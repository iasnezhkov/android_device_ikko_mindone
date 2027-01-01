// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt;

pub const AGENT_HDR_SIZE: usize = 20;
pub const XCAP_BUF_HDR_SIZE: usize = 0x0800;
pub const XCAP_BUF_HTTP_HDR_OFFSET: usize = 0x0800;
pub const XCAP_BUF_HTTP_HDR_SIZE: usize = 0x0600;
pub const XCAP_BUF_HTTP_BODY_OFFSET: usize = 0x0e00;
pub const XCAP_BUF_HTTP_BODY_SIZE: usize = 0x3200;
pub const XCAP_BUF_SIZE: usize = 0x4000;
pub const MAX_FRAME_SIZE: usize = AGENT_HDR_SIZE + XCAP_BUF_SIZE;

pub const MOD_MD_XCAP: u16 = 12;
pub const MOD_AP_XCAP: u16 = 15;
pub const SAP_XCAP: u16 = 0;
pub const MSG_ID_XCAP_HTTP_REQ: u16 = 0;
pub const MSG_ID_XCAP_HTTP_RSP: u16 = 1;

pub const HTTP_STATUS_TRANSPORT_ERROR: u32 = 831;

pub const REQ_URL_LEN: usize = 0x340;
pub const REQ_METHOD_OFFSET: usize = 0x340;
pub const REQ_NETID_OFFSET: usize = 0x344;
pub const REQ_REUSE_PDN_OFFSET: usize = 0x348;
pub const REQ_DNSV4_NUM_OFFSET: usize = 0x34c;
pub const REQ_DNSV4_ADDR_OFFSET: usize = 0x350;
pub const REQ_DNSV6_NUM_OFFSET: usize = 0x378;
pub const REQ_DNSV6_ADDR_OFFSET: usize = 0x37c;
pub const REQ_APN_PROTOCOL_OFFSET: usize = 0x41c;
pub const REQ_TIMEOUT_MS_OFFSET: usize = 0x420;
pub const REQ_CONTENT_LEN_OFFSET: usize = 0x424;
pub const REQ_ALWAYS_TRUST_OFFSET: usize = 0x428;
pub const REQ_ENABLE_GZIP_OFFSET: usize = 0x429;
pub const REQ_DNS_IP_SEQ_ORDER_OFFSET: usize = 0x42a;
pub const REQ_HTTP_TYPE_OFFSET: usize = 0x42c;
pub const REQ_CONN_IPV4V6_OFFSET: usize = 0x430;
pub const REQ_DNS_TTL_OFFSET: usize = 0x434;
pub const REQ_REUSE_CONN_OFFSET: usize = 0x438;
pub const MAX_DNS_SERVERS: usize = 10;

pub const RSP_STATUS_OFFSET: usize = 0x000;
pub const RSP_CONTENT_LEN_OFFSET: usize = 0x004;
pub const RSP_CONTENT_TYPE_OFFSET: usize = 0x008;
pub const RSP_CONTENT_TYPE_LEN: usize = 256;
pub const RSP_TRANSPORT_ERR_OFFSET: usize = 0x108;
pub const RSP_TLS_CIPHER_OFFSET: usize = 0x10c;
pub const RSP_MASTER_KEY_LEN_OFFSET: usize = 0x110;
pub const RSP_MASTER_KEY_OFFSET: usize = 0x114;
pub const RSP_MASTER_KEY_MAX: usize = 48;
pub const RSP_SESSION_ID_LEN_OFFSET: usize = 0x144;
pub const RSP_SESSION_ID_OFFSET: usize = 0x148;
pub const RSP_SESSION_ID_MAX: usize = 32;
pub const RSP_CLIENT_RANDOM_LEN_OFFSET: usize = 0x168;
pub const RSP_CLIENT_RANDOM_OFFSET: usize = 0x16c;
pub const RSP_CLIENT_RANDOM_MAX: usize = 32;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum AgentHdrType {
    HandshakeReq = 1,
    HandshakeAck = 2,
    Data = 3,
}

