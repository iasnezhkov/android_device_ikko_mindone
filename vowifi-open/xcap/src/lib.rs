// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub mod engine;
pub mod http;
pub mod tls_ffi;
pub mod wire;

#[cfg(test)]
mod tests {
    use std::collections::VecDeque;
    use std::io::{self, Read, Write};
    use std::net::TcpListener;
    use std::thread;

    use crate::engine::{CcciTransport, HandshakeState, XcapEngine};
    use crate::http::{
        build_http_request, decode_chunked_body, is_http_response_complete, parse_http_response,
        HttpError, HttpExchangeOutput, ParsedUrl, PlainTcpHttpClient, TlsHttpClient,
        MAX_RESPONSE_HEADER_BYTES,
    };
    use crate::wire::{
        AgentHdrType, AgentHeader, ApnProtocol, HttpMethod, TlsSessionMeta, XcapHttpRequest,
        XcapHttpResponse, XcapHttpType, XcapNetInfo, AGENT_HDR_SIZE, HTTP_STATUS_TRANSPORT_ERROR,
        MOD_AP_XCAP, MOD_MD_XCAP, MSG_ID_XCAP_HTTP_REQ, MSG_ID_XCAP_HTTP_RSP,
        XCAP_BUF_HTTP_BODY_OFFSET,
    };

    struct MockTransport {
        rx: VecDeque<u8>,
        tx: Vec<u8>,
    }

    impl MockTransport {
        fn new() -> Self {
            Self {
                rx: VecDeque::new(),
                tx: Vec::new(),
            }
        }

        fn push_rx(&mut self, data: &[u8]) {
            self.rx.extend(data);
        }
    }

    impl CcciTransport for MockTransport {
        fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            if self.rx.is_empty() {
                return Err(io::Error::new(io::ErrorKind::WouldBlock, "empty"));
            }
            let n = buf.len().min(self.rx.len());
            for slot in buf.iter_mut().take(n) {
                *slot = self.rx.pop_front().unwrap();
            }
            Ok(n)
        }

