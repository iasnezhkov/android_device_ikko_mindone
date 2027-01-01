// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub mod channels;
pub mod engine;
pub mod netlink;
pub mod wire;

#[cfg(test)]
mod tests {
    use std::collections::VecDeque;
    use std::io::{self, Read, Write};
    use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
    use std::time::Duration;

    use crate::channels::{connect_tcp_with_pre_bind, ChannelConfig};
    use crate::engine::{BipEngine, BipTransport};
    use crate::netlink::{
        WlanStatus, AF_INET6_U8, AF_INET_U8, IFA_LOCAL, IFF_RUNNING_U32, IFF_UP_U32,
        IFLA_IFNAME, RTA_OIF, RTM_DELADDR, RTM_DELLINK, RTM_DELROUTE, RTM_NEWADDR, RTM_NEWLINK,
        RTM_NEWROUTE,
    };
    use crate::wire::{
        decode_frame, decode_message, encode_handshake_req, encode_handshake_rsp,
        encode_ilm_frame, encode_message, AgentFrame, AgentHeader, BipMessage, BipProtocol,
        FrameDecoder, HandshakeInfo, WireError, AGENT_HDR_LEN, CLOSE_ACTION_ALL,
        CLOSE_ACTION_CLIENT_ONLY, HANDSHAKE_RSP_TOTAL_LEN, IPPROTO_TCP_U32, LINK_STATUS_CLOSED,
        LINK_STATUS_ESTABLISHED, LINK_STATUS_LISTEN, MAX_BIP_DATA_LEN, MAX_DECODER_BUFFER,
        MAX_PKT_DATA_LEN, PKT_TYPE_DATA, PKT_TYPE_HANDSHAKE_REQ, STATUS_CLOSED,
        STATUS_ERR_PARAM, STATUS_ESTABLISHED, STATUS_LISTEN,
    };

    struct MockTransport {
        rx_chunks: VecDeque<io::Result<Vec<u8>>>,
        tx_frames: Vec<Vec<u8>>,
        fail_write_once: Option<io::ErrorKind>,
    }

    impl MockTransport {
        fn new() -> Self {
            Self {
                rx_chunks: VecDeque::new(),
                tx_frames: Vec::new(),
                fail_write_once: None,
            }
        }

        fn push_rx(&mut self, bytes: Vec<u8>) {
            self.rx_chunks.push_back(Ok(bytes));
        }

        fn push_rx_err(&mut self, kind: io::ErrorKind) {
            self.rx_chunks
                .push_back(Err(io::Error::new(kind, "injected")));
        }

        fn pop_tx_message(&mut self) -> BipMessage {
            assert!(!self.tx_frames.is_empty(), "expected TX frame");
            let raw = self.tx_frames.remove(0);
            let (frame, consumed) = decode_frame(&raw).expect("valid tx frame");
            assert_eq!(consumed, raw.len());
            match frame {
                AgentFrame::Data(pkt) => decode_message(&pkt).expect("valid bip msg"),
                other => panic!("expected Data frame, got {other:?}"),
            }
        }
    }

    impl BipTransport for MockTransport {
        fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            match self.rx_chunks.pop_front() {
                None => Err(io::Error::new(io::ErrorKind::WouldBlock, "empty")),
                Some(Err(e)) => Err(e),
                Some(Ok(chunk)) => {
                    let n = chunk.len().min(buf.len());
                    buf[..n].copy_from_slice(&chunk[..n]);
                    if n < chunk.len() {
                        self.rx_chunks.push_front(Ok(chunk[n..].to_vec()));
                    }
                    Ok(n)
                }
            }
        }

