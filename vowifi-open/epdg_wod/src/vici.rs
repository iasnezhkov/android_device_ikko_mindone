// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::VecDeque;
use std::fmt;
use std::io::{self, Read, Write};
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::time::Duration;

pub const DEFAULT_VICI_SOCKET: &str = "/data/vendor/ipsec/charon.vici";
pub const MAX_VICI_PACKET_SIZE: usize = 1024 * 1024;
pub const MAX_VICI_DEPTH: usize = 32;
pub const MAX_QUEUED_VICI_EVENTS: usize = 256;

pub const VICI_PKT_CMD_REQUEST: u8 = 0;
pub const VICI_PKT_CMD_RESPONSE: u8 = 1;
pub const VICI_PKT_CMD_UNKNOWN: u8 = 2;
pub const VICI_PKT_EVENT_REGISTER: u8 = 3;
pub const VICI_PKT_EVENT_UNREGISTER: u8 = 4;
pub const VICI_PKT_EVENT_CONFIRM: u8 = 5;
pub const VICI_PKT_EVENT_UNKNOWN: u8 = 6;
pub const VICI_PKT_EVENT: u8 = 7;

pub const VICI_ELEM_SECTION_START: u8 = 1;
pub const VICI_ELEM_SECTION_END: u8 = 2;
pub const VICI_ELEM_KEY_VALUE: u8 = 3;
pub const VICI_ELEM_LIST_START: u8 = 4;
pub const VICI_ELEM_LIST_ITEM: u8 = 5;
pub const VICI_ELEM_LIST_END: u8 = 6;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ViciEntry {
    KeyValue(String, Vec<u8>),
    List(String, Vec<Vec<u8>>),
    Section(String, ViciSection),
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct ViciSection {
    pub entries: Vec<ViciEntry>,
}

impl ViciSection {
    pub fn new() -> Self {
        Self {
            entries: Vec::new(),
        }
    }

    pub fn kv_str(mut self, key: impl Into<String>, val: impl Into<String>) -> Self {
        self.entries
            .push(ViciEntry::KeyValue(key.into(), val.into().into_bytes()));
        self
    }

    pub fn kv_bytes(mut self, key: impl Into<String>, val: Vec<u8>) -> Self {
        self.entries.push(ViciEntry::KeyValue(key.into(), val));
        self
    }

    pub fn list_str(mut self, key: impl Into<String>, items: &[&str]) -> Self {
        let vec = items.iter().map(|s| s.as_bytes().to_vec()).collect();
        self.entries.push(ViciEntry::List(key.into(), vec));
        self
    }

    pub fn list_strings(mut self, key: impl Into<String>, items: Vec<String>) -> Self {
        let vec = items.into_iter().map(String::into_bytes).collect();
        self.entries.push(ViciEntry::List(key.into(), vec));
        self
    }

    pub fn section(mut self, name: impl Into<String>, sec: ViciSection) -> Self {
        self.entries.push(ViciEntry::Section(name.into(), sec));
        self
    }

    pub fn get_bytes(&self, key: &str) -> Option<&[u8]> {
        for entry in &self.entries {
            if let ViciEntry::KeyValue(k, v) = entry {
                if k == key {
                    return Some(v.as_slice());
                }
            }
        }
        None
    }

    pub fn get_str(&self, key: &str) -> Option<&str> {
        self.get_bytes(key).and_then(|b| std::str::from_utf8(b).ok())
    }

    pub fn get_list_str(&self, key: &str) -> Vec<String> {
        for entry in &self.entries {
            if let ViciEntry::List(k, items) = entry {
                if k == key {
                    return items
                        .iter()
                        .filter_map(|b| std::str::from_utf8(b).ok().map(str::to_string))
                        .collect();
                }
            }
        }
        Vec::new()
    }

    pub fn get_section(&self, name: &str) -> Option<&ViciSection> {
        for entry in &self.entries {
            if let ViciEntry::Section(n, s) = entry {
                if n == name {
                    return Some(s);
                }
            }
        }
        None
    }

    pub fn sections(&self) -> impl Iterator<Item = (&str, &ViciSection)> {
        self.entries.iter().filter_map(|e| match e {
            ViciEntry::Section(name, sec) => Some((name.as_str(), sec)),
            _ => None,
        })
    }

    pub fn encode(&self) -> Result<Vec<u8>, ViciError> {
        let mut out = Vec::new();
        encode_section_entries(&self.entries, &mut out, 0)?;
        Ok(out)
    }

    pub fn decode(data: &[u8]) -> Result<Self, ViciError> {
        let mut pos = 0usize;
        let sec = decode_section_entries(data, &mut pos, false, 0)?;
        if pos != data.len() {
            return Err(ViciError::TrailingBytes(data.len() - pos));
        }
        Ok(sec)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ViciPacket {
    CmdRequest { name: String, msg: ViciSection },
    CmdResponse { msg: ViciSection },
    CmdUnknown,
    EventRegister { name: String },
    EventUnregister { name: String },
    EventConfirm,
    EventUnknown,
    Event { name: String, msg: ViciSection },
}

impl ViciPacket {
    pub fn encode_framed(&self) -> Result<Vec<u8>, ViciError> {
        let body = self.encode_body()?;
        if body.len() > MAX_VICI_PACKET_SIZE {
            return Err(ViciError::PacketTooLarge(body.len()));
        }
        let mut framed = Vec::with_capacity(4 + body.len());
        framed.extend_from_slice(&(body.len() as u32).to_be_bytes());
        framed.extend_from_slice(&body);
        Ok(framed)
    }

    pub fn encode_body(&self) -> Result<Vec<u8>, ViciError> {
        let mut out = Vec::new();
        match self {
            Self::CmdRequest { name, msg } => {
                out.push(VICI_PKT_CMD_REQUEST);
                encode_name(name, &mut out)?;
                out.extend_from_slice(&msg.encode()?);
            }
            Self::CmdResponse { msg } => {
                out.push(VICI_PKT_CMD_RESPONSE);
                out.extend_from_slice(&msg.encode()?);
            }
            Self::CmdUnknown => out.push(VICI_PKT_CMD_UNKNOWN),
            Self::EventRegister { name } => {
                out.push(VICI_PKT_EVENT_REGISTER);
                encode_name(name, &mut out)?;
            }
            Self::EventUnregister { name } => {
                out.push(VICI_PKT_EVENT_UNREGISTER);
                encode_name(name, &mut out)?;
            }
            Self::EventConfirm => out.push(VICI_PKT_EVENT_CONFIRM),
            Self::EventUnknown => out.push(VICI_PKT_EVENT_UNKNOWN),
            Self::Event { name, msg } => {
                out.push(VICI_PKT_EVENT);
                encode_name(name, &mut out)?;
                out.extend_from_slice(&msg.encode()?);
            }
        }
        Ok(out)
    }

    pub fn decode_body(body: &[u8]) -> Result<Self, ViciError> {
        if body.is_empty() {
            return Err(ViciError::Truncated);
        }
        let pkt_type = body[0];
        let mut pos = 1usize;
        match pkt_type {
            VICI_PKT_CMD_REQUEST => {
                let name = decode_name(body, &mut pos)?;
                let msg = ViciSection::decode(&body[pos..])?;
                Ok(Self::CmdRequest { name, msg })
            }
            VICI_PKT_CMD_RESPONSE => {
                let msg = ViciSection::decode(&body[pos..])?;
                Ok(Self::CmdResponse { msg })
            }
            VICI_PKT_CMD_UNKNOWN => {
                if pos != body.len() {
                    return Err(ViciError::TrailingBytes(body.len() - pos));
                }
                Ok(Self::CmdUnknown)
            }
            VICI_PKT_EVENT_REGISTER => {
                let name = decode_name(body, &mut pos)?;
                if pos != body.len() {
                    return Err(ViciError::TrailingBytes(body.len() - pos));
                }
                Ok(Self::EventRegister { name })
            }
            VICI_PKT_EVENT_UNREGISTER => {
                let name = decode_name(body, &mut pos)?;
                if pos != body.len() {
                    return Err(ViciError::TrailingBytes(body.len() - pos));
                }
                Ok(Self::EventUnregister { name })
            }
            VICI_PKT_EVENT_CONFIRM => {
                if pos != body.len() {
                    return Err(ViciError::TrailingBytes(body.len() - pos));
                }
                Ok(Self::EventConfirm)
            }
            VICI_PKT_EVENT_UNKNOWN => {
                if pos != body.len() {
                    return Err(ViciError::TrailingBytes(body.len() - pos));
                }
                Ok(Self::EventUnknown)
            }
            VICI_PKT_EVENT => {
                let name = decode_name(body, &mut pos)?;
                let msg = ViciSection::decode(&body[pos..])?;
                Ok(Self::Event { name, msg })
            }
            other => Err(ViciError::UnknownPacketType(other)),
        }
    }

    pub fn read_from<R: Read>(reader: &mut R) -> Result<Self, ViciError> {
        let mut len_buf = [0u8; 4];
        read_exact_eintr(reader, &mut len_buf)?;
        let len = u32::from_be_bytes(len_buf) as usize;
        if len == 0 || len > MAX_VICI_PACKET_SIZE {
            return Err(ViciError::PacketTooLarge(len));
        }
        let mut body = vec![0u8; len];
        read_exact_eintr(reader, &mut body)?;
        Self::decode_body(&body)
    }

    pub fn write_to<W: Write>(&self, writer: &mut W) -> Result<(), ViciError> {
        let framed = self.encode_framed()?;
        write_all_eintr(writer, &framed)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EpdgConnConfig {
    pub conn_name: String,
    pub child_name: String,
    pub local_addr: String,
    pub remote_addr: String,
    pub local_id: String,
    pub remote_id: String,
    pub eap_method: String,
    pub vips: Vec<String>,
    pub dpd_delay_sec: u32,
    pub if_id_in: u32,
    pub if_id_out: u32,
    pub ike_proposals: Vec<String>,
    pub esp_proposals: Vec<String>,
    pub mobike: bool,
    pub encap: bool,
}

impl EpdgConnConfig {
    pub fn to_vici_load_conn(&self) -> ViciSection {
        let local_sec = ViciSection::new()
            .kv_str("auth", self.eap_method.clone())
            .kv_str("id", self.local_id.clone())
            .kv_str("eap_id", self.local_id.clone());

        let remote_sec = ViciSection::new()
            .kv_str("auth", "pubkey")
            .kv_str("id", self.remote_id.clone());

        let child_sec = ViciSection::new()
            .list_str("local_ts", &["0.0.0.0/0", "::/0"])
            .list_str("remote_ts", &["0.0.0.0/0", "::/0"])
            .list_strings("esp_proposals", self.esp_proposals.clone())
            .kv_str("dpd_action", "clear")
            .kv_str("start_action", "none")
            .kv_str("if_id_in", self.if_id_in.to_string())
            .kv_str("if_id_out", self.if_id_out.to_string());

        let children_sec = ViciSection::new().section(self.child_name.clone(), child_sec);

        let mut conn_sec = ViciSection::new()
            .kv_str("version", "2")
            .list_strings("local_addrs", vec![self.local_addr.clone()])
            .list_strings("remote_addrs", vec![self.remote_addr.clone()])
            .list_strings("proposals", self.ike_proposals.clone())
            .kv_str("dpd_delay", format!("{}s", self.dpd_delay_sec))
            .kv_str("encap", if self.encap { "yes" } else { "no" })
            .kv_str("mobike", if self.mobike { "yes" } else { "no" })
            .kv_str("if_id_in", self.if_id_in.to_string())
            .kv_str("if_id_out", self.if_id_out.to_string())
            .section("local", local_sec)
            .section("remote", remote_sec)
            .section("children", children_sec);

        if !self.vips.is_empty() {
            conn_sec = conn_sec.list_strings("vips", self.vips.clone());
        }

        ViciSection::new().section(self.conn_name.clone(), conn_sec)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ViciSaEvent {
    IkeUpDown {
        conn_name: String,
        up: bool,
        local_host: String,
        remote_host: String,
        local_vips: Vec<String>,
        pcscf_v4: Vec<String>,
        pcscf_v6: Vec<String>,
        dns_v4: Vec<String>,
        dns_v6: Vec<String>,
    },
    ChildUpDown {
        ike_name: String,
        child_name: String,
        up: bool,
        if_id_in: Option<u32>,
        if_id_out: Option<u32>,
    },
    IkeRekey {
        conn_name: String,
        old_unique_id: String,
        new_unique_id: String,
    },
}

pub fn parse_sa_event(event_name: &str, msg: &ViciSection) -> Option<ViciSaEvent> {
    match event_name {
        "ike-updown" => {
            let up = msg.get_str("up") == Some("yes");
            let (conn_name, ike_sec) = msg.sections().next()?;
            let local_host = ike_sec.get_str("local-host").unwrap_or("").to_string();
            let remote_host = ike_sec.get_str("remote-host").unwrap_or("").to_string();
            let local_vips = ike_sec.get_list_str("local-vips");
            let pcscf_v4 = ike_sec.get_list_str("pcscf-v4");
            let pcscf_v6 = ike_sec.get_list_str("pcscf-v6");
            let dns_v4 = ike_sec.get_list_str("dns-v4");
            let dns_v6 = ike_sec.get_list_str("dns-v6");
            Some(ViciSaEvent::IkeUpDown {
                conn_name: conn_name.to_string(),
                up,
                local_host,
                remote_host,
                local_vips,
                pcscf_v4,
                pcscf_v6,
                dns_v4,
                dns_v6,
            })
        }
        "child-updown" => {
            let up = msg.get_str("up") == Some("yes");
            let (ike_name, ike_sec) = msg.sections().next()?;
            let child_sas = ike_sec.get_section("child-sas")?;
            let (child_name, child_sec) = child_sas.sections().next()?;
            let if_id_in = child_sec.get_str("if-id-in").and_then(parse_vici_hex_u32);
            let if_id_out = child_sec.get_str("if-id-out").and_then(parse_vici_hex_u32);
            Some(ViciSaEvent::ChildUpDown {
                ike_name: ike_name.to_string(),
                child_name: child_name.to_string(),
                up,
                if_id_in,
                if_id_out,
            })
        }
        "ike-rekey" => {
            let (conn_name, rekey_sec) = msg.sections().next()?;
            let old_unique_id = rekey_sec
                .get_section("old")
                .and_then(|s| s.get_str("uniqueid"))
                .unwrap_or("")
                .to_string();
            let new_unique_id = rekey_sec
                .get_section("new")
                .and_then(|s| s.get_str("uniqueid"))
                .unwrap_or("")
                .to_string();
            Some(ViciSaEvent::IkeRekey {
                conn_name: conn_name.to_string(),
                old_unique_id,
                new_unique_id,
            })
        }
        _ => None,
    }
}

pub struct ViciClient<S: Read + Write> {
    stream: S,
    queued_events: VecDeque<(String, ViciSection)>,
}

impl ViciClient<UnixStream> {
    pub fn connect(path: impl AsRef<Path>) -> Result<Self, ViciError> {
        let stream = UnixStream::connect(path).map_err(ViciError::Io)?;
        let _ = stream.set_read_timeout(Some(Duration::from_secs(15)));
        let _ = stream.set_write_timeout(Some(Duration::from_secs(15)));
        Ok(Self::new(stream))
    }

    pub fn set_read_timeout(&self, timeout: Option<Duration>) -> Result<(), ViciError> {
        self.stream.set_read_timeout(timeout).map_err(ViciError::Io)
    }

    pub fn raw_fd(&self) -> libc::c_int {
        use std::os::fd::AsRawFd;
        self.stream.as_raw_fd()
    }

    pub fn try_poll_event(&mut self) -> Result<Option<(String, ViciSection)>, ViciError> {
        use std::os::fd::AsRawFd;
        if let Some(ev) = self.queued_events.pop_front() {
            return Ok(Some(ev));
        }
        let mut pfd = libc::pollfd {
            fd: self.stream.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        let rc = unsafe { libc::poll(&raw mut pfd, 1, 0) };
        if rc < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == io::ErrorKind::Interrupted {
                return Ok(None);
            }
            return Err(ViciError::Io(err));
        }
        if rc == 0 {
            return Ok(None);
        }
        if (pfd.revents & libc::POLLIN) == 0 {
            if (pfd.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL)) != 0 {
                return Err(ViciError::Io(io::Error::new(
                    io::ErrorKind::UnexpectedEof,
                    "vici socket peer closed",
                )));
            }
            return Ok(None);
        }
        match ViciPacket::read_from(&mut self.stream)? {
            ViciPacket::Event { name, msg } => Ok(Some((name, msg))),
            other => Err(ViciError::UnexpectedPacket(format!("{other:?}"))),
        }
    }
}

impl<S: Read + Write> ViciClient<S> {
    pub fn new(stream: S) -> Self {
        Self {
            stream,
            queued_events: VecDeque::new(),
        }
    }

    pub fn pop_queued_event(&mut self) -> Option<(String, ViciSection)> {
        self.queued_events.pop_front()
    }

    fn push_queued_event(&mut self, name: String, msg: ViciSection) {
        if self.queued_events.len() >= MAX_QUEUED_VICI_EVENTS {
            let _ = self.queued_events.pop_front();
        }
        self.queued_events.push_back((name, msg));
    }

    pub fn next_event(&mut self) -> Result<(String, ViciSection), ViciError> {
        if let Some(ev) = self.queued_events.pop_front() {
            return Ok(ev);
        }
        match ViciPacket::read_from(&mut self.stream)? {
            ViciPacket::Event { name, msg } => Ok((name, msg)),
            other => Err(ViciError::UnexpectedPacket(format!("{other:?}"))),
        }
    }

    pub fn register_event(&mut self, name: &str) -> Result<(), ViciError> {
        ViciPacket::EventRegister {
            name: name.to_string(),
        }
        .write_to(&mut self.stream)?;

        loop {
            match ViciPacket::read_from(&mut self.stream)? {
                ViciPacket::EventConfirm => return Ok(()),
                ViciPacket::EventUnknown => return Err(ViciError::UnknownEvent(name.to_string())),
                ViciPacket::Event { name: ev, msg } => self.push_queued_event(ev, msg),
                other => return Err(ViciError::UnexpectedPacket(format!("{other:?}"))),
            }
        }
    }

    pub fn unregister_event(&mut self, name: &str) -> Result<(), ViciError> {
        ViciPacket::EventUnregister {
            name: name.to_string(),
        }
        .write_to(&mut self.stream)?;

        loop {
            match ViciPacket::read_from(&mut self.stream)? {
                ViciPacket::EventConfirm => return Ok(()),
                ViciPacket::EventUnknown => return Err(ViciError::UnknownEvent(name.to_string())),
                ViciPacket::Event { name: ev, msg } => self.push_queued_event(ev, msg),
                other => return Err(ViciError::UnexpectedPacket(format!("{other:?}"))),
            }
        }
    }

    pub fn request(&mut self, name: &str, msg: ViciSection) -> Result<ViciSection, ViciError> {
        ViciPacket::CmdRequest {
            name: name.to_string(),
            msg,
        }
        .write_to(&mut self.stream)?;

        loop {
            match ViciPacket::read_from(&mut self.stream)? {
                ViciPacket::CmdResponse { msg } => return Ok(msg),
                ViciPacket::CmdUnknown => return Err(ViciError::UnknownCommand(name.to_string())),
                ViciPacket::Event { name: ev, msg } => self.push_queued_event(ev, msg),
                other => return Err(ViciError::UnexpectedPacket(format!("{other:?}"))),
            }
        }
    }

    pub fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), ViciError> {
        let rsp = self.request("load-conn", cfg.to_vici_load_conn())?;
        check_vici_success(&rsp)
    }

    pub fn load_cert(&mut self, data: &[u8]) -> Result<(), ViciError> {
        let req = ViciSection::new()
            .kv_str("type", "X509")
            .kv_str("flag", "CA")
            .kv_bytes("data", data.to_vec());
        let rsp = self.request("load-cert", req)?;
        check_vici_success(&rsp)
    }

    pub fn unload_conn(&mut self, name: &str) -> Result<(), ViciError> {
        let req = ViciSection::new().kv_str("name", name);
        let rsp = self.request("unload-conn", req)?;
        check_vici_success(&rsp)
    }

    pub fn initiate(
        &mut self,
        ike: &str,
        child: &str,
        timeout_ms: i32,
    ) -> Result<ViciSection, ViciError> {
        let req = ViciSection::new()
            .kv_str("ike", ike)
            .kv_str("child", child)
            .kv_str("timeout", timeout_ms.to_string());
        let rsp = self.request("initiate", req)?;
        check_vici_success(&rsp)?;
        Ok(rsp)
    }

    pub fn terminate(
        &mut self,
        ike: Option<&str>,
        child: Option<&str>,
        force: bool,
    ) -> Result<ViciSection, ViciError> {
        let mut req = ViciSection::new();
        if let Some(i) = ike {
            req = req.kv_str("ike", i);
        }
        if let Some(c) = child {
            req = req.kv_str("child", c);
        }
        if force {
            req = req.kv_str("force", "yes");
        }
        let rsp = self.request("terminate", req)?;
        check_vici_success(&rsp)?;
        Ok(rsp)
    }

    pub fn list_sas(&mut self, ike: Option<&str>) -> Result<ViciSection, ViciError> {
        self.register_event("list-sa")?;

        let mut req = ViciSection::new();
        if let Some(i) = ike {
            req = req.kv_str("ike", i);
        }
        ViciPacket::CmdRequest {
            name: "list-sas".to_string(),
            msg: req,
        }
        .write_to(&mut self.stream)?;

        let mut collected = ViciSection::new();
        let read_res = loop {
            match ViciPacket::read_from(&mut self.stream) {
                Ok(ViciPacket::Event { name, msg }) if name == "list-sa" => {
                    collected.entries.extend(msg.entries);
                }
                Ok(ViciPacket::Event { name: ev, msg }) => {
                    self.push_queued_event(ev, msg);
                }
                Ok(ViciPacket::CmdResponse { msg }) => {
                    collected.entries.extend(msg.entries);
                    break Ok(());
                }
                Ok(ViciPacket::CmdUnknown) => {
                    break Err(ViciError::UnknownCommand("list-sas".to_string()));
                }
                Ok(other) => {
                    break Err(ViciError::UnexpectedPacket(format!("{other:?}")));
                }
                Err(e) => break Err(e),
            }
        };

        if !matches!(read_res, Err(ViciError::Io(_))) {
            let unreg_res = self.unregister_event("list-sa");
            if read_res.is_ok() {
                unreg_res?;
            }
        }
        read_res?;
        Ok(collected)
    }
}

fn parse_vici_hex_u32(s: &str) -> Option<u32> {
    let trimmed = s.trim();
    if trimmed.is_empty() {
        return None;
    }
    let hex = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
        .unwrap_or(trimmed);
    u32::from_str_radix(hex, 16).ok()
}

fn check_vici_success(rsp: &ViciSection) -> Result<(), ViciError> {
    if rsp.get_str("success") == Some("no") {
        let err = rsp.get_str("errmsg").unwrap_or("command failed").to_string();
        return Err(ViciError::CommandFailed(err));
    }
    Ok(())
}

#[derive(Debug)]
pub enum ViciError {
    Io(io::Error),
    Truncated,
    PacketTooLarge(usize),
    NameTooLong(usize),
    ValueTooLong(usize),
    DepthExceeded,
    UnknownPacketType(u8),
    UnknownElementType(u8),
    InvalidUtf8,
    UnexpectedSectionEnd,
    UnexpectedListItem,
    TrailingBytes(usize),
    UnknownCommand(String),
    UnknownEvent(String),
    CommandFailed(String),
    UnexpectedPacket(String),
}

impl fmt::Display for ViciError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(e) => write!(f, "vici i/o error: {e}"),
            Self::Truncated => write!(f, "truncated vici packet"),
            Self::PacketTooLarge(n) => write!(f, "vici packet size invalid: {n}"),
            Self::NameTooLong(n) => write!(f, "vici name too long: {n}"),
            Self::ValueTooLong(n) => write!(f, "vici value too long: {n}"),
            Self::DepthExceeded => write!(f, "vici section nesting depth exceeded"),
            Self::UnknownPacketType(t) => write!(f, "unknown vici packet type {t}"),
            Self::UnknownElementType(t) => write!(f, "unknown vici element type {t}"),
            Self::InvalidUtf8 => write!(f, "invalid utf-8 in vici identifier"),
            Self::UnexpectedSectionEnd => write!(f, "unexpected vici section end"),
            Self::UnexpectedListItem => write!(f, "unexpected vici list element"),
            Self::TrailingBytes(n) => write!(f, "trailing {n} bytes in vici message"),
            Self::UnknownCommand(c) => write!(f, "unknown vici command {c}"),
            Self::UnknownEvent(e) => write!(f, "unknown vici event {e}"),
            Self::CommandFailed(m) => write!(f, "vici command failed: {m}"),
            Self::UnexpectedPacket(p) => write!(f, "unexpected vici packet {p}"),
        }
    }
}

impl std::error::Error for ViciError {}

fn encode_name(name: &str, out: &mut Vec<u8>) -> Result<(), ViciError> {
    let bytes = name.as_bytes();
    if bytes.len() > u8::MAX as usize {
        return Err(ViciError::NameTooLong(bytes.len()));
    }
    out.push(bytes.len() as u8);
    out.extend_from_slice(bytes);
    Ok(())
}

fn encode_value(val: &[u8], out: &mut Vec<u8>) -> Result<(), ViciError> {
    if val.len() > u16::MAX as usize {
        return Err(ViciError::ValueTooLong(val.len()));
    }
    out.extend_from_slice(&(val.len() as u16).to_be_bytes());
    out.extend_from_slice(val);
    Ok(())
}

fn encode_section_entries(
    entries: &[ViciEntry],
    out: &mut Vec<u8>,
    depth: usize,
) -> Result<(), ViciError> {
    if depth > MAX_VICI_DEPTH {
        return Err(ViciError::DepthExceeded);
    }
    for entry in entries {
        match entry {
            ViciEntry::KeyValue(k, v) => {
                out.push(VICI_ELEM_KEY_VALUE);
                encode_name(k, out)?;
                encode_value(v, out)?;
            }
            ViciEntry::List(k, items) => {
                out.push(VICI_ELEM_LIST_START);
                encode_name(k, out)?;
                for item in items {
                    out.push(VICI_ELEM_LIST_ITEM);
                    encode_value(item, out)?;
                }
                out.push(VICI_ELEM_LIST_END);
            }
            ViciEntry::Section(name, sec) => {
                out.push(VICI_ELEM_SECTION_START);
                encode_name(name, out)?;
                encode_section_entries(&sec.entries, out, depth + 1)?;
                out.push(VICI_ELEM_SECTION_END);
            }
        }
    }
    Ok(())
}

fn decode_name(buf: &[u8], pos: &mut usize) -> Result<String, ViciError> {
    if *pos >= buf.len() {
        return Err(ViciError::Truncated);
    }
    let len = buf[*pos] as usize;
    *pos += 1;
    if *pos + len > buf.len() {
        return Err(ViciError::Truncated);
    }
    let s = std::str::from_utf8(&buf[*pos..*pos + len])
        .map_err(|_| ViciError::InvalidUtf8)?
        .to_string();
    *pos += len;
    Ok(s)
}

fn decode_value(buf: &[u8], pos: &mut usize) -> Result<Vec<u8>, ViciError> {
    if *pos + 2 > buf.len() {
        return Err(ViciError::Truncated);
    }
    let len = u16::from_be_bytes([buf[*pos], buf[*pos + 1]]) as usize;
    *pos += 2;
    if *pos + len > buf.len() {
        return Err(ViciError::Truncated);
    }
    let val = buf[*pos..*pos + len].to_vec();
    *pos += len;
    Ok(val)
}

fn decode_section_entries(
    buf: &[u8],
    pos: &mut usize,
    expect_end: bool,
    depth: usize,
) -> Result<ViciSection, ViciError> {
    if depth > MAX_VICI_DEPTH {
        return Err(ViciError::DepthExceeded);
    }
    let mut entries = Vec::new();
    while *pos < buf.len() {
        let elem = buf[*pos];
        *pos += 1;
        match elem {
            VICI_ELEM_SECTION_START => {
                let name = decode_name(buf, pos)?;
                let sub = decode_section_entries(buf, pos, true, depth + 1)?;
                entries.push(ViciEntry::Section(name, sub));
            }
            VICI_ELEM_SECTION_END => {
                if expect_end {
                    return Ok(ViciSection { entries });
                }
                return Err(ViciError::UnexpectedSectionEnd);
            }
            VICI_ELEM_KEY_VALUE => {
                let k = decode_name(buf, pos)?;
                let v = decode_value(buf, pos)?;
                entries.push(ViciEntry::KeyValue(k, v));
            }
            VICI_ELEM_LIST_START => {
                let k = decode_name(buf, pos)?;
                let mut items = Vec::new();
                loop {
                    if *pos >= buf.len() {
                        return Err(ViciError::Truncated);
                    }
                    let tag = buf[*pos];
                    *pos += 1;
                    match tag {
                        VICI_ELEM_LIST_ITEM => items.push(decode_value(buf, pos)?),
                        VICI_ELEM_LIST_END => break,
                        _ => return Err(ViciError::UnexpectedListItem),
                    }
                }
                entries.push(ViciEntry::List(k, items));
            }
            VICI_ELEM_LIST_ITEM | VICI_ELEM_LIST_END => {
                return Err(ViciError::UnexpectedListItem);
            }
            other => return Err(ViciError::UnknownElementType(other)),
        }
    }
    if expect_end {
        return Err(ViciError::Truncated);
    }
    Ok(ViciSection { entries })
}

fn read_exact_eintr<R: Read>(reader: &mut R, buf: &mut [u8]) -> Result<(), ViciError> {
    let mut off = 0usize;
    while off < buf.len() {
        match reader.read(&mut buf[off..]) {
            Ok(0) => {
                return Err(ViciError::Io(io::Error::new(
                    io::ErrorKind::UnexpectedEof,
                    "vici socket closed",
                )));
            }
            Ok(n) => off += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(ViciError::Io(e)),
        }
    }
    Ok(())
}

fn write_all_eintr<W: Write>(writer: &mut W, buf: &[u8]) -> Result<(), ViciError> {
    let mut off = 0usize;
    while off < buf.len() {
        match writer.write(&buf[off..]) {
            Ok(0) => {
                return Err(ViciError::Io(io::Error::new(
                    io::ErrorKind::WriteZero,
                    "vici socket zero write",
                )));
            }
            Ok(n) => off += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(ViciError::Io(e)),
        }
    }
    Ok(())
}
