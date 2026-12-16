// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

pub const HEADER_BYTES: usize = 16;
pub const RECORD_BYTES: usize = 24;
pub const STREAM_CONT_PREFIX_BYTES: usize = 20;
pub const MAX_RECORD_BYTES: usize = 2048;
pub const MAX_STREAM_PACKET_BYTES: usize = 0x0D94;
pub const MAX_ARGUMENTS: usize = 6;
pub const MAX_REQUEST_INDEX: u32 = 4;
pub const MAX_SLOTS: usize = 5;
pub const RX_CHANNEL: u16 = 32;
pub const TX_CHANNEL: u16 = 33;
pub const RESPONSE_MASK: u32 = 0xFFFF_0000;
pub const STREAM_CONT_BIT: u32 = 0x8000_0000;

pub const OP_QUERY_AP_SYS_PROPERTY: u32 = 0x400F;
pub const OP_SAR_TABLE_IDX_QUERY: u32 = 0x4010;
pub const OP_AMMS_DRDI_CONTROL: u32 = 0x4014;
pub const OP_SAVE_MD_CAPID: u32 = 0x4015;

pub const FS_NO_ERROR: i32 = 0;
pub const FS_NO_OP: i32 = -1;
pub const FS_PARAM_ERROR: i32 = -2;
pub const FS_NO_FEATURE: i32 = -3;
pub const FS_NO_MATCH: i32 = -4;
pub const FS_FUNC_FAIL: i32 = -5;
pub const FS_MEM_OVERFLOW: i32 = -7;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WireError {
    Truncated,
    OversizedRecord,
    Channel,
    RequestIndex,
    ResponseOpcode,
    TooManyArguments,
    ArgumentLength,
    MissingPadding,
    TrailingBytes,
    OutputCapacity,
    InvalidStreamLength,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Operation {
    QueryApSystemProperty,
    SarTableIndexQuery,
    AmmsDrdiControl,
    SaveModemCapid,
    Unsupported(u32),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Header {
    pub data0: u32,
    pub data1: u32,
    pub channel: u16,
    pub sequence: u16,
    pub asserted: bool,
    pub request_index: u32,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Request<'a> {
    header: Header,
    opcode: u32,
    arguments: [&'a [u8]; MAX_ARGUMENTS],
    count: usize,
}

fn read_u32_le(input: &[u8], offset: usize) -> Result<u32, WireError> {
    let bytes = input.get(offset..offset + 4).ok_or(WireError::Truncated)?;
    Ok(u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]))
}

pub fn aligned4(length: usize) -> Result<usize, WireError> {
    length
        .checked_add(3)
        .map(|v| v & !3)
        .ok_or(WireError::OversizedRecord)
}

impl<'a> Request<'a> {
    pub fn parse(input: &'a [u8]) -> Result<Self, WireError> {
        if input.len() < RECORD_BYTES {
            return Err(WireError::Truncated);
        }
        if input.len() > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
        let channel_word = read_u32_le(input, 8)?;
        let header = Header {
            data0: read_u32_le(input, 0)?,
            data1: read_u32_le(input, 4)?,
            channel: channel_word as u16,
            sequence: ((channel_word >> 16) & 0x7FFF) as u16,
            asserted: (channel_word & 0x8000_0000) != 0,
            request_index: read_u32_le(input, 12)?,
        };
        if header.channel != RX_CHANNEL {
            return Err(WireError::Channel);
        }
        if header.request_index > MAX_REQUEST_INDEX {
            return Err(WireError::RequestIndex);
        }
        let opcode = read_u32_le(input, 16)?;
        if (opcode & RESPONSE_MASK) != 0 {
            return Err(WireError::ResponseOpcode);
        }
        let count = read_u32_le(input, 20)? as usize;
        if count > MAX_ARGUMENTS {
            return Err(WireError::TooManyArguments);
        }
        let mut arguments = [&[][..]; MAX_ARGUMENTS];
        let mut offset = RECORD_BYTES;
        for (idx, slot) in arguments.iter_mut().take(count).enumerate() {
            let length = read_u32_le(input, offset)? as usize;
            offset += 4;
            if length > input.len() - offset {
                return Err(WireError::ArgumentLength);
            }
            let end = offset + length;
            *slot = &input[offset..end];
            let padded = aligned4(length)?;
            let next_offset = offset
                .checked_add(padded)
                .ok_or(WireError::OversizedRecord)?;
            if next_offset > MAX_RECORD_BYTES {
                return Err(WireError::OversizedRecord);
            }
            if idx + 1 < count {
                if next_offset > input.len() {
                    return Err(WireError::MissingPadding);
                }
                offset = next_offset;
            } else {
                offset = next_offset.min(input.len());
            }
        }
        Ok(Self {
            header,
            opcode,
            arguments,
            count,
        })
    }

    pub fn header(&self) -> Header {
        self.header
    }

    pub fn opcode(&self) -> u32 {
        self.opcode
    }

    pub fn argument_count(&self) -> usize {
        self.count
    }

    pub fn argument(&self, index: usize) -> Option<&'a [u8]> {
        self.arguments.get(..self.count)?.get(index).copied()
    }

    pub fn operation(&self) -> Operation {
        match self.opcode {
            OP_QUERY_AP_SYS_PROPERTY => Operation::QueryApSystemProperty,
            OP_SAR_TABLE_IDX_QUERY => Operation::SarTableIndexQuery,
            OP_AMMS_DRDI_CONTROL => Operation::AmmsDrdiControl,
            OP_SAVE_MD_CAPID => Operation::SaveModemCapid,
            other => Operation::Unsupported(other),
        }
    }
}