        fn write_all(&mut self, buf: &[u8]) -> io::Result<()> {
            if let Some(kind) = self.fail_write_once.take() {
                return Err(io::Error::new(kind, "injected write err"));
            }
            self.tx_frames.push(buf.to_vec());
            Ok(())
        }
    }

    fn loopback_config() -> ChannelConfig {
        ChannelConfig {
            uicc_bind_ip: Ipv4Addr::LOCALHOST,
            allow_private_destinations: true,
            connect_timeout: Duration::from_secs(2),
            io_timeout: Duration::from_secs(2),
        }
    }

    fn reserve_loopback_port() -> u16 {
        let probe = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).expect("ephemeral bind");
        probe.local_addr().expect("local addr").port()
    }

    fn encode_req_bytes(seq: u32, msg: &BipMessage) -> Vec<u8> {
        let pkt = encode_message(seq, msg).expect("encode msg");
        encode_ilm_frame(&pkt).expect("encode frame")
    }

    #[test]
    fn handshake_12b_req_and_26b_rsp_roundtrip() {
        let req = encode_handshake_req();
        assert_eq!(req.len(), AGENT_HDR_LEN);
        assert_eq!(
            u32::from_le_bytes([req[0], req[1], req[2], req[3]]),
            PKT_TYPE_HANDSHAKE_REQ
        );
        let (decoded_req, n) = decode_frame(&req).unwrap();
        assert_eq!(n, AGENT_HDR_LEN);
        assert_eq!(decoded_req, AgentFrame::HandshakeReq);

        let info = HandshakeInfo {
            md_buf_size: 4096,
            queue_capacity: 16,
        };
        let rsp = encode_handshake_rsp(info);
        assert_eq!(rsp.len(), HANDSHAKE_RSP_TOTAL_LEN);
        let (decoded_rsp, n2) = decode_frame(&rsp).unwrap();
        assert_eq!(n2, HANDSHAKE_RSP_TOTAL_LEN);
        assert_eq!(decoded_rsp, AgentFrame::HandshakeRsp(info));
    }

    #[test]
    fn wire_roundtrip_all_message_types() {
        let messages = vec![
            BipMessage::UiccCreateConnectionReq {
                sim_id: 0,
                channel_id: 2,
                port: 8080,
                protocol: IPPROTO_TCP_U32,
            },
            BipMessage::UiccCreateConnectionRsp {
                sim_id: 0,
                channel_id: 2,
                status: STATUS_LISTEN,
                link_status: LINK_STATUS_LISTEN,
            },
            BipMessage::UiccCloseConnectionReq {
                sim_id: 1,
                channel_id: 6,
                close_action: CLOSE_ACTION_ALL,
            },
            BipMessage::UiccSendDataReq {
                sim_id: 0,
                channel_id: 0,
                data: b"hello uicc".to_vec(),
            },
            BipMessage::UiccSendDataRsp {
                sim_id: 0,
                channel_id: 0,
                status: STATUS_ESTABLISHED,
            },
            BipMessage::UiccRecvDataInd {
                sim_id: 3,
                channel_id: 6,
                status: STATUS_ESTABLISHED,
                data: vec![0xAA; MAX_BIP_DATA_LEN],
            },
            BipMessage::UiccRecvDataCnf {
                sim_id: 3,
                channel_id: 6,
            },
            BipMessage::UiccSimErrorInd { sim_id: 2 },
            BipMessage::UiccSimErrorRsp {
                sim_id: 2,
                status: STATUS_CLOSED,
                link_status: LINK_STATUS_CLOSED,
            },
            BipMessage::UiccChannelStatusInd {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
                link_status: LINK_STATUS_ESTABLISHED,
            },
            BipMessage::ClientOpenChannelReq {
                sim_id: 0,
                channel_id: 3,
                addr: IpAddr::V4(Ipv4Addr::new(127, 0, 0, 1)),
                port: 443,
                protocol: BipProtocol::Tcp,
                bind_wlan: true,
            },
            BipMessage::ClientOpenChannelReq {
                sim_id: 1,
                channel_id: 4,
                addr: IpAddr::V6(Ipv6Addr::LOCALHOST),
                port: 53,
                protocol: BipProtocol::Udp,
                bind_wlan: false,
            },
            BipMessage::WifiStatusRsp {
                sim_id: 0,
                connected: true,
                ipv4: Some(Ipv4Addr::new(192, 168, 1, 42)),
                ipv6: Some(Ipv6Addr::new(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1)),
            },
        ];
        for (i, msg) in messages.iter().enumerate() {
            let pkt = encode_message((i + 1) as u32, msg).unwrap();
            let raw = encode_ilm_frame(&pkt).unwrap();
            let (frame, consumed) = decode_frame(&raw).unwrap();
            assert_eq!(consumed, raw.len());
            match frame {
                AgentFrame::Data(decoded_pkt) => {
                    let decoded_msg = decode_message(&decoded_pkt).unwrap();
                    assert_eq!(&decoded_msg, msg);
                }
                _ => panic!("expected Data"),
            }
        }
    }

    #[test]
    fn decoder_handles_split_and_coalesced_frames() {
        let f1 = encode_req_bytes(
            1,
            &BipMessage::UiccCreateConnectionReq {
                sim_id: 0,
                channel_id: 0,
                port: 1234,
                protocol: IPPROTO_TCP_U32,
            },
        );
        let f2 = encode_req_bytes(2, &BipMessage::UiccSimErrorInd { sim_id: 1 });
        let mut combined = Vec::new();
        combined.extend_from_slice(&f1);
        combined.extend_from_slice(&f2);

        let mut dec = FrameDecoder::new();
        let mut out = Vec::new();
        for chunk in combined.chunks(7) {
            dec.push(chunk).unwrap();
            while let Some(fr) = dec.next_frame().unwrap() {
                out.push(fr);
            }
        }
        assert_eq!(out.len(), 2);
        assert_eq!(dec.pending_len(), 0);
    }

    #[test]
    fn decoder_recovers_after_malformed_header_instead_of_wedging() {
        let good = encode_req_bytes(9, &BipMessage::UiccSimErrorInd { sim_id: 1 });

        let malformed: Vec<Vec<u8>> = vec![
            AgentHeader {
                pkt_type: 0xDEAD_BEEF,
                pkt_seq: 7,
                pkt_data_len: 0,
            }
            .encode()
            .to_vec(),
            AgentHeader {
                pkt_type: PKT_TYPE_DATA,
                pkt_seq: 7,
                pkt_data_len: (MAX_PKT_DATA_LEN + 1) as u32,
            }
            .encode()
            .to_vec(),
            {
                let mut short_data = AgentHeader {
                    pkt_type: PKT_TYPE_DATA,
                    pkt_seq: 7,
                    pkt_data_len: 4,
                }
                .encode()
                .to_vec();
                short_data.extend_from_slice(&[0u8; 4]);
                short_data
            },
        ];

        for bad in malformed {
            let mut dec = FrameDecoder::new();
            dec.push(&bad).unwrap();
            assert!(dec.next_frame().is_err());
            assert_eq!(dec.pending_len(), 0);

            dec.push(&good).unwrap();
            let frame = dec.next_frame().unwrap().expect("good frame after malformed");
            match frame {
                AgentFrame::Data(pkt) => assert_eq!(pkt.seq, 9),
                other => panic!("unexpected frame after recovery: {other:?}"),
            }
            assert_eq!(dec.pending_len(), 0);
            assert!(dec.next_frame().unwrap().is_none());
        }

        let mut dec = FrameDecoder::new();
        dec.push(&[0xFFu8; AGENT_HDR_LEN]).unwrap();
        assert!(dec.next_frame().is_err());
        assert_eq!(dec.pending_len(), 0);
        dec.push(&good).unwrap();
        assert!(dec.next_frame().unwrap().is_some());
    }

    #[test]
    fn wire_rejects_truncation_overflow_and_bounds() {
        assert_eq!(decode_frame(&[0u8; 4]), Err(WireError::Truncated));

        let bad_type = AgentHeader {
            pkt_type: 0xDEAD_BEEF,
            pkt_seq: 0,
            pkt_data_len: 0,
        }
        .encode();
        assert_eq!(
            decode_frame(&bad_type),
            Err(WireError::UnknownPacketType(0xDEAD_BEEF))
        );

        let oversized = AgentHeader {
            pkt_type: PKT_TYPE_DATA,
            pkt_seq: 1,
            pkt_data_len: (MAX_PKT_DATA_LEN + 1) as u32,
        }
        .encode();
        assert_eq!(
            decode_frame(&oversized),
            Err(WireError::PacketTooLarge((MAX_PKT_DATA_LEN + 1) as u32))
        );

        let bad_data = encode_message(
            1,
            &BipMessage::UiccSendDataReq {
                sim_id: 0,
                channel_id: 0,
                data: vec![0u8; MAX_BIP_DATA_LEN + 1],
            },
        );
        assert_eq!(
            bad_data,
            Err(WireError::DataLengthOutOfRange((MAX_BIP_DATA_LEN + 1) as u16))
        );

        let bad_slot = encode_message(
            1,
            &BipMessage::UiccCreateConnectionReq {
                sim_id: 4,
                channel_id: 0,
                port: 80,
                protocol: IPPROTO_TCP_U32,
            },
        );
        assert_eq!(
            bad_slot,
            Err(WireError::InvalidSlot {
                sim_id: 4,
                channel_id: 0
            })
        );

        let mut dec = FrameDecoder::new();
        assert_eq!(
            dec.push(&vec![0u8; MAX_DECODER_BUFFER + 1]),
            Err(WireError::BufferOverflow)
        );
    }

    #[test]
    fn default_config_binds_loopback_and_blocks_ssrf_and_privileged_ports() {
        let cfg = ChannelConfig::default();
        assert_eq!(cfg.uicc_bind_ip, Ipv4Addr::LOCALHOST);
        assert!(!cfg.allow_private_destinations);

        let mut mgr = crate::channels::ChannelManager::new(cfg);
        assert_eq!(
            mgr.uicc_create_connection(0, 0, 80, IPPROTO_TCP_U32),
            (STATUS_ERR_PARAM, LINK_STATUS_CLOSED)
        );
        let mut bad_bind = crate::channels::ChannelManager::new(ChannelConfig {
            uicc_bind_ip: Ipv4Addr::UNSPECIFIED,
            ..cfg
        });
        assert_eq!(
            bad_bind.uicc_create_connection(0, 0, 8080, IPPROTO_TCP_U32),
            (STATUS_ERR_PARAM, LINK_STATUS_CLOSED)
        );

        let blocked_addrs = [
            IpAddr::V4(Ipv4Addr::LOCALHOST),
            IpAddr::V4(Ipv4Addr::UNSPECIFIED),
            IpAddr::V4(Ipv4Addr::new(169, 254, 169, 254)),
            IpAddr::V4(Ipv4Addr::new(10, 0, 0, 1)),
            IpAddr::V4(Ipv4Addr::new(192, 168, 1, 1)),
            IpAddr::V4(Ipv4Addr::new(172, 16, 0, 1)),
            IpAddr::V4(Ipv4Addr::new(224, 0, 0, 1)),
            IpAddr::V4(Ipv4Addr::BROADCAST),
            IpAddr::V6(Ipv6Addr::LOCALHOST),
            IpAddr::V6(Ipv6Addr::UNSPECIFIED),
            IpAddr::V6(Ipv4Addr::LOCALHOST.to_ipv6_mapped()),
            IpAddr::V6(Ipv4Addr::new(192, 168, 1, 1).to_ipv6_mapped()),
            IpAddr::V6("fe80::1".parse().unwrap()),
            IpAddr::V6("fc00::1".parse().unwrap()),
        ];
        for addr in blocked_addrs {
            assert_eq!(
                mgr.client_open_channel(0, 0, addr, 80, BipProtocol::Tcp, false),
                (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
                "expected {addr} to be rejected"
            );
        }
    }

    #[test]
    fn engine_handshake_recovers_from_eintr_and_eagain() {
        let mut engine = BipEngine::new(loopback_config());
        let mut transport = MockTransport::new();
        transport.fail_write_once = Some(io::ErrorKind::Interrupted);
        transport.push_rx_err(io::ErrorKind::Interrupted);
        transport.push_rx_err(io::ErrorKind::WouldBlock);
        let rsp = encode_handshake_rsp(HandshakeInfo {
            md_buf_size: 2048,
            queue_capacity: 8,
        });
        transport.push_rx(rsp[..10].to_vec());
        transport.push_rx(rsp[10..].to_vec());

        let info = engine.perform_handshake(&mut transport, 10).unwrap();
        assert_eq!(info.md_buf_size, 2048);
        assert_eq!(info.queue_capacity, 8);
        assert_eq!(transport.tx_frames.len(), 1);
        assert_eq!(transport.tx_frames[0], encode_handshake_req());
    }

    #[test]
    fn uicc_server_tcp_loopback_lifecycle() {
        let port = reserve_loopback_port();
        let mut engine = BipEngine::new(loopback_config());
        let mut transport = MockTransport::new();

        transport.push_rx(encode_req_bytes(
            1,
            &BipMessage::UiccCreateConnectionReq {
                sim_id: 0,
                channel_id: 1,
                port,
                protocol: IPPROTO_TCP_U32,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccCreateConnectionRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_LISTEN,
                link_status: LINK_STATUS_LISTEN,
            }
        );

        let mut client = TcpStream::connect((Ipv4Addr::LOCALHOST, port)).unwrap();
        client
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();

        for _ in 0..20 {
            engine.step(&mut transport).unwrap();
            if !transport.tx_frames.is_empty() {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccChannelStatusInd {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
                link_status: LINK_STATUS_ESTABLISHED,
            }
        );

        client.write_all(b"ping-from-peer").unwrap();
        for _ in 0..20 {
            engine.step(&mut transport).unwrap();
            if !transport.tx_frames.is_empty() {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccRecvDataInd {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
                data: b"ping-from-peer".to_vec(),
            }
        );

        transport.push_rx(encode_req_bytes(
            2,
            &BipMessage::UiccRecvDataCnf {
                sim_id: 0,
                channel_id: 1,
            },
        ));
        transport.push_rx(encode_req_bytes(
            3,
            &BipMessage::UiccSendDataReq {
                sim_id: 0,
                channel_id: 1,
                data: b"pong-from-sim".to_vec(),
            },
        ));
        engine.step(&mut transport).unwrap();
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccSendDataRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
            }
        );
        let mut reply_buf = [0u8; 32];
        let n = client.read(&mut reply_buf).unwrap();
        assert_eq!(&reply_buf[..n], b"pong-from-sim");

        transport.push_rx(encode_req_bytes(
            4,
            &BipMessage::UiccCloseConnectionReq {
                sim_id: 0,
                channel_id: 1,
                close_action: CLOSE_ACTION_CLIENT_ONLY,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccCloseConnectionRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_LISTEN,
                link_status: LINK_STATUS_LISTEN,
            }
        );

        transport.push_rx(encode_req_bytes(
            5,
            &BipMessage::UiccCloseConnectionReq {
                sim_id: 0,
                channel_id: 1,
                close_action: 99,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccCloseConnectionRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ERR_PARAM,
                link_status: LINK_STATUS_LISTEN,
            }
        );

        transport.push_rx(encode_req_bytes(
            6,
            &BipMessage::UiccCloseConnectionReq {
                sim_id: 0,
                channel_id: 1,
                close_action: CLOSE_ACTION_ALL,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccCloseConnectionRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_CLOSED,
                link_status: LINK_STATUS_CLOSED,
            }
        );
    }

    #[test]
    fn client_tcp_and_udp_loopback_sockets() {
        let tcp_server = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let tcp_port = tcp_server.local_addr().unwrap().port();
        let udp_peer = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let udp_port = udp_peer.local_addr().unwrap().port();
        udp_peer
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();

        let mut engine = BipEngine::new(loopback_config());
        let mut transport = MockTransport::new();

        transport.push_rx(encode_req_bytes(
            1,
            &BipMessage::ClientOpenChannelReq {
                sim_id: 0,
                channel_id: 0,
                addr: IpAddr::V4(Ipv4Addr::LOCALHOST),
                port: tcp_port,
                protocol: BipProtocol::Tcp,
                bind_wlan: false,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientOpenChannelRsp {
                sim_id: 0,
                channel_id: 0,
                status: STATUS_ESTABLISHED,
                link_status: LINK_STATUS_ESTABLISHED,
            }
        );

        let (mut accepted, _) = tcp_server.accept().unwrap();
        accepted
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();

        transport.push_rx(encode_req_bytes(
            2,
            &BipMessage::ClientSendDataReq {
                sim_id: 0,
                channel_id: 0,
                data: b"bip-tcp-tx".to_vec(),
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientSendDataRsp {
                sim_id: 0,
                channel_id: 0,
                status: STATUS_ESTABLISHED,
            }
        );
        let mut buf = [0u8; 32];
        let n = accepted.read(&mut buf).unwrap();
        assert_eq!(&buf[..n], b"bip-tcp-tx");

        accepted.write_all(b"bip-tcp-rx").unwrap();
        for _ in 0..20 {
            engine.step(&mut transport).unwrap();
            if !transport.tx_frames.is_empty() {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientRecvDataInd {
                sim_id: 0,
                channel_id: 0,
                status: STATUS_ESTABLISHED,
                data: b"bip-tcp-rx".to_vec(),
            }
        );

        transport.push_rx(encode_req_bytes(
            3,
            &BipMessage::ClientOpenChannelReq {
                sim_id: 0,
                channel_id: 1,
                addr: IpAddr::V4(Ipv4Addr::LOCALHOST),
                port: udp_port,
                protocol: BipProtocol::Udp,
                bind_wlan: false,
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientOpenChannelRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
                link_status: LINK_STATUS_ESTABLISHED,
            }
        );

        transport.push_rx(encode_req_bytes(
            4,
            &BipMessage::ClientSendDataReq {
                sim_id: 0,
                channel_id: 1,
                data: b"bip-udp-tx".to_vec(),
            },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientSendDataRsp {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
            }
        );

        let (un, src_addr) = udp_peer.recv_from(&mut buf).unwrap();
        assert_eq!(&buf[..un], b"bip-udp-tx");
        udp_peer.send_to(b"bip-udp-rx", src_addr).unwrap();

        for _ in 0..20 {
            engine.step(&mut transport).unwrap();
            if !transport.tx_frames.is_empty() {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::ClientRecvDataInd {
                sim_id: 0,
                channel_id: 1,
                status: STATUS_ESTABLISHED,
                data: b"bip-udp-rx".to_vec(),
            }
        );

        transport.push_rx(encode_req_bytes(
            5,
            &BipMessage::UiccSimErrorInd { sim_id: 0 },
        ));
        engine.step(&mut transport).unwrap();
        assert_eq!(
            transport.pop_tx_message(),
            BipMessage::UiccSimErrorRsp {
                sim_id: 0,
                status: STATUS_CLOSED,
                link_status: LINK_STATUS_CLOSED,
            }
        );
        let _ = SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), tcp_port);
    }

    fn build_rtattr(rta_type: u16, payload: &[u8]) -> Vec<u8> {
        let len = 4 + payload.len();
        let aligned = (len + 3) & !3;
        let mut out = vec![0u8; aligned];
        out[0..2].copy_from_slice(&(len as u16).to_ne_bytes());
        out[2..4].copy_from_slice(&rta_type.to_ne_bytes());
        out[4..4 + payload.len()].copy_from_slice(payload);
        out
    }

    fn build_nlmsg(msg_type: u16, payload: &[u8]) -> Vec<u8> {
        let len = 16 + payload.len();
        let aligned = (len + 3) & !3;
        let mut out = vec![0u8; aligned];
        out[0..4].copy_from_slice(&(len as u32).to_ne_bytes());
        out[4..6].copy_from_slice(&msg_type.to_ne_bytes());
        out[16..16 + payload.len()].copy_from_slice(payload);
        out
    }

    #[test]
    fn rtnetlink_tracks_wlan0_link_addr_route() {
        let mut wlan = WlanStatus::new("wlan0");
        assert!(!wlan.is_connected());

        let mut ifinfo = vec![0u8; 16];
        ifinfo[4..8].copy_from_slice(&7i32.to_ne_bytes());
        ifinfo[8..12].copy_from_slice(&(IFF_UP_U32 | IFF_RUNNING_U32).to_ne_bytes());
        ifinfo.extend_from_slice(&build_rtattr(IFLA_IFNAME, b"wlan0\0"));
        let msg_link = build_nlmsg(RTM_NEWLINK, &ifinfo);
        assert!(wlan.apply_netlink_packet(&msg_link));
        assert_eq!(wlan.ifindex, Some(7));
        assert!(wlan.link_up);
        assert!(!wlan.is_connected());

        let mut ifaddr4 = vec![0u8; 8];
        ifaddr4[0] = AF_INET_U8;
        ifaddr4[4..8].copy_from_slice(&7i32.to_ne_bytes());
        ifaddr4.extend_from_slice(&build_rtattr(IFA_LOCAL, &[192, 168, 1, 50]));
        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_NEWADDR, &ifaddr4)));
        assert_eq!(wlan.ipv4, Some(Ipv4Addr::new(192, 168, 1, 50)));
        assert!(!wlan.is_connected());

        let mut rt4 = vec![0u8; 12];
        rt4[0] = AF_INET_U8;
        rt4[1] = 0;
        rt4.extend_from_slice(&build_rtattr(RTA_OIF, &7i32.to_ne_bytes()));
        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_NEWROUTE, &rt4)));
        assert!(wlan.is_connected());

        let mut ifaddr6 = vec![0u8; 8];
        ifaddr6[0] = AF_INET6_U8;
        ifaddr6[4..8].copy_from_slice(&7i32.to_ne_bytes());
        let v6 = Ipv6Addr::new(0x2001, 0xdb8, 0, 0, 0, 0, 0, 9);
        ifaddr6.extend_from_slice(&build_rtattr(IFA_LOCAL, &v6.octets()));
        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_NEWADDR, &ifaddr6)));
        assert_eq!(wlan.ipv6, Some(v6));

        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_DELROUTE, &rt4)));
        assert!(!wlan.is_connected());
        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_DELADDR, &ifaddr4)));
        assert_eq!(wlan.ipv4, None);
        assert!(wlan.apply_netlink_packet(&build_nlmsg(RTM_DELLINK, &ifinfo)));
        assert!(!wlan.link_up);
        assert_eq!(wlan.ipv6, None);

        assert!(!wlan.apply_netlink_packet(&[0u8; 4]));
    }

    #[test]
    fn tcp_client_binds_before_connect_and_aborts_on_bind_error() {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let target = listener.local_addr().unwrap();

        let mut events: Vec<&'static str> = Vec::new();
        let stream = connect_tcp_with_pre_bind(target, Duration::from_secs(2), true, |fd| {
            let mut peer: libc::sockaddr_storage = unsafe { std::mem::zeroed() };
            let mut len = std::mem::size_of::<libc::sockaddr_storage>() as libc::socklen_t;
            let rc = unsafe {
                libc::getpeername(
                    fd,
                    (&mut peer as *mut libc::sockaddr_storage).cast::<libc::sockaddr>(),
                    &mut len,
                )
            };
            assert!(rc < 0);
            assert_eq!(
                io::Error::last_os_error().raw_os_error(),
                Some(libc::ENOTCONN)
            );
            events.push("pre_bind_unconnected");
            Ok(())
        })
        .unwrap();
        assert_eq!(events, vec!["pre_bind_unconnected"]);
        assert_eq!(stream.peer_addr().unwrap(), target);
        let (_accepted, _) = listener.accept().unwrap();

        listener.set_nonblocking(true).unwrap();
        let err = connect_tcp_with_pre_bind(target, Duration::from_secs(2), true, |_fd| {
            Err(io::Error::from_raw_os_error(libc::ENODEV))
        })
        .unwrap_err();
        assert_eq!(err.raw_os_error(), Some(libc::ENODEV));
        assert_eq!(listener.accept().unwrap_err().kind(), io::ErrorKind::WouldBlock);
    }
}
