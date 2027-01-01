// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fs::{self, OpenOptions};
use std::io::{Read, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

use crate::abi::{
    TeecUuid, TEE_ERROR_BAD_PARAMETERS, TEE_ERROR_GENERIC, TEE_ERROR_ITEM_NOT_FOUND,
    TEE_ERROR_NOT_SUPPORTED, TEE_ERROR_SHORT_BUFFER, TEE_SUCCESS,
};

pub const TEE_ERROR_BAD_FORMAT: u32 = 0xFFFF_0005;
const JSON_MAX_DEPTH: usize = 20;

static TMP_SEQ: AtomicU64 = AtomicU64::new(0);

#[cfg(target_os = "macos")]
const TA_OPEN_FLAGS: i32 = 0x0100 | 0x0100_0000;
#[cfg(all(
    not(target_os = "macos"),
    any(target_arch = "aarch64", target_arch = "arm")
))]
const TA_OPEN_FLAGS: i32 = 0o010_0000 | 0o200_0000;
#[cfg(all(
    not(target_os = "macos"),
    not(any(target_arch = "aarch64", target_arch = "arm"))
))]
const TA_OPEN_FLAGS: i32 = 0o040_0000 | 0o200_0000;

fn read_regular_nofollow(path: &Path) -> std::io::Result<Vec<u8>> {
    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(TA_OPEN_FLAGS)
        .open(path)?;
    let mut out = Vec::new();
    file.read_to_end(&mut out)?;
    Ok(out)
}

#[derive(Clone, Debug)]
pub struct TaStore {
    systapath: PathBuf,
    sptapath: Option<PathBuf>,
}

impl TaStore {
    pub fn new(systapath: PathBuf, sptapath: Option<PathBuf>) -> Self {
        Self {
            systapath,
            sptapath,
        }
    }

    pub fn sptapath(&self) -> Option<&Path> {
        self.sptapath.as_deref()
    }

    pub fn systapath(&self) -> &Path {
        &self.systapath
    }

    pub fn load_ta(&self, uuid: &TeecUuid) -> Result<Vec<u8>, u32> {
        let filename = uuid.ta_filename();
        if let Some(sp) = &self.sptapath {
            let candidate = sp.join(&filename);
            if let Ok(bytes) = read_regular_nofollow(&candidate) {
                return Ok(bytes);
            }
        }
        let sys_candidate = self.systapath.join(&filename);
        read_regular_nofollow(&sys_candidate).map_err(|_| TEE_ERROR_ITEM_NOT_FOUND)
    }

    pub fn delete_ta(&self, raw_uuid: &[u8]) -> u32 {
        let sp = match &self.sptapath {
            Some(p) => p,
            None => return u32::MAX,
        };
        if raw_uuid.len() != 16 {
            return u32::MAX;
        }
        let uuid = match TeecUuid::from_le_bytes(raw_uuid) {
            Some(u) => u,
            None => return u32::MAX,
        };
        let path = sp.join(uuid.ta_filename());
        if fs::remove_file(&path).is_ok() {
            TEE_SUCCESS
        } else {
            u32::MAX
        }
    }

