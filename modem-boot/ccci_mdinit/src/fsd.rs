// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::ioctl::{
    OtpCtl, CCCI_FS_RX_CH, CCCI_FS_TX_CH, OTP_BLOCK_DEV, OTP_GET_LENGTH, OTP_GET_LENGTH_MAGIC,
    OTP_GET_STATUS, OTP_LEGACY_DEV, OTP_READ,
};
use std::collections::BTreeMap;
use std::ffi::{CStr, CString, OsStr};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::io::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::path::{Path, PathBuf};

pub const MINDONE_ENABLE_BINREGION_RESTORE: bool = false;

pub const CCCI_HEADER_BYTES: usize = 16;
pub const FS_CONT_PREFIX_BYTES: usize = 20;
pub const FS_STREAM_HDR_BYTES: usize = 24;
pub const FS_MAX_FRAG_PAYLOAD: usize = 0x0D80;
pub const FS_MAX_FRAG_BYTES: usize = 0x0D94;
pub const FS_MAX_STREAM_BUF: usize = 0x4000;
pub const FS_MAX_STREAM_BUF_EXT: usize = 0x40C8;
pub const FS_MAX_SLOT_BYTES: usize = 0x40DC;
pub const FS_MAX_SLOTS: usize = 5;
pub const FS_MAX_PACKETS: usize = 6;
pub const FS_MAX_FILE_HANDLES: usize = 128;
pub const FS_MAX_SEARCH_HANDLES: usize = 32;
pub const FS_SEARCH_HANDLE_BASE: i32 = 129;
pub const FS_MAX_PATH_LEN: usize = 1024;

pub const FS_CONT_BIT: u32 = 0x8000_0000;
pub const FS_WAKEUP_BIT: u32 = 0x4000_0000;
pub const FS_RESP_OP_MASK: u32 = 0xFFFF_0000;

pub const FS_CCCI_OP_OPEN: u32 = 0x1001;
pub const FS_CCCI_OP_SEEK: u32 = 0x1002;
pub const FS_CCCI_OP_READ: u32 = 0x1003;
pub const FS_CCCI_OP_WRITE: u32 = 0x1004;
pub const FS_CCCI_OP_CLOSE: u32 = 0x1005;
pub const FS_CCCI_OP_CLOSE_ALL: u32 = 0x1006;
pub const FS_CCCI_OP_CREATE_DIR: u32 = 0x1007;
pub const FS_CCCI_OP_REMOVE_DIR: u32 = 0x1008;
pub const FS_CCCI_OP_GET_FILE_SIZE: u32 = 0x1009;
pub const FS_CCCI_OP_GET_FOLDER_SIZE: u32 = 0x100A;
pub const FS_CCCI_OP_RENAME: u32 = 0x100B;
pub const FS_CCCI_OP_MOVE: u32 = 0x100C;
pub const FS_CCCI_OP_COUNT: u32 = 0x100D;
pub const FS_CCCI_OP_GET_DISK_INFO: u32 = 0x100E;
pub const FS_CCCI_OP_DELETE: u32 = 0x100F;
pub const FS_CCCI_OP_GET_ATTRIBUTES: u32 = 0x1010;
pub const FS_CCCI_OP_OPEN_HINT: u32 = 0x1011;
pub const FS_CCCI_OP_FIND_FIRST: u32 = 0x1012;
pub const FS_CCCI_OP_FIND_NEXT: u32 = 0x1013;
pub const FS_CCCI_OP_FIND_CLOSE: u32 = 0x1014;
pub const FS_CCCI_OP_LOCK_FAT: u32 = 0x1015;
pub const FS_CCCI_OP_UNLOCK_ALL: u32 = 0x1016;
pub const FS_CCCI_OP_SHUTDOWN: u32 = 0x1017;
pub const FS_CCCI_OP_XDELETE: u32 = 0x1018;
pub const FS_CCCI_OP_CLEAR_DISK_FLAG: u32 = 0x1019;
pub const FS_CCCI_OP_GET_DRIVE: u32 = 0x101A;
pub const FS_CCCI_OP_GET_CLUSTER_SIZE: u32 = 0x101B;
pub const FS_CCCI_OP_SET_DISK_FLAG: u32 = 0x101C;
pub const FS_CCCI_OP_OTP_WRITE: u32 = 0x101D;
pub const FS_CCCI_OP_OTP_READ: u32 = 0x101E;
pub const FS_CCCI_OP_OTP_QUERY_LENGTH: u32 = 0x101F;
pub const FS_CCCI_OP_OTP_LOCK: u32 = 0x1020;
pub const FS_CCCI_OP_RESTORE: u32 = 0x1021;
pub const FS_CCCI_OP_CMPT_READ: u32 = 0x1022;
pub const FS_CCCI_OP_BIN_REGION_ACCESS: u32 = 0x1023;
pub const FS_CCCI_OP_CMPT_WRITE: u32 = 0x1024;
pub const FS_CCCI_OP_GET_FILE_DETAIL: u32 = 0x1025;

pub const FS_NO_ERROR: i32 = 0;
pub const FS_ERROR_RESERVED: i32 = -1;
pub const FS_PARAM_ERROR: i32 = -2;
pub const FS_NO_FEATURE: i32 = -3;
pub const FS_DRIVE_NOT_FOUND: i32 = -4;
pub const FS_TOO_MANY_FILES: i32 = -5;
pub const FS_NO_MORE_FILES: i32 = -6;
pub const FS_WRONG_MEDIA: i32 = -7;
pub const FS_FILE_NOT_FOUND: i32 = -9;
pub const FS_ACCESS_DENIED: i32 = -16;
pub const FS_GENERAL_FAILURE: i32 = -18;
pub const FS_PATH_NOT_FOUND: i32 = -19;
pub const FS_FILE_EXISTS: i32 = -36;
pub const FS_PATH_OVER_LEN_ERROR: i32 = -49;

pub const FS_FLAG_READ_ONLY: u32 = 0x0000_0100;
pub const FS_FLAG_CREATE: u32 = 0x0001_0000;
pub const FS_FLAG_CREATE_ALWAYS: u32 = 0x0002_0000;
pub const FS_FLAG_NONBLOCK: u32 = 0x1000_0000;

pub const CMPT_OP_OPEN: u32 = 0x01;
pub const CMPT_OP_GET_SIZE: u32 = 0x02;
pub const CMPT_OP_SEEK: u32 = 0x04;
pub const CMPT_OP_READ: u32 = 0x08;
pub const CMPT_OP_CLOSE: u32 = 0x10;
pub const CMPT_OP_WRITE: u32 = 0x20;

pub const FS_ATTR_READ_ONLY: u8 = 0x01;
pub const FS_ATTR_DIR: u8 = 0x10;
pub const FS_ATTR_ARCHIVE: u8 = 0x20;

pub const FS_DOS_DIR_ENTRY_BYTES: usize = 52;
pub const FS_DISK_INFO_BYTES: usize = 84;
pub const FS_FILE_DETAIL_BYTES: usize = 24;
pub const FS_CMPT_READ_WIRE_BYTES: usize = 40;
pub const FS_CMPT_WRITE_WIRE_BYTES: usize = 36;

