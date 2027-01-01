// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt;
use std::io::{Read, Write};
use std::net::{IpAddr, SocketAddr, TcpStream, ToSocketAddrs};
use std::time::{Duration, Instant};

use crate::wire::{
    HttpMethod, TlsSessionMeta, XcapHttpRequest, XCAP_BUF_HTTP_BODY_SIZE, XCAP_BUF_HTTP_HDR_SIZE,
};

pub const DEFAULT_TIMEOUT_MS: u32 = 30_000;
pub const MAX_RESPONSE_HEADER_BYTES: usize = 16_384;
pub const MAX_RAW_HTTP_RESPONSE_BYTES: usize = MAX_RESPONSE_HEADER_BYTES + XCAP_BUF_HTTP_BODY_SIZE + 4096;

pub const ERR_UNSUPPORTED_PROTOCOL: u32 = 1;
pub const ERR_URL_MALFORMAT: u32 = 3;
pub const ERR_COULDNT_RESOLVE_HOST: u32 = 6;
pub const ERR_COULDNT_CONNECT: u32 = 7;
pub const ERR_PARTIAL_FILE: u32 = 18;
pub const ERR_WRITE_OVERFLOW: u32 = 23;
pub const ERR_OPERATION_TIMEDOUT: u32 = 28;
pub const ERR_SSL_CONNECT_ERROR: u32 = 35;
pub const ERR_SEND_ERROR: u32 = 55;
pub const ERR_RECV_ERROR: u32 = 56;
pub const ERR_PEER_FAILED_VERIFICATION: u32 = 60;
pub const ERR_BAD_RESPONSE: u32 = 52;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HttpScheme {
    Http,
    Https,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParsedUrl {
    pub scheme: HttpScheme,
    pub host: String,
    pub port: u16,
    pub target: String,
    pub host_header: String,
}

impl ParsedUrl {
    pub fn parse(raw: &str) -> Result<Self, HttpError> {
        if raw.is_empty() || contains_control_or_whitespace(raw) {
            return Err(HttpError::InvalidUrl("empty or contains control/whitespace characters"));
        }

        let (scheme, rest, default_port) = if let Some(r) = raw.strip_prefix("http://") {
            (HttpScheme::Http, r, 80u16)
        } else if let Some(r) = raw.strip_prefix("https://") {
            (HttpScheme::Https, r, 443u16)
        } else {
            return Err(HttpError::InvalidUrl("unsupported scheme"));
        };

        let (authority, target) = match rest.find(['/', '?']) {
            Some(idx) => {
                let auth = &rest[..idx];
                let tail = &rest[idx..];
                if tail.starts_with('?') {
                    (auth, format!("/{tail}"))
                } else {
                    (auth, tail.to_string())
                }
            }
            None => (rest, "/".to_string()),
        };

        if authority.is_empty() || authority.contains('@') {
            return Err(HttpError::InvalidUrl("invalid authority"));
        }

        let (host, port, is_ipv6) = if let Some(after_open) = authority.strip_prefix('[') {
            let close_idx = after_open
                .find(']')
                .ok_or(HttpError::InvalidUrl("unclosed ipv6 bracket"))?;
            let h = &after_open[..close_idx];
            if h.is_empty() {
                return Err(HttpError::InvalidUrl("empty ipv6 host"));
            }
            let suffix = &after_open[close_idx + 1..];
            let port = if suffix.is_empty() {
                default_port
            } else if let Some(p_str) = suffix.strip_prefix(':') {
                parse_port(p_str)?
            } else {
                return Err(HttpError::InvalidUrl("invalid ipv6 port suffix"));
            };
            (h.to_string(), port, true)
        } else if let Some((h, p_str)) = authority.rsplit_once(':') {
            if h.is_empty() || h.contains(':') {
                return Err(HttpError::InvalidUrl("invalid host:port"));
            }
            (h.to_string(), parse_port(p_str)?, false)
        } else {
            (authority.to_string(), default_port, false)
        };

        if !is_valid_host(&host, is_ipv6) {
            return Err(HttpError::InvalidUrl("invalid host characters"));
        }

        let host_header = if is_ipv6 {
            if port == default_port {
                format!("[{host}]")
            } else {
                format!("[{host}]:{port}")
            }
        } else if port == default_port {
            host.clone()
        } else {
            format!("{host}:{port}")
        };

        Ok(Self {
            scheme,
            host,
            port,
            target,
            host_header,
        })
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParsedHttpResponse {
    pub status_code: u16,
    pub content_type: String,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HttpExchangeOutput {
    pub status_code: u16,
    pub content_type: String,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
    pub tls: TlsSessionMeta,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum HttpError {
    InvalidUrl(&'static str),
    HeaderInjection(&'static str),
    MalformedResponse(&'static str),
    ConflictingFraming,
    TruncatedBody,
    BodyTooLarge { limit: usize },
    UnsupportedScheme,
    ResolveFailed,
    ConnectFailed,
    Timeout,
    TlsFailed(u32),
    Io(String),
}

impl HttpError {
    pub fn transport_error_code(&self) -> u32 {
        match self {
            Self::InvalidUrl(_) | Self::HeaderInjection(_) => ERR_URL_MALFORMAT,
            Self::UnsupportedScheme => ERR_UNSUPPORTED_PROTOCOL,
            Self::ResolveFailed => ERR_COULDNT_RESOLVE_HOST,
            Self::ConnectFailed => ERR_COULDNT_CONNECT,
            Self::Timeout => ERR_OPERATION_TIMEDOUT,
            Self::TruncatedBody => ERR_PARTIAL_FILE,
            Self::BodyTooLarge { .. } => ERR_WRITE_OVERFLOW,
            Self::TlsFailed(code) => *code,
            Self::MalformedResponse(_) | Self::ConflictingFraming => ERR_BAD_RESPONSE,
            Self::Io(_) => ERR_RECV_ERROR,
        }
    }
}

impl fmt::Display for HttpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidUrl(m) => write!(f, "invalid url: {m}"),
            Self::HeaderInjection(m) => write!(f, "header sanitization rejected input: {m}"),
            Self::MalformedResponse(m) => write!(f, "malformed http response: {m}"),
            Self::ConflictingFraming => {
                write!(f, "conflicting transfer-encoding and content-length headers")
            }
            Self::TruncatedBody => write!(f, "truncated http response body"),
            Self::BodyTooLarge { limit } => {
                write!(f, "http response body exceeds max cap of {limit} bytes")
            }
            Self::UnsupportedScheme => write!(f, "unsupported url scheme for transport"),
            Self::ResolveFailed => write!(f, "dns resolution failed"),
            Self::ConnectFailed => write!(f, "tcp connect failed"),
            Self::Timeout => write!(f, "http exchange timed out"),
            Self::TlsFailed(code) => write!(f, "tls failure code {code}"),
            Self::Io(m) => write!(f, "http i/o error: {m}"),
        }
    }
}

impl std::error::Error for HttpError {}

pub fn validate_header_name(name: &str) -> Result<(), HttpError> {
    if name.is_empty() {
        return Err(HttpError::HeaderInjection("empty header name"));
    }
    for &b in name.as_bytes() {
        let ok = matches!(
            b,
            b'!' | b'#' | b'$' | b'%' | b'&' | b'\'' | b'*' | b'+' | b'-' | b'.' | b'^'
                | b'_' | b'`' | b'|' | b'~' | b'0'..=b'9' | b'A'..=b'Z' | b'a'..=b'z'
        );
        if !ok {
            return Err(HttpError::HeaderInjection("illegal header name byte"));
        }
    }
    Ok(())
}

pub fn validate_header_value(value: &str) -> Result<(), HttpError> {
    for &b in value.as_bytes() {
        if b == b'\r' || b == b'\n' || b == 0 || (b < 0x20 && b != b'\t') || b == 0x7f {
            return Err(HttpError::HeaderInjection("illegal control byte in header value"));
        }
    }
    Ok(())
}

pub fn build_http_request(
    url: &ParsedUrl,
    method: HttpMethod,
    headers: &[(String, String)],
    body: &[u8],
    _enable_gzip: bool,
) -> Result<Vec<u8>, HttpError> {
    if contains_control_or_whitespace(&url.target) {
        return Err(HttpError::HeaderInjection("illegal byte in request target"));
    }
    validate_header_value(&url.host_header)?;

    let mut out = Vec::with_capacity(256 + body.len());
    out.extend_from_slice(method.as_str().as_bytes());
    out.push(b' ');
    out.extend_from_slice(url.target.as_bytes());
    out.extend_from_slice(b" HTTP/1.1\r\n");

    let mut host_count = 0usize;
    for (name, value) in headers {
        validate_header_name(name)?;
        validate_header_value(value)?;
        if name.eq_ignore_ascii_case("host") {
            host_count += 1;
            if host_count > 1 {
                return Err(HttpError::HeaderInjection("duplicate host header"));
            }
        }
    }

    out.extend_from_slice(b"Host: ");
    out.extend_from_slice(url.host_header.as_bytes());
    out.extend_from_slice(b"\r\n");

    for (name, value) in headers {
        if name.eq_ignore_ascii_case("host")
            || name.eq_ignore_ascii_case("content-length")
            || name.eq_ignore_ascii_case("transfer-encoding")
            || name.eq_ignore_ascii_case("accept-encoding")
            || name.eq_ignore_ascii_case("connection")
        {
            continue;
        }
        out.extend_from_slice(name.as_bytes());
        out.extend_from_slice(b": ");
        out.extend_from_slice(value.as_bytes());
        out.extend_from_slice(b"\r\n");
    }

    out.extend_from_slice(b"Accept-Encoding: identity\r\n");
    out.extend_from_slice(b"Connection: close\r\n");
    if !body.is_empty() || matches!(method, HttpMethod::Put | HttpMethod::Post) {
        out.extend_from_slice(format!("Content-Length: {}\r\n", body.len()).as_bytes());
    }
    out.extend_from_slice(b"\r\n");
    out.extend_from_slice(body);
    Ok(out)
}

pub fn parse_http_response(
    raw: &[u8],
    max_body_len: usize,
) -> Result<ParsedHttpResponse, HttpError> {
    let mut offset = 0usize;
    let mut interim_count = 0usize;
    let (hdr_end, status_code, hdr_block) = loop {
        let slice = &raw[offset..];
        let rel_end =
            find_header_end(slice).ok_or(HttpError::MalformedResponse("missing header end"))?;
        if rel_end > MAX_RESPONSE_HEADER_BYTES {
            return Err(HttpError::MalformedResponse("header block too large"));
        }
        let block = std::str::from_utf8(&slice[..rel_end])
            .map_err(|_| HttpError::MalformedResponse("non-utf8 headers"))?;
        let status_line = block
            .split("\r\n")
            .next()
            .ok_or(HttpError::MalformedResponse("missing status line"))?;
        let code = parse_status_line(status_line)?;
        if (100..200).contains(&code) && code != 101 {
            interim_count += 1;
            if interim_count > 16 {
                return Err(HttpError::MalformedResponse("too many 1xx responses"));
            }
            offset += rel_end + 4;
            if offset >= raw.len() {
                return Err(HttpError::MalformedResponse(
                    "missing final response after 1xx",
                ));
            }
            continue;
        }
        break (offset + rel_end, code, block);
    };

    let mut lines = hdr_block.split("\r\n");
    let _ = lines.next();

    let mut headers = Vec::new();
    let mut content_length: Option<usize> = None;
    let mut is_chunked = false;
    let mut has_transfer_encoding = false;
    let mut te_tokens: Vec<String> = Vec::new();
    let mut content_type = String::new();

    for line in lines {
        if line.is_empty() {
            continue;
        }
        if line.contains('\r') || line.contains('\n') || line.contains('\0') {
            return Err(HttpError::MalformedResponse("bare control char in header line"));
        }
        let (name, v) = line
            .split_once(':')
            .ok_or(HttpError::MalformedResponse("header line missing colon"))?;
        validate_header_name(name)?;
        let value = v.trim();
        validate_header_value(value)?;

        if name.eq_ignore_ascii_case("content-length") {
            if value.is_empty() || !value.bytes().all(|b| b.is_ascii_digit()) {
                return Err(HttpError::MalformedResponse("invalid content-length"));
            }
            let parsed = value
                .parse::<usize>()
                .map_err(|_| HttpError::MalformedResponse("invalid content-length"))?;
            if let Some(prev) = content_length {
                if prev != parsed {
                    return Err(HttpError::ConflictingFraming);
                }
            }
            content_length = Some(parsed);
        } else if name.eq_ignore_ascii_case("transfer-encoding") {
            has_transfer_encoding = true;
            for tok in value.split(',') {
                let t = tok.trim();
                if t.is_empty() {
                    return Err(HttpError::MalformedResponse("empty transfer-encoding token"));
                }
                te_tokens.push(t.to_ascii_lowercase());
            }
        } else if name.eq_ignore_ascii_case("content-type") && content_type.is_empty() {
            content_type = value.to_string();
        }

        headers.push((name.to_string(), value.to_string()));
    }

    if has_transfer_encoding && content_length.is_some() {
        return Err(HttpError::ConflictingFraming);
    }
    if has_transfer_encoding {
        if te_tokens.len() != 1 || te_tokens[0] != "chunked" {
            return Err(HttpError::MalformedResponse("unsupported transfer-encoding"));
        }
        is_chunked = true;
    }

    let body_raw = &raw[hdr_end + 4..];
    let body = if (100..200).contains(&status_code) || status_code == 204 || status_code == 304 {
        Vec::new()
    } else if is_chunked {
        decode_chunked_body(body_raw, max_body_len)?
    } else if let Some(cl) = content_length {
        if cl > max_body_len {
            return Err(HttpError::BodyTooLarge { limit: max_body_len });
        }
        if body_raw.len() < cl {
            return Err(HttpError::TruncatedBody);
        }
        body_raw[..cl].to_vec()
    } else {
        if body_raw.len() > max_body_len {
            return Err(HttpError::BodyTooLarge { limit: max_body_len });
        }
        body_raw.to_vec()
    };

    Ok(ParsedHttpResponse {
        status_code,
        content_type,
        headers,
        body,
    })
}

pub fn is_http_response_complete(raw: &[u8]) -> bool {
    let mut offset = 0usize;
    for _ in 0..16 {
        let slice = &raw[offset..];
        let Some(rel_end) = find_header_end(slice) else {
            return false;
        };
        if rel_end > MAX_RESPONSE_HEADER_BYTES {
            return true;
        }
        let Ok(block) = std::str::from_utf8(&slice[..rel_end]) else {
            return true;
        };
        let mut lines = block.split("\r\n");
        let Some(status_line) = lines.next() else {
            return true;
        };
        let Ok(status_code) = parse_status_line(status_line) else {
            return true;
        };
        if (100..200).contains(&status_code) && status_code != 101 {
            offset += rel_end + 4;
            continue;
        }
        if status_code == 101 || status_code == 204 || status_code == 304 {
            return true;
        }

        let mut content_length: Option<usize> = None;
        let mut has_te = false;
        let mut te_tokens: Vec<String> = Vec::new();
        for line in lines {
            if line.is_empty() {
                continue;
            }
            let Some((name, v)) = line.split_once(':') else {
                return true;
            };
            if validate_header_name(name).is_err() {
                return true;
            }
            let value = v.trim();
            if name.eq_ignore_ascii_case("content-length") {
                if value.is_empty() || !value.bytes().all(|b| b.is_ascii_digit()) {
                    return true;
                }
                let Ok(parsed) = value.parse::<usize>() else {
                    return true;
                };
                if let Some(prev) = content_length {
                    if prev != parsed {
                        return true;
                    }
                }
                content_length = Some(parsed);
            } else if name.eq_ignore_ascii_case("transfer-encoding") {
                has_te = true;
                for tok in value.split(',') {
                    let t = tok.trim();
                    if t.is_empty() {
                        return true;
                    }
                    te_tokens.push(t.to_ascii_lowercase());
                }
            }
        }

        let body_raw = &raw[offset + rel_end + 4..];
        if has_te && content_length.is_some() {
            return true;
        }
        if has_te {
            if te_tokens.len() != 1 || te_tokens[0] != "chunked" {
                return true;
            }
            return is_chunked_body_complete(body_raw);
        }
        if let Some(cl) = content_length {
            return body_raw.len() >= cl;
        }
        return false;
    }
    true
}

fn is_chunked_body_complete(input: &[u8]) -> bool {
    let mut pos = 0usize;
    loop {
        let Some(line_rel) = find_crlf(&input[pos..]) else {
            return false;
        };
        let Ok(size_line) = std::str::from_utf8(&input[pos..pos + line_rel]) else {
            return true;
        };
        let hex_part = size_line.split(';').next().unwrap_or("").trim();
        if hex_part.is_empty() || !hex_part.bytes().all(|b| b.is_ascii_hexdigit()) {
            return true;
        }
        let Ok(chunk_len) = usize::from_str_radix(hex_part, 16) else {
            return true;
        };
        pos += line_rel + 2;

        if chunk_len == 0 {
            loop {
                if pos + 2 <= input.len() && &input[pos..pos + 2] == b"\r\n" {
                    return true;
                }
                let Some(trailer_rel) = find_crlf(&input[pos..]) else {
                    return false;
                };
                if trailer_rel == 0 {
                    return true;
                }
                pos += trailer_rel + 2;
            }
        }

        let Some(chunk_end) = pos.checked_add(chunk_len) else {
            return true;
        };
        let Some(next_pos) = chunk_end.checked_add(2) else {
            return true;
        };
        if next_pos > input.len() {
            return false;
        }
        if &input[chunk_end..next_pos] != b"\r\n" {
            return true;
        }
        pos = next_pos;
    }
}

pub fn decode_chunked_body(input: &[u8], max_body_len: usize) -> Result<Vec<u8>, HttpError> {
    let mut out = Vec::new();
    let mut pos = 0usize;

    loop {
        let line_rel = find_crlf(&input[pos..]).ok_or(HttpError::TruncatedBody)?;
        let size_line = std::str::from_utf8(&input[pos..pos + line_rel])
            .map_err(|_| HttpError::MalformedResponse("non-utf8 chunk size"))?;
        let hex_part = size_line.split(';').next().unwrap_or("").trim();
        if hex_part.is_empty() || !hex_part.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(HttpError::MalformedResponse("invalid chunk size hex"));
        }
        let chunk_len = usize::from_str_radix(hex_part, 16)
            .map_err(|_| HttpError::BodyTooLarge { limit: max_body_len })?;
        pos += line_rel + 2;

        if chunk_len == 0 {
            loop {
                if pos + 2 <= input.len() && &input[pos..pos + 2] == b"\r\n" {
                    return Ok(out);
                }
                let trailer_rel = find_crlf(&input[pos..]).ok_or(HttpError::TruncatedBody)?;
                if trailer_rel == 0 {
                    return Ok(out);
                }
                pos += trailer_rel + 2;
            }
        }

        let new_len = out
            .len()
            .checked_add(chunk_len)
            .ok_or(HttpError::BodyTooLarge { limit: max_body_len })?;
        if new_len > max_body_len {
            return Err(HttpError::BodyTooLarge { limit: max_body_len });
        }

        let chunk_end = pos.checked_add(chunk_len).ok_or(HttpError::TruncatedBody)?;
        if chunk_end + 2 > input.len() {
            return Err(HttpError::TruncatedBody);
        }
        if &input[chunk_end..chunk_end + 2] != b"\r\n" {
            return Err(HttpError::MalformedResponse("missing crlf after chunk data"));
        }
        out.extend_from_slice(&input[pos..chunk_end]);
        pos = chunk_end + 2;
    }
}

pub trait TlsHttpClient {
    fn execute(&mut self, req: &XcapHttpRequest) -> Result<HttpExchangeOutput, HttpError>;
}

#[derive(Debug, Clone)]
pub struct PlainTcpHttpClient {
    pub max_body_len: usize,
    pub allow_private_when_unmarked: bool,
}

impl Default for PlainTcpHttpClient {
    fn default() -> Self {
        Self {
            max_body_len: XCAP_BUF_HTTP_BODY_SIZE,
            allow_private_when_unmarked: false,
        }
    }
}

fn is_allowed_xcap_ipv4(v4: std::net::Ipv4Addr, netid: u32, allow_private: bool) -> bool {
    if v4.octets()[0] == 0 || v4.is_multicast() || v4.is_broadcast() || v4.is_link_local() {
        return false;
    }
    if v4.is_loopback() {
        return allow_private;
    }
    if netid == 0 && !allow_private && v4.is_private() {
        return false;
    }
    true
}

pub fn is_allowed_xcap_ip(ip: IpAddr, netid: u32, allow_private: bool) -> bool {
    match ip {
        IpAddr::V4(v4) => is_allowed_xcap_ipv4(v4, netid, allow_private),
        IpAddr::V6(v6) => {
            if let Some(v4) = v6.to_ipv4_mapped() {
                return is_allowed_xcap_ipv4(v4, netid, allow_private);
            }
            let seg0 = v6.segments()[0];
            let is_link_local = (seg0 & 0xffc0) == 0xfe80;
            let is_ula = (seg0 & 0xfe00) == 0xfc00;
            if v6.is_unspecified() || v6.is_multicast() || is_link_local {
                return false;
            }
            if v6.is_loopback() {
                return allow_private;
            }
            if netid == 0 && !allow_private && is_ula {
                return false;
            }
            true
        }
    }
}

impl PlainTcpHttpClient {
    pub fn execute_plain_http(
        &self,
        url: &ParsedUrl,
        req: &XcapHttpRequest,
    ) -> Result<HttpExchangeOutput, HttpError> {
        let req_bytes = build_http_request(url, req.method, &req.headers, &req.body, req.enable_gzip)?;
        let timeout_ms = if req.timeout_ms == 0 {
            DEFAULT_TIMEOUT_MS
        } else {
            req.timeout_ms
        };
        let deadline = Instant::now() + Duration::from_millis(u64::from(timeout_ms));

        let addrs: Vec<SocketAddr> = resolve_addrs(
            &url.host,
            url.port,
            req.connection_ipv4v6_select,
            req.dns_ipv4_first,
        )?
        .into_iter()
        .filter(|a| is_allowed_xcap_ip(a.ip(), req.netinfo.netid, self.allow_private_when_unmarked))
        .collect();
        if addrs.is_empty() {
            return Err(HttpError::ConnectFailed);
        }
        let mut stream = connect_with_mark(&addrs, req.netinfo.netid, deadline)?;

        let rem = deadline
            .checked_duration_since(Instant::now())
            .ok_or(HttpError::Timeout)?;
        let _ = stream.set_write_timeout(Some(rem));
        let _ = stream.set_read_timeout(Some(rem));

        stream
            .write_all(&req_bytes)
            .map_err(|e| map_io_err(e, ERR_SEND_ERROR))?;

        let raw_cap = MAX_RESPONSE_HEADER_BYTES + self.max_body_len + 4096;
        let mut raw = Vec::new();
        let mut chunk = [0u8; 4096];
        loop {
            let rem = deadline
                .checked_duration_since(Instant::now())
                .ok_or(HttpError::Timeout)?;
            if rem.is_zero() {
                return Err(HttpError::Timeout);
            }
            let _ = stream.set_read_timeout(Some(rem));

            if raw.len() == raw_cap {
                let mut probe = [0u8; 1];
                match stream.read(&mut probe) {
                    Ok(0) => break,
                    Ok(_) => {
                        return Err(HttpError::BodyTooLarge {
                            limit: self.max_body_len,
                        });
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                    Err(e) => return Err(map_io_err(e, ERR_RECV_ERROR)),
                }
            }

            let max_read = (raw_cap - raw.len()).min(chunk.len());
            match stream.read(&mut chunk[..max_read]) {
                Ok(0) => break,
                Ok(n) => {
                    raw.extend_from_slice(&chunk[..n]);
                    if is_http_response_complete(&raw) {
                        break;
                    }
                }
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                Err(e) => return Err(map_io_err(e, ERR_RECV_ERROR)),
            }
        }

        let parsed = parse_http_response(&raw, self.max_body_len)?;
        let headers = truncate_headers_for_wire(parsed.headers, XCAP_BUF_HTTP_HDR_SIZE - 1);
        Ok(HttpExchangeOutput {
            status_code: parsed.status_code,
            content_type: parsed.content_type,
            headers,
            body: parsed.body,
            tls: TlsSessionMeta::default(),
        })
    }
}

impl TlsHttpClient for PlainTcpHttpClient {
    fn execute(&mut self, req: &XcapHttpRequest) -> Result<HttpExchangeOutput, HttpError> {
        let url = ParsedUrl::parse(&req.url)?;
        if url.scheme != HttpScheme::Http {
            return Err(HttpError::UnsupportedScheme);
        }
        self.execute_plain_http(&url, req)
    }
}

pub fn truncate_headers_for_wire(
    headers: Vec<(String, String)>,
    max_bytes: usize,
) -> Vec<(String, String)> {
    let mut out = Vec::new();
    let mut used = 0usize;
    for (k, v) in headers {
        let need = k.len() + 2 + v.len() + 2;
        if used + need > max_bytes {
            break;
        }
        used += need;
        out.push((k, v));
    }
    out
}

fn resolve_addrs(
    host: &str,
    port: u16,
    ip_select: u8,
    ipv4_first: bool,
) -> Result<Vec<SocketAddr>, HttpError> {
    let iter = (host, port)
        .to_socket_addrs()
        .map_err(|_| HttpError::ResolveFailed)?;
    let mut addrs: Vec<SocketAddr> = iter
        .filter(|a| match ip_select {
            1 => a.is_ipv4(),
            2 => a.is_ipv6(),
            _ => true,
        })
        .collect();
    if addrs.is_empty() {
        return Err(HttpError::ResolveFailed);
    }
    if ip_select == 0 {
        addrs.sort_by_key(|a| {
            if ipv4_first {
                u8::from(!a.is_ipv4())
            } else {
                u8::from(!a.is_ipv6())
            }
        });
    }
    Ok(addrs)
}

fn connect_with_mark(
    addrs: &[SocketAddr],
    netid: u32,
    deadline: Instant,
) -> Result<TcpStream, HttpError> {
    let mut last_err = HttpError::ConnectFailed;
    let total = addrs.len();
    for (idx, &addr) in addrs.iter().enumerate() {
        let rem = match deadline.checked_duration_since(Instant::now()) {
            Some(d) if !d.is_zero() => d,
            _ => return Err(HttpError::Timeout),
        };
        let remaining_addrs = (total - idx).max(1) as u32;
        let slice = (rem / remaining_addrs).max(Duration::from_millis(1));
        match connect_single_with_mark(addr, netid, slice) {
            Ok(s) => return Ok(s),
            Err(e) => last_err = e,
        }
    }
    Err(last_err)
}

#[cfg(any(target_os = "android", target_os = "linux"))]
fn connect_single_with_mark(
    addr: SocketAddr,
    netid: u32,
    timeout: Duration,
) -> Result<TcpStream, HttpError> {
    use std::os::fd::FromRawFd;

    let domain = match addr {
        SocketAddr::V4(_) => libc::AF_INET,
        SocketAddr::V6(_) => libc::AF_INET6,
    };
    let fd = unsafe {
        libc::socket(
            domain,
            libc::SOCK_STREAM | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC,
            0,
        )
    };
    if fd < 0 {
        return Err(HttpError::ConnectFailed);
    }
    if netid != 0 {
        let mark = ((netid & 0xffff) | (1u32 << 16)) as libc::c_int;
        unsafe {
            libc::setsockopt(
                fd,
                libc::SOL_SOCKET,
                libc::SO_MARK,
                (&raw const mark).cast::<libc::c_void>(),
                std::mem::size_of::<libc::c_int>() as libc::socklen_t,
            );
        }
    }

    let rc = match addr {
        SocketAddr::V4(v4) => {
            let mut sa: libc::sockaddr_in = unsafe { std::mem::zeroed() };
            sa.sin_family = libc::AF_INET as libc::sa_family_t;
            sa.sin_port = v4.port().to_be();
            sa.sin_addr = libc::in_addr {
                s_addr: u32::from_ne_bytes(v4.ip().octets()),
            };
            unsafe {
                libc::connect(
                    fd,
                    (&raw const sa).cast::<libc::sockaddr>(),
                    std::mem::size_of::<libc::sockaddr_in>() as libc::socklen_t,
                )
            }
        }
        SocketAddr::V6(v6) => {
            let mut sa: libc::sockaddr_in6 = unsafe { std::mem::zeroed() };
            sa.sin6_family = libc::AF_INET6 as libc::sa_family_t;
            sa.sin6_port = v6.port().to_be();
            sa.sin6_flowinfo = v6.flowinfo().to_be();
            sa.sin6_scope_id = v6.scope_id();
            sa.sin6_addr = libc::in6_addr {
                s6_addr: v6.ip().octets(),
            };
            unsafe {
                libc::connect(
                    fd,
                    (&raw const sa).cast::<libc::sockaddr>(),
                    std::mem::size_of::<libc::sockaddr_in6>() as libc::socklen_t,
                )
            }
        }
    };

    if rc != 0 {
        let err = std::io::Error::last_os_error();
        if err.raw_os_error() != Some(libc::EINPROGRESS) {
            unsafe {
                libc::close(fd);
            }
            return Err(HttpError::ConnectFailed);
        }
        let connect_deadline = Instant::now() + timeout;
        loop {
            let Some(rem) = connect_deadline.checked_duration_since(Instant::now()) else {
                unsafe {
                    libc::close(fd);
                }
                return Err(HttpError::Timeout);
            };
            if rem.is_zero() {
                unsafe {
                    libc::close(fd);
                }
                return Err(HttpError::Timeout);
            }
            let mut pfd = libc::pollfd {
                fd,
                events: libc::POLLOUT,
                revents: 0,
            };
            let poll_ms = rem.as_millis().min(i32::MAX as u128) as libc::c_int;
            let prc = unsafe { libc::poll(&raw mut pfd, 1, poll_ms) };
            if prc > 0 {
                break;
            }
            if prc == 0 {
                unsafe {
                    libc::close(fd);
                }
                return Err(HttpError::Timeout);
            }
            if std::io::Error::last_os_error().raw_os_error() == Some(libc::EINTR) {
                continue;
            }
            unsafe {
                libc::close(fd);
            }
            return Err(HttpError::ConnectFailed);
        }
        let mut so_err: libc::c_int = 0;
        let mut so_len = std::mem::size_of::<libc::c_int>() as libc::socklen_t;
        let grc = unsafe {
            libc::getsockopt(
                fd,
                libc::SOL_SOCKET,
                libc::SO_ERROR,
                (&raw mut so_err).cast::<libc::c_void>(),
                &raw mut so_len,
            )
        };
        if grc != 0 || so_err != 0 {
            unsafe {
                libc::close(fd);
            }
            return Err(HttpError::ConnectFailed);
        }
    }

    let flags = unsafe { libc::fcntl(fd, libc::F_GETFL, 0) };
    if flags >= 0 {
        unsafe {
            libc::fcntl(fd, libc::F_SETFL, flags & !libc::O_NONBLOCK);
        }
    }

    Ok(unsafe { TcpStream::from_raw_fd(fd) })
}

#[cfg(not(any(target_os = "android", target_os = "linux")))]
fn connect_single_with_mark(
    addr: SocketAddr,
    _netid: u32,
    timeout: Duration,
) -> Result<TcpStream, HttpError> {
    TcpStream::connect_timeout(&addr, timeout).map_err(|e| {
        if e.kind() == std::io::ErrorKind::TimedOut {
            HttpError::Timeout
        } else {
            HttpError::ConnectFailed
        }
    })
}

fn map_io_err(e: std::io::Error, _fallback: u32) -> HttpError {
    if e.kind() == std::io::ErrorKind::TimedOut || e.kind() == std::io::ErrorKind::WouldBlock {
        HttpError::Timeout
    } else {
        HttpError::Io(e.to_string())
    }
}

fn contains_control_or_whitespace(s: &str) -> bool {
    s.bytes().any(|b| b <= 0x20 || b == 0x7f)
}

fn parse_port(s: &str) -> Result<u16, HttpError> {
    if s.is_empty() || !s.bytes().all(|b| b.is_ascii_digit()) {
        return Err(HttpError::InvalidUrl("invalid port"));
    }
    let port = s
        .parse::<u16>()
        .map_err(|_| HttpError::InvalidUrl("port out of range"))?;
    if port == 0 {
        return Err(HttpError::InvalidUrl("port cannot be zero"));
    }
    Ok(port)
}

fn is_valid_host(host: &str, is_ipv6: bool) -> bool {
    if host.is_empty() || host.len() > 255 {
        return false;
    }
    if is_ipv6 {
        return host.parse::<IpAddr>().is_ok();
    }
    host.bytes()
        .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.')
}

fn find_header_end(buf: &[u8]) -> Option<usize> {
    buf.windows(4).position(|w| w == b"\r\n\r\n")
}

fn find_crlf(buf: &[u8]) -> Option<usize> {
    buf.windows(2).position(|w| w == b"\r\n")
}

fn parse_status_line(line: &str) -> Result<u16, HttpError> {
    let mut parts = line.splitn(3, ' ');
    let version = parts
        .next()
        .ok_or(HttpError::MalformedResponse("missing http version"))?;
    if version != "HTTP/1.1" && version != "HTTP/1.0" {
        return Err(HttpError::MalformedResponse("unsupported http version"));
    }
    let code_str = parts
        .next()
        .ok_or(HttpError::MalformedResponse("missing status code"))?;
    if code_str.len() != 3 || !code_str.bytes().all(|b| b.is_ascii_digit()) {
        return Err(HttpError::MalformedResponse("invalid status code"));
    }
    let code = code_str
        .parse::<u16>()
        .map_err(|_| HttpError::MalformedResponse("invalid status code"))?;
    if !(100..=599).contains(&code) {
        return Err(HttpError::MalformedResponse("status code out of range"));
    }
    Ok(code)
}
