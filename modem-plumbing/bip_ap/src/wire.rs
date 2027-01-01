// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

use std::fmt;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr};

pub const AGENT_HDR_LEN: usize = 12;
pub const ILM_HDR_LEN: usize = 8;
pub const LP64_ILM_STRUCT_LEN: usize = 24;
pub const LOCAL_PARA_HDR_LEN: usize = 12;
pub const HANDSHAKE_RSP_DATA_LEN: usize = 14;
pub const HANDSHAKE_RSP_TOTAL_LEN: usize = AGENT_HDR_LEN + HANDSHAKE_RSP_DATA_LEN;

pub const MAX_SIM_COUNT: usize = 4;
pub const MAX_BIP_CHANNELS: usize = 7;
pub const MAX_BIP_DATA_LEN: usize = 1422;
pub const MAX_PKT_DATA_LEN: usize = 4096;
pub const MAX_DECODER_BUFFER: usize = 16384;

pub const PKT_TYPE_DATA: u32 = 0x0000_0001;
pub const PKT_TYPE_HANDSHAKE_REQ: u32 = 0xFFFF_0000;
pub const PKT_TYPE_HANDSHAKE_RSP: u32 = 0xFFFF_0001;

pub const MOD_BIP_MD_UICC_SERVER: u16 = 4;
pub const MOD_BIP_MD_WIFI: u16 = 5;
pub const MOD_BIP_AGENT: u16 = 6;
pub const MOD_BIP_AP_WIFI: u16 = 7;
pub const MOD_BIP_AP_UICC_SERVER: u16 = 8;

pub const IPPROTO_TCP_U32: u32 = 6;
pub const IPPROTO_UDP_U32: u32 = 17;

pub const IP_TYPE_IPV4: u8 = 0x21;
pub const IP_TYPE_IPV6: u8 = 0x57;

pub const MSG_ID_CLIENT_OPEN_CHANNEL_REQ: u16 = 0x0001;
pub const MSG_ID_CLIENT_OPEN_CHANNEL_RSP: u16 = 0x0002;
pub const MSG_ID_CLIENT_CLOSE_CHANNEL_REQ: u16 = 0x0003;
pub const MSG_ID_CLIENT_CLOSE_CHANNEL_RSP: u16 = 0x0004;
pub const MSG_ID_CLIENT_SEND_DATA_REQ: u16 = 0x0005;
pub const MSG_ID_CLIENT_SEND_DATA_RSP: u16 = 0x0006;
pub const MSG_ID_CLIENT_RECV_DATA_IND: u16 = 0x0007;
pub const MSG_ID_CLIENT_RECV_DATA_CNF: u16 = 0x0008;
pub const MSG_ID_WIFI_STATUS_REQ: u16 = 0x0009;
pub const MSG_ID_WIFI_STATUS_RSP: u16 = 0x000A;

pub const MSG_ID_UICC_CREATE_CONNECTION_REQ: u16 = 0x0010;
pub const MSG_ID_UICC_CREATE_CONNECTION_RSP: u16 = 0x0011;
pub const MSG_ID_UICC_CLOSE_CONNECTION_REQ: u16 = 0x0012;
pub const MSG_ID_UICC_CLOSE_CONNECTION_RSP: u16 = 0x0013;
pub const MSG_ID_UICC_SEND_DATA_REQ: u16 = 0x0014;
pub const MSG_ID_UICC_SEND_DATA_RSP: u16 = 0x0015;
pub const MSG_ID_UICC_RECV_DATA_IND: u16 = 0x0016;
pub const MSG_ID_UICC_RECV_DATA_CNF: u16 = 0x0017;
pub const MSG_ID_UICC_SIM_ERROR_IND: u16 = 0x0018;
pub const MSG_ID_UICC_SIM_ERROR_RSP: u16 = 0x0019;
pub const MSG_ID_UICC_CHANNEL_STATUS_IND: u16 = 0x001A;
pub const MSG_ID_UICC_CHANNEL_STATUS_CNF: u16 = 0x001B;

pub const UICC_SHORT_MSG_LEN: usize = 28;
pub const UICC_DATA_MSG_LEN: usize = 1440;
pub const UICC_DATA_LEN_FIELD_OFFSET: usize = 0x592;
pub const CLIENT_OPEN_MIN_BODY_LEN: usize = 24;

pub const STATUS_CLOSED: i32 = 0;
pub const STATUS_OPENING: i32 = 1;
pub const STATUS_LISTEN: i32 = 2;
pub const STATUS_ESTABLISHED: i32 = 3;
pub const STATUS_ERR_PARAM: i32 = -1;
pub const STATUS_ERR_CLOSED: i32 = -2;
pub const STATUS_ERR_TIMEOUT: i32 = -3;
pub const STATUS_ERR_SOCKET: i32 = -4;

pub const LINK_STATUS_CLOSED: u32 = 0;
pub const LINK_STATUS_LISTEN: u32 = 1;
pub const LINK_STATUS_ESTABLISHED: u32 = 2;