    pub fn install_sys_ta(&self, buf: &[u8]) -> u32 {
        let sp = match &self.sptapath {
            Some(p) => p,
            None => return TEE_ERROR_NOT_SUPPORTED,
        };
        if buf.len() <= 20 {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let uuid = match TeecUuid::from_le_bytes(&buf[0..16]) {
            Some(u) => u,
            None => return TEE_ERROR_BAD_PARAMETERS,
        };
        let ta_size = u32::from_le_bytes([buf[16], buf[17], buf[18], buf[19]]) as usize;
        if ta_size.checked_add(20) != Some(buf.len()) {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        let path = sp.join(uuid.ta_filename());
        let mut file = match OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .custom_flags(TA_OPEN_FLAGS)
            .open(&path)
        {
            Ok(f) => f,
            Err(_) => return TEE_ERROR_ITEM_NOT_FOUND,
        };
        if file.write_all(&buf[20..]).is_err() || file.sync_all().is_err() {
            drop(file);
            let _ = fs::remove_file(&path);
            return TEE_ERROR_GENERIC;
        }
        TEE_SUCCESS
    }

    pub fn apply_install_ta_response(&self, out_buf: &mut [u8], out_len: usize) -> u32 {
        if out_len > out_buf.len() || out_len < 12 {
            write_u32_le(out_buf, TEE_ERROR_BAD_FORMAT);
            return TEE_ERROR_BAD_FORMAT;
        }
        let tee_res = u32::from_le_bytes([out_buf[0], out_buf[1], out_buf[2], out_buf[3]]);
        if tee_res != TEE_SUCCESS {
            return tee_res;
        }
        let resp_msg_len =
            u32::from_le_bytes([out_buf[4], out_buf[5], out_buf[6], out_buf[7]]) as usize;
        if out_len - 12 < resp_msg_len {
            write_u32_le(out_buf, TEE_ERROR_BAD_FORMAT);
            return TEE_ERROR_BAD_FORMAT;
        }
        let ta_len_off = 8 + resp_msg_len;
        let ta_bin_len = u32::from_le_bytes([
            out_buf[ta_len_off],
            out_buf[ta_len_off + 1],
            out_buf[ta_len_off + 2],
            out_buf[ta_len_off + 3],
        ]) as usize;
        if out_len - 12 - resp_msg_len < ta_bin_len {
            write_u32_le(out_buf, TEE_ERROR_BAD_FORMAT);
            return TEE_ERROR_BAD_FORMAT;
        }
        let json_str = match std::str::from_utf8(&out_buf[8..8 + resp_msg_len]) {
            Ok(s) => s,
            Err(_) => {
                write_u32_le(out_buf, TEE_ERROR_BAD_FORMAT);
                return TEE_ERROR_BAD_FORMAT;
            }
        };
        let decoded = match decode_install_response(json_str) {
            Some(d) => d,
            None => {
                write_u32_le(out_buf, TEE_ERROR_BAD_FORMAT);
                return TEE_ERROR_BAD_FORMAT;
            }
        };
        if decoded.status != "pass" {
            write_u32_le(out_buf, TEE_ERROR_GENERIC);
            return TEE_ERROR_GENERIC;
        }
        let filename = match format_taid_filename(&decoded.taid) {
            Some(f) => f,
            None => {
                write_u32_le(out_buf, TEE_ERROR_SHORT_BUFFER);
                return TEE_ERROR_SHORT_BUFFER;
            }
        };
        let sp = match &self.sptapath {
            Some(p) => p,
            None => {
                write_u32_le(out_buf, TEE_ERROR_GENERIC);
                return TEE_ERROR_GENERIC;
            }
        };
        let path = sp.join(&filename);
        let seq = TMP_SEQ.fetch_add(1, Ordering::Relaxed);
        let tmp_path = sp.join(format!(".{filename}.tmp.{}.{seq}", std::process::id()));
        let ta_bin_off = 12 + resp_msg_len;
        let ta_bin = &out_buf[ta_bin_off..ta_bin_off + ta_bin_len];
        let mut file = match OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .custom_flags(TA_OPEN_FLAGS)
            .open(&tmp_path)
        {
            Ok(f) => f,
            Err(_) => {
                write_u32_le(out_buf, TEE_ERROR_GENERIC);
                return TEE_ERROR_GENERIC;
            }
        };
        if file.write_all(ta_bin).is_err() || file.sync_all().is_err() {
            drop(file);
            let _ = fs::remove_file(&tmp_path);
            write_u32_le(out_buf, TEE_ERROR_GENERIC);
            return TEE_ERROR_GENERIC;
        }
        drop(file);
        if fs::rename(&tmp_path, &path).is_err() {
            let _ = fs::remove_file(&tmp_path);
            write_u32_le(out_buf, TEE_ERROR_GENERIC);
            return TEE_ERROR_GENERIC;
        }
        TEE_SUCCESS
    }
}

fn write_u32_le(dst: &mut [u8], val: u32) {
    if dst.len() >= 4 {
        dst[0..4].copy_from_slice(&val.to_le_bytes());
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DecodedInstallResponse {
    pub taid: String,
    pub status: String,
}

pub fn format_taid_filename(taid: &str) -> Option<String> {
    if taid.len() != 32 || !taid.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    let lower = taid.to_ascii_lowercase();
    Some(format!(
        "{}-{}-{}-{}.ta",
        &lower[0..8],
        &lower[8..12],
        &lower[12..16],
        &lower[16..32],
    ))
}

pub fn decode_install_response(resp_json: &str) -> Option<DecodedInstallResponse> {
    let root = parse_json(resp_json)?;
    let outer = root
        .get_object("InstallTAResponse")
        .or_else(|| root.get_object("UpdateTAResponse"))?;
    let payload_b64 = outer.get_str("payload")?;
    let payload_bytes = base64url_decode(payload_b64)?;
    let payload_str = std::str::from_utf8(&payload_bytes).ok()?;
    let inner_root = parse_json(payload_str)?;
    let tbs = inner_root
        .get_object("InstallTATBSResponse")
        .or_else(|| inner_root.get_object("UpdateTATBSResponse"))?;
    let taid = tbs.get_str("taid")?.to_string();
    let status = tbs.get_str("status")?.to_string();
    Some(DecodedInstallResponse { taid, status })
}

pub fn base64url_decode(input: &str) -> Option<Vec<u8>> {
    let mut vals: Vec<u8> = Vec::with_capacity(input.len());
    let mut pad_count = 0usize;
    for b in input.bytes() {
        if b.is_ascii_whitespace() {
            continue;
        }
        if b == b'=' {
            pad_count += 1;
            if pad_count > 2 {
                return None;
            }
            continue;
        }
        if pad_count > 0 {
            return None;
        }
        let v = match b {
            b'A'..=b'Z' => b - b'A',
            b'a'..=b'z' => b - b'a' + 26,
            b'0'..=b'9' => b - b'0' + 52,
            b'+' | b'-' => 62,
            b'/' | b'_' => 63,
            _ => return None,
        };
        vals.push(v);
    }
    if vals.len() % 4 == 1 {
        return None;
    }
    if pad_count > 0 && ((vals.len() + pad_count) & 3) != 0 {
        return None;
    }
    let mut out = Vec::with_capacity((vals.len() * 3) / 4);
    let mut i = 0usize;
    while i + 4 <= vals.len() {
        let a = vals[i];
        let b = vals[i + 1];
        let c = vals[i + 2];
        let d = vals[i + 3];
        out.push((a << 2) | (b >> 4));
        out.push((b << 4) | (c >> 2));
        out.push((c << 6) | d);
        i += 4;
    }
    match vals.len() - i {
        0 => {}
        2 => {
            let a = vals[i];
            let b = vals[i + 1];
            out.push((a << 2) | (b >> 4));
        }
        3 => {
            let a = vals[i];
            let b = vals[i + 1];
            let c = vals[i + 2];
            out.push((a << 2) | (b >> 4));
            out.push((b << 4) | (c >> 2));
        }
        _ => return None,
    }
    Some(out)
}

#[derive(Debug, PartialEq)]
enum JsonVal {
    Null,
    Bool(bool),
    Number,
    Str(String),
    Array(Vec<JsonVal>),
    Object(Vec<(String, JsonVal)>),
}

impl JsonVal {
    fn get_object(&self, key: &str) -> Option<&JsonVal> {
        match self {
            JsonVal::Object(entries) => entries.iter().find_map(|(k, v)| {
                if k == key && matches!(v, JsonVal::Object(_)) {
                    Some(v)
                } else {
                    None
                }
            }),
            _ => None,
        }
    }

    fn get_str(&self, key: &str) -> Option<&str> {
        match self {
            JsonVal::Object(entries) => entries.iter().find_map(|(k, v)| {
                if k == key {
                    if let JsonVal::Str(s) = v {
                        return Some(s.as_str());
                    }
                }
                None
            }),
            _ => None,
        }
    }
}

struct JsonParser<'a> {
    bytes: &'a [u8],
    pos: usize,
}

impl<'a> JsonParser<'a> {
    fn new(text: &'a str) -> Self {
        Self {
            bytes: text.as_bytes(),
            pos: 0,
        }
    }

    fn skip_ws(&mut self) {
        while self.pos < self.bytes.len() && self.bytes[self.pos].is_ascii_whitespace() {
            self.pos += 1;
        }
    }

    fn peek(&self) -> Option<u8> {
        self.bytes.get(self.pos).copied()
    }

    fn parse_val(&mut self, depth: usize) -> Option<JsonVal> {
        if depth >= JSON_MAX_DEPTH {
            return None;
        }
        self.skip_ws();
        match self.peek()? {
            b'"' => self.parse_string().map(JsonVal::Str),
            b'{' => self.parse_object(depth + 1),
            b'[' => self.parse_array(depth + 1),
            b't' => self.parse_lit(b"true", JsonVal::Bool(true)),
            b'f' => self.parse_lit(b"false", JsonVal::Bool(false)),
            b'n' => self.parse_lit(b"null", JsonVal::Null),
            b'-' | b'0'..=b'9' => self.parse_number(),
            _ => None,
        }
    }

    fn parse_lit(&mut self, lit: &[u8], val: JsonVal) -> Option<JsonVal> {
        if self.bytes.get(self.pos..self.pos + lit.len()) == Some(lit) {
            self.pos += lit.len();
            Some(val)
        } else {
            None
        }
    }

    fn parse_number(&mut self) -> Option<JsonVal> {
        let start = self.pos;
        if self.peek() == Some(b'-') {
            self.pos += 1;
        }
        match self.peek()? {
            b'0' => {
                self.pos += 1;
            }
            b'1'..=b'9' => {
                while self.peek().is_some_and(|b| b.is_ascii_digit()) {
                    self.pos += 1;
                }
            }
            _ => return None,
        }
        if self.peek() == Some(b'.') {
            self.pos += 1;
            if !self.peek().is_some_and(|b| b.is_ascii_digit()) {
                return None;
            }
            while self.peek().is_some_and(|b| b.is_ascii_digit()) {
                self.pos += 1;
            }
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            self.pos += 1;
            if matches!(self.peek(), Some(b'+' | b'-')) {
                self.pos += 1;
            }
            if !self.peek().is_some_and(|b| b.is_ascii_digit()) {
                return None;
            }
            while self.peek().is_some_and(|b| b.is_ascii_digit()) {
                self.pos += 1;
            }
        }
        if self.pos > start {
            Some(JsonVal::Number)
        } else {
            None
        }
    }

    fn parse_hex4(&mut self) -> Option<u16> {
        let slice = self.bytes.get(self.pos..self.pos + 4)?;
        let s = std::str::from_utf8(slice).ok()?;
        let val = u16::from_str_radix(s, 16).ok()?;
        self.pos += 4;
        Some(val)
    }

    fn parse_string(&mut self) -> Option<String> {
        if self.peek() != Some(b'"') {
            return None;
        }
        self.pos += 1;
        let mut out = String::new();
        while self.pos < self.bytes.len() {
            let b = self.bytes[self.pos];
            self.pos += 1;
            match b {
                b'"' => return Some(out),
                b'\\' => {
                    let esc = *self.bytes.get(self.pos)?;
                    self.pos += 1;
                    match esc {
                        b'"' => out.push('"'),
                        b'\\' => out.push('\\'),
                        b'/' => out.push('/'),
                        b'b' => out.push('\u{0008}'),
                        b'f' => out.push('\u{000C}'),
                        b'n' => out.push('\n'),
                        b'r' => out.push('\r'),
                        b't' => out.push('\t'),
                        b'u' => {
                            let code = self.parse_hex4()?;
                            if (0xD800..=0xDBFF).contains(&code) {
                                if self.bytes.get(self.pos..self.pos + 2) != Some(b"\\u") {
                                    return None;
                                }
                                self.pos += 2;
                                let low = self.parse_hex4()?;
                                if !(0xDC00..=0xDFFF).contains(&low) {
                                    return None;
                                }
                                let cp = 0x10000
                                    + (((u32::from(code) - 0xD800) << 10)
                                        | (u32::from(low) - 0xDC00));
                                out.push(char::from_u32(cp)?);
                            } else if (0xDC00..=0xDFFF).contains(&code) {
                                return None;
                            } else {
                                out.push(char::from_u32(u32::from(code))?);
                            }
                        }
                        _ => return None,
                    }
                }
                0x00..=0x1F => return None,
                _ => {
                    let start = self.pos - 1;
                    let ch_len = utf8_char_len(b)?;
                    let slice = self.bytes.get(start..start + ch_len)?;
                    let s = std::str::from_utf8(slice).ok()?;
                    out.push_str(s);
                    self.pos = start + ch_len;
                }
            }
        }
        None
    }

    fn parse_array(&mut self, depth: usize) -> Option<JsonVal> {
        self.pos += 1;
        let mut items = Vec::new();
        self.skip_ws();
        if self.peek() == Some(b']') {
            self.pos += 1;
            return Some(JsonVal::Array(items));
        }
        loop {
            items.push(self.parse_val(depth)?);
            self.skip_ws();
            match self.peek()? {
                b',' => {
                    self.pos += 1;
                }
                b']' => {
                    self.pos += 1;
                    return Some(JsonVal::Array(items));
                }
                _ => return None,
            }
        }
    }

    fn parse_object(&mut self, depth: usize) -> Option<JsonVal> {
        self.pos += 1;
        let mut entries = Vec::new();
        self.skip_ws();
        if self.peek() == Some(b'}') {
            self.pos += 1;
            return Some(JsonVal::Object(entries));
        }
        loop {
            self.skip_ws();
            let key = self.parse_string()?;
            self.skip_ws();
            if self.peek() != Some(b':') {
                return None;
            }
            self.pos += 1;
            let val = self.parse_val(depth)?;
            entries.push((key, val));
            self.skip_ws();
            match self.peek()? {
                b',' => {
                    self.pos += 1;
                }
                b'}' => {
                    self.pos += 1;
                    return Some(JsonVal::Object(entries));
                }
                _ => return None,
            }
        }
    }
}

fn utf8_char_len(first: u8) -> Option<usize> {
    if first < 0x80 {
        Some(1)
    } else if (first & 0xE0) == 0xC0 {
        Some(2)
    } else if (first & 0xF0) == 0xE0 {
        Some(3)
    } else if (first & 0xF8) == 0xF0 {
        Some(4)
    } else {
        None
    }
}

fn parse_json(text: &str) -> Option<JsonVal> {
    let mut p = JsonParser::new(text);
    let val = p.parse_val(0)?;
    p.skip_ws();
    if p.pos == p.bytes.len() {
        Some(val)
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static COUNTER: AtomicUsize = AtomicUsize::new(0);

    fn temp_ta_dirs() -> (PathBuf, PathBuf, PathBuf) {
        let id = COUNTER.fetch_add(1, Ordering::Relaxed);
        let base = std::env::temp_dir().join(format!(
            "mindone_teed_ta_{}_{}",
            std::process::id(),
            id
        ));
        let _ = fs::remove_dir_all(&base);
        let sys = base.join("sys");
        let sp = base.join("sp");
        fs::create_dir_all(&sys).unwrap();
        fs::create_dir_all(&sp).unwrap();
        (base, sys, sp)
    }

    fn base64url_encode(input: &[u8]) -> String {
        const TABLE: &[u8; 64] =
            b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        let mut out = String::new();
        let mut i = 0;
        while i + 3 <= input.len() {
            let n = (u32::from(input[i]) << 16)
                | (u32::from(input[i + 1]) << 8)
                | u32::from(input[i + 2]);
            out.push(TABLE[((n >> 18) & 63) as usize] as char);
            out.push(TABLE[((n >> 12) & 63) as usize] as char);
            out.push(TABLE[((n >> 6) & 63) as usize] as char);
            out.push(TABLE[(n & 63) as usize] as char);
            i += 3;
        }
        match input.len() - i {
            1 => {
                let n = u32::from(input[i]) << 16;
                out.push(TABLE[((n >> 18) & 63) as usize] as char);
                out.push(TABLE[((n >> 12) & 63) as usize] as char);
            }
            2 => {
                let n = (u32::from(input[i]) << 16) | (u32::from(input[i + 1]) << 8);
                out.push(TABLE[((n >> 18) & 63) as usize] as char);
                out.push(TABLE[((n >> 12) & 63) as usize] as char);
                out.push(TABLE[((n >> 6) & 63) as usize] as char);
            }
            _ => {}
        }
        out
    }

    #[test]
    fn load_prefers_sp_over_sys_and_install_delete_sys_ta() {
        let (base, sys, sp) = temp_ta_dirs();
        let store = TaStore::new(sys.clone(), Some(sp.clone()));
        let uuid = TeecUuid::from_dashed_str("02662e8e-e126-11e5-b86d9a79f06e9478").unwrap();

        assert_eq!(store.load_ta(&uuid), Err(TEE_ERROR_ITEM_NOT_FOUND));

        fs::write(sys.join(uuid.ta_filename()), b"SYS_TA_DATA").unwrap();
        assert_eq!(store.load_ta(&uuid).unwrap(), b"SYS_TA_DATA");

        let mut install_buf = Vec::new();
        install_buf.extend_from_slice(&uuid.to_le_bytes());
        let sp_bytes = b"SP_OVERRIDE_TA_DATA";
        install_buf.extend_from_slice(&(sp_bytes.len() as u32).to_le_bytes());
        install_buf.extend_from_slice(sp_bytes);
        assert_eq!(store.install_sys_ta(&install_buf), TEE_SUCCESS);
        assert_eq!(store.load_ta(&uuid).unwrap(), sp_bytes);

        assert_eq!(store.install_sys_ta(&install_buf), TEE_ERROR_ITEM_NOT_FOUND);
        assert_eq!(store.delete_ta(&uuid.to_le_bytes()), TEE_SUCCESS);
        assert_eq!(store.load_ta(&uuid).unwrap(), b"SYS_TA_DATA");

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn decode_and_apply_install_and_update_ta_responses() {
        let (base, sys, sp) = temp_ta_dirs();
        let store = TaStore::new(sys, Some(sp.clone()));

        let inner = r#"{"InstallTATBSResponse":{"taid":"9ef777817bd54e39965f20f6f211f400","status":"pass"}}"#;
        let payload = base64url_encode(inner.as_bytes());
        let outer = format!(r#"{{"InstallTAResponse":{{"payload":"{payload}"}}}}"#);
        let ta_bin = b"OTSH_SIGNED_TA_PAYLOAD";

        let mut buf = Vec::new();
        buf.extend_from_slice(&TEE_SUCCESS.to_le_bytes());
        buf.extend_from_slice(&(outer.len() as u32).to_le_bytes());
        buf.extend_from_slice(outer.as_bytes());
        buf.extend_from_slice(&(ta_bin.len() as u32).to_le_bytes());
        buf.extend_from_slice(ta_bin);
        let len = buf.len();
        assert_eq!(store.apply_install_ta_response(&mut buf, len), TEE_SUCCESS);
        assert_eq!(
            fs::read(sp.join("9ef77781-7bd5-4e39-965f20f6f211f400.ta")).unwrap(),
            ta_bin
        );

        let inner_upd = r#"{"UpdateTATBSResponse":{"taid":"9ef777817bd54e39965f20f6f211f400","status":"pass"}}"#;
        let payload_upd = base64url_encode(inner_upd.as_bytes());
        let outer_upd = format!(r#"{{"UpdateTAResponse":{{"payload":"{payload_upd}"}}}}"#);
        let ta_bin_v2 = b"OTSH_UPDATED_V2";
        let mut buf2 = Vec::new();
        buf2.extend_from_slice(&TEE_SUCCESS.to_le_bytes());
        buf2.extend_from_slice(&(outer_upd.len() as u32).to_le_bytes());
        buf2.extend_from_slice(outer_upd.as_bytes());
        buf2.extend_from_slice(&(ta_bin_v2.len() as u32).to_le_bytes());
        buf2.extend_from_slice(ta_bin_v2);
        let len2 = buf2.len();
        assert_eq!(store.apply_install_ta_response(&mut buf2, len2), TEE_SUCCESS);
        assert_eq!(
            fs::read(sp.join("9ef77781-7bd5-4e39-965f20f6f211f400.ta")).unwrap(),
            ta_bin_v2
        );

        let inner_fail = r#"{"InstallTATBSResponse":{"taid":"9ef777817bd54e39965f20f6f211f400","status":"deny"}}"#;
        let payload_fail = base64url_encode(inner_fail.as_bytes());
        let outer_fail = format!(r#"{{"InstallTAResponse":{{"payload":"{payload_fail}"}}}}"#);
        let mut buf3 = Vec::new();
        buf3.extend_from_slice(&TEE_SUCCESS.to_le_bytes());
        buf3.extend_from_slice(&(outer_fail.len() as u32).to_le_bytes());
        buf3.extend_from_slice(outer_fail.as_bytes());
        buf3.extend_from_slice(&4u32.to_le_bytes());
        buf3.extend_from_slice(b"FAIL");
        let len3 = buf3.len();
        assert_eq!(
            store.apply_install_ta_response(&mut buf3, len3),
            TEE_ERROR_GENERIC
        );
        assert_eq!(
            u32::from_le_bytes([buf3[0], buf3[1], buf3[2], buf3[3]]),
            TEE_ERROR_GENERIC
        );

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn truncated_install_ta_response_writes_bad_format_and_hardens_taid_b64() {
        let (base, sys, sp) = temp_ta_dirs();
        let store = TaStore::new(sys, Some(sp));

        let mut short_buf = [0u8; 16];
        assert_eq!(
            store.apply_install_ta_response(&mut short_buf, 8),
            TEE_ERROR_BAD_FORMAT
        );
        assert_eq!(
            u32::from_le_bytes([short_buf[0], short_buf[1], short_buf[2], short_buf[3]]),
            TEE_ERROR_BAD_FORMAT
        );

        let mut oob_buf = [0u8; 16];
        assert_eq!(
            store.apply_install_ta_response(&mut oob_buf, 32),
            TEE_ERROR_BAD_FORMAT
        );
        assert_eq!(
            u32::from_le_bytes([oob_buf[0], oob_buf[1], oob_buf[2], oob_buf[3]]),
            TEE_ERROR_BAD_FORMAT
        );

        let mut tiny_buf = [0u8; 2];
        assert_eq!(
            store.apply_install_ta_response(&mut tiny_buf, 2),
            TEE_ERROR_BAD_FORMAT
        );

        assert_eq!(
            format_taid_filename("9EF777817BD54E39965F20F6F211F400").as_deref(),
            Some("9ef77781-7bd5-4e39-965f20f6f211f400.ta")
        );

        assert_eq!(base64url_decode("SGVsbG8=").as_deref(), Some(b"Hello".as_slice()));
        assert_eq!(base64url_decode("SGVsbG8").as_deref(), Some(b"Hello".as_slice()));
        assert_eq!(base64url_decode("SGVs=bG8"), None);
        assert_eq!(base64url_decode("SGVsbG8==="), None);
        assert_eq!(base64url_decode("SGVsbG8=="), None);

        let _ = fs::remove_dir_all(&base);
    }
}