        fn write_all(&mut self, buf: &[u8]) -> io::Result<()> {
            self.tx.extend_from_slice(buf);
            Ok(())
        }
    }

    struct StubTlsClient {
        result: Result<HttpExchangeOutput, HttpError>,
    }

    impl TlsHttpClient for StubTlsClient {
        fn execute(&mut self, _req: &XcapHttpRequest) -> Result<HttpExchangeOutput, HttpError> {
            self.result.clone()
        }
    }

    #[test]
    fn agent_header_roundtrip() {
        let hdr = AgentHeader::http_rsp(7, XCAP_BUF_HTTP_BODY_OFFSET + 42).unwrap();
        let raw = hdr.encode();
        assert_eq!(raw.len(), AGENT_HDR_SIZE);
        let decoded = AgentHeader::decode(&raw).unwrap();
        assert_eq!(decoded, hdr);
        assert_eq!(decoded.length as usize, AGENT_HDR_SIZE + XCAP_BUF_HTTP_BODY_OFFSET + 42);
        assert_eq!(decoded.src_mod_id, MOD_AP_XCAP);
        assert_eq!(decoded.dest_mod_id, MOD_MD_XCAP);
        assert_eq!(decoded.msg_id, MSG_ID_XCAP_HTTP_RSP);
    }

    #[test]
    fn xcap_request_and_response_wire_roundtrip() {
        let req = XcapHttpRequest {
            url: "https://xcap.ims.mnc020.mcc440.pub.3gppnetwork.org/simservs.xml".to_string(),
            method: HttpMethod::Put,
            netinfo: XcapNetInfo {
                netid: 109,
                is_reuse_pdn: true,
                dnsv4: vec![[8, 8, 8, 8], [1, 1, 1, 1]],
                dnsv6: vec![[0x20, 0x01, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88]],
                apn_protocol: ApnProtocol::Ipv4v6,
            },
            timeout_ms: 15_000,
            always_trust: false,
            enable_gzip: true,
            dns_ipv4_first: true,
            http_type: XcapHttpType::GbaBsf,
            connection_ipv4v6_select: 2,
            dns_ttl: 300,
            reuse_connection: true,
            headers: vec![
                ("X-3GPP-Intended-Identity".to_string(), "sip:user@ims.example".to_string()),
                ("Content-Type".to_string(), "application/simservs+xml".to_string()),
            ],
            body: b"<simservs/>".to_vec(),
        };

        let encoded = req.encode().unwrap();
        assert_eq!(encoded.len(), XCAP_BUF_HTTP_BODY_OFFSET + 11);
        let decoded = XcapHttpRequest::decode(&encoded).unwrap();
        assert_eq!(decoded, req);

        let rsp = XcapHttpResponse {
            http_status_code: 200,
            content_type: "application/simservs+xml".to_string(),
            transport_error_code: 0,
            tls: TlsSessionMeta {
                tls_cipher_id: 0x1301,
                master_key: vec![0xaa; 48],
                session_id: vec![0xbb; 32],
                client_random: vec![0xcc; 32],
            },
            headers: vec![("ETag".to_string(), "\"v1\"".to_string())],
            body: b"<ok/>".to_vec(),
        };
        let rsp_bytes = rsp.encode().unwrap();
        assert_eq!(rsp_bytes.len(), XCAP_BUF_HTTP_BODY_OFFSET + 5);
        let rsp_dec = XcapHttpResponse::decode(&rsp_bytes).unwrap();
        assert_eq!(rsp_dec, rsp);
    }

    #[test]
    fn http_header_sanitization_rejects_crlf_injection() {
        let url = ParsedUrl::parse("http://127.0.0.1:8080/xcap").unwrap();
        let bad_val = vec![("X-Test".to_string(), "ok\r\nX-Injected: yes".to_string())];
        assert!(matches!(
            build_http_request(&url, HttpMethod::Get, &bad_val, &[], false),
            Err(HttpError::HeaderInjection(_))
        ));

        let bad_name = vec![("Bad Name".to_string(), "value".to_string())];
        assert!(matches!(
            build_http_request(&url, HttpMethod::Get, &bad_name, &[], false),
            Err(HttpError::HeaderInjection(_))
        ));

        assert!(matches!(
            ParsedUrl::parse("http://example.com/a\r\nEvil: 1"),
            Err(HttpError::InvalidUrl(_))
        ));
    }

    #[test]
    fn http_response_chunked_truncation_and_max_body_cap() {
        let raw_chunked = b"HTTP/1.1 200 OK\r\nContent-Type: application/xml\r\nTransfer-Encoding: chunked\r\n\r\n5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: done\r\n\r\n";
        let parsed = parse_http_response(raw_chunked, 1024).unwrap();
        assert_eq!(parsed.status_code, 200);
        assert_eq!(parsed.content_type, "application/xml");
        assert_eq!(parsed.body, b"hello world");

        let truncated_chunk = b"5\r\nhel";
        assert_eq!(decode_chunked_body(truncated_chunk, 1024), Err(HttpError::TruncatedBody));

        let oversize_chunk = b"a\r\n0123456789\r\n0\r\n\r\n";
        assert_eq!(
            decode_chunked_body(oversize_chunk, 8),
            Err(HttpError::BodyTooLarge { limit: 8 })
        );

        let truncated_cl = b"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabcd";
        assert_eq!(parse_http_response(truncated_cl, 1024), Err(HttpError::TruncatedBody));

        let conflicting = b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nabcd\r\n0\r\n\r\n";
        assert_eq!(parse_http_response(conflicting, 1024), Err(HttpError::ConflictingFraming));
    }

    #[test]
    fn loopback_tcp_http_server_roundtrip() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();

        let server = thread::spawn(move || {
            let (mut sock, _) = listener.accept().unwrap();
            let mut req_buf = [0u8; 2048];
            let n = sock.read(&mut req_buf).unwrap();
            let req_text = std::str::from_utf8(&req_buf[..n]).unwrap();
            assert!(req_text.starts_with("PUT /simservs HTTP/1.1\r\n"));
            assert!(req_text.contains("X-3GPP-Id: test\r\n"));
            assert!(req_text.ends_with("<cf/>"));

            let reply = b"HTTP/1.1 200 OK\r\nContent-Type: application/xml\r\nTransfer-Encoding: chunked\r\n\r\n7\r\n<saved>\r\n8\r\n</saved>\r\n0\r\n\r\n";
            sock.write_all(reply).unwrap();
        });

        let mut client = PlainTcpHttpClient {
            allow_private_when_unmarked: true,
            ..PlainTcpHttpClient::default()
        };
        let req = XcapHttpRequest {
            url: format!("http://{addr}/simservs"),
            method: HttpMethod::Put,
            netinfo: XcapNetInfo::default(),
            timeout_ms: 5000,
            always_trust: false,
            enable_gzip: false,
            dns_ipv4_first: true,
            http_type: XcapHttpType::Xcap,
            connection_ipv4v6_select: 1,
            dns_ttl: 60,
            reuse_connection: false,
            headers: vec![("X-3GPP-Id".to_string(), "test".to_string())],
            body: b"<cf/>".to_vec(),
        };

        let out = client.execute(&req).unwrap();
        server.join().unwrap();
        assert_eq!(out.status_code, 200);
        assert_eq!(out.content_type, "application/xml");
        assert_eq!(out.body, b"<saved></saved>");
    }

    #[test]
    fn default_client_blocks_loopback_link_local_and_private_ssrf_when_netid_zero() {
        let mut client = PlainTcpHttpClient::default();
        for url in [
            "http://127.0.0.1:8080/xcap",
            "http://[::1]:8080/xcap",
            "http://169.254.169.254/latest",
            "http://192.168.1.1/xcap",
            "http://10.0.0.1/xcap",
            "http://[fe80::1]:8080/xcap",
            "http://[fc00::1]:8080/xcap",
            "http://[::ffff:127.0.0.1]:8080/xcap",
        ] {
            let req = XcapHttpRequest {
                url: url.to_string(),
                method: HttpMethod::Get,
                netinfo: XcapNetInfo::default(),
                timeout_ms: 1000,
                always_trust: false,
                enable_gzip: false,
                dns_ipv4_first: true,
                http_type: XcapHttpType::Xcap,
                connection_ipv4v6_select: 0,
                dns_ttl: 60,
                reuse_connection: false,
                headers: Vec::new(),
                body: Vec::new(),
            };
            assert_eq!(
                client.execute(&req),
                Err(HttpError::ConnectFailed),
                "expected {url} to be blocked"
            );
        }
    }

    #[test]
    fn engine_handshake_request_and_error_flow() {
        let client = StubTlsClient {
            result: Ok(HttpExchangeOutput {
                status_code: 200,
                content_type: "text/xml".to_string(),
                headers: vec![("ETag".to_string(), "\"1\"".to_string())],
                body: b"<ok/>".to_vec(),
                tls: TlsSessionMeta {
                    tls_cipher_id: 0x1302,
                    master_key: vec![1, 2, 3, 4],
                    session_id: vec![5, 6],
                    client_random: vec![7, 8],
                },
            }),
        };

        let mut engine = XcapEngine::new(client);
        let mut transport = MockTransport::new();

        engine.send_handshake_req(&mut transport).unwrap();
        assert_eq!(engine.state(), HandshakeState::WaitingAck);
        let sent_hs = AgentHeader::decode(&transport.tx[..AGENT_HDR_SIZE]).unwrap();
        assert_eq!(sent_hs.hdr_type, AgentHdrType::HandshakeReq);
        assert_eq!(sent_hs.hdr_seq, 0);
        transport.tx.clear();

        let ack = AgentHeader {
            hdr_type: AgentHdrType::HandshakeAck,
            hdr_seq: 0,
            reserved: 0,
            length: 0,
            src_mod_id: 0,
            dest_mod_id: 0,
            sap_id: 0,
            msg_id: 0,
        };
        transport.push_rx(&ack.encode());
        assert!(engine.step(&mut transport).unwrap());
        assert_eq!(engine.state(), HandshakeState::Ready);

        let req = XcapHttpRequest {
            url: "https://xcap.example/test".to_string(),
            method: HttpMethod::Get,
            netinfo: XcapNetInfo::default(),
            timeout_ms: 5000,
            always_trust: false,
            enable_gzip: false,
            dns_ipv4_first: true,
            http_type: XcapHttpType::GbaBsf,
            connection_ipv4v6_select: 0,
            dns_ttl: 60,
            reuse_connection: false,
            headers: Vec::new(),
            body: Vec::new(),
        };
        let req_payload = req.encode().unwrap();
        let req_hdr = AgentHeader {
            hdr_type: AgentHdrType::Data,
            hdr_seq: 1,
            reserved: 0,
            length: (AGENT_HDR_SIZE + req_payload.len()) as u32,
            src_mod_id: MOD_MD_XCAP,
            dest_mod_id: MOD_AP_XCAP,
            sap_id: 0,
            msg_id: MSG_ID_XCAP_HTTP_REQ,
        };
        transport.push_rx(&req_hdr.encode());
        transport.push_rx(&req_payload);
        assert!(engine.step(&mut transport).unwrap());

        let rsp_hdr = AgentHeader::decode(&transport.tx[..AGENT_HDR_SIZE]).unwrap();
        assert_eq!(rsp_hdr.hdr_type, AgentHdrType::Data);
        assert_eq!(rsp_hdr.hdr_seq, 1);
        assert_eq!(rsp_hdr.msg_id, MSG_ID_XCAP_HTTP_RSP);
        let rsp = XcapHttpResponse::decode(&transport.tx[AGENT_HDR_SIZE..]).unwrap();
        assert_eq!(rsp.http_status_code, 200);
        assert_eq!(rsp.tls.tls_cipher_id, 0x1302);
        assert_eq!(rsp.body, b"<ok/>");
        transport.tx.clear();

        engine.client_mut().result = Err(HttpError::Timeout);
        let req_hdr2 = AgentHeader {
            hdr_type: AgentHdrType::Data,
            hdr_seq: 2,
            reserved: 0,
            length: (AGENT_HDR_SIZE + req_payload.len()) as u32,
            src_mod_id: MOD_MD_XCAP,
            dest_mod_id: MOD_AP_XCAP,
            sap_id: 0,
            msg_id: MSG_ID_XCAP_HTTP_REQ,
        };
        transport.push_rx(&req_hdr2.encode());
        transport.push_rx(&req_payload);
        assert!(engine.step(&mut transport).unwrap());

        let err_rsp = XcapHttpResponse::decode(&transport.tx[AGENT_HDR_SIZE..]).unwrap();
        assert_eq!(err_rsp.http_status_code, HTTP_STATUS_TRANSPORT_ERROR);
        assert_eq!(err_rsp.transport_error_code, 28);
    }

    #[test]
    fn url_parser_ipv6_ports_and_rejections() {
        let v6 = ParsedUrl::parse("https://[2001:db8::1]:8443/simservs?q=1").unwrap();
        assert_eq!(v6.host, "2001:db8::1");
        assert_eq!(v6.port, 8443);
        assert_eq!(v6.host_header, "[2001:db8::1]:8443");
        assert_eq!(v6.target, "/simservs?q=1");

        let v6_def = ParsedUrl::parse("https://[2001:db8::1]").unwrap();
        assert_eq!(v6_def.port, 443);
        assert_eq!(v6_def.host_header, "[2001:db8::1]");
        assert_eq!(v6_def.target, "/");

        assert!(ParsedUrl::parse("https://user@example.com/a").is_err());
        assert!(ParsedUrl::parse("http://example.com:0/a").is_err());
        assert!(ParsedUrl::parse("ftp://example.com/a").is_err());
    }

    #[test]
    fn engine_eintr_recovery_and_sequence_mismatch() {
        struct EintrTransport {
            inner: MockTransport,
            inject_eintr_once: bool,
        }

        impl CcciTransport for EintrTransport {
            fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
                if self.inject_eintr_once {
                    self.inject_eintr_once = false;
                    return Err(io::Error::new(io::ErrorKind::Interrupted, "eintr"));
                }
                self.inner.read(buf)
            }

            fn write_all(&mut self, buf: &[u8]) -> io::Result<()> {
                self.inner.write_all(buf)
            }
        }

        let client = StubTlsClient {
            result: Ok(HttpExchangeOutput {
                status_code: 204,
                content_type: String::new(),
                headers: Vec::new(),
                body: Vec::new(),
                tls: TlsSessionMeta::default(),
            }),
        };
        let mut engine = XcapEngine::new(client);
        let mut tr = EintrTransport {
            inner: MockTransport::new(),
            inject_eintr_once: true,
        };
        engine.send_handshake_req(&mut tr).unwrap();

        let ack = AgentHeader {
            hdr_type: AgentHdrType::HandshakeAck,
            hdr_seq: 0,
            reserved: 0,
            length: 0,
            src_mod_id: 0,
            dest_mod_id: 0,
            sap_id: 0,
            msg_id: 0,
        };
        tr.inner.push_rx(&ack.encode());
        assert!(engine.step(&mut tr).unwrap());
        assert_eq!(engine.state(), HandshakeState::Ready);

        let bad_seq = AgentHeader {
            hdr_type: AgentHdrType::HandshakeAck,
            hdr_seq: 9,
            reserved: 0,
            length: 0,
            src_mod_id: 0,
            dest_mod_id: 0,
            sap_id: 0,
            msg_id: 0,
        };
        tr.inner.push_rx(&bad_seq.encode());
        assert!(matches!(
            engine.step(&mut tr),
            Err(crate::engine::EngineError::SequenceMismatch { expected: 1, got: 9 })
        ));
    }

    #[test]
    fn loopback_tcp_rejects_oversize_body_and_handles_204() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();

        let server = thread::spawn(move || {
            {
                let (mut s1, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s1.read(&mut req_buf).unwrap();
                s1.write_all(b"HTTP/1.1 204 No Content\r\n\r\n").unwrap();
            }
            {
                let (mut s2, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s2.read(&mut req_buf).unwrap();
                s2.write_all(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 32\r\n\r\n01234567890123456789012345678901",
                )
                .unwrap();
            }
        });

        let mut client = PlainTcpHttpClient {
            max_body_len: 16,
            allow_private_when_unmarked: true,
        };
        let req = XcapHttpRequest {
            url: format!("http://{addr}/check"),
            method: HttpMethod::Get,
            netinfo: XcapNetInfo::default(),
            timeout_ms: 5000,
            always_trust: false,
            enable_gzip: true,
            dns_ipv4_first: true,
            http_type: XcapHttpType::Xcap,
            connection_ipv4v6_select: 1,
            dns_ttl: 60,
            reuse_connection: false,
            headers: Vec::new(),
            body: Vec::new(),
        };
        let r1 = client.execute(&req).unwrap();
        assert_eq!(r1.status_code, 204);
        assert!(r1.body.is_empty());

        let r2 = client.execute(&req);
        assert_eq!(r2, Err(HttpError::BodyTooLarge { limit: 16 }));
        server.join().unwrap();
    }

    #[test]
    fn build_request_forces_identity_close_and_sanitizes_host() {
        let url = ParsedUrl::parse("https://xcap.carrier.test:8443/simservs").unwrap();
        let caller_hdrs = vec![
            ("Host".to_string(), "spoofed.example".to_string()),
            ("Connection".to_string(), "keep-alive".to_string()),
            ("Accept-Encoding".to_string(), "gzip, br".to_string()),
            ("X-Custom".to_string(), "ok".to_string()),
        ];
        let req_bytes =
            build_http_request(&url, HttpMethod::Get, &caller_hdrs, &[], true).unwrap();
        let req_str = std::str::from_utf8(&req_bytes).unwrap();
        assert!(req_str.contains("Host: xcap.carrier.test:8443\r\n"));
        assert!(!req_str.contains("spoofed.example"));
        assert!(req_str.contains("Accept-Encoding: identity\r\n"));
        assert!(!req_str.contains("gzip"));
        assert!(req_str.contains("Connection: close\r\n"));
        assert!(!req_str.contains("keep-alive"));
        assert!(req_str.contains("X-Custom: ok\r\n"));

        let dup_host = vec![
            ("Host".to_string(), "a.test".to_string()),
            ("host".to_string(), "b.test".to_string()),
        ];
        assert!(matches!(
            build_http_request(&url, HttpMethod::Get, &dup_host, &[], false),
            Err(HttpError::HeaderInjection(_))
        ));
    }

    #[test]
    fn parse_response_handles_1xx_interim_and_rejects_smuggling_vectors() {
        let with_100 = b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </a.xml>; rel=preload\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: application/xml\r\nContent-Length: 5\r\n\r\n<ok/>";
        assert!(is_http_response_complete(with_100));
        let parsed = parse_http_response(with_100, 1024).unwrap();
        assert_eq!(parsed.status_code, 200);
        assert_eq!(parsed.content_type, "application/xml");
        assert_eq!(parsed.body, b"<ok/>");

        let only_100 = b"HTTP/1.1 100 Continue\r\n\r\n";
        assert!(!is_http_response_complete(only_100));
        assert!(matches!(
            parse_http_response(only_100, 1024),
            Err(HttpError::MalformedResponse(_))
        ));

        let status_101 = b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: h2c\r\n\r\n";
        assert!(is_http_response_complete(status_101));
        assert_eq!(parse_http_response(status_101, 1024).unwrap().status_code, 101);

        let space_before_colon = b"HTTP/1.1 200 OK\r\nContent-Length : 4\r\n\r\ntest";
        assert!(matches!(
            parse_http_response(space_before_colon, 1024),
            Err(HttpError::HeaderInjection(_))
        ));

        let leading_space_name = b"HTTP/1.1 200 OK\r\n X-Foo: bar\r\nContent-Length: 0\r\n\r\n";
        assert!(matches!(
            parse_http_response(leading_space_name, 1024),
            Err(HttpError::HeaderInjection(_))
        ));

        let plus_cl = b"HTTP/1.1 200 OK\r\nContent-Length: +4\r\n\r\ntest";
        assert!(matches!(
            parse_http_response(plus_cl, 1024),
            Err(HttpError::MalformedResponse(_))
        ));

        let te_gzip_chunked = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n4\r\ntest\r\n0\r\n\r\n";
        assert!(matches!(
            parse_http_response(te_gzip_chunked, 1024),
            Err(HttpError::MalformedResponse(_))
        ));

        let te_dup_chunked = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n4\r\ntest\r\n0\r\n\r\n";
        assert!(matches!(
            parse_http_response(te_dup_chunked, 1024),
            Err(HttpError::MalformedResponse(_))
        ));
    }

    #[test]
    fn loopback_tcp_keepalive_does_not_hang_and_exact_cap_succeeds() {
        use std::sync::mpsc;
        use std::time::{Duration, Instant};

        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let (done_tx, done_rx) = mpsc::channel::<()>();

        let server = thread::spawn(move || {
            let mut held_sockets = Vec::new();
            {
                let (mut s, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s.read(&mut req_buf).unwrap();
                s.write_all(b"HTTP/1.1 100 Continue\r\n\r\n").unwrap();
                s.write_all(b"HTTP/1.1 200 OK\r\nConnection: keep-alive\r\nContent-Length: 5\r\n\r\nhello")
                    .unwrap();
                held_sockets.push(s);
            }
            {
                let (mut s, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s.read(&mut req_buf).unwrap();
                s.write_all(b"HTTP/1.1 200 OK\r\nConnection: keep-alive\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n")
                    .unwrap();
                held_sockets.push(s);
            }
            {
                let (mut s, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s.read(&mut req_buf).unwrap();
                let mut interim = String::from("HTTP/1.1 100 Continue\r\n");
                while interim.len() + 20 <= 4092 {
                    interim.push_str("X-Int: 01234567890\r\n");
                }
                let rem_i = 4092 - interim.len();
                if rem_i >= 7 {
                    interim.push_str("X-I: ");
                    interim.extend(std::iter::repeat_n('a', rem_i - 7));
                    interim.push_str("\r\n");
                }
                interim.push_str("\r\n");
                assert_eq!(interim.len(), 4094);

                let mut final_hdr = String::from("HTTP/1.1 200 OK\r\n");
                while final_hdr.len() + 20 <= MAX_RESPONSE_HEADER_BYTES {
                    final_hdr.push_str("X-Pad: 01234567890\r\n");
                }
                let rem_f = MAX_RESPONSE_HEADER_BYTES - final_hdr.len();
                if rem_f >= 7 {
                    final_hdr.push_str("X-F: ");
                    final_hdr.extend(std::iter::repeat_n('b', rem_f - 7));
                    final_hdr.push_str("\r\n");
                }
                assert_eq!(final_hdr.len(), MAX_RESPONSE_HEADER_BYTES);
                final_hdr.push_str("\r\n");

                let body = [b'z'; 64];
                assert_eq!(
                    interim.len() + final_hdr.len() + body.len(),
                    MAX_RESPONSE_HEADER_BYTES + 64 + 4096
                );
                s.write_all(interim.as_bytes()).unwrap();
                s.write_all(final_hdr.as_bytes()).unwrap();
                s.write_all(&body).unwrap();
            }
            {
                let (mut s, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 1024];
                let _ = s.read(&mut req_buf).unwrap();
                let mut interim = String::from("HTTP/1.1 100 Continue\r\n");
                while interim.len() + 20 <= 4092 {
                    interim.push_str("X-Int: 01234567890\r\n");
                }
                let rem_i = 4092 - interim.len();
                if rem_i >= 7 {
                    interim.push_str("X-I: ");
                    interim.extend(std::iter::repeat_n('a', rem_i - 7));
                    interim.push_str("\r\n");
                }
                interim.push_str("\r\n");
                let mut final_hdr = String::from("HTTP/1.1 200 OK\r\n");
                while final_hdr.len() + 20 <= MAX_RESPONSE_HEADER_BYTES {
                    final_hdr.push_str("X-Pad: 01234567890\r\n");
                }
                let rem_f = MAX_RESPONSE_HEADER_BYTES - final_hdr.len();
                if rem_f >= 7 {
                    final_hdr.push_str("X-F: ");
                    final_hdr.extend(std::iter::repeat_n('b', rem_f - 7));
                    final_hdr.push_str("\r\n");
                }
                final_hdr.push_str("\r\n");
                s.write_all(interim.as_bytes()).unwrap();
                s.write_all(final_hdr.as_bytes()).unwrap();
                s.write_all(&[b'z'; 65]).unwrap();
            }
            let _ = done_rx.recv_timeout(Duration::from_secs(5));
            drop(held_sockets);
        });

        let mut client = PlainTcpHttpClient {
            max_body_len: 64,
            allow_private_when_unmarked: true,
        };
        let req = XcapHttpRequest {
            url: format!("http://{addr}/ka"),
            method: HttpMethod::Get,
            netinfo: XcapNetInfo::default(),
            timeout_ms: 4000,
            always_trust: false,
            enable_gzip: true,
            dns_ipv4_first: true,
            http_type: XcapHttpType::Xcap,
            connection_ipv4v6_select: 1,
            dns_ttl: 60,
            reuse_connection: false,
            headers: vec![("Connection".to_string(), "keep-alive".to_string())],
            body: Vec::new(),
        };

        let t0 = Instant::now();
        let r1 = client.execute(&req).unwrap();
        assert_eq!(r1.status_code, 200);
        assert_eq!(r1.body, b"hello");

        let r2 = client.execute(&req).unwrap();
        assert_eq!(r2.status_code, 200);
        assert_eq!(r2.body, b"abc");
        assert!(t0.elapsed() < Duration::from_secs(2));

        let r3 = client.execute(&req).unwrap();
        assert_eq!(r3.status_code, 200);
        assert_eq!(r3.body.len(), 64);

        let r4 = client.execute(&req);
        assert_eq!(r4, Err(HttpError::BodyTooLarge { limit: 64 }));

        let _ = done_tx.send(());
        server.join().unwrap();
    }
}