pub const ALLOWLISTED_WRITABLE_ROOTS: [&str; 7] = [
    "/mnt/vendor/nvdata/md",
    "/mnt/vendor/nvdata/md_cmn",
    "/mnt/vendor/protect_f/md",
    "/mnt/vendor/protect_s/md",
    "/mnt/vendor/nvcfg",
    "/data/vendor/mdlpm",
    "/data/vendor/md3",
];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FsWireError {
    Truncated,
    Oversized,
    InvalidChannel(u16),
    InvalidSlot(u32),
    InvalidPacketCount(u32),
    ZeroPacketLength(usize),
    InvalidFragmentLength(usize),
    InvalidCmptPayload(usize),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct FsHeader {
    pub data0: u32,
    pub data1: u32,
    pub channel_word: u32,
    pub slot_idx: u32,
}

impl FsHeader {
    pub fn parse(raw: &[u8]) -> Result<Self, FsWireError> {
        if raw.len() < CCCI_HEADER_BYTES {
            return Err(FsWireError::Truncated);
        }
        let data0 = u32::from_le_bytes([raw[0], raw[1], raw[2], raw[3]]);
        let data1 = u32::from_le_bytes([raw[4], raw[5], raw[6], raw[7]]);
        let channel_word = u32::from_le_bytes([raw[8], raw[9], raw[10], raw[11]]);
        let slot_idx = u32::from_le_bytes([raw[12], raw[13], raw[14], raw[15]]);
        Ok(Self {
            data0,
            data1,
            channel_word,
            slot_idx,
        })
    }

    pub fn encode(self) -> [u8; CCCI_HEADER_BYTES] {
        let mut out = [0u8; CCCI_HEADER_BYTES];
        out[0..4].copy_from_slice(&self.data0.to_le_bytes());
        out[4..8].copy_from_slice(&self.data1.to_le_bytes());
        out[8..12].copy_from_slice(&self.channel_word.to_le_bytes());
        out[12..16].copy_from_slice(&self.slot_idx.to_le_bytes());
        out
    }

    pub fn channel(self) -> u16 {
        (self.channel_word & 0xFFFF) as u16
    }

    pub fn has_more_fragments(self) -> bool {
        (self.data0 & FS_CONT_BIT) != 0
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct FsRequest {
    pub header: FsHeader,
    pub op_id: u32,
    pub args: Vec<Vec<u8>>,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct FsResponse {
    pub op_id: u32,
    pub tlvs: Vec<Vec<u8>>,
}

impl FsResponse {
    pub fn single_i32(op_id: u32, code: i32) -> Self {
        Self {
            op_id,
            tlvs: vec![code.to_le_bytes().to_vec()],
        }
    }

    pub fn encode_stream(&self, req_header: FsHeader) -> Result<Vec<u8>, FsWireError> {
        let mut body = Vec::with_capacity(64);
        let resp_op = self.op_id | FS_RESP_OP_MASK;
        body.extend_from_slice(&resp_op.to_le_bytes());
        body.extend_from_slice(&(self.tlvs.len() as u32).to_le_bytes());

        for tlv in &self.tlvs {
            let len = tlv.len();
            let aligned = align4(len).ok_or(FsWireError::Oversized)?;
            if body.len().saturating_add(4).saturating_add(aligned) > FS_MAX_STREAM_BUF_EXT + 4 {
                return Err(FsWireError::Oversized);
            }
            body.extend_from_slice(&(len as u32).to_le_bytes());
            body.extend_from_slice(tlv);
            let pad = aligned - len;
            body.resize(body.len() + pad, 0);
        }

        let total = CCCI_HEADER_BYTES + body.len();
        let resp_hdr = FsHeader {
            data0: req_header.data0 & !FS_CONT_BIT,
            data1: total as u32,
            channel_word: (req_header.channel_word & 0xFFFF_0000) | u32::from(CCCI_FS_TX_CH),
            slot_idx: req_header.slot_idx,
        };
        let mut out = Vec::with_capacity(total);
        out.extend_from_slice(&resp_hdr.encode());
        out.extend_from_slice(&body);
        Ok(out)
    }

    pub fn encode_fragments(&self, req_header: FsHeader) -> Result<Vec<Vec<u8>>, FsWireError> {
        let full = self.encode_stream(req_header)?;
        if full.len() <= FS_MAX_FRAG_BYTES {
            return Ok(vec![full]);
        }
        let base_hdr = FsHeader::parse(&full)?;
        let op_bytes = &full[CCCI_HEADER_BYTES..FS_CONT_PREFIX_BYTES];
        let payload = &full[FS_CONT_PREFIX_BYTES..];
        let mut fragments = Vec::new();
        let mut offset = 0usize;
        while offset < payload.len() {
            let remaining = payload.len() - offset;
            let chunk_len = remaining.min(FS_MAX_FRAG_PAYLOAD);
            let is_last = offset + chunk_len >= payload.len();
            let frag_total = FS_CONT_PREFIX_BYTES + chunk_len;
            let frag_hdr = FsHeader {
                data0: if is_last {
                    base_hdr.data0 & !FS_CONT_BIT
                } else {
                    base_hdr.data0 | FS_CONT_BIT
                },
                data1: frag_total as u32,
                channel_word: base_hdr.channel_word,
                slot_idx: base_hdr.slot_idx,
            };
            let mut frag = Vec::with_capacity(frag_total);
            frag.extend_from_slice(&frag_hdr.encode());
            frag.extend_from_slice(op_bytes);
            frag.extend_from_slice(&payload[offset..offset + chunk_len]);
            fragments.push(frag);
            offset += chunk_len;
        }
        Ok(fragments)
    }
}

pub fn align4(len: usize) -> Option<usize> {
    len.checked_add(3).map(|v| v & !3)
}

pub fn encode_request_stream(
    slot_idx: u32,
    op_id: u32,
    args: &[&[u8]],
) -> Result<Vec<u8>, FsWireError> {
    if slot_idx as usize >= FS_MAX_SLOTS {
        return Err(FsWireError::InvalidSlot(slot_idx));
    }
    if args.len() > FS_MAX_PACKETS {
        return Err(FsWireError::InvalidPacketCount(args.len() as u32));
    }
    let mut body = Vec::new();
    body.extend_from_slice(&op_id.to_le_bytes());
    body.extend_from_slice(&(args.len() as u32).to_le_bytes());
    for (idx, arg) in args.iter().enumerate() {
        if arg.is_empty() {
            return Err(FsWireError::ZeroPacketLength(idx));
        }
        let aligned = align4(arg.len()).ok_or(FsWireError::Oversized)?;
        body.extend_from_slice(&(arg.len() as u32).to_le_bytes());
        body.extend_from_slice(arg);
        body.resize(body.len() + (aligned - arg.len()), 0);
    }
    let total = CCCI_HEADER_BYTES + body.len();
    if total > FS_MAX_SLOT_BYTES {
        return Err(FsWireError::Oversized);
    }
    let hdr = FsHeader {
        data0: 0,
        data1: total as u32,
        channel_word: u32::from(CCCI_FS_RX_CH),
        slot_idx,
    };
    let mut out = Vec::with_capacity(total);
    out.extend_from_slice(&hdr.encode());
    out.extend_from_slice(&body);
    Ok(out)
}

pub fn fragment_request_stream(full: &[u8]) -> Result<Vec<Vec<u8>>, FsWireError> {
    if full.len() < FS_CONT_PREFIX_BYTES {
        return Err(FsWireError::Truncated);
    }
    if full.len() <= FS_MAX_FRAG_BYTES {
        return Ok(vec![full.to_vec()]);
    }
    let base_hdr = FsHeader::parse(full)?;
    let op_bytes = &full[CCCI_HEADER_BYTES..FS_CONT_PREFIX_BYTES];
    let payload = &full[FS_CONT_PREFIX_BYTES..];
    let mut frags = Vec::new();
    let mut offset = 0usize;
    while offset < payload.len() {
        let chunk_len = (payload.len() - offset).min(FS_MAX_FRAG_PAYLOAD);
        let is_last = offset + chunk_len >= payload.len();
        let frag_total = FS_CONT_PREFIX_BYTES + chunk_len;
        let hdr = FsHeader {
            data0: if is_last {
                base_hdr.data0 & !FS_CONT_BIT
            } else {
                base_hdr.data0 | FS_CONT_BIT
            },
            data1: frag_total as u32,
            channel_word: base_hdr.channel_word,
            slot_idx: base_hdr.slot_idx,
        };
        let mut frag = Vec::with_capacity(frag_total);
        frag.extend_from_slice(&hdr.encode());
        frag.extend_from_slice(op_bytes);
        frag.extend_from_slice(&payload[offset..offset + chunk_len]);
        frags.push(frag);
        offset += chunk_len;
    }
    Ok(frags)
}

pub fn parse_reassembled_request(buf: &[u8]) -> Result<FsRequest, FsWireError> {
    if buf.len() < FS_STREAM_HDR_BYTES {
        return Err(FsWireError::Truncated);
    }
    let header = FsHeader::parse(buf)?;
    if header.channel() != CCCI_FS_RX_CH {
        return Err(FsWireError::InvalidChannel(header.channel()));
    }
    if header.slot_idx as usize >= FS_MAX_SLOTS {
        return Err(FsWireError::InvalidSlot(header.slot_idx));
    }
    let op_id = u32::from_le_bytes([buf[16], buf[17], buf[18], buf[19]]);
    let pkt_num = u32::from_le_bytes([buf[20], buf[21], buf[22], buf[23]]);
    if pkt_num as usize > FS_MAX_PACKETS {
        return Err(FsWireError::InvalidPacketCount(pkt_num));
    }

    let mut cursor = FS_STREAM_HDR_BYTES;
    let mut args = Vec::with_capacity(pkt_num as usize);
    for idx in 0..(pkt_num as usize) {
        if cursor + 4 > buf.len() {
            return Err(FsWireError::Truncated);
        }
        let len = u32::from_le_bytes([
            buf[cursor],
            buf[cursor + 1],
            buf[cursor + 2],
            buf[cursor + 3],
        ]) as usize;
        cursor += 4;
        if len == 0 {
            return Err(FsWireError::ZeroPacketLength(idx));
        }
        let aligned = align4(len).ok_or(FsWireError::Oversized)?;
        if cursor + len > buf.len() || cursor + aligned > FS_MAX_SLOT_BYTES {
            return Err(FsWireError::Oversized);
        }
        args.push(buf[cursor..cursor + len].to_vec());
        cursor += aligned;
    }

    Ok(FsRequest {
        header,
        op_id,
        args,
    })
}

pub fn parse_response_stream(buf: &[u8]) -> Result<(FsHeader, u32, Vec<Vec<u8>>), FsWireError> {
    if buf.len() < FS_STREAM_HDR_BYTES {
        return Err(FsWireError::Truncated);
    }
    let header = FsHeader::parse(buf)?;
    if header.channel() != CCCI_FS_TX_CH {
        return Err(FsWireError::InvalidChannel(header.channel()));
    }
    let op_id = u32::from_le_bytes([buf[16], buf[17], buf[18], buf[19]]);
    let pkt_num = u32::from_le_bytes([buf[20], buf[21], buf[22], buf[23]]);
    if pkt_num as usize > FS_MAX_PACKETS {
        return Err(FsWireError::InvalidPacketCount(pkt_num));
    }
    let mut cursor = FS_STREAM_HDR_BYTES;
    let mut tlvs = Vec::with_capacity(pkt_num as usize);
    for _ in 0..(pkt_num as usize) {
        if cursor + 4 > buf.len() {
            return Err(FsWireError::Truncated);
        }
        let len = u32::from_le_bytes([
            buf[cursor],
            buf[cursor + 1],
            buf[cursor + 2],
            buf[cursor + 3],
        ]) as usize;
        cursor += 4;
        let aligned = align4(len).ok_or(FsWireError::Oversized)?;
        if cursor + len > buf.len() {
            return Err(FsWireError::Truncated);
        }
        tlvs.push(buf[cursor..cursor + len].to_vec());
        cursor = (cursor + aligned).min(buf.len());
    }
    Ok((header, op_id, tlvs))
}

#[derive(Clone, Debug, Default)]
struct SlotBuffer {
    in_progress: bool,
    bytes: Vec<u8>,
}

#[derive(Clone, Debug)]
pub struct FsReassembler {
    slots: [SlotBuffer; FS_MAX_SLOTS],
}

impl Default for FsReassembler {
    fn default() -> Self {
        Self {
            slots: std::array::from_fn(|_| SlotBuffer::default()),
        }
    }
}

impl FsReassembler {
    pub fn push_packet(&mut self, raw: &[u8]) -> Result<Option<FsRequest>, FsWireError> {
        if raw.len() < CCCI_HEADER_BYTES {
            return Err(FsWireError::Truncated);
        }
        let mut hdr = FsHeader::parse(raw)?;
        hdr.data0 &= !FS_WAKEUP_BIT;
        if hdr.slot_idx as usize >= FS_MAX_SLOTS {
            return Err(FsWireError::InvalidSlot(hdr.slot_idx));
        }
        if hdr.channel() != CCCI_FS_RX_CH {
            return Err(FsWireError::InvalidChannel(hdr.channel()));
        }
        let slot = &mut self.slots[hdr.slot_idx as usize];
        let pkt_len = hdr.data1 as usize;
        if pkt_len < FS_CONT_PREFIX_BYTES || pkt_len > raw.len() || pkt_len > FS_MAX_SLOT_BYTES {
            slot.in_progress = false;
            slot.bytes.clear();
            return Err(FsWireError::InvalidFragmentLength(pkt_len));
        }
        let pkt = &raw[..pkt_len];

        if hdr.has_more_fragments() {
            if !slot.in_progress {
                slot.bytes.clear();
                slot.bytes.extend_from_slice(pkt);
                slot.bytes[0..4].copy_from_slice(&hdr.data0.to_le_bytes());
                slot.in_progress = true;
            } else {
                if pkt_len <= FS_CONT_PREFIX_BYTES {
                    slot.in_progress = false;
                    slot.bytes.clear();
                    return Err(FsWireError::InvalidFragmentLength(pkt_len));
                }
                let payload = &pkt[FS_CONT_PREFIX_BYTES..];
                if slot.bytes.len() + payload.len() > FS_MAX_SLOT_BYTES {
                    slot.in_progress = false;
                    slot.bytes.clear();
                    return Err(FsWireError::Oversized);
                }
                slot.bytes.extend_from_slice(payload);
            }
            return Ok(None);
        }

        if slot.in_progress {
            if pkt_len <= FS_CONT_PREFIX_BYTES {
                slot.bytes.clear();
                slot.in_progress = false;
                return Err(FsWireError::InvalidFragmentLength(pkt_len));
            }
            let payload = &pkt[FS_CONT_PREFIX_BYTES..];
            if slot.bytes.len() + payload.len() > FS_MAX_SLOT_BYTES {
                slot.bytes.clear();
                slot.in_progress = false;
                return Err(FsWireError::Oversized);
            }
            slot.bytes.extend_from_slice(payload);
            slot.bytes[0..CCCI_HEADER_BYTES].copy_from_slice(&hdr.encode());
            slot.in_progress = false;
            let req = parse_reassembled_request(&slot.bytes);
            slot.bytes.clear();
            req.map(Some)
        } else {
            slot.bytes.clear();
            slot.bytes.extend_from_slice(pkt);
            slot.bytes[0..4].copy_from_slice(&hdr.data0.to_le_bytes());
            let req = parse_reassembled_request(&slot.bytes);
            slot.bytes.clear();
            req.map(Some)
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct CmptReadWire {
    pub opid_map: u32,
    pub ret_bitmap: u32,
    pub ret_errno: i32,
    pub flag: u32,
    pub file_size: u32,
    pub offset: i32,
    pub whence: i32,
    pub buf_ptr_32: u32,
    pub length: u32,
    pub act_read: u32,
}

impl CmptReadWire {
    pub fn parse(raw: &[u8]) -> Result<Self, FsWireError> {
        if raw.len() < FS_CMPT_READ_WIRE_BYTES {
            return Err(FsWireError::InvalidCmptPayload(raw.len()));
        }
        Ok(Self {
            opid_map: read_u32(raw, 0),
            ret_bitmap: read_u32(raw, 4),
            ret_errno: read_i32(raw, 8),
            flag: read_u32(raw, 12),
            file_size: read_u32(raw, 16),
            offset: read_i32(raw, 20),
            whence: read_i32(raw, 24),
            buf_ptr_32: read_u32(raw, 28),
            length: read_u32(raw, 32),
            act_read: read_u32(raw, 36),
        })
    }

    pub fn encode(self) -> [u8; FS_CMPT_READ_WIRE_BYTES] {
        let mut out = [0u8; FS_CMPT_READ_WIRE_BYTES];
        out[0..4].copy_from_slice(&self.opid_map.to_le_bytes());
        out[4..8].copy_from_slice(&self.ret_bitmap.to_le_bytes());
        out[8..12].copy_from_slice(&self.ret_errno.to_le_bytes());
        out[12..16].copy_from_slice(&self.flag.to_le_bytes());
        out[16..20].copy_from_slice(&self.file_size.to_le_bytes());
        out[20..24].copy_from_slice(&self.offset.to_le_bytes());
        out[24..28].copy_from_slice(&self.whence.to_le_bytes());
        out[28..32].copy_from_slice(&self.buf_ptr_32.to_le_bytes());
        out[32..36].copy_from_slice(&self.length.to_le_bytes());
        out[36..40].copy_from_slice(&self.act_read.to_le_bytes());
        out
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct CmptWriteWire {
    pub opid_map: u32,
    pub ret_bitmap: u32,
    pub ret_errno: i32,
    pub flag: u32,
    pub offset: i32,
    pub whence: i32,
    pub buf_ptr_32: u32,
    pub length: u32,
    pub file_handle: i32,
}

impl CmptWriteWire {
    pub fn parse(raw: &[u8]) -> Result<Self, FsWireError> {
        if raw.len() < FS_CMPT_WRITE_WIRE_BYTES {
            return Err(FsWireError::InvalidCmptPayload(raw.len()));
        }
        Ok(Self {
            opid_map: read_u32(raw, 0),
            ret_bitmap: read_u32(raw, 4),
            ret_errno: read_i32(raw, 8),
            flag: read_u32(raw, 12),
            offset: read_i32(raw, 16),
            whence: read_i32(raw, 20),
            buf_ptr_32: read_u32(raw, 24),
            length: read_u32(raw, 28),
            file_handle: read_i32(raw, 32),
        })
    }

    pub fn encode(self) -> [u8; FS_CMPT_WRITE_WIRE_BYTES] {
        let mut out = [0u8; FS_CMPT_WRITE_WIRE_BYTES];
        out[0..4].copy_from_slice(&self.opid_map.to_le_bytes());
        out[4..8].copy_from_slice(&self.ret_bitmap.to_le_bytes());
        out[8..12].copy_from_slice(&self.ret_errno.to_le_bytes());
        out[12..16].copy_from_slice(&self.flag.to_le_bytes());
        out[16..20].copy_from_slice(&self.offset.to_le_bytes());
        out[20..24].copy_from_slice(&self.whence.to_le_bytes());
        out[24..28].copy_from_slice(&self.buf_ptr_32.to_le_bytes());
        out[28..32].copy_from_slice(&self.length.to_le_bytes());
        out[32..36].copy_from_slice(&self.file_handle.to_le_bytes());
        out
    }
}

fn read_u32(buf: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([buf[off], buf[off + 1], buf[off + 2], buf[off + 3]])
}

fn read_i32(buf: &[u8], off: usize) -> i32 {
    i32::from_le_bytes([buf[off], buf[off + 1], buf[off + 2], buf[off + 3]])
}

pub fn decode_utf16le_path(raw: &[u8]) -> Result<String, i32> {
    if raw.len() < 2 || (raw.len() & 1) != 0 {
        return Err(FS_PARAM_ERROR);
    }
    let mut units = Vec::with_capacity(raw.len() / 2);
    for pair in raw.chunks_exact(2) {
        let code = u16::from_le_bytes([pair[0], pair[1]]);
        if code == 0 {
            break;
        }
        if code < 0x20 {
            return Err(FS_PARAM_ERROR);
        }
        units.push(code);
    }
    let decoded = String::from_utf16(&units).map_err(|_| FS_PARAM_ERROR)?;
    if decoded.len() > FS_MAX_PATH_LEN {
        return Err(FS_PATH_OVER_LEN_ERROR);
    }
    Ok(decoded)
}

pub fn encode_utf16le_nul(text: &str) -> Vec<u8> {
    let mut out = Vec::with_capacity((text.len() + 1) * 2);
    for unit in text.encode_utf16() {
        out.extend_from_slice(&unit.to_le_bytes());
    }
    out.extend_from_slice(&0u16.to_le_bytes());
    out
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct DriveRoot {
    pub letter: char,
    pub path: PathBuf,
    pub writable: bool,
}

#[derive(Clone, Debug)]
pub struct SandboxConfig {
    drives: BTreeMap<char, DriveRoot>,
}

impl SandboxConfig {
    pub fn mindone_default() -> Self {
        let roots = [
            ('Z', "/mnt/vendor/nvdata/md", true),
            ('X', "/mnt/vendor/protect_f/md", true),
            ('Y', "/mnt/vendor/protect_s/md", true),
            ('V', "/mnt/vendor/nvdata/md_cmn", true),
            ('U', "/data/vendor/mdlpm", true),
            ('S', "/mnt/vendor/nvcfg", true),
            ('Q', "/data/vendor/md3", true),
            ('W', "/vendor/firmware", false),
            ('T', "/vendor/etc/mdota", false),
            ('R', "/vendor/etc/md", false),
        ];
        Self::from_roots(&roots)
    }

    pub fn from_roots(roots: &[(char, &str, bool)]) -> Self {
        let mut drives = BTreeMap::new();
        for &(letter, path, writable) in roots {
            let upper = letter.to_ascii_uppercase();
            drives.insert(
                upper,
                DriveRoot {
                    letter: upper,
                    path: PathBuf::from(path),
                    writable,
                },
            );
        }
        Self { drives }
    }

    pub fn get_drive(&self, letter: char) -> Option<&DriveRoot> {
        self.drives.get(&letter.to_ascii_uppercase())
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct ValidatedPath {
    pub root: DriveRoot,
    pub components: Vec<String>,
}

impl ValidatedPath {
    pub fn parse(config: &SandboxConfig, raw_modem_path: &str) -> Result<Self, i32> {
        let bytes = raw_modem_path.as_bytes();
        if bytes.len() < 2 || bytes[1] != b':' {
            return Err(FS_DRIVE_NOT_FOUND);
        }
        let drive_char = (bytes[0] as char).to_ascii_uppercase();
        let root = config
            .get_drive(drive_char)
            .ok_or(FS_DRIVE_NOT_FOUND)?
            .clone();

        let suffix = &raw_modem_path[2..];
        let normalized = suffix.replace('\\', "/");
        if normalized.contains('\0') {
            return Err(FS_PARAM_ERROR);
        }
        let mut components = Vec::new();
        for part in normalized.split('/') {
            if part.is_empty() {
                continue;
            }
            if part == "." || part == ".." {
                return Err(FS_ACCESS_DENIED);
            }
            if part.contains('\0') {
                return Err(FS_PARAM_ERROR);
            }
            components.push(part.to_string());
        }
        Ok(Self { root, components })
    }

    pub fn require_writable(&self) -> Result<(), i32> {
        if !self.root.writable {
            return Err(FS_ACCESS_DENIED);
        }
        Ok(())
    }
}

fn map_errno(errno: i32) -> i32 {
    match errno {
        libc::ENOENT => FS_FILE_NOT_FOUND,
        libc::EACCES | libc::EPERM | libc::EROFS | libc::ELOOP => FS_ACCESS_DENIED,
        libc::EMFILE | libc::ENFILE => FS_TOO_MANY_FILES,
        libc::EEXIST => FS_FILE_EXISTS,
        libc::ENOTDIR => FS_PATH_NOT_FOUND,
        libc::ENAMETOOLONG => FS_PATH_OVER_LEN_ERROR,
        _ => FS_GENERAL_FAILURE,
    }
}

fn last_errno() -> i32 {
    std::io::Error::last_os_error()
        .raw_os_error()
        .unwrap_or(libc::EIO)
}

fn is_symlink_at(parent_fd: RawFd, c_name: &CStr) -> bool {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    let rc = unsafe {
        libc::fstatat(
            parent_fd,
            c_name.as_ptr(),
            &mut st as *mut libc::stat,
            libc::AT_SYMLINK_NOFOLLOW,
        )
    };
    rc == 0 && (st.st_mode & libc::S_IFMT) == libc::S_IFLNK
}

fn open_dir_nofollow(parent_fd: RawFd, name: &str) -> Result<OwnedFd, i32> {
    let c_name = CString::new(name).map_err(|_| FS_PARAM_ERROR)?;
    let flags = libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC;
    let fd = unsafe { libc::openat(parent_fd, c_name.as_ptr(), flags) };
    if fd < 0 {
        let errno = last_errno();
        if errno == libc::ENOTDIR && is_symlink_at(parent_fd, &c_name) {
            return Err(FS_ACCESS_DENIED);
        }
        return Err(map_errno(errno));
    }
    Ok(unsafe { OwnedFd::from_raw_fd(fd) })
}

fn open_root_dir(root: &Path) -> Result<(OwnedFd, PathBuf), i32> {
    let canonical_root = std::fs::canonicalize(root).map_err(|err| {
        map_errno(err.raw_os_error().unwrap_or(libc::ENOENT))
    })?;
    let c_root = CString::new(canonical_root.as_os_str().as_bytes()).map_err(|_| FS_PARAM_ERROR)?;
    let fd = unsafe {
        libc::open(
            c_root.as_ptr(),
            libc::O_RDONLY | libc::O_DIRECTORY | libc::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return Err(map_errno(last_errno()));
    }
    Ok((unsafe { OwnedFd::from_raw_fd(fd) }, canonical_root))
}

fn walk_parent_dir(validated: &ValidatedPath) -> Result<(OwnedFd, String, PathBuf), i32> {
    if validated.components.is_empty() {
        return Err(FS_PARAM_ERROR);
    }
    let (mut cur_fd, canonical_root) = open_root_dir(&validated.root.path)?;
    let mut cur_path = canonical_root.clone();
    let parent_count = validated.components.len() - 1;
    for comp in &validated.components[..parent_count] {
        cur_fd = open_dir_nofollow(cur_fd.as_raw_fd(), comp)?;
        cur_path.push(comp);
        let canon = std::fs::canonicalize(&cur_path).map_err(|err| {
            map_errno(err.raw_os_error().unwrap_or(libc::EACCES))
        })?;
        if !canon.starts_with(&canonical_root) {
            return Err(FS_ACCESS_DENIED);
        }
    }
    let leaf = validated.components[parent_count].clone();
    cur_path.push(&leaf);
    Ok((cur_fd, leaf, cur_path))
}

fn walk_existing_dir(validated: &ValidatedPath) -> Result<(OwnedFd, PathBuf), i32> {
    let (mut cur_fd, canonical_root) = open_root_dir(&validated.root.path)?;
    let mut cur_path = canonical_root.clone();
    for comp in &validated.components {
        cur_fd = open_dir_nofollow(cur_fd.as_raw_fd(), comp)?;
        cur_path.push(comp);
        let canon = std::fs::canonicalize(&cur_path).map_err(|err| {
            map_errno(err.raw_os_error().unwrap_or(libc::EACCES))
        })?;
        if !canon.starts_with(&canonical_root) {
            return Err(FS_ACCESS_DENIED);
        }
    }
    Ok((cur_fd, cur_path))
}

fn fstatat_nofollow(parent_fd: RawFd, leaf: &str) -> Result<libc::stat, i32> {
    let c_leaf = CString::new(leaf).map_err(|_| FS_PARAM_ERROR)?;
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    let rc = unsafe {
        libc::fstatat(
            parent_fd,
            c_leaf.as_ptr(),
            &mut st as *mut libc::stat,
            libc::AT_SYMLINK_NOFOLLOW,
        )
    };
    if rc < 0 {
        return Err(map_errno(last_errno()));
    }
    if (st.st_mode & libc::S_IFMT) == libc::S_IFLNK {
        return Err(FS_ACCESS_DENIED);
    }
    Ok(st)
}

pub fn decode_open_flags(modem_flags: u32, writable_root: bool) -> Result<libc::c_int, i32> {
    let wants_create = (modem_flags & (FS_FLAG_CREATE | FS_FLAG_CREATE_ALWAYS)) != 0;
    let wants_write = (modem_flags & FS_FLAG_READ_ONLY) == 0 || wants_create;
    if wants_write && !writable_root {
        return Err(FS_ACCESS_DENIED);
    }
    let mut flags = if (modem_flags & FS_FLAG_READ_ONLY) != 0 {
        libc::O_RDONLY
    } else {
        libc::O_RDWR
    };
    if (modem_flags & FS_FLAG_CREATE) != 0 {
        flags = libc::O_RDWR | libc::O_CREAT;
    }
    if (modem_flags & FS_FLAG_CREATE_ALWAYS) != 0 {
        flags = libc::O_RDWR | libc::O_CREAT | libc::O_TRUNC;
    }
    if (modem_flags & FS_FLAG_NONBLOCK) != 0 {
        flags |= libc::O_NONBLOCK;
    }
    Ok(flags | libc::O_NOFOLLOW | libc::O_CLOEXEC)
}

pub trait OtpBackend {
    fn query_length(&self, dev_type: u32) -> Result<u32, i32>;
    fn read_bytes(&self, dev_type: u32, offset: u32, out: &mut [u8]) -> Result<usize, i32>;
    fn get_status(&self) -> Result<u32, i32>;
}

#[derive(Clone, Debug)]
pub struct PosixReadOnlyOtp {
    legacy_dev: PathBuf,
    block_dev: PathBuf,
    md_id: u32,
}

impl PosixReadOnlyOtp {
    pub fn new(md_id: u32) -> Self {
        Self {
            legacy_dev: PathBuf::from(OTP_LEGACY_DEV),
            block_dev: PathBuf::from(OTP_BLOCK_DEV),
            md_id,
        }
    }

    pub fn with_paths(legacy_dev: PathBuf, block_dev: PathBuf, md_id: u32) -> Self {
        Self {
            legacy_dev,
            block_dev,
            md_id,
        }
    }

    fn open_ro(path: &Path) -> Option<OwnedFd> {
        let c_path = CString::new(path.as_os_str().as_bytes()).ok()?;
        let fd = unsafe { libc::open(c_path.as_ptr(), libc::O_RDONLY | libc::O_CLOEXEC) };
        if fd < 0 {
            None
        } else {
            Some(unsafe { OwnedFd::from_raw_fd(fd) })
        }
    }
}

impl OtpBackend for PosixReadOnlyOtp {
    fn query_length(&self, _dev_type: u32) -> Result<u32, i32> {
        if let Some(fd) = Self::open_ro(&self.legacy_dev) {
            let mut ctl = OtpCtl {
                status: OTP_GET_LENGTH_MAGIC,
                ..OtpCtl::default()
            };
            #[cfg(target_os = "android")]
            let rc = unsafe {
                libc::ioctl(
                    fd.as_raw_fd(),
                    OTP_GET_LENGTH as libc::c_int,
                    &mut ctl as *mut OtpCtl,
                )
            };
            #[cfg(not(target_os = "android"))]
            let rc = unsafe {
                libc::ioctl(
                    fd.as_raw_fd(),
                    libc::c_ulong::from(OTP_GET_LENGTH),
                    &mut ctl as *mut OtpCtl,
                )
            };
            if rc == 0 {
                return Ok(ctl.q_length >> 1);
            }
        }
        let file = File::open(&self.block_dev).map_err(|_| FS_FILE_NOT_FOUND)?;
        let len = file.metadata().map_err(|_| FS_GENERAL_FAILURE)?.len();
        let half = (len / 2).min(u64::from(u32::MAX)) as u32;
        Ok(half)
    }

    fn read_bytes(&self, _dev_type: u32, offset: u32, out: &mut [u8]) -> Result<usize, i32> {
        let half = self.query_length(0)?;
        let out_len = u32::try_from(out.len()).map_err(|_| FS_PARAM_ERROR)?;
        let end_off = offset.checked_add(out_len).ok_or(FS_PARAM_ERROR)?;
        if end_off > half {
            return Err(FS_PARAM_ERROR);
        }
        let base_off = if self.md_id == 0 { 0 } else { half };
        let abs_off = base_off.checked_add(offset).ok_or(FS_PARAM_ERROR)?;

        if let Some(fd) = Self::open_ro(&self.legacy_dev) {
            let mut ctl = OtpCtl {
                q_length: 0,
                offset: abs_off,
                length: out.len() as u32,
                buffer_ptr: out.as_mut_ptr(),
                status: 0,
            };
            #[cfg(target_os = "android")]
            let rc = unsafe {
                libc::ioctl(
                    fd.as_raw_fd(),
                    OTP_READ as libc::c_int,
                    &mut ctl as *mut OtpCtl,
                )
            };
            #[cfg(not(target_os = "android"))]
            let rc = unsafe {
                libc::ioctl(
                    fd.as_raw_fd(),
                    libc::c_ulong::from(OTP_READ),
                    &mut ctl as *mut OtpCtl,
                )
            };
            if rc == 0 && ctl.status == 0 {
                return Ok(out.len());
            }
        }

        let mut file = File::open(&self.block_dev).map_err(|_| FS_FILE_NOT_FOUND)?;
        file.seek(SeekFrom::Start(u64::from(abs_off)))
            .map_err(|_| FS_GENERAL_FAILURE)?;
        file.read_exact(out).map_err(|_| FS_GENERAL_FAILURE)?;
        Ok(out.len())
    }

    fn get_status(&self) -> Result<u32, i32> {
        let Some(fd) = Self::open_ro(&self.legacy_dev) else {
            return Err(FS_FILE_NOT_FOUND);
        };
        let mut ctl = OtpCtl::default();
        #[cfg(target_os = "android")]
        let rc = unsafe {
            libc::ioctl(
                fd.as_raw_fd(),
                OTP_GET_STATUS as libc::c_int,
                &mut ctl as *mut OtpCtl,
            )
        };
        #[cfg(not(target_os = "android"))]
        let rc = unsafe {
            libc::ioctl(
                fd.as_raw_fd(),
                libc::c_ulong::from(OTP_GET_STATUS),
                &mut ctl as *mut OtpCtl,
            )
        };
        if rc == 0 {
            Ok(ctl.status)
        } else {
            Err(FS_GENERAL_FAILURE)
        }
    }
}

#[derive(Clone, Debug)]
struct SearchEntry {
    name: String,
    dos_entry: [u8; FS_DOS_DIR_ENTRY_BYTES],
}

#[derive(Clone, Debug)]
struct SearchCursor {
    entries: Vec<SearchEntry>,
    next_idx: usize,
}

fn dos_wildcard_match(pattern: &str, name: &str) -> bool {
    let p: Vec<u8> = pattern.bytes().map(|b| b.to_ascii_lowercase()).collect();
    let s: Vec<u8> = name.bytes().map(|b| b.to_ascii_lowercase()).collect();
    let (mut pi, mut si) = (0usize, 0usize);
    let (mut star_idx, mut match_idx) = (None, 0usize);
    while si < s.len() {
        if pi < p.len() && (p[pi] == b'?' || p[pi] == s[si]) {
            pi += 1;
            si += 1;
        } else if pi < p.len() && p[pi] == b'*' {
            star_idx = Some(pi);
            match_idx = si;
            pi += 1;
        } else if let Some(star) = star_idx {
            pi = star + 1;
            match_idx += 1;
            si = match_idx;
        } else {
            return false;
        }
    }
    while pi < p.len() && p[pi] == b'*' {
        pi += 1;
    }
    pi == p.len()
}

fn build_dos_dir_entry(name: &str, st: &libc::stat) -> [u8; FS_DOS_DIR_ENTRY_BYTES] {
    let mut entry = [0u8; FS_DOS_DIR_ENTRY_BYTES];
    let (stem, ext) = match name.rfind('.') {
        Some(dot) if dot > 0 => (&name[..dot], &name[dot + 1..]),
        _ => (name, ""),
    };
    for (dst, src) in entry[0..8].iter_mut().zip(stem.bytes().take(8)) {
        *dst = src.to_ascii_uppercase();
    }
    for (dst, src) in entry[8..11].iter_mut().zip(ext.bytes().take(3)) {
        *dst = src.to_ascii_uppercase();
    }
    let mode = st.st_mode;
    let mut attr = 0u8;
    if (mode & libc::S_IFMT) == libc::S_IFDIR {
        attr |= FS_ATTR_DIR;
    } else {
        attr |= FS_ATTR_ARCHIVE;
    }
    if (mode & 0o222) == 0 {
        attr |= FS_ATTR_READ_ONLY;
    }
    entry[11] = attr;
    let size = (st.st_size.max(0) as u64).min(u64::from(u32::MAX)) as u32;
    entry[28..32].copy_from_slice(&size.to_le_bytes());
    entry
}

fn recursive_dir_metrics(dir_fd: RawFd, depth: usize) -> Result<(u64, u32), i32> {
    if depth > 32 {
        return Err(FS_PATH_OVER_LEN_ERROR);
    }
    let dup_fd = unsafe { libc::fcntl(dir_fd, libc::F_DUPFD_CLOEXEC, 0) };
    if dup_fd < 0 {
        return Err(map_errno(last_errno()));
    }
    let dirp = unsafe { libc::fdopendir(dup_fd) };
    if dirp.is_null() {
        unsafe {
            libc::close(dup_fd);
        }
        return Err(map_errno(last_errno()));
    }
    let mut total_bytes = 0u64;
    let mut total_count = 0u32;
    loop {
        let ent = unsafe { libc::readdir(dirp) };
        if ent.is_null() {
            break;
        }
        let name_cstr = unsafe { CStr::from_ptr((*ent).d_name.as_ptr()) };
        let Ok(name) = name_cstr.to_str() else {
            continue;
        };
        if name == "." || name == ".." {
            continue;
        }
        let Ok(st) = fstatat_nofollow(dir_fd, name) else {
            continue;
        };
        total_count = total_count.saturating_add(1);
        let ftype = st.st_mode & libc::S_IFMT;
        if ftype == libc::S_IFDIR {
            if let Ok(sub_fd) = open_dir_nofollow(dir_fd, name) {
                let (sub_bytes, sub_cnt) = recursive_dir_metrics(sub_fd.as_raw_fd(), depth + 1)?;
                total_bytes = total_bytes.saturating_add(sub_bytes);
                total_count = total_count.saturating_add(sub_cnt);
            }
        } else if ftype == libc::S_IFREG {
            total_bytes = total_bytes.saturating_add(st.st_size.max(0) as u64);
        }
    }
    unsafe {
        libc::closedir(dirp);
    }
    Ok((total_bytes, total_count))
}

fn recursive_delete_dir_contents(dir_fd: RawFd, depth: usize) -> Result<(), i32> {
    if depth > 32 {
        return Err(FS_PATH_OVER_LEN_ERROR);
    }
    let dup_fd = unsafe { libc::fcntl(dir_fd, libc::F_DUPFD_CLOEXEC, 0) };
    if dup_fd < 0 {
        return Err(map_errno(last_errno()));
    }
    let dirp = unsafe { libc::fdopendir(dup_fd) };
    if dirp.is_null() {
        unsafe {
            libc::close(dup_fd);
        }
        return Err(map_errno(last_errno()));
    }
    let mut entries = Vec::new();
    loop {
        let ent = unsafe { libc::readdir(dirp) };
        if ent.is_null() {
            break;
        }
        let name_cstr = unsafe { CStr::from_ptr((*ent).d_name.as_ptr()) };
        if let Ok(name) = name_cstr.to_str() {
            if name != "." && name != ".." {
                entries.push(name.to_string());
            }
        }
    }
    unsafe {
        libc::closedir(dirp);
    }

    for name in entries {
        let st = fstatat_nofollow(dir_fd, &name)?;
        let c_name = CString::new(name.as_str()).map_err(|_| FS_PARAM_ERROR)?;
        let ftype = st.st_mode & libc::S_IFMT;
        if ftype == libc::S_IFDIR {
            let sub_fd = open_dir_nofollow(dir_fd, &name)?;
            recursive_delete_dir_contents(sub_fd.as_raw_fd(), depth + 1)?;
            drop(sub_fd);
            let rc = unsafe { libc::unlinkat(dir_fd, c_name.as_ptr(), libc::AT_REMOVEDIR) };
            if rc < 0 {
                return Err(map_errno(last_errno()));
            }
        } else {
            let rc = unsafe { libc::unlinkat(dir_fd, c_name.as_ptr(), 0) };
            if rc < 0 {
                return Err(map_errno(last_errno()));
            }
        }
    }
    Ok(())
}

pub struct FsService<O: OtpBackend> {
    sandbox: SandboxConfig,
    otp: O,
    files: Vec<Option<File>>,
    searches: Vec<Option<SearchCursor>>,
    reassembler: FsReassembler,
}

impl<O: OtpBackend> FsService<O> {
    pub fn new(sandbox: SandboxConfig, otp: O) -> Self {
        Self {
            sandbox,
            otp,
            files: (0..FS_MAX_FILE_HANDLES).map(|_| None).collect(),
            searches: (0..FS_MAX_SEARCH_HANDLES).map(|_| None).collect(),
            reassembler: FsReassembler::default(),
        }
    }

    pub fn open_file_count(&self) -> usize {
        self.files.iter().filter(|f| f.is_some()).count()
    }

    pub fn open_search_count(&self) -> usize {
        self.searches.iter().filter(|s| s.is_some()).count()
    }

    pub fn handle_raw_packet(&mut self, raw: &[u8]) -> Result<Option<Vec<Vec<u8>>>, FsWireError> {
        let Some(req) = self.reassembler.push_packet(raw)? else {
            return Ok(None);
        };
        let resp = self.dispatch_request(&req);
        let frags = resp.encode_fragments(req.header)?;
        Ok(Some(frags))
    }

    pub fn dispatch_request(&mut self, req: &FsRequest) -> FsResponse {
        match req.op_id {
            FS_CCCI_OP_OPEN => self.op_open(req),
            FS_CCCI_OP_SEEK => self.op_seek(req),
            FS_CCCI_OP_READ => self.op_read(req),
            FS_CCCI_OP_WRITE => self.op_write(req),
            FS_CCCI_OP_CLOSE => self.op_close(req),
            FS_CCCI_OP_CLOSE_ALL => self.op_close_all(req.op_id),
            FS_CCCI_OP_CREATE_DIR => self.op_create_dir(req),
            FS_CCCI_OP_REMOVE_DIR => self.op_remove_dir(req),
            FS_CCCI_OP_GET_FILE_SIZE => self.op_get_file_size(req),
            FS_CCCI_OP_GET_FOLDER_SIZE => self.op_get_folder_size(req),
            FS_CCCI_OP_RENAME => self.op_rename(req),
            FS_CCCI_OP_MOVE => self.op_move(req),
            FS_CCCI_OP_COUNT => self.op_count(req),
            FS_CCCI_OP_GET_DISK_INFO => self.op_get_disk_info(req),
            FS_CCCI_OP_DELETE => self.op_delete(req),
            FS_CCCI_OP_GET_ATTRIBUTES => self.op_get_attributes(req),
            FS_CCCI_OP_OPEN_HINT => self.op_open_hint(req),
            FS_CCCI_OP_FIND_FIRST => self.op_find_first(req),
            FS_CCCI_OP_FIND_NEXT => self.op_find_next(req),
            FS_CCCI_OP_FIND_CLOSE => self.op_find_close(req),
            FS_CCCI_OP_LOCK_FAT => FsResponse::single_i32(req.op_id, 0),
            FS_CCCI_OP_UNLOCK_ALL => FsResponse::single_i32(req.op_id, 1),
            FS_CCCI_OP_SHUTDOWN => self.op_shutdown(req.op_id),
            FS_CCCI_OP_XDELETE => self.op_xdelete(req),
            FS_CCCI_OP_CLEAR_DISK_FLAG => FsResponse::single_i32(req.op_id, 0),
            FS_CCCI_OP_GET_DRIVE => self.op_get_drive(req),
            FS_CCCI_OP_GET_CLUSTER_SIZE => self.op_get_cluster_size(req),
            FS_CCCI_OP_SET_DISK_FLAG => FsResponse::single_i32(req.op_id, 0),
            FS_CCCI_OP_OTP_WRITE => FsResponse::single_i32(req.op_id, FS_NO_FEATURE),
            FS_CCCI_OP_OTP_READ => self.op_otp_read(req),
            FS_CCCI_OP_OTP_QUERY_LENGTH => self.op_otp_query_length(req),
            FS_CCCI_OP_OTP_LOCK => FsResponse::single_i32(req.op_id, FS_NO_FEATURE),
            FS_CCCI_OP_RESTORE => {
                let _ = MINDONE_ENABLE_BINREGION_RESTORE;
                FsResponse::single_i32(req.op_id, FS_NO_FEATURE)
            }
            FS_CCCI_OP_CMPT_READ => self.op_cmpt_read(req),
            FS_CCCI_OP_BIN_REGION_ACCESS => FsResponse::single_i32(req.op_id, FS_NO_FEATURE),
            FS_CCCI_OP_CMPT_WRITE => self.op_cmpt_write(req),
            FS_CCCI_OP_GET_FILE_DETAIL => self.op_get_file_detail(req),
            _ => FsResponse::single_i32(req.op_id, FS_PARAM_ERROR),
        }
    }

    fn internal_open(&mut self, modem_path: &str, modem_flags: u32) -> i32 {
        let validated = match ValidatedPath::parse(&self.sandbox, modem_path) {
            Ok(v) => v,
            Err(code) => return code,
        };
        let os_flags = match decode_open_flags(modem_flags, validated.root.writable) {
            Ok(f) => f,
            Err(code) => return code,
        };
        let slot_idx = match self.files.iter().position(|slot| slot.is_none()) {
            Some(idx) => idx,
            None => return FS_TOO_MANY_FILES,
        };
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => return code,
        };
        let Ok(c_leaf) = CString::new(leaf.as_str()) else {
            return FS_PARAM_ERROR;
        };
        let fd = unsafe {
            libc::openat(
                parent_fd.as_raw_fd(),
                c_leaf.as_ptr(),
                os_flags,
                0o660 as libc::c_uint,
            )
        };
        if fd < 0 {
            return map_errno(last_errno());
        }
        let file = unsafe { File::from_raw_fd(fd) };
        self.files[slot_idx] = Some(file);
        (slot_idx + 1) as i32
    }

    fn get_file_mut(&mut self, handle: i32) -> Result<&mut File, i32> {
        if handle <= 0 || handle as usize > FS_MAX_FILE_HANDLES {
            return Err(FS_PARAM_ERROR);
        }
        self.files[(handle - 1) as usize]
            .as_mut()
            .ok_or(FS_PARAM_ERROR)
    }

    fn internal_close(&mut self, handle: i32) -> i32 {
        if handle <= 0 || handle as usize > FS_MAX_FILE_HANDLES {
            return FS_PARAM_ERROR;
        }
        let slot = &mut self.files[(handle - 1) as usize];
        if slot.take().is_some() {
            FS_NO_ERROR
        } else {
            FS_PARAM_ERROR
        }
    }

    fn internal_seek(&mut self, handle: i32, offset: i32, whence: i32) -> i32 {
        let seek_from = match whence {
            0 => {
                if offset < 0 {
                    return FS_PARAM_ERROR;
                }
                SeekFrom::Start(offset as u64)
            }
            1 => SeekFrom::Current(i64::from(offset)),
            2 => SeekFrom::End(i64::from(offset)),
            _ => return FS_PARAM_ERROR,
        };
        let file = match self.get_file_mut(handle) {
            Ok(f) => f,
            Err(code) => return code,
        };
        match file.seek(seek_from) {
            Ok(pos) => pos.min(i32::MAX as u64) as i32,
            Err(err) => map_errno(err.raw_os_error().unwrap_or(libc::EIO)),
        }
    }

    fn internal_read(&mut self, handle: i32, want: usize) -> Result<Vec<u8>, i32> {
        let clamped = want.min(FS_MAX_STREAM_BUF);
        let file = self.get_file_mut(handle)?;
        let mut buf = vec![0u8; clamped];
        match file.read(&mut buf) {
            Ok(n) => {
                buf.truncate(n);
                Ok(buf)
            }
            Err(err) => Err(map_errno(err.raw_os_error().unwrap_or(libc::EIO))),
        }
    }

    fn internal_write(&mut self, handle: i32, data: &[u8]) -> Result<usize, i32> {
        let file = self.get_file_mut(handle)?;
        match file.write(data) {
            Ok(n) => Ok(n),
            Err(err) => Err(map_errno(err.raw_os_error().unwrap_or(libc::EIO))),
        }
    }

    fn internal_file_size(&mut self, handle: i32) -> Result<u32, i32> {
        let file = self.get_file_mut(handle)?;
        match file.metadata() {
            Ok(meta) => Ok(meta.len().min(u64::from(u32::MAX)) as u32),
            Err(err) => Err(map_errno(err.raw_os_error().unwrap_or(libc::EIO))),
        }
    }

    fn op_open(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 2 || req.args[1].len() < 4 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let flags = read_u32(&req.args[1], 0);
        FsResponse::single_i32(req.op_id, self.internal_open(&path, flags))
    }

    fn op_open_hint(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 3 || req.args[1].len() < 4 || req.args[2].len() < 8 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), vec![0u8; 8]],
                };
            }
        };
        let flags = read_u32(&req.args[1], 0);
        let ret = self.internal_open(&path, flags);
        FsResponse {
            op_id: req.op_id,
            tlvs: vec![ret.to_le_bytes().to_vec(), req.args[2][..8].to_vec()],
        }
    }

    fn op_seek(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 3
            || req.args[0].len() < 4
            || req.args[1].len() < 4
            || req.args[2].len() < 4
        {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let handle = read_i32(&req.args[0], 0);
        let offset = read_i32(&req.args[1], 0);
        let whence = read_i32(&req.args[2], 0);
        FsResponse::single_i32(req.op_id, self.internal_seek(handle, offset, whence))
    }

    fn op_read(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 2 || req.args[0].len() < 4 || req.args[1].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                    Vec::new(),
                ],
            };
        }
        let handle = read_i32(&req.args[0], 0);
        let want = read_u32(&req.args[1], 0) as usize;
        match self.internal_read(handle, want) {
            Ok(data) => {
                let len = data.len() as u32;
                FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![
                        FS_NO_ERROR.to_le_bytes().to_vec(),
                        len.to_le_bytes().to_vec(),
                        data,
                    ],
                }
            }
            Err(code) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    code.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                    Vec::new(),
                ],
            },
        }
    }

    fn op_write(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 3 || req.args[0].len() < 4 || req.args[2].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            };
        }
        let handle = read_i32(&req.args[0], 0);
        let req_len = read_u32(&req.args[2], 0) as usize;
        let data_len = req_len.min(req.args[1].len());
        match self.internal_write(handle, &req.args[1][..data_len]) {
            Ok(written) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_NO_ERROR.to_le_bytes().to_vec(),
                    (written as u32).to_le_bytes().to_vec(),
                ],
            },
            Err(code) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    code.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            },
        }
    }

    fn op_close(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() || req.args[0].len() < 4 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let handle = read_i32(&req.args[0], 0);
        FsResponse::single_i32(req.op_id, self.internal_close(handle))
    }

    fn op_close_all(&mut self, op_id: u32) -> FsResponse {
        for slot in &mut self.files {
            *slot = None;
        }
        for slot in &mut self.searches {
            *slot = None;
        }
        FsResponse::single_i32(op_id, FS_NO_ERROR)
    }

    fn op_shutdown(&mut self, op_id: u32) -> FsResponse {
        self.op_close_all(op_id)
    }

    fn op_create_dir(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = validated.require_writable() {
            return FsResponse::single_i32(req.op_id, code);
        }
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let Ok(c_leaf) = CString::new(leaf.as_str()) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let rc = unsafe { libc::mkdirat(parent_fd.as_raw_fd(), c_leaf.as_ptr(), 0o770) };
        if rc < 0 {
            let errno = last_errno();
            if errno == libc::EEXIST {
                return FsResponse::single_i32(req.op_id, FS_FILE_EXISTS);
            }
            return FsResponse::single_i32(req.op_id, map_errno(errno));
        }
        FsResponse::single_i32(req.op_id, FS_NO_ERROR)
    }

    fn op_remove_dir(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = validated.require_writable() {
            return FsResponse::single_i32(req.op_id, code);
        }
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = fstatat_nofollow(parent_fd.as_raw_fd(), &leaf) {
            return FsResponse::single_i32(req.op_id, code);
        }
        let Ok(c_leaf) = CString::new(leaf.as_str()) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let rc = unsafe { libc::unlinkat(parent_fd.as_raw_fd(), c_leaf.as_ptr(), libc::AT_REMOVEDIR) };
        if rc < 0 {
            FsResponse::single_i32(req.op_id, map_errno(last_errno()))
        } else {
            FsResponse::single_i32(req.op_id, FS_NO_ERROR)
        }
    }

    fn op_delete(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = validated.require_writable() {
            return FsResponse::single_i32(req.op_id, code);
        }
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = fstatat_nofollow(parent_fd.as_raw_fd(), &leaf) {
            return FsResponse::single_i32(req.op_id, code);
        }
        let Ok(c_leaf) = CString::new(leaf.as_str()) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let rc = unsafe { libc::unlinkat(parent_fd.as_raw_fd(), c_leaf.as_ptr(), 0) };
        if rc < 0 {
            FsResponse::single_i32(req.op_id, map_errno(last_errno()))
        } else {
            FsResponse::single_i32(req.op_id, FS_NO_ERROR)
        }
    }

    fn op_xdelete(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = validated.require_writable() {
            return FsResponse::single_i32(req.op_id, code);
        }
        if validated.components.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_ACCESS_DENIED);
        }
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let st = match fstatat_nofollow(parent_fd.as_raw_fd(), &leaf) {
            Ok(s) => s,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let Ok(c_leaf) = CString::new(leaf.as_str()) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let ftype = st.st_mode & libc::S_IFMT;
        if ftype == libc::S_IFDIR {
            let dir_fd = match open_dir_nofollow(parent_fd.as_raw_fd(), &leaf) {
                Ok(fd) => fd,
                Err(code) => return FsResponse::single_i32(req.op_id, code),
            };
            if let Err(code) = recursive_delete_dir_contents(dir_fd.as_raw_fd(), 0) {
                return FsResponse::single_i32(req.op_id, code);
            }
            drop(dir_fd);
            let rc = unsafe { libc::unlinkat(parent_fd.as_raw_fd(), c_leaf.as_ptr(), libc::AT_REMOVEDIR) };
            if rc < 0 {
                return FsResponse::single_i32(req.op_id, map_errno(last_errno()));
            }
        } else {
            let rc = unsafe { libc::unlinkat(parent_fd.as_raw_fd(), c_leaf.as_ptr(), 0) };
            if rc < 0 {
                return FsResponse::single_i32(req.op_id, map_errno(last_errno()));
            }
        }
        FsResponse::single_i32(req.op_id, FS_NO_ERROR)
    }

    fn op_rename(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 2 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let old_path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let new_path = match decode_utf16le_path(&req.args[1]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let old_v = match ValidatedPath::parse(&self.sandbox, &old_path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let new_v = match ValidatedPath::parse(&self.sandbox, &new_path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = old_v.require_writable().and_then(|()| new_v.require_writable()) {
            return FsResponse::single_i32(req.op_id, code);
        }
        let (old_pfd, old_leaf, _) = match walk_parent_dir(&old_v) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let (new_pfd, new_leaf, _) = match walk_parent_dir(&new_v) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        if let Err(code) = fstatat_nofollow(old_pfd.as_raw_fd(), &old_leaf) {
            return FsResponse::single_i32(req.op_id, code);
        }
        let (Ok(c_old), Ok(c_new)) = (
            CString::new(old_leaf.as_str()),
            CString::new(new_leaf.as_str()),
        ) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let rc = unsafe {
            libc::renameat(
                old_pfd.as_raw_fd(),
                c_old.as_ptr(),
                new_pfd.as_raw_fd(),
                c_new.as_ptr(),
            )
        };
        if rc < 0 {
            FsResponse::single_i32(req.op_id, map_errno(last_errno()))
        } else {
            FsResponse::single_i32(req.op_id, FS_NO_ERROR)
        }
    }

    fn op_move(&mut self, req: &FsRequest) -> FsResponse {
        self.op_rename(req)
    }

    fn op_get_file_size(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() || req.args[0].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            };
        }
        let handle = read_i32(&req.args[0], 0);
        match self.internal_file_size(handle) {
            Ok(sz) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_NO_ERROR.to_le_bytes().to_vec(),
                    sz.to_le_bytes().to_vec(),
                ],
            },
            Err(code) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    code.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            },
        }
    }

    fn op_get_folder_size(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let (dir_fd, _) = match walk_existing_dir(&validated) {
            Ok(d) => d,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        match recursive_dir_metrics(dir_fd.as_raw_fd(), 0) {
            Ok((bytes, _)) => {
                FsResponse::single_i32(req.op_id, bytes.min(i32::MAX as u64) as i32)
            }
            Err(code) => FsResponse::single_i32(req.op_id, code),
        }
    }

    fn op_count(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let (dir_fd, _) = match walk_existing_dir(&validated) {
            Ok(d) => d,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        match recursive_dir_metrics(dir_fd.as_raw_fd(), 0) {
            Ok((_, cnt)) => FsResponse::single_i32(req.op_id, cnt.min(i32::MAX as u32) as i32),
            Err(code) => FsResponse::single_i32(req.op_id, code),
        }
    }

    fn op_get_attributes(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => return FsResponse::single_i32(req.op_id, code),
        };
        let st = if validated.components.is_empty() {
            let (dir_fd, _) = match open_root_dir(&validated.root.path) {
                Ok(d) => d,
                Err(code) => return FsResponse::single_i32(req.op_id, code),
            };
            let mut st: libc::stat = unsafe { std::mem::zeroed() };
            if unsafe { libc::fstat(dir_fd.as_raw_fd(), &mut st as *mut libc::stat) } < 0 {
                return FsResponse::single_i32(req.op_id, map_errno(last_errno()));
            }
            st
        } else {
            let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
                Ok(p) => p,
                Err(code) => return FsResponse::single_i32(req.op_id, code),
            };
            match fstatat_nofollow(parent_fd.as_raw_fd(), &leaf) {
                Ok(s) => s,
                Err(code) => return FsResponse::single_i32(req.op_id, code),
            }
        };
        let mode = st.st_mode;
        let mut attr = 0i32;
        if (mode & libc::S_IFMT) == libc::S_IFDIR {
            attr |= i32::from(FS_ATTR_DIR);
        }
        if !validated.root.writable || (mode & 0o222) == 0 {
            attr |= i32::from(FS_ATTR_READ_ONLY);
        }
        FsResponse::single_i32(req.op_id, attr)
    }

    fn op_get_file_detail(&mut self, req: &FsRequest) -> FsResponse {
        let mut detail = [0u8; FS_FILE_DETAIL_BYTES];
        if req.args.is_empty() {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_PARAM_ERROR.to_le_bytes().to_vec(), detail.to_vec()],
            };
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), detail.to_vec()],
                };
            }
        };
        let validated = match ValidatedPath::parse(&self.sandbox, &path) {
            Ok(v) => v,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), detail.to_vec()],
                };
            }
        };
        let (parent_fd, leaf, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), detail.to_vec()],
                };
            }
        };
        let st = match fstatat_nofollow(parent_fd.as_raw_fd(), &leaf) {
            Ok(s) => s,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), detail.to_vec()],
                };
            }
        };
        detail[0..8].copy_from_slice(&(st.st_mtime as i64).to_le_bytes());
        detail[8..16].copy_from_slice(&(st.st_atime as i64).to_le_bytes());
        detail[16..24].copy_from_slice(&(st.st_ctime as i64).to_le_bytes());
        FsResponse {
            op_id: req.op_id,
            tlvs: vec![FS_NO_ERROR.to_le_bytes().to_vec(), detail.to_vec()],
        }
    }

    fn op_get_disk_info(&mut self, req: &FsRequest) -> FsResponse {
        let mut info = [0u8; FS_DISK_INFO_BYTES];
        let Some(root) = self.sandbox.get_drive('Z') else {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_DRIVE_NOT_FOUND.to_le_bytes().to_vec(), info.to_vec()],
            };
        };
        let Ok(c_path) = CString::new(root.path.as_os_str().as_bytes()) else {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_PARAM_ERROR.to_le_bytes().to_vec(), info.to_vec()],
            };
        };
        let mut sfs: libc::statfs = unsafe { std::mem::zeroed() };
        if unsafe { libc::statfs(c_path.as_ptr(), &mut sfs as *mut libc::statfs) } < 0 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![map_errno(last_errno()).to_le_bytes().to_vec(), info.to_vec()],
            };
        }
        let bsize = sfs.f_bsize as u64;
        let sectors_per_cluster = (bsize >> 9).max(1).min(u64::from(u32::MAX)) as u32;
        let total_clusters = (sfs.f_blocks as u64).min(u64::from(u32::MAX)) as u32;
        let free_clusters = (sfs.f_bfree as u64).min(u64::from(u32::MAX)) as u32;
        info[0x30..0x34].copy_from_slice(&512u32.to_le_bytes());
        info[0x34..0x38].copy_from_slice(&sectors_per_cluster.to_le_bytes());
        info[0x38..0x3C].copy_from_slice(&total_clusters.to_le_bytes());
        info[0x3C..0x40].copy_from_slice(&free_clusters.to_le_bytes());
        info[0x40..0x44].copy_from_slice(&512u32.to_le_bytes());
        FsResponse {
            op_id: req.op_id,
            tlvs: vec![FS_NO_ERROR.to_le_bytes().to_vec(), info.to_vec()],
        }
    }

    fn op_get_drive(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 3
            || req.args[0].len() < 4
            || req.args[1].len() < 4
            || req.args[2].len() < 4
        {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let drive_type = read_u32(&req.args[0], 0);
        let serial = read_u32(&req.args[1], 0);
        let alt_mask = read_u32(&req.args[2], 0);
        if drive_type == 0
            || (drive_type & !0x1Cu32) != 0
            || serial != 1
            || alt_mask > 2
            || (drive_type & 0x04) == 0
        {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let letter = if self.sandbox.get_drive('Z').is_some() {
            b'Z' as i32
        } else {
            FS_DRIVE_NOT_FOUND
        };
        FsResponse::single_i32(req.op_id, letter)
    }

    fn op_get_cluster_size(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() || req.args[0].len() < 4 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let drive_val = read_u32(&req.args[0], 0);
        let Some(letter) = char::from_u32(drive_val) else {
            return FsResponse::single_i32(req.op_id, FS_DRIVE_NOT_FOUND);
        };
        let Some(root) = self.sandbox.get_drive(letter) else {
            return FsResponse::single_i32(req.op_id, FS_DRIVE_NOT_FOUND);
        };
        let Ok(c_path) = CString::new(root.path.as_os_str().as_bytes()) else {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        };
        let mut sfs: libc::statfs = unsafe { std::mem::zeroed() };
        if unsafe { libc::statfs(c_path.as_ptr(), &mut sfs as *mut libc::statfs) } < 0 {
            return FsResponse::single_i32(req.op_id, map_errno(last_errno()));
        }
        let bsize = (sfs.f_bsize as u64).min(i32::MAX as u64) as i32;
        FsResponse::single_i32(req.op_id, bsize)
    }

    fn op_find_first(&mut self, req: &FsRequest) -> FsResponse {
        let empty_entry = vec![0u8; FS_DOS_DIR_ENTRY_BYTES];
        if req.args.len() < 4 || req.args[1].is_empty() || req.args[2].is_empty() || req.args[3].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    empty_entry,
                    Vec::new(),
                ],
            };
        }
        let pattern_path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), empty_entry, Vec::new()],
                };
            }
        };
        let req_attr = req.args[1][0];
        let mask_attr = req.args[2][0];
        let max_chars = read_u32(&req.args[3], 0) as usize;

        let validated = match ValidatedPath::parse(&self.sandbox, &pattern_path) {
            Ok(v) => v,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), empty_entry, Vec::new()],
                };
            }
        };
        if validated.components.is_empty() {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_FILE_NOT_FOUND.to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }
        let (parent_fd, leaf_pattern, _) = match walk_parent_dir(&validated) {
            Ok(p) => p,
            Err(code) => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![code.to_le_bytes().to_vec(), empty_entry, Vec::new()],
                };
            }
        };
        let slot_idx = match self.searches.iter().position(|s| s.is_none()) {
            Some(idx) => idx,
            None => {
                return FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![FS_TOO_MANY_FILES.to_le_bytes().to_vec(), empty_entry, Vec::new()],
                };
            }
        };

        let dup_fd = unsafe { libc::fcntl(parent_fd.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 0) };
        if dup_fd < 0 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![map_errno(last_errno()).to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }
        let dirp = unsafe { libc::fdopendir(dup_fd) };
        if dirp.is_null() {
            unsafe {
                libc::close(dup_fd);
            }
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![map_errno(last_errno()).to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }
        let mut matched = Vec::new();
        loop {
            let ent = unsafe { libc::readdir(dirp) };
            if ent.is_null() {
                break;
            }
            let name_cstr = unsafe { CStr::from_ptr((*ent).d_name.as_ptr()) };
            let Ok(name) = name_cstr.to_str() else {
                continue;
            };
            if name == "." || name == ".." {
                continue;
            }
            if !dos_wildcard_match(&leaf_pattern, name) {
                continue;
            }
            let Ok(st) = fstatat_nofollow(parent_fd.as_raw_fd(), name) else {
                continue;
            };
            let dos_entry = build_dos_dir_entry(name, &st);
            let entry_attr = dos_entry[11];
            if req_attr != 0 && (entry_attr & req_attr) != req_attr {
                continue;
            }
            if mask_attr != 0 && (entry_attr & mask_attr) != 0 {
                continue;
            }
            matched.push(SearchEntry {
                name: name.to_string(),
                dos_entry,
            });
        }
        unsafe {
            libc::closedir(dirp);
        }
        matched.sort_by(|a, b| a.name.cmp(&b.name));

        if matched.is_empty() {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_NO_MORE_FILES.to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }

        let first = matched[0].clone();
        self.searches[slot_idx] = Some(SearchCursor {
            entries: matched,
            next_idx: 1,
        });
        let handle = FS_SEARCH_HANDLE_BASE + slot_idx as i32;
        let name_utf16 = encode_clamped_utf16(&first.name, max_chars);
        FsResponse {
            op_id: req.op_id,
            tlvs: vec![
                handle.to_le_bytes().to_vec(),
                first.dos_entry.to_vec(),
                name_utf16,
            ],
        }
    }

    fn op_find_next(&mut self, req: &FsRequest) -> FsResponse {
        let empty_entry = vec![0u8; FS_DOS_DIR_ENTRY_BYTES];
        if req.args.len() < 2 || req.args[0].len() < 4 || req.args[1].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    empty_entry,
                    Vec::new(),
                ],
            };
        }
        let handle = read_i32(&req.args[0], 0);
        let max_chars = read_u32(&req.args[1], 0) as usize;
        if handle < FS_SEARCH_HANDLE_BASE
            || (handle - FS_SEARCH_HANDLE_BASE) as usize >= FS_MAX_SEARCH_HANDLES
        {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_PARAM_ERROR.to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }
        let idx = (handle - FS_SEARCH_HANDLE_BASE) as usize;
        let Some(cursor) = self.searches[idx].as_mut() else {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_PARAM_ERROR.to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        };
        if cursor.next_idx >= cursor.entries.len() {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_NO_MORE_FILES.to_le_bytes().to_vec(), empty_entry, Vec::new()],
            };
        }
        let next = cursor.entries[cursor.next_idx].clone();
        cursor.next_idx += 1;
        let name_utf16 = encode_clamped_utf16(&next.name, max_chars);
        FsResponse {
            op_id: req.op_id,
            tlvs: vec![
                FS_NO_ERROR.to_le_bytes().to_vec(),
                next.dos_entry.to_vec(),
                name_utf16,
            ],
        }
    }

    fn op_find_close(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() || req.args[0].len() < 4 {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let handle = read_i32(&req.args[0], 0);
        if handle < FS_SEARCH_HANDLE_BASE
            || (handle - FS_SEARCH_HANDLE_BASE) as usize >= FS_MAX_SEARCH_HANDLES
        {
            return FsResponse::single_i32(req.op_id, FS_PARAM_ERROR);
        }
        let idx = (handle - FS_SEARCH_HANDLE_BASE) as usize;
        if self.searches[idx].take().is_some() {
            FsResponse::single_i32(req.op_id, FS_NO_ERROR)
        } else {
            FsResponse::single_i32(req.op_id, FS_PARAM_ERROR)
        }
    }

    fn op_otp_query_length(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.is_empty() || req.args[0].len() < 4 {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_PARAM_ERROR.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            };
        }
        let dev_type = read_u32(&req.args[0], 0);
        match self.otp.query_length(dev_type) {
            Ok(len) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    FS_NO_ERROR.to_le_bytes().to_vec(),
                    len.to_le_bytes().to_vec(),
                ],
            },
            Err(code) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    code.to_le_bytes().to_vec(),
                    0u32.to_le_bytes().to_vec(),
                ],
            },
        }
    }

    fn op_otp_read(&mut self, req: &FsRequest) -> FsResponse {
        if req.args.len() < 3
            || req.args[0].len() < 4
            || req.args[1].len() < 4
            || req.args[2].len() < 4
        {
            return FsResponse {
                op_id: req.op_id,
                tlvs: vec![FS_PARAM_ERROR.to_le_bytes().to_vec(), Vec::new()],
            };
        }
        let dev_type = read_u32(&req.args[0], 0);
        let offset = read_u32(&req.args[1], 0);
        let len = (read_u32(&req.args[2], 0) as usize).min(FS_MAX_STREAM_BUF);
        let mut buf = vec![0u8; len];
        match self.otp.read_bytes(dev_type, offset, &mut buf) {
            Ok(n) => {
                buf.truncate(n);
                FsResponse {
                    op_id: req.op_id,
                    tlvs: vec![FS_NO_ERROR.to_le_bytes().to_vec(), buf],
                }
            }
            Err(code) => FsResponse {
                op_id: req.op_id,
                tlvs: vec![code.to_le_bytes().to_vec(), Vec::new()],
            },
        }
    }

    fn op_cmpt_read(&mut self, req: &FsRequest) -> FsResponse {
        let make_resp = |ret_map: u32, ret_err: i32, file_size: u32, data: Vec<u8>| {
            let mut ret8 = [0u8; 8];
            ret8[0..4].copy_from_slice(&ret_map.to_le_bytes());
            ret8[4..8].copy_from_slice(&ret_err.to_le_bytes());
            let act_read = data.len() as u32;
            FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    ret8.to_vec(),
                    file_size.to_le_bytes().to_vec(),
                    act_read.to_le_bytes().to_vec(),
                    data,
                ],
            }
        };

        if req.args.len() < 2 {
            return make_resp(0, FS_PARAM_ERROR, 0, Vec::new());
        }
        let path = match decode_utf16le_path(&req.args[0]) {
            Ok(p) => p,
            Err(code) => return make_resp(0, code, 0, Vec::new()),
        };
        let wire = match CmptReadWire::parse(&req.args[1]) {
            Ok(w) => w,
            Err(_) => return make_resp(0, FS_PARAM_ERROR, 0, Vec::new()),
        };
        if (wire.opid_map & CMPT_OP_OPEN) == 0 {
            return make_resp(0, FS_WRONG_MEDIA, 0, Vec::new());
        }

        let handle = self.internal_open(&path, wire.flag);
        if handle < 0 {
            return make_resp(0, handle, 0, Vec::new());
        }
        let mut ret_map = CMPT_OP_OPEN;
        let mut file_size = 0u32;
        let mut data = Vec::new();

        if (wire.opid_map & CMPT_OP_GET_SIZE) != 0 {
            match self.internal_file_size(handle) {
                Ok(sz) => {
                    file_size = sz;
                    ret_map |= CMPT_OP_GET_SIZE;
                }
                Err(code) => {
                    let _ = self.internal_close(handle);
                    return make_resp(ret_map, code, 0, Vec::new());
                }
            }
        }
        if (wire.opid_map & CMPT_OP_SEEK) != 0 {
            let seek_res = self.internal_seek(handle, wire.offset, wire.whence);
            if seek_res < 0 {
                let _ = self.internal_close(handle);
                return make_resp(ret_map, seek_res, file_size, Vec::new());
            }
            ret_map |= CMPT_OP_SEEK;
        }
        if (wire.opid_map & CMPT_OP_READ) != 0 {
            match self.internal_read(handle, wire.length as usize) {
                Ok(bytes) => {
                    data = bytes;
                    ret_map |= CMPT_OP_READ;
                }
                Err(code) => {
                    let _ = self.internal_close(handle);
                    return make_resp(ret_map, code, file_size, Vec::new());
                }
            }
        }
        if (wire.opid_map & CMPT_OP_CLOSE) != 0 {
            let close_res = self.internal_close(handle);
            if close_res < 0 {
                return make_resp(ret_map, close_res, file_size, data);
            }
            ret_map |= CMPT_OP_CLOSE;
        }
        make_resp(ret_map, FS_NO_ERROR, file_size, data)
    }

    fn op_cmpt_write(&mut self, req: &FsRequest) -> FsResponse {
        let make_resp = |ret_map: u32, ret_err: i32, written: u32, handle_out: i32| {
            let mut ret8 = [0u8; 8];
            ret8[0..4].copy_from_slice(&ret_map.to_le_bytes());
            ret8[4..8].copy_from_slice(&ret_err.to_le_bytes());
            FsResponse {
                op_id: req.op_id,
                tlvs: vec![
                    ret8.to_vec(),
                    handle_out.to_le_bytes().to_vec(),
                    written.to_le_bytes().to_vec(),
                ],
            }
        };

        if req.args.len() < 3 {
            return make_resp(0, FS_PARAM_ERROR, 0, -1);
        }
        let wire = match CmptWriteWire::parse(&req.args[1]) {
            Ok(w) => w,
            Err(_) => return make_resp(0, FS_PARAM_ERROR, 0, -1),
        };

        let mut ret_map = 0u32;
        let handle = if wire.file_handle >= 0 {
            wire.file_handle
        } else {
            if (wire.opid_map & CMPT_OP_OPEN) == 0 {
                return make_resp(0, FS_PARAM_ERROR, 0, -1);
            }
            let path = match decode_utf16le_path(&req.args[0]) {
                Ok(p) => p,
                Err(code) => return make_resp(0, code, 0, -1),
            };
            let h = self.internal_open(&path, wire.flag);
            if h < 0 {
                return make_resp(0, h, 0, -1);
            }
            ret_map |= CMPT_OP_OPEN;
            h
        };

        if (wire.opid_map & CMPT_OP_SEEK) != 0 {
            let seek_res = self.internal_seek(handle, wire.offset, wire.whence);
            if seek_res < 0 {
                let _ = self.internal_close(handle);
                return make_resp(ret_map, seek_res, 0, handle);
            }
            ret_map |= CMPT_OP_SEEK;
        }

        let mut written = 0u32;
        if (wire.opid_map & CMPT_OP_WRITE) != 0 {
            let len = (wire.length as usize).min(req.args[2].len());
            match self.internal_write(handle, &req.args[2][..len]) {
                Ok(n) => {
                    written = n as u32;
                    ret_map |= CMPT_OP_WRITE;
                }
                Err(code) => {
                    let _ = self.internal_close(handle);
                    return make_resp(ret_map, code, 0, handle);
                }
            }
        }

        if (wire.opid_map & CMPT_OP_CLOSE) != 0 {
            let close_res = self.internal_close(handle);
            if close_res < 0 {
                return make_resp(ret_map, close_res, written, handle);
            }
            ret_map |= CMPT_OP_CLOSE;
        }

        make_resp(ret_map, FS_NO_ERROR, written, handle)
    }
}