impl TryFrom<u32> for AgentHdrType {
    type Error = WireError;

    fn try_from(value: u32) -> Result<Self, Self::Error> {
        match value {
            1 => Ok(Self::HandshakeReq),
            2 => Ok(Self::HandshakeAck),
            3 => Ok(Self::Data),
            other => Err(WireError::UnknownHdrType(other)),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AgentHeader {
    pub hdr_type: AgentHdrType,
    pub hdr_seq: u16,
    pub reserved: u16,
    pub length: u32,
    pub src_mod_id: u16,
    pub dest_mod_id: u16,
    pub sap_id: u16,
    pub msg_id: u16,
}

impl AgentHeader {
    pub fn handshake_req(seq: u16) -> Self {
        Self {
            hdr_type: AgentHdrType::HandshakeReq,
            hdr_seq: seq,
            reserved: 0,
            length: 0,
            src_mod_id: 0,
            dest_mod_id: 0,
            sap_id: 0,
            msg_id: 0,
        }
    }

    pub fn http_rsp(seq: u16, payload_len: usize) -> Result<Self, WireError> {
        if payload_len > XCAP_BUF_SIZE {
            return Err(WireError::PayloadTooLarge(payload_len));
        }
        Ok(Self {
            hdr_type: AgentHdrType::Data,
            hdr_seq: seq,
            reserved: 0,
            length: (AGENT_HDR_SIZE + payload_len) as u32,
            src_mod_id: MOD_AP_XCAP,
            dest_mod_id: MOD_MD_XCAP,
            sap_id: SAP_XCAP,
            msg_id: MSG_ID_XCAP_HTTP_RSP,
        })
    }

    pub fn payload_len(&self) -> Result<usize, WireError> {
        match self.hdr_type {
            AgentHdrType::HandshakeReq | AgentHdrType::HandshakeAck => {
                if self.length == 0 {
                    Ok(0)
                } else if (self.length as usize) >= AGENT_HDR_SIZE
                    && (self.length as usize) <= MAX_FRAME_SIZE
                {
                    Ok(self.length as usize - AGENT_HDR_SIZE)
                } else {
                    Err(WireError::InvalidFrameLength(self.length))
                }
            }
            AgentHdrType::Data => {
                let len = self.length as usize;
                if !(AGENT_HDR_SIZE..=MAX_FRAME_SIZE).contains(&len) {
                    return Err(WireError::InvalidFrameLength(self.length));
                }
                Ok(len - AGENT_HDR_SIZE)
            }
        }
    }

    pub fn encode(&self) -> [u8; AGENT_HDR_SIZE] {
        let mut out = [0u8; AGENT_HDR_SIZE];
        out[0..4].copy_from_slice(&(self.hdr_type as u32).to_le_bytes());
        out[4..6].copy_from_slice(&self.hdr_seq.to_le_bytes());
        out[6..8].copy_from_slice(&self.reserved.to_le_bytes());
        out[8..12].copy_from_slice(&self.length.to_le_bytes());
        out[12..14].copy_from_slice(&self.src_mod_id.to_le_bytes());
        out[14..16].copy_from_slice(&self.dest_mod_id.to_le_bytes());
        out[16..18].copy_from_slice(&self.sap_id.to_le_bytes());
        out[18..20].copy_from_slice(&self.msg_id.to_le_bytes());
        out
    }

    pub fn decode(buf: &[u8]) -> Result<Self, WireError> {
        if buf.len() < AGENT_HDR_SIZE {
            return Err(WireError::BufferTooShort {
                needed: AGENT_HDR_SIZE,
                got: buf.len(),
            });
        }
        let hdr_type = AgentHdrType::try_from(read_u32_le(buf, 0))?;
        let hdr_seq = read_u16_le(buf, 4);
        let reserved = read_u16_le(buf, 6);
        let length = read_u32_le(buf, 8);
        let src_mod_id = read_u16_le(buf, 12);
        let dest_mod_id = read_u16_le(buf, 14);
        let sap_id = read_u16_le(buf, 16);
        let msg_id = read_u16_le(buf, 18);
        Ok(Self {
            hdr_type,
            hdr_seq,
            reserved,
            length,
            src_mod_id,
            dest_mod_id,
            sap_id,
            msg_id,
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HttpMethod {
    Put,
    Get,
    Post,
    Delete,
}

impl HttpMethod {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Put => "PUT",
            Self::Get => "GET",
            Self::Post => "POST",
            Self::Delete => "DELETE",
        }
    }

    pub fn to_wire(self) -> u32 {
        match self {
            Self::Put => 0,
            Self::Get => 1,
            Self::Post => 2,
            Self::Delete => 3,
        }
    }

    pub fn from_wire(v: u32) -> Self {
        match v {
            0 => Self::Put,
            2 => Self::Post,
            3 => Self::Delete,
            _ => Self::Get,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ApnProtocol {
    Ipv4,
    Ipv6,
    Ipv4v6,
}

impl ApnProtocol {
    pub fn from_wire(v: u32) -> Self {
        match v {
            1 => Self::Ipv4,
            2 => Self::Ipv6,
            _ => Self::Ipv4v6,
        }
    }

    pub fn to_wire(self) -> u32 {
        match self {
            Self::Ipv4 => 1,
            Self::Ipv6 => 2,
            Self::Ipv4v6 => 3,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum XcapHttpType {
    Xcap,
    GbaBsf,
}

impl XcapHttpType {
    pub fn from_wire(v: u32) -> Self {
        match v {
            1 => Self::GbaBsf,
            _ => Self::Xcap,
        }
    }

    pub fn to_wire(self) -> u32 {
        match self {
            Self::Xcap => 0,
            Self::GbaBsf => 1,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct XcapNetInfo {
    pub netid: u32,
    pub is_reuse_pdn: bool,
    pub dnsv4: Vec<[u8; 4]>,
    pub dnsv6: Vec<[u8; 16]>,
    pub apn_protocol: ApnProtocol,
}

impl Default for XcapNetInfo {
    fn default() -> Self {
        Self {
            netid: 0,
            is_reuse_pdn: false,
            dnsv4: Vec::new(),
            dnsv6: Vec::new(),
            apn_protocol: ApnProtocol::Ipv4v6,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct XcapHttpRequest {
    pub url: String,
    pub method: HttpMethod,
    pub netinfo: XcapNetInfo,
    pub timeout_ms: u32,
    pub always_trust: bool,
    pub enable_gzip: bool,
    pub dns_ipv4_first: bool,
    pub http_type: XcapHttpType,
    pub connection_ipv4v6_select: u8,
    pub dns_ttl: u32,
    pub reuse_connection: bool,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}

impl XcapHttpRequest {
    pub fn decode(payload: &[u8]) -> Result<Self, WireError> {
        if payload.len() < XCAP_BUF_HTTP_BODY_OFFSET {
            return Err(WireError::BufferTooShort {
                needed: XCAP_BUF_HTTP_BODY_OFFSET,
                got: payload.len(),
            });
        }
        if payload.len() > XCAP_BUF_SIZE {
            return Err(WireError::PayloadTooLarge(payload.len()));
        }

        let url = read_cstr(&payload[0..REQ_URL_LEN])?;
        let method = HttpMethod::from_wire(read_u32_le(payload, REQ_METHOD_OFFSET));
        let netid = read_u32_le(payload, REQ_NETID_OFFSET);
        let is_reuse_pdn = read_u32_le(payload, REQ_REUSE_PDN_OFFSET) != 0;

        let dnsv4_num = (read_u32_le(payload, REQ_DNSV4_NUM_OFFSET) as usize).min(MAX_DNS_SERVERS);
        let mut dnsv4 = Vec::with_capacity(dnsv4_num);
        for i in 0..dnsv4_num {
            let off = REQ_DNSV4_ADDR_OFFSET + i * 4;
            let mut addr = [0u8; 4];
            addr.copy_from_slice(&payload[off..off + 4]);
            dnsv4.push(addr);
        }

        let dnsv6_num = (read_u32_le(payload, REQ_DNSV6_NUM_OFFSET) as usize).min(MAX_DNS_SERVERS);
        let mut dnsv6 = Vec::with_capacity(dnsv6_num);
        for i in 0..dnsv6_num {
            let off = REQ_DNSV6_ADDR_OFFSET + i * 16;
            let mut addr = [0u8; 16];
            addr.copy_from_slice(&payload[off..off + 16]);
            dnsv6.push(addr);
        }

        let apn_protocol = ApnProtocol::from_wire(read_u32_le(payload, REQ_APN_PROTOCOL_OFFSET));
        let timeout_ms = read_u32_le(payload, REQ_TIMEOUT_MS_OFFSET);
        let content_length = read_u32_le(payload, REQ_CONTENT_LEN_OFFSET) as usize;
        let always_trust = payload[REQ_ALWAYS_TRUST_OFFSET] != 0;
        let enable_gzip = payload[REQ_ENABLE_GZIP_OFFSET] != 0;
        let dns_ipv4_first = payload[REQ_DNS_IP_SEQ_ORDER_OFFSET] != 0;
        let http_type = XcapHttpType::from_wire(read_u32_le(payload, REQ_HTTP_TYPE_OFFSET));
        let connection_ipv4v6_select = payload[REQ_CONN_IPV4V6_OFFSET];
        let dns_ttl = read_u32_le(payload, REQ_DNS_TTL_OFFSET);
        let reuse_connection = read_u32_le(payload, REQ_REUSE_CONN_OFFSET) != 0;

        let raw_hdrs = read_cstr(
            &payload[XCAP_BUF_HTTP_HDR_OFFSET..XCAP_BUF_HTTP_HDR_OFFSET + XCAP_BUF_HTTP_HDR_SIZE],
        )?;
        let headers = parse_wire_headers(&raw_hdrs);

        let avail_body = payload.len() - XCAP_BUF_HTTP_BODY_OFFSET;
        if content_length > XCAP_BUF_HTTP_BODY_SIZE || content_length > avail_body {
            return Err(WireError::InvalidContentLength {
                declared: content_length,
                available: avail_body,
            });
        }
        let body = payload[XCAP_BUF_HTTP_BODY_OFFSET..XCAP_BUF_HTTP_BODY_OFFSET + content_length]
            .to_vec();

        Ok(Self {
            url,
            method,
            netinfo: XcapNetInfo {
                netid,
                is_reuse_pdn,
                dnsv4,
                dnsv6,
                apn_protocol,
            },
            timeout_ms,
            always_trust,
            enable_gzip,
            dns_ipv4_first,
            http_type,
            connection_ipv4v6_select,
            dns_ttl,
            reuse_connection,
            headers,
            body,
        })
    }

    pub fn encode(&self) -> Result<Vec<u8>, WireError> {
        if self.url.len() >= REQ_URL_LEN {
            return Err(WireError::FieldTooLong("url"));
        }
        if self.body.len() > XCAP_BUF_HTTP_BODY_SIZE {
            return Err(WireError::PayloadTooLarge(self.body.len()));
        }

        let mut buf = vec![0u8; XCAP_BUF_HTTP_BODY_OFFSET + self.body.len()];
        buf[0..self.url.len()].copy_from_slice(self.url.as_bytes());
        write_u32_le(&mut buf, REQ_METHOD_OFFSET, self.method.to_wire());
        write_u32_le(&mut buf, REQ_NETID_OFFSET, self.netinfo.netid);
        write_u32_le(
            &mut buf,
            REQ_REUSE_PDN_OFFSET,
            u32::from(self.netinfo.is_reuse_pdn),
        );

        let v4_cnt = self.netinfo.dnsv4.len().min(MAX_DNS_SERVERS);
        write_u32_le(&mut buf, REQ_DNSV4_NUM_OFFSET, v4_cnt as u32);
        for (i, addr) in self.netinfo.dnsv4.iter().take(v4_cnt).enumerate() {
            let off = REQ_DNSV4_ADDR_OFFSET + i * 4;
            buf[off..off + 4].copy_from_slice(addr);
        }

        let v6_cnt = self.netinfo.dnsv6.len().min(MAX_DNS_SERVERS);
        write_u32_le(&mut buf, REQ_DNSV6_NUM_OFFSET, v6_cnt as u32);
        for (i, addr) in self.netinfo.dnsv6.iter().take(v6_cnt).enumerate() {
            let off = REQ_DNSV6_ADDR_OFFSET + i * 16;
            buf[off..off + 16].copy_from_slice(addr);
        }

        write_u32_le(
            &mut buf,
            REQ_APN_PROTOCOL_OFFSET,
            self.netinfo.apn_protocol.to_wire(),
        );
        write_u32_le(&mut buf, REQ_TIMEOUT_MS_OFFSET, self.timeout_ms);
        write_u32_le(&mut buf, REQ_CONTENT_LEN_OFFSET, self.body.len() as u32);
        buf[REQ_ALWAYS_TRUST_OFFSET] = u8::from(self.always_trust);
        buf[REQ_ENABLE_GZIP_OFFSET] = u8::from(self.enable_gzip);
        buf[REQ_DNS_IP_SEQ_ORDER_OFFSET] = u8::from(self.dns_ipv4_first);
        write_u32_le(&mut buf, REQ_HTTP_TYPE_OFFSET, self.http_type.to_wire());
        buf[REQ_CONN_IPV4V6_OFFSET] = self.connection_ipv4v6_select;
        write_u32_le(&mut buf, REQ_DNS_TTL_OFFSET, self.dns_ttl);
        write_u32_le(
            &mut buf,
            REQ_REUSE_CONN_OFFSET,
            u32::from(self.reuse_connection),
        );

        let hdr_str = format_wire_headers(&self.headers);
        if hdr_str.len() >= XCAP_BUF_HTTP_HDR_SIZE {
            return Err(WireError::FieldTooLong("headers"));
        }
        buf[XCAP_BUF_HTTP_HDR_OFFSET..XCAP_BUF_HTTP_HDR_OFFSET + hdr_str.len()]
            .copy_from_slice(hdr_str.as_bytes());

        if !self.body.is_empty() {
            buf[XCAP_BUF_HTTP_BODY_OFFSET..XCAP_BUF_HTTP_BODY_OFFSET + self.body.len()]
                .copy_from_slice(&self.body);
        }
        Ok(buf)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct TlsSessionMeta {
    pub tls_cipher_id: u32,
    pub master_key: Vec<u8>,
    pub session_id: Vec<u8>,
    pub client_random: Vec<u8>,
}

impl Drop for TlsSessionMeta {
    fn drop(&mut self) {
        for b in &mut self.master_key {
            unsafe {
                std::ptr::write_volatile(b, 0);
            }
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct XcapHttpResponse {
    pub http_status_code: u32,
    pub content_type: String,
    pub transport_error_code: u32,
    pub tls: TlsSessionMeta,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}

impl XcapHttpResponse {
    pub fn transport_error(transport_error_code: u32) -> Self {
        Self {
            http_status_code: HTTP_STATUS_TRANSPORT_ERROR,
            content_type: String::new(),
            transport_error_code,
            tls: TlsSessionMeta::default(),
            headers: Vec::new(),
            body: Vec::new(),
        }
    }

    pub fn encode(&self) -> Result<Vec<u8>, WireError> {
        if self.body.len() > XCAP_BUF_HTTP_BODY_SIZE {
            return Err(WireError::PayloadTooLarge(self.body.len()));
        }

        let mut buf = vec![0u8; XCAP_BUF_HTTP_BODY_OFFSET + self.body.len()];
        write_u32_le(&mut buf, RSP_STATUS_OFFSET, self.http_status_code);
        write_u32_le(&mut buf, RSP_CONTENT_LEN_OFFSET, self.body.len() as u32);

        let ct_bytes = self.content_type.as_bytes();
        let ct_copy = ct_bytes.len().min(RSP_CONTENT_TYPE_LEN - 1);
        buf[RSP_CONTENT_TYPE_OFFSET..RSP_CONTENT_TYPE_OFFSET + ct_copy]
            .copy_from_slice(&ct_bytes[..ct_copy]);

        write_u32_le(&mut buf, RSP_TRANSPORT_ERR_OFFSET, self.transport_error_code);
        write_u32_le(&mut buf, RSP_TLS_CIPHER_OFFSET, self.tls.tls_cipher_id);

        let mk_len = self.tls.master_key.len().min(RSP_MASTER_KEY_MAX);
        write_u32_le(&mut buf, RSP_MASTER_KEY_LEN_OFFSET, mk_len as u32);
        buf[RSP_MASTER_KEY_OFFSET..RSP_MASTER_KEY_OFFSET + mk_len]
            .copy_from_slice(&self.tls.master_key[..mk_len]);

        let sid_len = self.tls.session_id.len().min(RSP_SESSION_ID_MAX);
        write_u32_le(&mut buf, RSP_SESSION_ID_LEN_OFFSET, sid_len as u32);
        buf[RSP_SESSION_ID_OFFSET..RSP_SESSION_ID_OFFSET + sid_len]
            .copy_from_slice(&self.tls.session_id[..sid_len]);

        let cr_len = self.tls.client_random.len().min(RSP_CLIENT_RANDOM_MAX);
        write_u32_le(&mut buf, RSP_CLIENT_RANDOM_LEN_OFFSET, cr_len as u32);
        buf[RSP_CLIENT_RANDOM_OFFSET..RSP_CLIENT_RANDOM_OFFSET + cr_len]
            .copy_from_slice(&self.tls.client_random[..cr_len]);

        let hdr_str = format_wire_headers_capped(&self.headers, XCAP_BUF_HTTP_HDR_SIZE - 1);
        buf[XCAP_BUF_HTTP_HDR_OFFSET..XCAP_BUF_HTTP_HDR_OFFSET + hdr_str.len()]
            .copy_from_slice(hdr_str.as_bytes());

        if !self.body.is_empty() {
            buf[XCAP_BUF_HTTP_BODY_OFFSET..XCAP_BUF_HTTP_BODY_OFFSET + self.body.len()]
                .copy_from_slice(&self.body);
        }
        Ok(buf)
    }

    pub fn decode(payload: &[u8]) -> Result<Self, WireError> {
        if payload.len() < XCAP_BUF_HTTP_BODY_OFFSET {
            return Err(WireError::BufferTooShort {
                needed: XCAP_BUF_HTTP_BODY_OFFSET,
                got: payload.len(),
            });
        }
        if payload.len() > XCAP_BUF_SIZE {
            return Err(WireError::PayloadTooLarge(payload.len()));
        }

        let http_status_code = read_u32_le(payload, RSP_STATUS_OFFSET);
        let content_length = read_u32_le(payload, RSP_CONTENT_LEN_OFFSET) as usize;
        let content_type = read_cstr(
            &payload[RSP_CONTENT_TYPE_OFFSET..RSP_CONTENT_TYPE_OFFSET + RSP_CONTENT_TYPE_LEN],
        )?;
        let transport_error_code = read_u32_le(payload, RSP_TRANSPORT_ERR_OFFSET);
        let tls_cipher_id = read_u32_le(payload, RSP_TLS_CIPHER_OFFSET);

        let mk_len = (read_u32_le(payload, RSP_MASTER_KEY_LEN_OFFSET) as usize)
            .min(RSP_MASTER_KEY_MAX);
        let master_key = payload[RSP_MASTER_KEY_OFFSET..RSP_MASTER_KEY_OFFSET + mk_len].to_vec();

        let sid_len = (read_u32_le(payload, RSP_SESSION_ID_LEN_OFFSET) as usize)
            .min(RSP_SESSION_ID_MAX);
        let session_id = payload[RSP_SESSION_ID_OFFSET..RSP_SESSION_ID_OFFSET + sid_len].to_vec();

        let cr_len = (read_u32_le(payload, RSP_CLIENT_RANDOM_LEN_OFFSET) as usize)
            .min(RSP_CLIENT_RANDOM_MAX);
        let client_random =
            payload[RSP_CLIENT_RANDOM_OFFSET..RSP_CLIENT_RANDOM_OFFSET + cr_len].to_vec();

        let raw_hdrs = read_cstr(
            &payload[XCAP_BUF_HTTP_HDR_OFFSET..XCAP_BUF_HTTP_HDR_OFFSET + XCAP_BUF_HTTP_HDR_SIZE],
        )?;
        let headers = parse_wire_headers(&raw_hdrs);

        let avail_body = payload.len() - XCAP_BUF_HTTP_BODY_OFFSET;
        if content_length > XCAP_BUF_HTTP_BODY_SIZE || content_length > avail_body {
            return Err(WireError::InvalidContentLength {
                declared: content_length,
                available: avail_body,
            });
        }
        let body = payload[XCAP_BUF_HTTP_BODY_OFFSET..XCAP_BUF_HTTP_BODY_OFFSET + content_length]
            .to_vec();

        Ok(Self {
            http_status_code,
            content_type,
            transport_error_code,
            tls: TlsSessionMeta {
                tls_cipher_id,
                master_key,
                session_id,
                client_random,
            },
            headers,
            body,
        })
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WireError {
    BufferTooShort { needed: usize, got: usize },
    UnknownHdrType(u32),
    InvalidFrameLength(u32),
    PayloadTooLarge(usize),
    InvalidUtf8,
    FieldTooLong(&'static str),
    InvalidContentLength { declared: usize, available: usize },
}

impl fmt::Display for WireError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::BufferTooShort { needed, got } => {
                write!(f, "buffer too short: needed {needed}, got {got}")
            }
            Self::UnknownHdrType(t) => write!(f, "unknown ccci_ss_xcap header type {t}"),
            Self::InvalidFrameLength(n) => write!(f, "invalid frame length {n}"),
            Self::PayloadTooLarge(n) => write!(f, "payload too large: {n} bytes"),
            Self::InvalidUtf8 => write!(f, "invalid utf-8 in ccci_ss_xcap string field"),
            Self::FieldTooLong(name) => write!(f, "field {name} exceeds fixed buffer size"),
            Self::InvalidContentLength {
                declared,
                available,
            } => write!(
                f,
                "invalid content_length {declared} exceeds available {available}"
            ),
        }
    }
}

impl std::error::Error for WireError {}

fn read_u16_le(buf: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([buf[off], buf[off + 1]])
}

fn read_u32_le(buf: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([buf[off], buf[off + 1], buf[off + 2], buf[off + 3]])
}

fn write_u32_le(buf: &mut [u8], off: usize, val: u32) {
    buf[off..off + 4].copy_from_slice(&val.to_le_bytes());
}

fn read_cstr(slice: &[u8]) -> Result<String, WireError> {
    let end = slice.iter().position(|&b| b == 0).unwrap_or(slice.len());
    std::str::from_utf8(&slice[..end])
        .map(str::to_string)
        .map_err(|_| WireError::InvalidUtf8)
}

fn parse_wire_headers(raw: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    for line in raw.split("\r\n") {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        if let Some((k, v)) = trimmed.split_once(':') {
            let name = k.trim();
            if !name.is_empty() {
                out.push((name.to_string(), v.trim().to_string()));
            }
        }
    }
    out
}

fn format_wire_headers(headers: &[(String, String)]) -> String {
    let mut out = String::new();
    for (k, v) in headers {
        out.push_str(k);
        out.push_str(": ");
        out.push_str(v);
        out.push_str("\r\n");
    }
    out
}

fn format_wire_headers_capped(headers: &[(String, String)], max_bytes: usize) -> String {
    let mut out = String::new();
    for (k, v) in headers {
        let needed = k.len() + 2 + v.len() + 2;
        if out.len() + needed > max_bytes {
            break;
        }
        out.push_str(k);
        out.push_str(": ");
        out.push_str(v);
        out.push_str("\r\n");
    }
    out
}