pub const CLOSE_ACTION_ALL: u32 = 3;
pub const CLOSE_ACTION_CLIENT_ONLY: u32 = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WireError {
    Truncated,
    UnknownPacketType(u32),
    PacketTooLarge(u32),
    InvalidHandshakeLength(u32),
    InvalidLocalParaLength(u16),
    LocalParaExceedsPacket { msg_len: u16, pkt_data_len: u32 },
    InvalidSlot { sim_id: u8, channel_id: u8 },
    DataLengthOutOfRange(u16),
    InvalidIpType(u8),
    InvalidProtocol(u32),
    BufferOverflow,
}

impl fmt::Display for WireError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            WireError::Truncated => write!(f, "truncated BIP frame"),
            WireError::UnknownPacketType(t) => write!(f, "unknown BIP packet type {t:#x}"),
            WireError::PacketTooLarge(n) => write!(f, "BIP packet data length {n} exceeds limit"),
            WireError::InvalidHandshakeLength(n) => {
                write!(f, "unexpected handshake response length {n}")
            }
            WireError::InvalidLocalParaLength(n) => {
                write!(f, "invalid local_para msg_len {n}")
            }
            WireError::LocalParaExceedsPacket {
                msg_len,
                pkt_data_len,
            } => write!(
                f,
                "local_para msg_len {msg_len} exceeds packet data len {pkt_data_len}"
            ),
            WireError::InvalidSlot { sim_id, channel_id } => {
                write!(f, "invalid BIP slot sim={sim_id} ch={channel_id}")
            }
            WireError::DataLengthOutOfRange(n) => {
                write!(f, "BIP payload data_len {n} exceeds {MAX_BIP_DATA_LEN}")
            }
            WireError::InvalidIpType(t) => write!(f, "unsupported BIP ip_type {t:#x}"),
            WireError::InvalidProtocol(p) => write!(f, "unsupported BIP protocol {p}"),
            WireError::BufferOverflow => write!(f, "BIP decoder buffer limit exceeded"),
        }
    }
}

impl std::error::Error for WireError {}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AgentHeader {
    pub pkt_type: u32,
    pub pkt_seq: u32,
    pub pkt_data_len: u32,
}