fn encode_clamped_utf16(name: &str, max_chars: usize) -> Vec<u8> {
    if max_chars == 0 {
        return Vec::new();
    }
    let truncated: String = name.chars().take(max_chars).collect();
    encode_utf16le_nul(&truncated)
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FsDeviceError {
    Interrupted,
    WouldBlock,
    Os(i32),
}

pub trait FsCharDevice {
    fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, FsDeviceError>;
    fn write_packet(&mut self, data: &[u8]) -> Result<usize, FsDeviceError>;
}

pub fn run_fsd_loop<D, O, F>(
    dev: &mut D,
    service: &mut FsService<O>,
    mut should_stop: F,
) -> Result<usize, FsDeviceError>
where
    D: FsCharDevice,
    O: OtpBackend,
    F: FnMut() -> bool,
{
    let mut rx_buf = vec![0u8; FS_MAX_SLOT_BYTES];
    let mut handled = 0usize;
    while !should_stop() {
        let n = match dev.read_packet(&mut rx_buf) {
            Ok(0) => return Ok(handled),
            Ok(n) => n,
            Err(FsDeviceError::Interrupted | FsDeviceError::WouldBlock) => continue,
            Err(err) => return Err(err),
        };
        if let Ok(Some(frags)) = service.handle_raw_packet(&rx_buf[..n]) {
            for frag in frags {
                let mut written = 0usize;
                while written < frag.len() {
                    match dev.write_packet(&frag[written..]) {
                        Ok(0) => return Err(FsDeviceError::Os(libc::EIO)),
                        Ok(w) => written += w,
                        Err(FsDeviceError::Interrupted | FsDeviceError::WouldBlock) => continue,
                        Err(err) => return Err(err),
                    }
                }
            }
            handled += 1;
        }
    }
    Ok(handled)
}

pub fn normalize_os_str(path: &Path) -> String {
    OsStr::new(path.as_os_str()).to_string_lossy().into_owned()
}