pub fn encode_request(
    header: Header,
    opcode: u32,
    arguments: &[&[u8]],
    output: &mut [u8],
) -> Result<usize, WireError> {
    if arguments.len() > MAX_ARGUMENTS {
        return Err(WireError::TooManyArguments);
    }
    if (opcode & RESPONSE_MASK) != 0 {
        return Err(WireError::ResponseOpcode);
    }
    if header.request_index > MAX_REQUEST_INDEX {
        return Err(WireError::RequestIndex);
    }
    let mut length = RECORD_BYTES;
    for arg in arguments {
        if arg.len() > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
        let padded = aligned4(arg.len())?;
        length = length
            .checked_add(4 + padded)
            .ok_or(WireError::OversizedRecord)?;
        if length > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
    }
    if output.len() < length {
        return Err(WireError::OutputCapacity);
    }
    output[..length].fill(0);
    output[0..4].copy_from_slice(&header.data0.to_le_bytes());
    output[4..8].copy_from_slice(&(length as u32).to_le_bytes());
    let channel_word = u32::from(header.channel)
        | (u32::from(header.sequence & 0x7FFF) << 16)
        | if header.asserted { 0x8000_0000 } else { 0 };
    output[8..12].copy_from_slice(&channel_word.to_le_bytes());
    output[12..16].copy_from_slice(&header.request_index.to_le_bytes());
    output[16..20].copy_from_slice(&opcode.to_le_bytes());
    output[20..24].copy_from_slice(&(arguments.len() as u32).to_le_bytes());
    let mut offset = RECORD_BYTES;
    for arg in arguments {
        output[offset..offset + 4].copy_from_slice(&(arg.len() as u32).to_le_bytes());
        offset += 4;
        output[offset..offset + arg.len()].copy_from_slice(arg);
        offset += aligned4(arg.len())?;
    }
    Ok(length)
}

pub fn parse_reply_header(input: &[u8]) -> Option<(Header, u32)> {
    if input.len() < STREAM_CONT_PREFIX_BYTES {
        return None;
    }
    let data0 = read_u32_le(input, 0).ok()?;
    let data1 = read_u32_le(input, 4).ok()?;
    let channel_word = read_u32_le(input, 8).ok()?;
    let request_index = read_u32_le(input, 12).ok()?;
    let opcode = read_u32_le(input, 16).ok()?;
    let header = Header {
        data0,
        data1,
        channel: channel_word as u16,
        sequence: ((channel_word >> 16) & 0x7FFF) as u16,
        asserted: (channel_word & 0x8000_0000) != 0,
        request_index,
    };
    if header.channel != RX_CHANNEL
        || header.request_index > MAX_REQUEST_INDEX
        || (opcode & RESPONSE_MASK) != 0
    {
        return None;
    }
    Some((header, opcode))
}