impl AgentHeader {
    pub fn decode(buf: &[u8]) -> Result<Self, WireError> {
        if buf.len() < AGENT_HDR_LEN {
            return Err(WireError::Truncated);
        }
        let pkt_type = u32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]);
        let pkt_seq = u32::from_le_bytes([buf[4], buf[5], buf[6], buf[7]]);
        let pkt_data_len = u32::from_le_bytes([buf[8], buf[9], buf[10], buf[11]]);
        Ok(Self {
            pkt_type,
            pkt_seq,
            pkt_data_len,
        })
    }

    pub fn encode(&self) -> [u8; AGENT_HDR_LEN] {
        let mut out = [0u8; AGENT_HDR_LEN];
        out[0..4].copy_from_slice(&self.pkt_type.to_le_bytes());
        out[4..8].copy_from_slice(&self.pkt_seq.to_le_bytes());
        out[8..12].copy_from_slice(&self.pkt_data_len.to_le_bytes());
        out
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HandshakeInfo {
    pub md_buf_size: u16,
    pub queue_capacity: u16,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct IlmHeader {
    pub src_mod: u16,
    pub dest_mod: u16,
    pub sap_id: u16,
    pub msg_id: u16,
}

impl IlmHeader {
    pub fn decode(buf: &[u8]) -> Result<Self, WireError> {
        if buf.len() < ILM_HDR_LEN {
            return Err(WireError::Truncated);
        }
        Ok(Self {
            src_mod: u16::from_le_bytes([buf[0], buf[1]]),
            dest_mod: u16::from_le_bytes([buf[2], buf[3]]),
            sap_id: u16::from_le_bytes([buf[4], buf[5]]),
            msg_id: u16::from_le_bytes([buf[6], buf[7]]),
        })
    }

    pub fn encode(&self) -> [u8; ILM_HDR_LEN] {
        let mut out = [0u8; ILM_HDR_LEN];
        out[0..2].copy_from_slice(&self.src_mod.to_le_bytes());
        out[2..4].copy_from_slice(&self.dest_mod.to_le_bytes());
        out[4..6].copy_from_slice(&self.sap_id.to_le_bytes());
        out[6..8].copy_from_slice(&self.msg_id.to_le_bytes());
        out
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LocalParaHeader {
    pub ref_count: u8,
    pub lp_reserved: u8,
    pub msg_len: u16,
    pub sim_id: u8,
    pub channel_id: u8,
}

impl LocalParaHeader {
    pub fn decode(buf: &[u8]) -> Result<Self, WireError> {
        if buf.len() < LOCAL_PARA_HDR_LEN {
            return Err(WireError::Truncated);
        }
        let msg_len = u16::from_le_bytes([buf[2], buf[3]]);
        if usize::from(msg_len) < LOCAL_PARA_HDR_LEN {
            return Err(WireError::InvalidLocalParaLength(msg_len));
        }
        Ok(Self {
            ref_count: buf[0],
            lp_reserved: buf[1],
            msg_len,
            sim_id: buf[4],
            channel_id: buf[5],
        })
    }

    pub fn encode(&self) -> [u8; LOCAL_PARA_HDR_LEN] {
        let mut out = [0u8; LOCAL_PARA_HDR_LEN];
        out[0] = self.ref_count;
        out[1] = self.lp_reserved;
        out[2..4].copy_from_slice(&self.msg_len.to_le_bytes());
        out[4] = self.sim_id;
        out[5] = self.channel_id;
        out
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IlmPacket {
    pub seq: u32,
    pub ilm: IlmHeader,
    pub local_para: LocalParaHeader,
    pub body: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AgentFrame {
    HandshakeReq,
    HandshakeRsp(HandshakeInfo),
    Data(IlmPacket),
}

pub fn encode_handshake_req() -> [u8; AGENT_HDR_LEN] {
    AgentHeader {
        pkt_type: PKT_TYPE_HANDSHAKE_REQ,
        pkt_seq: 0,
        pkt_data_len: 0,
    }
    .encode()
}

pub fn encode_handshake_rsp(info: HandshakeInfo) -> [u8; HANDSHAKE_RSP_TOTAL_LEN] {
    let mut out = [0u8; HANDSHAKE_RSP_TOTAL_LEN];
    let hdr = AgentHeader {
        pkt_type: PKT_TYPE_HANDSHAKE_RSP,
        pkt_seq: 0,
        pkt_data_len: HANDSHAKE_RSP_DATA_LEN as u32,
    };
    out[0..AGENT_HDR_LEN].copy_from_slice(&hdr.encode());
    out[20..22].copy_from_slice(&info.md_buf_size.to_le_bytes());
    out[24..26].copy_from_slice(&info.queue_capacity.to_le_bytes());
    out
}

pub fn encode_ilm_frame(pkt: &IlmPacket) -> Result<Vec<u8>, WireError> {
    let msg_len = LOCAL_PARA_HDR_LEN
        .checked_add(pkt.body.len())
        .ok_or(WireError::BufferOverflow)?;
    if msg_len > u16::MAX as usize {
        return Err(WireError::InvalidLocalParaLength(u16::MAX));
    }
    let pkt_data_len = LP64_ILM_STRUCT_LEN
        .checked_add(msg_len)
        .ok_or(WireError::BufferOverflow)?;
    if pkt_data_len > MAX_PKT_DATA_LEN {
        return Err(WireError::PacketTooLarge(pkt_data_len as u32));
    }
    let total_len = AGENT_HDR_LEN + pkt_data_len;
    let mut out = vec![0u8; total_len];
    let hdr = AgentHeader {
        pkt_type: PKT_TYPE_DATA,
        pkt_seq: pkt.seq,
        pkt_data_len: pkt_data_len as u32,
    };
    out[0..AGENT_HDR_LEN].copy_from_slice(&hdr.encode());
    out[AGENT_HDR_LEN..AGENT_HDR_LEN + ILM_HDR_LEN].copy_from_slice(&pkt.ilm.encode());
    let lp = LocalParaHeader {
        ref_count: pkt.local_para.ref_count.max(1),
        lp_reserved: pkt.local_para.lp_reserved,
        msg_len: msg_len as u16,
        sim_id: pkt.local_para.sim_id,
        channel_id: pkt.local_para.channel_id,
    };
    let lp_start = AGENT_HDR_LEN + ILM_HDR_LEN;
    out[lp_start..lp_start + LOCAL_PARA_HDR_LEN].copy_from_slice(&lp.encode());
    let body_start = lp_start + LOCAL_PARA_HDR_LEN;
    out[body_start..body_start + pkt.body.len()].copy_from_slice(&pkt.body);
    Ok(out)
}

pub fn decode_frame(buf: &[u8]) -> Result<(AgentFrame, usize), WireError> {
    let hdr = AgentHeader::decode(buf)?;
    if hdr.pkt_data_len as usize > MAX_PKT_DATA_LEN {
        return Err(WireError::PacketTooLarge(hdr.pkt_data_len));
    }
    let total_len = AGENT_HDR_LEN
        .checked_add(hdr.pkt_data_len as usize)
        .ok_or(WireError::PacketTooLarge(hdr.pkt_data_len))?;
    if buf.len() < total_len {
        return Err(WireError::Truncated);
    }
    match hdr.pkt_type {
        PKT_TYPE_HANDSHAKE_REQ => {
            if hdr.pkt_data_len != 0 {
                return Err(WireError::InvalidHandshakeLength(hdr.pkt_data_len));
            }
            Ok((AgentFrame::HandshakeReq, total_len))
        }
        PKT_TYPE_HANDSHAKE_RSP => {
            if hdr.pkt_data_len as usize != HANDSHAKE_RSP_DATA_LEN {
                return Err(WireError::InvalidHandshakeLength(hdr.pkt_data_len));
            }
            let md_buf_size = u16::from_le_bytes([buf[20], buf[21]]);
            let queue_capacity = u16::from_le_bytes([buf[24], buf[25]]);
            Ok((
                AgentFrame::HandshakeRsp(HandshakeInfo {
                    md_buf_size,
                    queue_capacity,
                }),
                total_len,
            ))
        }
        PKT_TYPE_DATA => {
            let payload = &buf[AGENT_HDR_LEN..total_len];
            if payload.len() < ILM_HDR_LEN + LOCAL_PARA_HDR_LEN {
                return Err(WireError::Truncated);
            }
            let ilm = IlmHeader::decode(&payload[0..ILM_HDR_LEN])?;
            let lp = LocalParaHeader::decode(&payload[ILM_HDR_LEN..ILM_HDR_LEN + LOCAL_PARA_HDR_LEN])?;
            let required = ILM_HDR_LEN + usize::from(lp.msg_len);
            if required > payload.len() {
                return Err(WireError::LocalParaExceedsPacket {
                    msg_len: lp.msg_len,
                    pkt_data_len: hdr.pkt_data_len,
                });
            }
            let body_start = ILM_HDR_LEN + LOCAL_PARA_HDR_LEN;
            let body = payload[body_start..required].to_vec();
            Ok((
                AgentFrame::Data(IlmPacket {
                    seq: hdr.pkt_seq,
                    ilm,
                    local_para: lp,
                    body,
                }),
                total_len,
            ))
        }
        other => Err(WireError::UnknownPacketType(other)),
    }
}

#[derive(Debug, Default)]
pub struct FrameDecoder {
    buf: Vec<u8>,
}

impl FrameDecoder {
    pub fn new() -> Self {
        Self { buf: Vec::new() }
    }

    pub fn push(&mut self, chunk: &[u8]) -> Result<(), WireError> {
        if self.buf.len().saturating_add(chunk.len()) > MAX_DECODER_BUFFER {
            self.buf.clear();
            return Err(WireError::BufferOverflow);
        }
        self.buf.extend_from_slice(chunk);
        Ok(())
    }

    pub fn next_frame(&mut self) -> Result<Option<AgentFrame>, WireError> {
        if self.buf.len() < AGENT_HDR_LEN {
            return Ok(None);
        }
        let hdr = match AgentHeader::decode(&self.buf) {
            Ok(hdr) => hdr,
            Err(e) => {
                self.buf.clear();
                return Err(e);
            }
        };
        if hdr.pkt_data_len as usize > MAX_PKT_DATA_LEN {
            self.buf.clear();
            return Err(WireError::PacketTooLarge(hdr.pkt_data_len));
        }
        let total = AGENT_HDR_LEN + hdr.pkt_data_len as usize;
        if self.buf.len() < total {
            return Ok(None);
        }
        let res = decode_frame(&self.buf[..total]);
        self.buf.drain(..total);
        res.map(|(frame, _)| Some(frame))
    }

    pub fn pending_len(&self) -> usize {
        self.buf.len()
    }
}

pub fn validate_slot(sim_id: u8, channel_id: u8) -> Result<(usize, usize), WireError> {
    if usize::from(sim_id) >= MAX_SIM_COUNT || usize::from(channel_id) >= MAX_BIP_CHANNELS {
        return Err(WireError::InvalidSlot { sim_id, channel_id });
    }
    Ok((usize::from(sim_id), usize::from(channel_id)))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BipProtocol {
    Tcp,
    Udp,
}

impl BipProtocol {
    pub fn from_u32(v: u32) -> Result<Self, WireError> {
        match v {
            IPPROTO_TCP_U32 => Ok(BipProtocol::Tcp),
            IPPROTO_UDP_U32 => Ok(BipProtocol::Udp),
            other => Err(WireError::InvalidProtocol(other)),
        }
    }

    pub fn as_u32(self) -> u32 {
        match self {
            BipProtocol::Tcp => IPPROTO_TCP_U32,
            BipProtocol::Udp => IPPROTO_UDP_U32,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BipMessage {
    UiccCreateConnectionReq {
        sim_id: u8,
        channel_id: u8,
        port: u16,
        protocol: u32,
    },
    UiccCreateConnectionRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        link_status: u32,
    },
    UiccCloseConnectionReq {
        sim_id: u8,
        channel_id: u8,
        close_action: u32,
    },
    UiccCloseConnectionRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        link_status: u32,
    },
    UiccSendDataReq {
        sim_id: u8,
        channel_id: u8,
        data: Vec<u8>,
    },
    UiccSendDataRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
    },
    UiccRecvDataInd {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        data: Vec<u8>,
    },
    UiccRecvDataCnf {
        sim_id: u8,
        channel_id: u8,
    },
    UiccSimErrorInd {
        sim_id: u8,
    },
    UiccSimErrorRsp {
        sim_id: u8,
        status: i32,
        link_status: u32,
    },
    UiccChannelStatusInd {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        link_status: u32,
    },
    UiccChannelStatusCnf {
        sim_id: u8,
        channel_id: u8,
    },
    ClientOpenChannelReq {
        sim_id: u8,
        channel_id: u8,
        addr: IpAddr,
        port: u16,
        protocol: BipProtocol,
        bind_wlan: bool,
    },
    ClientOpenChannelRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        link_status: u32,
    },
    ClientCloseChannelReq {
        sim_id: u8,
        channel_id: u8,
    },
    ClientCloseChannelRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        link_status: u32,
    },
    ClientSendDataReq {
        sim_id: u8,
        channel_id: u8,
        data: Vec<u8>,
    },
    ClientSendDataRsp {
        sim_id: u8,
        channel_id: u8,
        status: i32,
    },
    ClientRecvDataInd {
        sim_id: u8,
        channel_id: u8,
        status: i32,
        data: Vec<u8>,
    },
    ClientRecvDataCnf {
        sim_id: u8,
        channel_id: u8,
    },
    WifiStatusReq {
        sim_id: u8,
    },
    WifiStatusRsp {
        sim_id: u8,
        connected: bool,
        ipv4: Option<Ipv4Addr>,
        ipv6: Option<Ipv6Addr>,
    },
    Unknown {
        msg_id: u16,
        sim_id: u8,
        channel_id: u8,
    },
}

fn read_u16_le(buf: &[u8], off: usize) -> Result<u16, WireError> {
    if off + 2 > buf.len() {
        return Err(WireError::Truncated);
    }
    Ok(u16::from_le_bytes([buf[off], buf[off + 1]]))
}

fn read_u32_le(buf: &[u8], off: usize) -> Result<u32, WireError> {
    if off + 4 > buf.len() {
        return Err(WireError::Truncated);
    }
    Ok(u32::from_le_bytes([
        buf[off],
        buf[off + 1],
        buf[off + 2],
        buf[off + 3],
    ]))
}

fn read_i32_le(buf: &[u8], off: usize) -> Result<i32, WireError> {
    Ok(read_u32_le(buf, off)? as i32)
}

pub fn decode_message(pkt: &IlmPacket) -> Result<BipMessage, WireError> {
    let sim_id = pkt.local_para.sim_id;
    let channel_id = pkt.local_para.channel_id;
    let body = &pkt.body;
    match pkt.ilm.msg_id {
        MSG_ID_UICC_CREATE_CONNECTION_REQ => {
            validate_slot(sim_id, channel_id)?;
            let port = read_u16_le(body, 8)?;
            let protocol = read_u32_le(body, 12)?;
            Ok(BipMessage::UiccCreateConnectionReq {
                sim_id,
                channel_id,
                port,
                protocol,
            })
        }
        MSG_ID_UICC_CREATE_CONNECTION_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccCreateConnectionRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_UICC_CLOSE_CONNECTION_REQ => {
            validate_slot(sim_id, channel_id)?;
            let close_action = read_u32_le(body, 4)?;
            Ok(BipMessage::UiccCloseConnectionReq {
                sim_id,
                channel_id,
                close_action,
            })
        }
        MSG_ID_UICC_CLOSE_CONNECTION_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccCloseConnectionRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_UICC_SEND_DATA_REQ => {
            validate_slot(sim_id, channel_id)?;
            let data_len = read_u16_le(body, UICC_DATA_LEN_FIELD_OFFSET)?;
            if usize::from(data_len) > MAX_BIP_DATA_LEN {
                return Err(WireError::DataLengthOutOfRange(data_len));
            }
            let end = 4 + usize::from(data_len);
            if end > body.len() {
                return Err(WireError::Truncated);
            }
            Ok(BipMessage::UiccSendDataReq {
                sim_id,
                channel_id,
                data: body[4..end].to_vec(),
            })
        }
        MSG_ID_UICC_SEND_DATA_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccSendDataRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
            })
        }
        MSG_ID_UICC_RECV_DATA_IND => {
            validate_slot(sim_id, channel_id)?;
            let status = read_i32_le(body, 0)?;
            let data_len = read_u16_le(body, UICC_DATA_LEN_FIELD_OFFSET)?;
            if usize::from(data_len) > MAX_BIP_DATA_LEN {
                return Err(WireError::DataLengthOutOfRange(data_len));
            }
            let end = 4 + usize::from(data_len);
            if end > body.len() {
                return Err(WireError::Truncated);
            }
            Ok(BipMessage::UiccRecvDataInd {
                sim_id,
                channel_id,
                status,
                data: body[4..end].to_vec(),
            })
        }
        MSG_ID_UICC_RECV_DATA_CNF => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccRecvDataCnf { sim_id, channel_id })
        }
        MSG_ID_UICC_SIM_ERROR_IND => {
            if usize::from(sim_id) >= MAX_SIM_COUNT {
                return Err(WireError::InvalidSlot { sim_id, channel_id });
            }
            Ok(BipMessage::UiccSimErrorInd { sim_id })
        }
        MSG_ID_UICC_SIM_ERROR_RSP => {
            if usize::from(sim_id) >= MAX_SIM_COUNT {
                return Err(WireError::InvalidSlot { sim_id, channel_id });
            }
            Ok(BipMessage::UiccSimErrorRsp {
                sim_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_UICC_CHANNEL_STATUS_IND => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccChannelStatusInd {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_UICC_CHANNEL_STATUS_CNF => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::UiccChannelStatusCnf { sim_id, channel_id })
        }
        MSG_ID_CLIENT_OPEN_CHANNEL_REQ => {
            validate_slot(sim_id, channel_id)?;
            if body.len() < CLIENT_OPEN_MIN_BODY_LEN {
                return Err(WireError::Truncated);
            }
            let ip_type = body[0];
            let bind_wlan = body[1] != 0;
            let port = read_u16_le(body, 2)?;
            let protocol = BipProtocol::from_u32(read_u32_le(body, 4)?)?;
            let addr = match ip_type {
                IP_TYPE_IPV4 => IpAddr::V4(Ipv4Addr::new(body[8], body[9], body[10], body[11])),
                IP_TYPE_IPV6 => {
                    let mut octets = [0u8; 16];
                    octets.copy_from_slice(&body[8..24]);
                    IpAddr::V6(Ipv6Addr::from(octets))
                }
                other => return Err(WireError::InvalidIpType(other)),
            };
            Ok(BipMessage::ClientOpenChannelReq {
                sim_id,
                channel_id,
                addr,
                port,
                protocol,
                bind_wlan,
            })
        }
        MSG_ID_CLIENT_OPEN_CHANNEL_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::ClientOpenChannelRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_CLIENT_CLOSE_CHANNEL_REQ => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::ClientCloseChannelReq { sim_id, channel_id })
        }
        MSG_ID_CLIENT_CLOSE_CHANNEL_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::ClientCloseChannelRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
                link_status: read_u32_le(body, 4)?,
            })
        }
        MSG_ID_CLIENT_SEND_DATA_REQ => {
            validate_slot(sim_id, channel_id)?;
            let data_len = read_u16_le(body, UICC_DATA_LEN_FIELD_OFFSET)?;
            if usize::from(data_len) > MAX_BIP_DATA_LEN {
                return Err(WireError::DataLengthOutOfRange(data_len));
            }
            let end = 4 + usize::from(data_len);
            if end > body.len() {
                return Err(WireError::Truncated);
            }
            Ok(BipMessage::ClientSendDataReq {
                sim_id,
                channel_id,
                data: body[4..end].to_vec(),
            })
        }
        MSG_ID_CLIENT_SEND_DATA_RSP => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::ClientSendDataRsp {
                sim_id,
                channel_id,
                status: read_i32_le(body, 0)?,
            })
        }
        MSG_ID_CLIENT_RECV_DATA_IND => {
            validate_slot(sim_id, channel_id)?;
            let status = read_i32_le(body, 0)?;
            let data_len = read_u16_le(body, UICC_DATA_LEN_FIELD_OFFSET)?;
            if usize::from(data_len) > MAX_BIP_DATA_LEN {
                return Err(WireError::DataLengthOutOfRange(data_len));
            }
            let end = 4 + usize::from(data_len);
            if end > body.len() {
                return Err(WireError::Truncated);
            }
            Ok(BipMessage::ClientRecvDataInd {
                sim_id,
                channel_id,
                status,
                data: body[4..end].to_vec(),
            })
        }
        MSG_ID_CLIENT_RECV_DATA_CNF => {
            validate_slot(sim_id, channel_id)?;
            Ok(BipMessage::ClientRecvDataCnf { sim_id, channel_id })
        }
        MSG_ID_WIFI_STATUS_REQ => {
            if usize::from(sim_id) >= MAX_SIM_COUNT {
                return Err(WireError::InvalidSlot { sim_id, channel_id });
            }
            Ok(BipMessage::WifiStatusReq { sim_id })
        }
        MSG_ID_WIFI_STATUS_RSP => {
            if usize::from(sim_id) >= MAX_SIM_COUNT {
                return Err(WireError::InvalidSlot { sim_id, channel_id });
            }
            if body.len() < 24 {
                return Err(WireError::Truncated);
            }
            let connected = body[0] != 0;
            let has_v4 = body[1] != 0;
            let has_v6 = body[2] != 0;
            let ipv4 = if has_v4 {
                Some(Ipv4Addr::new(body[4], body[5], body[6], body[7]))
            } else {
                None
            };
            let ipv6 = if has_v6 {
                let mut octets = [0u8; 16];
                octets.copy_from_slice(&body[8..24]);
                Some(Ipv6Addr::from(octets))
            } else {
                None
            };
            Ok(BipMessage::WifiStatusRsp {
                sim_id,
                connected,
                ipv4,
                ipv6,
            })
        }
        other => Ok(BipMessage::Unknown {
            msg_id: other,
            sim_id,
            channel_id,
        }),
    }
}

