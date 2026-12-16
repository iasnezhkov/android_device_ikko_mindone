// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

use crate::drdi::{AmmsResponse, DrdiBackend, AMMS_REQUEST_LEN};
use crate::rpc_wire::{
    encode_response, encode_response_raw, parse_reply_header, Operation, Request,
    StreamReassembler, WireError, FS_NO_ERROR, FS_NO_OP, FS_PARAM_ERROR, MAX_RECORD_BYTES,
    MAX_STREAM_PACKET_BYTES,
};

pub const PROPERTY_KEY_MAX: usize = 92;
pub const PROPERTY_VALUE_MAX: usize = 92;
pub const SAR_TABLE_SYSENV_KEY: &str = "sar_table_id";

pub trait PropertyLookup {
    fn get_property(&self, key: &str) -> Option<String>;
}

pub trait SysenvLookup {
    fn get_sysenv(&self, key: &str) -> Option<String>;
}

pub trait EventSink {
    fn on_capid(&mut self, md_capid: u32, md_aac: u32);
    fn on_unknown_op(&mut self, opcode: u32);
    fn on_wire_error(&mut self, err: WireError);
}

#[derive(Default)]
pub struct NullEventSink;

impl EventSink for NullEventSink {
    fn on_capid(&mut self, _md_capid: u32, _md_aac: u32) {}
    fn on_unknown_op(&mut self, _opcode: u32) {}
    fn on_wire_error(&mut self, _err: WireError) {}
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DeviceIoError {
    Interrupted,
    WouldBlock,
    Eof,
    Os(i32),
}

pub trait RpcDevice {
    fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, DeviceIoError>;
    fn write_packet(&mut self, data: &[u8]) -> Result<usize, DeviceIoError>;
}

pub struct RpcDispatcher<P, S, D, E> {
    props: P,
    sysenv: S,
    drdi: D,
    sink: E,
    reassembler: StreamReassembler,
}

impl<P, S, D, E> RpcDispatcher<P, S, D, E>
where
    P: PropertyLookup,
    S: SysenvLookup,
    D: DrdiBackend,
    E: EventSink,
{
    pub fn new(props: P, sysenv: S, drdi: D, sink: E) -> Self {
        Self {
            props,
            sysenv,
            drdi,
            sink,
            reassembler: StreamReassembler::new(),
        }
    }

    pub fn sink(&self) -> &E {
        &self.sink
    }

    pub fn drdi(&self) -> &D {
        &self.drdi
    }

    pub fn handle_request(
        &mut self,
        request: &Request<'_>,
        output: &mut [u8],
    ) -> Result<usize, WireError> {
        match request.operation() {
            Operation::QueryApSystemProperty => self.handle_query_property(request, output),
            Operation::SarTableIndexQuery => self.handle_sar_table_query(request, output),
            Operation::AmmsDrdiControl => self.handle_amms_drdi(request, output),
            Operation::SaveModemCapid => self.handle_save_capid(request, output),
            Operation::Unsupported(op) => {
                self.sink.on_unknown_op(op);
                let code = FS_NO_OP.to_le_bytes();
                encode_response(request, &[&code], output)
            }
        }
    }

    fn handle_query_property(
        &mut self,
        request: &Request<'_>,
        output: &mut [u8],
    ) -> Result<usize, WireError> {
        let raw_key = request.argument(0).unwrap_or(&[]);
        let key_len = raw_key
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(raw_key.len())
            .min(PROPERTY_KEY_MAX - 1);
        let value = std::str::from_utf8(&raw_key[..key_len])
            .ok()
            .filter(|k| !k.is_empty())
            .and_then(|k| self.props.get_property(k))
            .unwrap_or_default();

        let mut val_bytes = Vec::with_capacity(PROPERTY_VALUE_MAX);
        let copy_len = value.len().min(PROPERTY_VALUE_MAX - 1);
        val_bytes.extend_from_slice(&value.as_bytes()[..copy_len]);
        val_bytes.push(0);
        let ret_len = (copy_len as i32).to_le_bytes();
        encode_response(request, &[&ret_len, &val_bytes], output)
    }

    fn handle_sar_table_query(
        &mut self,
        request: &Request<'_>,
        output: &mut [u8],
    ) -> Result<usize, WireError> {
        let (ret, value) = match self
            .sysenv
            .get_sysenv(SAR_TABLE_SYSENV_KEY)
            .and_then(|v| v.trim().parse::<i32>().ok())
        {
            Some(idx) => (1i32, idx),
            None => (0i32, 0i32),
        };
        let ret_bytes = ret.to_le_bytes();
        let val_bytes = value.to_le_bytes();
        encode_response(request, &[&ret_bytes, &val_bytes], output)
    }

    fn handle_amms_drdi(
        &mut self,
        request: &Request<'_>,
        output: &mut [u8],
    ) -> Result<usize, WireError> {
        let (ret, resp) = match request.argument(0) {
            Some(payload) if payload.len() == AMMS_REQUEST_LEN => self.drdi.handle(payload),
            Some(payload) => (
                FS_PARAM_ERROR,
                AmmsResponse::failure(payload.get(1).copied().unwrap_or(0)),
            ),
            None => (FS_PARAM_ERROR, AmmsResponse::failure(0)),
        };
        let ret_bytes = ret.to_le_bytes();
        let resp_bytes = resp.to_bytes();
        encode_response(request, &[&ret_bytes, &resp_bytes], output)
    }

    fn handle_save_capid(
        &mut self,
        request: &Request<'_>,
        output: &mut [u8],
    ) -> Result<usize, WireError> {
        let (ret, status) = match request.argument(0) {
            Some(payload) if payload.len() == 8 => {
                let md_capid =
                    u32::from_le_bytes([payload[0], payload[1], payload[2], payload[3]]);
                let md_aac =
                    u32::from_le_bytes([payload[4], payload[5], payload[6], payload[7]]);
                self.sink.on_capid(md_capid, md_aac);
                (FS_NO_ERROR, FS_NO_ERROR)
            }
            _ => (FS_PARAM_ERROR, FS_PARAM_ERROR),
        };
        let ret_bytes = ret.to_le_bytes();
        let status_bytes = status.to_le_bytes();
        encode_response(request, &[&ret_bytes, &status_bytes], output)
    }

    pub fn step(&mut self, device: &mut dyn RpcDevice) -> Result<bool, DeviceIoError> {
        let mut rx = [0u8; MAX_STREAM_PACKET_BYTES];
        let n = match device.read_packet(&mut rx) {
            Ok(0) => return Err(DeviceIoError::Eof),
            Ok(n) => n,
            Err(DeviceIoError::Interrupted) | Err(DeviceIoError::WouldBlock) => return Ok(false),
            Err(err) => return Err(err),
        };
        let packet = match self.reassembler.push_chunk(&rx[..n]) {
            Ok(Some(complete)) => complete,
            Ok(None) => return Ok(false),
            Err(err) => {
                self.sink.on_wire_error(err);
                return Ok(false);
            }
        };
        let request = match Request::parse(&packet) {
            Ok(req) => req,
            Err(err) => {
                self.sink.on_wire_error(err);
                if let Some((header, opcode)) = parse_reply_header(&packet) {
                    let mut tx = [0u8; MAX_RECORD_BYTES];
                    let code = FS_PARAM_ERROR.to_le_bytes();
                    if let Ok(tx_len) = encode_response_raw(header, opcode, &[&code], &mut tx) {
                        let _ = device.write_packet(&tx[..tx_len])?;
                    }
                }
                return Ok(false);
            }
        };
        let mut tx = [0u8; MAX_RECORD_BYTES];
        let tx_len = match self.handle_request(&request, &mut tx) {
            Ok(len) => len,
            Err(err) => {
                self.sink.on_wire_error(err);
                return Ok(false);
            }
        };
        let written = device.write_packet(&tx[..tx_len])?;
        Ok(written == tx_len)
    }

    pub fn run_until(
        &mut self,
        device: &mut dyn RpcDevice,
        mut should_stop: impl FnMut() -> bool,
    ) -> Result<usize, DeviceIoError> {
        let mut handled = 0usize;
        while !should_stop() {
            match self.step(device) {
                Ok(true) => handled += 1,
                Ok(false) => {}
                Err(DeviceIoError::Eof) => break,
                Err(err) => return Err(err),
            }
        }
        Ok(handled)
    }
}
