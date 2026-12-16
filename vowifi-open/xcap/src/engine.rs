// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt;
use std::io;

use crate::http::{TlsHttpClient, ERR_URL_MALFORMAT};
use crate::wire::{
    AgentHdrType, AgentHeader, WireError, XcapHttpRequest, XcapHttpResponse, AGENT_HDR_SIZE,
    MOD_AP_XCAP, MSG_ID_XCAP_HTTP_REQ,
};

pub trait CcciTransport {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize>;
    fn write_all(&mut self, buf: &[u8]) -> io::Result<()>;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HandshakeState {
    Init,
    WaitingAck,
    Ready,
}

#[derive(Debug)]
pub enum EngineError {
    Closed,
    Io(io::Error),
    Wire(WireError),
    SequenceMismatch { expected: u16, got: u16 },
    UnexpectedFrameDuringHandshake,
}

impl fmt::Display for EngineError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Closed => write!(f, "ccci_ss_xcap closed"),
            Self::Io(e) => write!(f, "ccci_ss_xcap i/o error: {e}"),
            Self::Wire(e) => write!(f, "ccci_ss_xcap wire error: {e}"),
            Self::SequenceMismatch { expected, got } => {
                write!(f, "ccci_ss_xcap rx_seq mismatch: expected {expected}, got {got}")
            }
            Self::UnexpectedFrameDuringHandshake => {
                write!(f, "unexpected frame before handshake completion")
            }
        }
    }
}

impl std::error::Error for EngineError {}

pub struct XcapEngine<C: TlsHttpClient> {
    client: C,
    state: HandshakeState,
    tx_seq: u16,
    rx_seq: u16,
}

impl<C: TlsHttpClient> XcapEngine<C> {
    pub fn new(client: C) -> Self {
        Self {
            client,
            state: HandshakeState::Init,
            tx_seq: 0,
            rx_seq: 0,
        }
    }

    pub fn state(&self) -> HandshakeState {
        self.state
    }

    pub fn client_mut(&mut self) -> &mut C {
        &mut self.client
    }

    pub fn send_handshake_req<T: CcciTransport>(
        &mut self,
        transport: &mut T,
    ) -> Result<(), EngineError> {
        let hdr = AgentHeader::handshake_req(self.tx_seq);
        self.tx_seq = self.tx_seq.wrapping_add(1);
        transport
            .write_all(&hdr.encode())
            .map_err(EngineError::Io)?;
        self.state = HandshakeState::WaitingAck;
        Ok(())
    }

    pub fn step<T: CcciTransport>(&mut self, transport: &mut T) -> Result<bool, EngineError> {
        let mut hdr_buf = [0u8; AGENT_HDR_SIZE];
        if !read_exact_eintr(transport, &mut hdr_buf)? {
            return Ok(false);
        }

        let hdr = AgentHeader::decode(&hdr_buf).map_err(EngineError::Wire)?;
        let payload_len = hdr.payload_len().map_err(EngineError::Wire)?;
        let mut payload = vec![0u8; payload_len];
        if payload_len > 0 && !read_exact_eintr_blocking(transport, &mut payload)? {
            return Err(EngineError::Closed);
        }

        if hdr.hdr_seq != self.rx_seq {
            let err = EngineError::SequenceMismatch {
                expected: self.rx_seq,
                got: hdr.hdr_seq,
            };
            self.rx_seq = hdr.hdr_seq.wrapping_add(1);
            return Err(err);
        }
        self.rx_seq = self.rx_seq.wrapping_add(1);

        match hdr.hdr_type {
            AgentHdrType::HandshakeAck => {
                self.state = HandshakeState::Ready;
                Ok(true)
            }
            AgentHdrType::HandshakeReq => Ok(true),
            AgentHdrType::Data => {
                if self.state != HandshakeState::Ready {
                    return Err(EngineError::UnexpectedFrameDuringHandshake);
                }
                if hdr.dest_mod_id != MOD_AP_XCAP || hdr.msg_id != MSG_ID_XCAP_HTTP_REQ {
                    return Ok(true);
                }
                let rsp = match XcapHttpRequest::decode(&payload) {
                    Ok(req) => match self.client.execute(&req) {
                        Ok(out) => XcapHttpResponse {
                            http_status_code: u32::from(out.status_code),
                            content_type: out.content_type,
                            transport_error_code: 0,
                            tls: out.tls,
                            headers: out.headers,
                            body: out.body,
                        },
                        Err(e) => XcapHttpResponse::transport_error(e.transport_error_code()),
                    },
                    Err(_) => XcapHttpResponse::transport_error(ERR_URL_MALFORMAT),
                };

                self.send_response(transport, &rsp)?;
                Ok(true)
            }
        }
    }

    fn send_response<T: CcciTransport>(
        &mut self,
        transport: &mut T,
        rsp: &XcapHttpResponse,
    ) -> Result<(), EngineError> {
        let body_payload = rsp.encode().map_err(EngineError::Wire)?;
        let hdr = AgentHeader::http_rsp(self.tx_seq, body_payload.len()).map_err(EngineError::Wire)?;
        self.tx_seq = self.tx_seq.wrapping_add(1);

        let mut frame = Vec::with_capacity(AGENT_HDR_SIZE + body_payload.len());
        frame.extend_from_slice(&hdr.encode());
        frame.extend_from_slice(&body_payload);
        transport.write_all(&frame).map_err(EngineError::Io)
    }
}

fn read_exact_eintr<T: CcciTransport>(
    transport: &mut T,
    buf: &mut [u8],
) -> Result<bool, EngineError> {
    let mut off = 0usize;
    while off < buf.len() {
        match transport.read(&mut buf[off..]) {
            Ok(0) => {
                return Err(EngineError::Closed);
            }
            Ok(n) => {
                off += n;
            }
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock && off == 0 => return Ok(false),
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => continue,
            Err(e) => return Err(EngineError::Io(e)),
        }
    }
    Ok(true)
}

fn read_exact_eintr_blocking<T: CcciTransport>(
    transport: &mut T,
    buf: &mut [u8],
) -> Result<bool, EngineError> {
    let mut off = 0usize;
    while off < buf.len() {
        match transport.read(&mut buf[off..]) {
            Ok(0) => return Ok(false),
            Ok(n) => off += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => continue,
            Err(e) => return Err(EngineError::Io(e)),
        }
    }
    Ok(true)
}