fn build_short_body(status: i32, link_status: u32) -> Vec<u8> {
    let mut body = vec![0u8; UICC_SHORT_MSG_LEN - LOCAL_PARA_HDR_LEN];
    body[0..4].copy_from_slice(&status.to_le_bytes());
    body[4..8].copy_from_slice(&link_status.to_le_bytes());
    body
}

fn build_data_body(status: i32, data: &[u8]) -> Result<Vec<u8>, WireError> {
    if data.len() > MAX_BIP_DATA_LEN {
        return Err(WireError::DataLengthOutOfRange(data.len() as u16));
    }
    let mut body = vec![0u8; UICC_DATA_MSG_LEN - LOCAL_PARA_HDR_LEN];
    body[0..4].copy_from_slice(&status.to_le_bytes());
    body[4..4 + data.len()].copy_from_slice(data);
    body[UICC_DATA_LEN_FIELD_OFFSET..UICC_DATA_LEN_FIELD_OFFSET + 2]
        .copy_from_slice(&(data.len() as u16).to_le_bytes());
    Ok(body)
}

pub fn encode_message(seq: u32, msg: &BipMessage) -> Result<IlmPacket, WireError> {
    let (src_mod, dest_mod, msg_id, sim_id, channel_id, body) = match msg {
        BipMessage::UiccCreateConnectionReq {
            sim_id,
            channel_id,
            port,
            protocol,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            let mut body = vec![0u8; UICC_SHORT_MSG_LEN - LOCAL_PARA_HDR_LEN];
            body[8..10].copy_from_slice(&port.to_le_bytes());
            body[12..16].copy_from_slice(&protocol.to_le_bytes());
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_CREATE_CONNECTION_REQ,
                *sim_id,
                *channel_id,
                body,
            )
        }
        BipMessage::UiccCreateConnectionRsp {
            sim_id,
            channel_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_CREATE_CONNECTION_RSP,
                *sim_id,
                *channel_id,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::UiccCloseConnectionReq {
            sim_id,
            channel_id,
            close_action,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            let mut body = vec![0u8; UICC_SHORT_MSG_LEN - LOCAL_PARA_HDR_LEN];
            body[4..8].copy_from_slice(&close_action.to_le_bytes());
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_CLOSE_CONNECTION_REQ,
                *sim_id,
                *channel_id,
                body,
            )
        }
        BipMessage::UiccCloseConnectionRsp {
            sim_id,
            channel_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_CLOSE_CONNECTION_RSP,
                *sim_id,
                *channel_id,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::UiccSendDataReq {
            sim_id,
            channel_id,
            data,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_SEND_DATA_REQ,
                *sim_id,
                *channel_id,
                build_data_body(0, data)?,
            )
        }
        BipMessage::UiccSendDataRsp {
            sim_id,
            channel_id,
            status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_SEND_DATA_RSP,
                *sim_id,
                *channel_id,
                build_data_body(*status, &[])?,
            )
        }
        BipMessage::UiccRecvDataInd {
            sim_id,
            channel_id,
            status,
            data,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_RECV_DATA_IND,
                *sim_id,
                *channel_id,
                build_data_body(*status, data)?,
            )
        }
        BipMessage::UiccRecvDataCnf { sim_id, channel_id } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_RECV_DATA_CNF,
                *sim_id,
                *channel_id,
                build_short_body(0, 0),
            )
        }
        BipMessage::UiccSimErrorInd { sim_id } => {
            validate_slot(*sim_id, 0)?;
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_SIM_ERROR_IND,
                *sim_id,
                0,
                build_short_body(0, 0),
            )
        }
        BipMessage::UiccSimErrorRsp {
            sim_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, 0)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_SIM_ERROR_RSP,
                *sim_id,
                0,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::UiccChannelStatusInd {
            sim_id,
            channel_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_UICC_SERVER,
                MOD_BIP_MD_UICC_SERVER,
                MSG_ID_UICC_CHANNEL_STATUS_IND,
                *sim_id,
                *channel_id,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::UiccChannelStatusCnf { sim_id, channel_id } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_UICC_SERVER,
                MOD_BIP_AP_UICC_SERVER,
                MSG_ID_UICC_CHANNEL_STATUS_CNF,
                *sim_id,
                *channel_id,
                build_short_body(0, 0),
            )
        }
        BipMessage::ClientOpenChannelReq {
            sim_id,
            channel_id,
            addr,
            port,
            protocol,
            bind_wlan,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            let mut body = vec![0u8; CLIENT_OPEN_MIN_BODY_LEN];
            body[1] = u8::from(*bind_wlan);
            body[2..4].copy_from_slice(&port.to_le_bytes());
            body[4..8].copy_from_slice(&protocol.as_u32().to_le_bytes());
            match addr {
                IpAddr::V4(v4) => {
                    body[0] = IP_TYPE_IPV4;
                    body[8..12].copy_from_slice(&v4.octets());
                }
                IpAddr::V6(v6) => {
                    body[0] = IP_TYPE_IPV6;
                    body[8..24].copy_from_slice(&v6.octets());
                }
            }
            (
                MOD_BIP_MD_WIFI,
                MOD_BIP_AP_WIFI,
                MSG_ID_CLIENT_OPEN_CHANNEL_REQ,
                *sim_id,
                *channel_id,
                body,
            )
        }
        BipMessage::ClientOpenChannelRsp {
            sim_id,
            channel_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_WIFI,
                MOD_BIP_MD_WIFI,
                MSG_ID_CLIENT_OPEN_CHANNEL_RSP,
                *sim_id,
                *channel_id,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::ClientCloseChannelReq { sim_id, channel_id } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_WIFI,
                MOD_BIP_AP_WIFI,
                MSG_ID_CLIENT_CLOSE_CHANNEL_REQ,
                *sim_id,
                *channel_id,
                build_short_body(0, 0),
            )
        }
        BipMessage::ClientCloseChannelRsp {
            sim_id,
            channel_id,
            status,
            link_status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_WIFI,
                MOD_BIP_MD_WIFI,
                MSG_ID_CLIENT_CLOSE_CHANNEL_RSP,
                *sim_id,
                *channel_id,
                build_short_body(*status, *link_status),
            )
        }
        BipMessage::ClientSendDataReq {
            sim_id,
            channel_id,
            data,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_WIFI,
                MOD_BIP_AP_WIFI,
                MSG_ID_CLIENT_SEND_DATA_REQ,
                *sim_id,
                *channel_id,
                build_data_body(0, data)?,
            )
        }
        BipMessage::ClientSendDataRsp {
            sim_id,
            channel_id,
            status,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_WIFI,
                MOD_BIP_MD_WIFI,
                MSG_ID_CLIENT_SEND_DATA_RSP,
                *sim_id,
                *channel_id,
                build_data_body(*status, &[])?,
            )
        }
        BipMessage::ClientRecvDataInd {
            sim_id,
            channel_id,
            status,
            data,
        } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_AP_WIFI,
                MOD_BIP_MD_WIFI,
                MSG_ID_CLIENT_RECV_DATA_IND,
                *sim_id,
                *channel_id,
                build_data_body(*status, data)?,
            )
        }
        BipMessage::ClientRecvDataCnf { sim_id, channel_id } => {
            validate_slot(*sim_id, *channel_id)?;
            (
                MOD_BIP_MD_WIFI,
                MOD_BIP_AP_WIFI,
                MSG_ID_CLIENT_RECV_DATA_CNF,
                *sim_id,
                *channel_id,
                build_short_body(0, 0),
            )
        }
        BipMessage::WifiStatusReq { sim_id } => {
            validate_slot(*sim_id, 0)?;
            (
                MOD_BIP_MD_WIFI,
                MOD_BIP_AP_WIFI,
                MSG_ID_WIFI_STATUS_REQ,
                *sim_id,
                0,
                build_short_body(0, 0),
            )
        }
        BipMessage::WifiStatusRsp {
            sim_id,
            connected,
            ipv4,
            ipv6,
        } => {
            validate_slot(*sim_id, 0)?;
            let mut body = vec![0u8; 24];
            body[0] = u8::from(*connected);
            if let Some(v4) = ipv4 {
                body[1] = 1;
                body[4..8].copy_from_slice(&v4.octets());
            }
            if let Some(v6) = ipv6 {
                body[2] = 1;
                body[8..24].copy_from_slice(&v6.octets());
            }
            (
                MOD_BIP_AP_WIFI,
                MOD_BIP_MD_WIFI,
                MSG_ID_WIFI_STATUS_RSP,
                *sim_id,
                0,
                body,
            )
        }
        BipMessage::Unknown {
            msg_id,
            sim_id,
            channel_id,
        } => (
            MOD_BIP_AGENT,
            MOD_BIP_MD_UICC_SERVER,
            *msg_id,
            *sim_id,
            *channel_id,
            build_short_body(STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        ),
    };
    let msg_len = (LOCAL_PARA_HDR_LEN + body.len()) as u16;
    Ok(IlmPacket {
        seq,
        ilm: IlmHeader {
            src_mod,
            dest_mod,
            sap_id: 0,
            msg_id,
        },
        local_para: LocalParaHeader {
            ref_count: 1,
            lp_reserved: 0,
            msg_len,
            sim_id,
            channel_id,
        },
        body,
    })
}