pub fn encode_response_raw(
    header: Header,
    opcode: u32,
    arguments: &[&[u8]],
    output: &mut [u8],
) -> Result<usize, WireError> {
    if arguments.len() > MAX_ARGUMENTS {
        return Err(WireError::TooManyArguments);
    }
    let mut length = RECORD_BYTES;
    for arg in arguments {
        if arg.len() > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
        let padded = aligned4(arg.len())?;
        length = length
            .checked_add(4 + padded)
            .ok_or(WireError::OversizedRecord)?;
        if length > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
    }
    if output.len() < length {
        return Err(WireError::OutputCapacity);
    }
    output[..length].fill(0);
    let resp_data0 = header.data0 & !STREAM_CONT_BIT;
    output[0..4].copy_from_slice(&resp_data0.to_le_bytes());
    output[4..8].copy_from_slice(&(length as u32).to_le_bytes());
    let channel_word = u32::from(TX_CHANNEL)
        | (u32::from(header.sequence & 0x7FFF) << 16)
        | if header.asserted { 0x8000_0000 } else { 0 };
    output[8..12].copy_from_slice(&channel_word.to_le_bytes());
    output[12..16].copy_from_slice(&header.request_index.to_le_bytes());
    output[16..20].copy_from_slice(&(opcode | RESPONSE_MASK).to_le_bytes());
    output[20..24].copy_from_slice(&(arguments.len() as u32).to_le_bytes());
    let mut offset = RECORD_BYTES;
    for arg in arguments {
        output[offset..offset + 4].copy_from_slice(&(arg.len() as u32).to_le_bytes());
        offset += 4;
        output[offset..offset + arg.len()].copy_from_slice(arg);
        offset += aligned4(arg.len())?;
    }
    Ok(length)
}

pub fn encode_response(
    request: &Request<'_>,
    arguments: &[&[u8]],
    output: &mut [u8],
) -> Result<usize, WireError> {
    encode_response_raw(request.header, request.opcode, arguments, output)
}

#[derive(Default)]
pub struct StreamReassembler {
    slots: [Vec<u8>; MAX_SLOTS],
    in_progress: [bool; MAX_SLOTS],
}

impl StreamReassembler {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn push_chunk(&mut self, packet: &[u8]) -> Result<Option<Vec<u8>>, WireError> {
        if packet.len() < HEADER_BYTES {
            return Err(WireError::Truncated);
        }
        if packet.len() > MAX_STREAM_PACKET_BYTES {
            return Err(WireError::OversizedRecord);
        }
        let data0 = read_u32_le(packet, 0)?;
        let declared_len = read_u32_le(packet, 4)? as usize;
        let req_idx = read_u32_le(packet, 12)? as usize;
        if req_idx >= MAX_SLOTS {
            return Err(WireError::RequestIndex);
        }
        if declared_len < HEADER_BYTES || declared_len > packet.len() {
            return Err(WireError::InvalidStreamLength);
        }
        let frame = &packet[..declared_len];
        let is_cont = (data0 & STREAM_CONT_BIT) != 0;

        if is_cont {
            if !self.in_progress[req_idx] {
                if frame.len() > MAX_RECORD_BYTES {
                    return Err(WireError::OversizedRecord);
                }
                self.slots[req_idx].clear();
                self.slots[req_idx].extend_from_slice(frame);
                self.in_progress[req_idx] = true;
            } else {
                if frame.len() < STREAM_CONT_PREFIX_BYTES {
                    self.reset_slot(req_idx);
                    return Err(WireError::Truncated);
                }
                let payload = &frame[STREAM_CONT_PREFIX_BYTES..];
                if self.slots[req_idx].len() + payload.len() > MAX_RECORD_BYTES {
                    self.reset_slot(req_idx);
                    return Err(WireError::OversizedRecord);
                }
                self.slots[req_idx].extend_from_slice(payload);
            }
            return Ok(None);
        }

        if self.in_progress[req_idx] {
            if frame.len() < STREAM_CONT_PREFIX_BYTES {
                self.reset_slot(req_idx);
                return Err(WireError::Truncated);
            }
            let payload = &frame[STREAM_CONT_PREFIX_BYTES..];
            if self.slots[req_idx].len() + payload.len() > MAX_RECORD_BYTES {
                self.reset_slot(req_idx);
                return Err(WireError::OversizedRecord);
            }
            self.slots[req_idx].extend_from_slice(payload);
            let total_len = self.slots[req_idx].len() as u32;
            self.slots[req_idx][0..16].copy_from_slice(&frame[0..16]);
            self.slots[req_idx][4..8].copy_from_slice(&total_len.to_le_bytes());
            let complete = std::mem::take(&mut self.slots[req_idx]);
            self.in_progress[req_idx] = false;
            return Ok(Some(complete));
        }

        if frame.len() > MAX_RECORD_BYTES {
            return Err(WireError::OversizedRecord);
        }
        Ok(Some(frame.to_vec()))
    }

    pub fn reset_slot(&mut self, slot: usize) {
        if slot < MAX_SLOTS {
            self.slots[slot].clear();
            self.in_progress[slot] = false;
        }
    }
}
