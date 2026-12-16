// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt;

pub const CCCI_WOA_DEVICE: &str = "/dev/ccci_woa";
pub const CCCI_IOC_GET_MD_STATE: u32 = 0x8004_4301;
pub const MD_STATE_READY: i32 = 2;
pub const MAX_WOA_FRAME_LEN: usize = 4096;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ChannelTarget {
    CcciWoa,
    IpsecSocket,
    SimSocket,
    ActionSocket,
}

pub fn route_message(msg: &str) -> ChannelTarget {
    if msg.starts_with("ipsec") {
        ChannelTarget::IpsecSocket
    } else if msg.starts_with("wosimeauth") || msg.starts_with("wo") || msg.starts_with("+wo") {
        ChannelTarget::CcciWoa
    } else {
        ChannelTarget::ActionSocket
    }
}

#[derive(Debug, Default)]
pub struct CommandSplitter {
    buf: Vec<u8>,
}

impl CommandSplitter {
    pub fn new() -> Self {
        Self { buf: Vec::new() }
    }

    pub fn push(&mut self, data: &[u8]) -> Result<Vec<String>, WireError> {
        let mut frames = Vec::new();
        for &b in data {
            if b == 0 {
                if !self.buf.is_empty() {
                    let raw = std::mem::take(&mut self.buf);
                    let s = String::from_utf8(raw).map_err(|_| WireError::InvalidUtf8)?;
                    if !s.is_empty() {
                        frames.push(s);
                    }
                }
            } else {
                if self.buf.len() >= MAX_WOA_FRAME_LEN {
                    self.buf.clear();
                    return Err(WireError::FrameTooLong);
                }
                self.buf.push(b);
            }
        }
        Ok(frames)
    }

    pub fn clear(&mut self) {
        self.buf.clear();
    }

    pub fn pending_len(&self) -> usize {
        self.buf.len()
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SimField {
    Imsi,
    Imei,
    Impi,
    Plmn,
    Mcc,
    Mnc,
    Hplmn,
    Oplmn,
}

impl SimField {
    pub fn verb(self) -> &'static str {
        match self {
            Self::Imsi => "wosimimsi",
            Self::Imei => "wosimimei",
            Self::Impi => "wosimimpi",
            Self::Plmn => "wosimplmn",
            Self::Mcc => "wosimmcc",
            Self::Mnc => "wosimmnc",
            Self::Hplmn => "wohplmn",
            Self::Oplmn => "wooplmn",
        }
    }

    pub fn from_verb(v: &str) -> Option<Self> {
        match v {
            "wosimimsi" => Some(Self::Imsi),
            "wosimimei" => Some(Self::Imei),
            "wosimimpi" => Some(Self::Impi),
            "wosimplmn" => Some(Self::Plmn),
            "wosimmcc" => Some(Self::Mcc),
            "wosimmnc" => Some(Self::Mnc),
            "wohplmn" => Some(Self::Hplmn),
            "wooplmn" => Some(Self::Oplmn),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WifiField {
    IfName,
    ApMac,
    Ssid,
    AddrV4,
    AddrV6,
}

impl WifiField {
    pub fn verb(self) -> &'static str {
        match self {
            Self::IfName => "wowifiif",
            Self::ApMac => "wowifiapmac",
            Self::Ssid => "wowifissid",
            Self::AddrV4 => "wowifiaddrv4",
            Self::AddrV6 => "wowifiaddrv6",
        }
    }

    pub fn from_verb(v: &str) -> Option<Self> {
        match v {
            "wowifiif" => Some(Self::IfName),
            "wowifiapmac" => Some(Self::ApMac),
            "wowifissid" => Some(Self::Ssid),
            "wowifiaddrv4" => Some(Self::AddrV4),
            "wowifiaddrv6" => Some(Self::AddrV6),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WoaCommand {
    WoAttach {
        sim_id: u32,
        apn: String,
        cid: u32,
        ifname: String,
        ip_type: u32,
        pdn_type: u32,
        emergency: u32,
        seq_num: u32,
    },
    WoHol {
        sim_id: u32,
        apn: String,
        cid: u32,
        ifname: String,
        ip_type: u32,
        pdn_type: u32,
        emergency: u32,
        seq_num: u32,
        ho_v4: String,
        ho_v6: String,
    },
    WoDetach {
        sim_id: u32,
        apn: String,
        cid: u32,
        reason: u32,
    },
    WoDpd {
        sim_id: u32,
        cid: u32,
    },
    WoQueryPcscf {
        sim_id: u32,
        cid: u32,
    },
    WoStatusGet {
        flag: u32,
    },
    WoSim {
        sim_id: u32,
        imsi: String,
        imei: String,
        impi: String,
        plmn: String,
        sim_type: u32,
    },
    WoSimField {
        sim_id: u32,
        field: SimField,
        value: String,
    },
    WoSimEauth {
        sim_id: u32,
        rand: String,
        autn: String,
    },
    WoWifi {
        sim_id: u32,
        ifname: String,
        ap_mac: String,
        ssid: String,
        ipv4: String,
        ipv6: String,
    },
    WoWifiField {
        sim_id: u32,
        field: WifiField,
        value: String,
    },
    WoWifiEn {
        sim_id: u32,
        enable: u32,
        flight_mode: u32,
    },
    WoWifiNatt {
        sim_id: u32,
        enable: u32,
        src_ip: String,
        src_port: u16,
        dst_ip: String,
        dst_port: u16,
        interval: u32,
    },
    WoSbp {
        sim_id: u32,
        sbp_id: u32,
        mcc: String,
        mnc: String,
    },
    WoNwState {
        sim_id: u32,
        roaming: u32,
        plmn: String,
        lac_tac: String,
        is_3gpp: u32,
    },
    WoEmGet {
        sim_id: u32,
        key: String,
    },
    WoEmSet {
        sim_id: u32,
        key: String,
        value: String,
    },
    WoRTimerGet {
        sim_id: u32,
        apn: String,
        cid: u32,
    },
    WoRTimerSet {
        sim_id: u32,
        apn: String,
        cid: u32,
        seconds: u32,
    },
    WoImsCfg {
        sim_id: u32,
        flags: [u32; 6],
    },
    WoNetIfCtl {
        ifname: String,
        up: u32,
    },
    WoReset,
    IpsecEauth {
        imsi: String,
        rand: String,
        autn: String,
    },
    IpsecFastReauth {
        imsi: String,
        fast_reauth_id: String,
    },
    Raw {
        verb: String,
        args: String,
    },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WoaResponse {
    WoAttach {
        sim_id: u32,
        apn: String,
        cid: u32,
        status: i32,
    },
    WoHol {
        sim_id: u32,
        apn: String,
        cid: u32,
        status: i32,
    },
    WoDetach {
        sim_id: u32,
        apn: String,
        cid: u32,
        status: i32,
    },
    WoDpd {
        sim_id: u32,
        cid: u32,
        status: i32,
    },
    WoStatusGet {
        sim_id: u32,
        ready: u32,
    },
    WoSimEauth {
        sim_id: u32,
        status: i32,
        len: u32,
        resp_hex: String,
    },
    WoQueryPcscf {
        sim_id: u32,
        cid: u32,
        v4: Vec<String>,
        v6: Vec<String>,
    },
    WoEmGet {
        sim_id: u32,
        key: String,
        value: String,
    },
    WoEmSet {
        sim_id: u32,
        key: String,
        status: i32,
    },
    WoRTimerGet {
        sim_id: u32,
        apn: String,
        cid: u32,
        seconds: u32,
    },
    WoRTimerSet {
        sim_id: u32,
        apn: String,
        cid: u32,
        status: i32,
    },
    SimpleStatus {
        verb: String,
        sim_id: u32,
        status: i32,
    },
    IpsecEauth {
        status: i32,
        len: u32,
        resp_hex: String,
    },
    IpsecStatus {
        verb: String,
        status: i32,
    },
    Raw {
        verb: String,
        args: String,
    },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WoaIndication {
    WoAttachOk {
        sim_id: u32,
        apn: String,
        cid: u32,
        ipv4: String,
        ipv6: String,
        ifname: String,
        mtu: u32,
        epdg_rat: u32,
        sub_err: u32,
    },
    WoAttachFail {
        sim_id: u32,
        apn: String,
        cid: u32,
        err: u32,
        sub_err: u32,
        backoff_sec: u32,
    },
    WoHolOk {
        sim_id: u32,
        apn: String,
        cid: u32,
        ipv4: String,
        ipv6: String,
        ifname: String,
        mtu: u32,
        epdg_rat: u32,
        sub_err: u32,
    },
    WoHolFail {
        sim_id: u32,
        apn: String,
        cid: u32,
        err: u32,
        sub_err: u32,
        backoff_sec: u32,
    },
    WoDetach {
        sim_id: u32,
        apn: String,
        cid: u32,
        status: i32,
    },
    WoDisconnect {
        sim_id: u32,
        apn: String,
        cid: u32,
        cause: u32,
        sub_cause: u32,
    },
    WoPcscf {
        sim_id: u32,
        apn: String,
        cid: u32,
        v4: Vec<String>,
        v6: Vec<String>,
    },
    WoDns {
        sim_id: u32,
        apn: String,
        cid: u32,
        v4: Vec<String>,
        v6: Vec<String>,
    },
    WoOos {
        sim_id: u32,
        apn: String,
        cid: u32,
        oos_flag: u32,
    },
    WoDpdIntvl {
        sim_id: u32,
        apn: String,
        cid: u32,
        interval_sec: u32,
    },
    WoWdrvKeepalive {
        sim_id: u32,
        enable: u32,
        interval: u32,
        src_ip: String,
        src_port: u16,
        dst_ip: String,
        dst_port: u16,
    },
    WoRTimerReset {
        sim_id: u32,
        apn: String,
        cid: u32,
    },
    Raw {
        verb: String,
        args: String,
    },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WoaFrame {
    Command(WoaCommand),
    Response(WoaResponse),
    Indication(WoaIndication),
}

impl WoaFrame {
    pub fn parse(raw: &str) -> Result<Self, WireError> {
        let s = raw.trim_end_matches('\0');
        if s.is_empty() {
            return Err(WireError::EmptyFrame);
        }
        if let Some(rest) = s.strip_prefix('+') {
            let (verb, args) = rest
                .split_once(':')
                .ok_or(WireError::MalformedFrame("indication missing colon"))?;
            return Ok(Self::Indication(parse_indication(verb, args)?));
        }

        let eq_pos = s.find('=');
        let col_pos = s.find(':');
        match (eq_pos, col_pos) {
            (Some(e), Some(c)) if e < c => {
                Ok(Self::Command(parse_command(&s[..e], &s[e + 1..])?))
            }
            (Some(e), None) => Ok(Self::Command(parse_command(&s[..e], &s[e + 1..])?)),
            (_, Some(c)) => Ok(Self::Response(parse_response(&s[..c], &s[c + 1..])?)),
            (None, None) => Err(WireError::MalformedFrame("missing delimiter")),
        }
    }

    pub fn format_ascii(&self) -> String {
        match self {
            Self::Command(cmd) => format_command(cmd),
            Self::Response(rsp) => format_response(rsp),
            Self::Indication(ind) => format_indication(ind),
        }
    }

    pub fn encode_nul(&self) -> Vec<u8> {
        let mut bytes = self.format_ascii().into_bytes();
        bytes.push(0);
        bytes
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WireError {
    EmptyFrame,
    FrameTooLong,
    InvalidUtf8,
    MalformedFrame(&'static str),
    InvalidArgCount { verb: String, expected: usize, got: usize },
    InvalidNumber(&'static str),
}

impl fmt::Display for WireError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::EmptyFrame => write!(f, "empty ccci_woa frame"),
            Self::FrameTooLong => write!(f, "ccci_woa frame exceeds maximum length"),
            Self::InvalidUtf8 => write!(f, "invalid utf-8 in ccci_woa frame"),
            Self::MalformedFrame(m) => write!(f, "malformed ccci_woa frame: {m}"),
            Self::InvalidArgCount {
                verb,
                expected,
                got,
            } => write!(f, "verb {verb} expected {expected} args, got {got}"),
            Self::InvalidNumber(field) => write!(f, "invalid integer in field {field}"),
        }
    }
}

impl std::error::Error for WireError {}

pub fn split_csv_args(input: &str) -> Result<Vec<String>, WireError> {
    if input.is_empty() {
        return Ok(Vec::new());
    }
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut in_quotes = false;
    let mut chars = input.chars().peekable();

    while let Some(ch) = chars.next() {
        if in_quotes {
            if ch == '"' {
                if chars.peek() == Some(&'"') {
                    let _ = chars.next();
                    cur.push('"');
                } else {
                    in_quotes = false;
                }
            } else {
                cur.push(ch);
            }
        } else if ch == '"' {
            in_quotes = true;
        } else if ch == ',' {
            out.push(cur.trim().to_string());
            cur.clear();
        } else {
            cur.push(ch);
        }
    }
    if in_quotes {
        return Err(WireError::MalformedFrame("unclosed quoted string"));
    }
    out.push(cur.trim().to_string());
    Ok(out)
}

fn quote(s: &str) -> String {
    let clean: String = s.chars().filter(|&c| c != '\0' && c != '"').collect();
    format!("\"{clean}\"")
}

fn parse_u32(s: &str, field: &'static str) -> Result<u32, WireError> {
    s.parse::<u32>().map_err(|_| WireError::InvalidNumber(field))
}

fn parse_i32(s: &str, field: &'static str) -> Result<i32, WireError> {
    s.parse::<i32>().map_err(|_| WireError::InvalidNumber(field))
}

fn parse_u16(s: &str, field: &'static str) -> Result<u16, WireError> {
    s.parse::<u16>().map_err(|_| WireError::InvalidNumber(field))
}

fn require_args<'a>(
    verb: &str,
    args: &'a [String],
    min: usize,
) -> Result<&'a [String], WireError> {
    if args.len() < min {
        return Err(WireError::InvalidArgCount {
            verb: verb.to_string(),
            expected: min,
            got: args.len(),
        });
    }
    Ok(args)
}

fn parse_command(verb: &str, raw_args: &str) -> Result<WoaCommand, WireError> {
    let args = split_csv_args(raw_args)?;
    if let Some(field) = SimField::from_verb(verb) {
        let a = require_args(verb, &args, 2)?;
        return Ok(WoaCommand::WoSimField {
            sim_id: parse_u32(&a[0], "sim_id")?,
            field,
            value: a[1].clone(),
        });
    }
    if let Some(field) = WifiField::from_verb(verb) {
        let a = require_args(verb, &args, 2)?;
        return Ok(WoaCommand::WoWifiField {
            sim_id: parse_u32(&a[0], "sim_id")?,
            field,
            value: a[1].clone(),
        });
    }

    match verb {
        "woattach" => {
            let a = require_args(verb, &args, 8)?;
            Ok(WoaCommand::WoAttach {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                ifname: a[3].clone(),
                ip_type: parse_u32(&a[4], "ip_type")?,
                pdn_type: parse_u32(&a[5], "pdn_type")?,
                emergency: parse_u32(&a[6], "emergency")?,
                seq_num: parse_u32(&a[7], "seq_num")?,
            })
        }
        "wohol" => {
            let a = require_args(verb, &args, 10)?;
            Ok(WoaCommand::WoHol {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                ifname: a[3].clone(),
                ip_type: parse_u32(&a[4], "ip_type")?,
                pdn_type: parse_u32(&a[5], "pdn_type")?,
                emergency: parse_u32(&a[6], "emergency")?,
                seq_num: parse_u32(&a[7], "seq_num")?,
                ho_v4: a[8].clone(),
                ho_v6: a[9].clone(),
            })
        }
        "wodetach" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaCommand::WoDetach {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                reason: parse_u32(&a[3], "reason")?,
            })
        }
        "wodpd" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::WoDpd {
                sim_id: parse_u32(&a[0], "sim_id")?,
                cid: parse_u32(&a[1], "cid")?,
            })
        }
        "woquerypcscf" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::WoQueryPcscf {
                sim_id: parse_u32(&a[0], "sim_id")?,
                cid: parse_u32(&a[1], "cid")?,
            })
        }
        "wostatusget" => {
            let a = require_args(verb, &args, 1)?;
            Ok(WoaCommand::WoStatusGet {
                flag: parse_u32(&a[0], "flag")?,
            })
        }
        "wosim" => {
            let a = require_args(verb, &args, 6)?;
            Ok(WoaCommand::WoSim {
                sim_id: parse_u32(&a[0], "sim_id")?,
                imsi: a[1].clone(),
                imei: a[2].clone(),
                impi: a[3].clone(),
                plmn: a[4].clone(),
                sim_type: parse_u32(&a[5], "sim_type")?,
            })
        }
        "wosimeauth" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::WoSimEauth {
                sim_id: parse_u32(&a[0], "sim_id")?,
                rand: a[1].clone(),
                autn: a.get(2).cloned().unwrap_or_default(),
            })
        }
        "wowifi" => {
            let a = require_args(verb, &args, 6)?;
            Ok(WoaCommand::WoWifi {
                sim_id: parse_u32(&a[0], "sim_id")?,
                ifname: a[1].clone(),
                ap_mac: a[2].clone(),
                ssid: a[3].clone(),
                ipv4: a[4].clone(),
                ipv6: a[5].clone(),
            })
        }
        "wowifien" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaCommand::WoWifiEn {
                sim_id: parse_u32(&a[0], "sim_id")?,
                enable: parse_u32(&a[1], "enable")?,
                flight_mode: parse_u32(&a[2], "flight_mode")?,
            })
        }
        "wowifinatt" => {
            let a = require_args(verb, &args, 7)?;
            Ok(WoaCommand::WoWifiNatt {
                sim_id: parse_u32(&a[0], "sim_id")?,
                enable: parse_u32(&a[1], "enable")?,
                src_ip: a[2].clone(),
                src_port: parse_u16(&a[3], "src_port")?,
                dst_ip: a[4].clone(),
                dst_port: parse_u16(&a[5], "dst_port")?,
                interval: parse_u32(&a[6], "interval")?,
            })
        }
        "wosbp" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaCommand::WoSbp {
                sim_id: parse_u32(&a[0], "sim_id")?,
                sbp_id: parse_u32(&a[1], "sbp_id")?,
                mcc: a[2].clone(),
                mnc: a[3].clone(),
            })
        }
        "wonwstate" => {
            let a = require_args(verb, &args, 5)?;
            Ok(WoaCommand::WoNwState {
                sim_id: parse_u32(&a[0], "sim_id")?,
                roaming: parse_u32(&a[1], "roaming")?,
                plmn: a[2].clone(),
                lac_tac: a[3].clone(),
                is_3gpp: parse_u32(&a[4], "is_3gpp")?,
            })
        }
        "woemget" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::WoEmGet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                key: a[1].clone(),
            })
        }
        "woemset" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaCommand::WoEmSet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                key: a[1].clone(),
                value: a[2].clone(),
            })
        }
        "wortimerget" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaCommand::WoRTimerGet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
            })
        }
        "wortimerset" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaCommand::WoRTimerSet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                seconds: parse_u32(&a[3], "seconds")?,
            })
        }
        "woimscfg" => {
            let a = require_args(verb, &args, 7)?;
            Ok(WoaCommand::WoImsCfg {
                sim_id: parse_u32(&a[0], "sim_id")?,
                flags: [
                    parse_u32(&a[1], "b0")?,
                    parse_u32(&a[2], "b1")?,
                    parse_u32(&a[3], "b2")?,
                    parse_u32(&a[4], "b3")?,
                    parse_u32(&a[5], "b4")?,
                    parse_u32(&a[6], "b5")?,
                ],
            })
        }
        "wonetifctl" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::WoNetIfCtl {
                ifname: a[0].clone(),
                up: parse_u32(&a[1], "up")?,
            })
        }
        "woreset" => Ok(WoaCommand::WoReset),
        "ipseceauth" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::IpsecEauth {
                imsi: a[0].clone(),
                rand: a[1].clone(),
                autn: a.get(2).cloned().unwrap_or_default(),
            })
        }
        "ipsecfastreauth" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaCommand::IpsecFastReauth {
                imsi: a[0].clone(),
                fast_reauth_id: a[1].clone(),
            })
        }
        _ => Ok(WoaCommand::Raw {
            verb: verb.to_string(),
            args: raw_args.to_string(),
        }),
    }
}

fn parse_response(verb: &str, raw_args: &str) -> Result<WoaResponse, WireError> {
    let args = split_csv_args(raw_args)?;
    match verb {
        "woattach" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoAttach {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                status: parse_i32(&a[3], "status")?,
            })
        }
        "wohol" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoHol {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                status: parse_i32(&a[3], "status")?,
            })
        }
        "wodetach" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoDetach {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                status: parse_i32(&a[3], "status")?,
            })
        }
        "wodpd" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaResponse::WoDpd {
                sim_id: parse_u32(&a[0], "sim_id")?,
                cid: parse_u32(&a[1], "cid")?,
                status: parse_i32(&a[2], "status")?,
            })
        }
        "wostatusget" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaResponse::WoStatusGet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                ready: parse_u32(&a[1], "ready")?,
            })
        }
        "wosimeauth" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoSimEauth {
                sim_id: parse_u32(&a[0], "sim_id")?,
                status: parse_i32(&a[1], "status")?,
                len: parse_u32(&a[2], "len")?,
                resp_hex: a[3].clone(),
            })
        }
        "woquerypcscf" => {
            let a = require_args(verb, &args, 4)?;
            let sim_id = parse_u32(&a[0], "sim_id")?;
            let cid = parse_u32(&a[1], "cid")?;
            let v4_cnt = parse_u32(&a[2], "v4_cnt")? as usize;
            let v6_cnt = parse_u32(&a[3], "v6_cnt")? as usize;
            let v4_end = 4usize
                .checked_add(v4_cnt)
                .ok_or(WireError::InvalidNumber("v4_cnt"))?;
            let total = v4_end
                .checked_add(v6_cnt)
                .ok_or(WireError::InvalidNumber("v6_cnt"))?;
            let _ = require_args(verb, &args, total)?;
            let v4 = a[4..v4_end].to_vec();
            let v6 = a[v4_end..total].to_vec();
            Ok(WoaResponse::WoQueryPcscf {
                sim_id,
                cid,
                v4,
                v6,
            })
        }
        "woemget" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaResponse::WoEmGet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                key: a[1].clone(),
                value: a[2].clone(),
            })
        }
        "woemset" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaResponse::WoEmSet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                key: a[1].clone(),
                status: parse_i32(&a[2], "status")?,
            })
        }
        "wortimerget" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoRTimerGet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                seconds: parse_u32(&a[3], "seconds")?,
            })
        }
        "wortimerset" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaResponse::WoRTimerSet {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                status: parse_i32(&a[3], "status")?,
            })
        }
        "ipseceauth" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaResponse::IpsecEauth {
                status: parse_i32(&a[0], "status")?,
                len: parse_u32(&a[1], "len")?,
                resp_hex: a[2].clone(),
            })
        }
        "wosim" | "wowifi" | "wowifien" | "wowifinatt" | "wosbp" | "wonwstate" | "woimscfg" => {
            let a = require_args(verb, &args, 2)?;
            Ok(WoaResponse::SimpleStatus {
                verb: verb.to_string(),
                sim_id: parse_u32(&a[0], "sim_id")?,
                status: parse_i32(&a[1], "status")?,
            })
        }
        v if v.starts_with("ipsec") && args.len() == 1 => {
            if let Ok(status) = parse_i32(&args[0], "status") {
                return Ok(WoaResponse::IpsecStatus {
                    verb: v.to_string(),
                    status,
                });
            }
            Ok(WoaResponse::Raw {
                verb: verb.to_string(),
                args: raw_args.to_string(),
            })
        }
        _ => Ok(WoaResponse::Raw {
            verb: verb.to_string(),
            args: raw_args.to_string(),
        }),
    }
}

fn parse_indication(verb: &str, raw_args: &str) -> Result<WoaIndication, WireError> {
    let args = split_csv_args(raw_args)?;
    match verb {
        "woattach" => {
            let a = require_args(verb, &args, 6)?;
            let status = parse_u32(&a[3], "status")?;
            if status == 0 {
                let a = require_args(verb, &args, 10)?;
                Ok(WoaIndication::WoAttachOk {
                    sim_id: parse_u32(&a[0], "sim_id")?,
                    apn: a[1].clone(),
                    cid: parse_u32(&a[2], "cid")?,
                    ipv4: a[4].clone(),
                    ipv6: a[5].clone(),
                    ifname: a[6].clone(),
                    mtu: parse_u32(&a[7], "mtu")?,
                    epdg_rat: parse_u32(&a[8], "epdg_rat")?,
                    sub_err: parse_u32(&a[9], "sub_err")?,
                })
            } else {
                Ok(WoaIndication::WoAttachFail {
                    sim_id: parse_u32(&a[0], "sim_id")?,
                    apn: a[1].clone(),
                    cid: parse_u32(&a[2], "cid")?,
                    err: status,
                    sub_err: parse_u32(&a[4], "sub_err")?,
                    backoff_sec: parse_u32(&a[5], "backoff_sec")?,
                })
            }
        }
        "wohol" => {
            let a = require_args(verb, &args, 6)?;
            let status = parse_u32(&a[3], "status")?;
            if status == 0 {
                let a = require_args(verb, &args, 10)?;
                Ok(WoaIndication::WoHolOk {
                    sim_id: parse_u32(&a[0], "sim_id")?,
                    apn: a[1].clone(),
                    cid: parse_u32(&a[2], "cid")?,
                    ipv4: a[4].clone(),
                    ipv6: a[5].clone(),
                    ifname: a[6].clone(),
                    mtu: parse_u32(&a[7], "mtu")?,
                    epdg_rat: parse_u32(&a[8], "epdg_rat")?,
                    sub_err: parse_u32(&a[9], "sub_err")?,
                })
            } else {
                Ok(WoaIndication::WoHolFail {
                    sim_id: parse_u32(&a[0], "sim_id")?,
                    apn: a[1].clone(),
                    cid: parse_u32(&a[2], "cid")?,
                    err: status,
                    sub_err: parse_u32(&a[4], "sub_err")?,
                    backoff_sec: parse_u32(&a[5], "backoff_sec")?,
                })
            }
        }
        "wodetach" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaIndication::WoDetach {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                status: parse_i32(&a[3], "status")?,
            })
        }
        "wodisconnect" => {
            let a = require_args(verb, &args, 5)?;
            Ok(WoaIndication::WoDisconnect {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                cause: parse_u32(&a[3], "cause")?,
                sub_cause: parse_u32(&a[4], "sub_cause")?,
            })
        }
        "wopcscf" => {
            let a = require_args(verb, &args, 5)?;
            let v4_cnt = parse_u32(&a[3], "v4_cnt")? as usize;
            let v6_cnt = parse_u32(&a[4], "v6_cnt")? as usize;
            let v4_end = 5usize
                .checked_add(v4_cnt)
                .ok_or(WireError::InvalidNumber("v4_cnt"))?;
            let total = v4_end
                .checked_add(v6_cnt)
                .ok_or(WireError::InvalidNumber("v6_cnt"))?;
            let _ = require_args(verb, &args, total)?;
            Ok(WoaIndication::WoPcscf {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                v4: a[5..v4_end].to_vec(),
                v6: a[v4_end..total].to_vec(),
            })
        }
        "wodns" => {
            let a = require_args(verb, &args, 5)?;
            let v4_cnt = parse_u32(&a[3], "v4_cnt")? as usize;
            let v6_cnt = parse_u32(&a[4], "v6_cnt")? as usize;
            let v4_end = 5usize
                .checked_add(v4_cnt)
                .ok_or(WireError::InvalidNumber("v4_cnt"))?;
            let total = v4_end
                .checked_add(v6_cnt)
                .ok_or(WireError::InvalidNumber("v6_cnt"))?;
            let _ = require_args(verb, &args, total)?;
            Ok(WoaIndication::WoDns {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                v4: a[5..v4_end].to_vec(),
                v6: a[v4_end..total].to_vec(),
            })
        }
        "wooos" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaIndication::WoOos {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                oos_flag: parse_u32(&a[3], "oos_flag")?,
            })
        }
        "wodpdintvl" => {
            let a = require_args(verb, &args, 4)?;
            Ok(WoaIndication::WoDpdIntvl {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
                interval_sec: parse_u32(&a[3], "interval_sec")?,
            })
        }
        "wowdrvkeepalive" => {
            let a = require_args(verb, &args, 7)?;
            Ok(WoaIndication::WoWdrvKeepalive {
                sim_id: parse_u32(&a[0], "sim_id")?,
                enable: parse_u32(&a[1], "enable")?,
                interval: parse_u32(&a[2], "interval")?,
                src_ip: a[3].clone(),
                src_port: parse_u16(&a[4], "src_port")?,
                dst_ip: a[5].clone(),
                dst_port: parse_u16(&a[6], "dst_port")?,
            })
        }
        "wortimerreset" => {
            let a = require_args(verb, &args, 3)?;
            Ok(WoaIndication::WoRTimerReset {
                sim_id: parse_u32(&a[0], "sim_id")?,
                apn: a[1].clone(),
                cid: parse_u32(&a[2], "cid")?,
            })
        }
        _ => Ok(WoaIndication::Raw {
            verb: verb.to_string(),
            args: raw_args.to_string(),
        }),
    }
}

fn format_command(cmd: &WoaCommand) -> String {
    match cmd {
        WoaCommand::WoAttach {
            sim_id,
            apn,
            cid,
            ifname,
            ip_type,
            pdn_type,
            emergency,
            seq_num,
        } => format!(
            "woattach={sim_id},{},{cid},{},{ip_type},{pdn_type},{emergency},{seq_num}",
            quote(apn),
            quote(ifname)
        ),
        WoaCommand::WoHol {
            sim_id,
            apn,
            cid,
            ifname,
            ip_type,
            pdn_type,
            emergency,
            seq_num,
            ho_v4,
            ho_v6,
        } => format!(
            "wohol={sim_id},{},{cid},{},{ip_type},{pdn_type},{emergency},{seq_num},{},{}",
            quote(apn),
            quote(ifname),
            quote(ho_v4),
            quote(ho_v6)
        ),
        WoaCommand::WoDetach {
            sim_id,
            apn,
            cid,
            reason,
        } => format!("wodetach={sim_id},{},{cid},{reason}", quote(apn)),
        WoaCommand::WoDpd { sim_id, cid } => format!("wodpd={sim_id},{cid}"),
        WoaCommand::WoQueryPcscf { sim_id, cid } => format!("woquerypcscf={sim_id},{cid}"),
        WoaCommand::WoStatusGet { flag } => format!("wostatusget={flag}"),
        WoaCommand::WoSim {
            sim_id,
            imsi,
            imei,
            impi,
            plmn,
            sim_type,
        } => format!(
            "wosim={sim_id},{},{},{},{},{sim_type}",
            quote(imsi),
            quote(imei),
            quote(impi),
            quote(plmn)
        ),
        WoaCommand::WoSimField {
            sim_id,
            field,
            value,
        } => format!("{}={sim_id},{}", field.verb(), quote(value)),
        WoaCommand::WoSimEauth { sim_id, rand, autn } => {
            if autn.is_empty() {
                format!("wosimeauth={sim_id},{}", quote(rand))
            } else {
                format!("wosimeauth={sim_id},{},{}", quote(rand), quote(autn))
            }
        }
        WoaCommand::WoWifi {
            sim_id,
            ifname,
            ap_mac,
            ssid,
            ipv4,
            ipv6,
        } => format!(
            "wowifi={sim_id},{},{},{},{},{}",
            quote(ifname),
            quote(ap_mac),
            quote(ssid),
            quote(ipv4),
            quote(ipv6)
        ),
        WoaCommand::WoWifiField {
            sim_id,
            field,
            value,
        } => format!("{}={sim_id},{}", field.verb(), quote(value)),
        WoaCommand::WoWifiEn {
            sim_id,
            enable,
            flight_mode,
        } => format!("wowifien={sim_id},{enable},{flight_mode}"),
        WoaCommand::WoWifiNatt {
            sim_id,
            enable,
            src_ip,
            src_port,
            dst_ip,
            dst_port,
            interval,
        } => format!(
            "wowifinatt={sim_id},{enable},{},{src_port},{},{dst_port},{interval}",
            quote(src_ip),
            quote(dst_ip)
        ),
        WoaCommand::WoSbp {
            sim_id,
            sbp_id,
            mcc,
            mnc,
        } => format!("wosbp={sim_id},{sbp_id},{},{}", quote(mcc), quote(mnc)),
        WoaCommand::WoNwState {
            sim_id,
            roaming,
            plmn,
            lac_tac,
            is_3gpp,
        } => format!(
            "wonwstate={sim_id},{roaming},{},{},{is_3gpp}",
            quote(plmn),
            quote(lac_tac)
        ),
        WoaCommand::WoEmGet { sim_id, key } => format!("woemget={sim_id},{}", quote(key)),
        WoaCommand::WoEmSet { sim_id, key, value } => {
            format!("woemset={sim_id},{},{}", quote(key), quote(value))
        }
        WoaCommand::WoRTimerGet { sim_id, apn, cid } => {
            format!("wortimerget={sim_id},{},{cid}", quote(apn))
        }
        WoaCommand::WoRTimerSet {
            sim_id,
            apn,
            cid,
            seconds,
        } => format!("wortimerset={sim_id},{},{cid},{seconds}", quote(apn)),
        WoaCommand::WoImsCfg { sim_id, flags } => format!(
            "woimscfg={sim_id},{},{},{},{},{},{}",
            flags[0], flags[1], flags[2], flags[3], flags[4], flags[5]
        ),
        WoaCommand::WoNetIfCtl { ifname, up } => format!("wonetifctl={},{up}", quote(ifname)),
        WoaCommand::WoReset => "woreset=".to_string(),
        WoaCommand::IpsecEauth { imsi, rand, autn } => {
            if autn.is_empty() {
                format!("ipseceauth={imsi},{}", quote(rand))
            } else {
                format!("ipseceauth={imsi},{},{}", quote(rand), quote(autn))
            }
        }
        WoaCommand::IpsecFastReauth {
            imsi,
            fast_reauth_id,
        } => format!("ipsecfastreauth={imsi},{}", quote(fast_reauth_id)),
        WoaCommand::Raw { verb, args } => format!("{verb}={args}"),
    }
}

fn format_response(rsp: &WoaResponse) -> String {
    match rsp {
        WoaResponse::WoAttach {
            sim_id,
            apn,
            cid,
            status,
        } => format!("woattach:{sim_id},{},{cid},{status}", quote(apn)),
        WoaResponse::WoHol {
            sim_id,
            apn,
            cid,
            status,
        } => format!("wohol:{sim_id},{},{cid},{status}", quote(apn)),
        WoaResponse::WoDetach {
            sim_id,
            apn,
            cid,
            status,
        } => format!("wodetach:{sim_id},{},{cid},{status}", quote(apn)),
        WoaResponse::WoDpd {
            sim_id,
            cid,
            status,
        } => format!("wodpd:{sim_id},{cid},{status}"),
        WoaResponse::WoStatusGet { sim_id, ready } => format!("wostatusget:{sim_id},{ready}"),
        WoaResponse::WoSimEauth {
            sim_id,
            status,
            len,
            resp_hex,
        } => format!("wosimeauth:{sim_id},{status},{len},{}", quote(resp_hex)),
        WoaResponse::WoQueryPcscf {
            sim_id,
            cid,
            v4,
            v6,
        } => {
            let mut s = format!("woquerypcscf:{sim_id},{cid},{},{}", v4.len(), v6.len());
            for addr in v4 {
                s.push(',');
                s.push_str(&quote(addr));
            }
            for addr in v6 {
                s.push(',');
                s.push_str(&quote(addr));
            }
            s
        }
        WoaResponse::WoEmGet { sim_id, key, value } => {
            format!("woemget:{sim_id},{},{}", quote(key), quote(value))
        }
        WoaResponse::WoEmSet {
            sim_id,
            key,
            status,
        } => format!("woemset:{sim_id},{},{status}", quote(key)),
        WoaResponse::WoRTimerGet {
            sim_id,
            apn,
            cid,
            seconds,
        } => format!("wortimerget:{sim_id},{},{cid},{seconds}", quote(apn)),
        WoaResponse::WoRTimerSet {
            sim_id,
            apn,
            cid,
            status,
        } => format!("wortimerset:{sim_id},{},{cid},{status}", quote(apn)),
        WoaResponse::SimpleStatus {
            verb,
            sim_id,
            status,
        } => format!("{verb}:{sim_id},{status}"),
        WoaResponse::IpsecEauth {
            status,
            len,
            resp_hex,
        } => format!("ipseceauth:{status},{len},{}", quote(resp_hex)),
        WoaResponse::IpsecStatus { verb, status } => format!("{verb}:{status}"),
        WoaResponse::Raw { verb, args } => format!("{verb}:{args}"),
    }
}

fn format_indication(ind: &WoaIndication) -> String {
    match ind {
        WoaIndication::WoAttachOk {
            sim_id,
            apn,
            cid,
            ipv4,
            ipv6,
            ifname,
            mtu,
            epdg_rat,
            sub_err,
        } => format!(
            "+woattach:{sim_id},{},{cid},0,{},{},{},{mtu},{epdg_rat},{sub_err}",
            quote(apn),
            quote(ipv4),
            quote(ipv6),
            quote(ifname)
        ),
        WoaIndication::WoAttachFail {
            sim_id,
            apn,
            cid,
            err,
            sub_err,
            backoff_sec,
        } => format!(
            "+woattach:{sim_id},{},{cid},{err},{sub_err},{backoff_sec}",
            quote(apn)
        ),
        WoaIndication::WoHolOk {
            sim_id,
            apn,
            cid,
            ipv4,
            ipv6,
            ifname,
            mtu,
            epdg_rat,
            sub_err,
        } => format!(
            "+wohol:{sim_id},{},{cid},0,{},{},{},{mtu},{epdg_rat},{sub_err}",
            quote(apn),
            quote(ipv4),
            quote(ipv6),
            quote(ifname)
        ),
        WoaIndication::WoHolFail {
            sim_id,
            apn,
            cid,
            err,
            sub_err,
            backoff_sec,
        } => format!(
            "+wohol:{sim_id},{},{cid},{err},{sub_err},{backoff_sec}",
            quote(apn)
        ),
        WoaIndication::WoDetach {
            sim_id,
            apn,
            cid,
            status,
        } => format!("+wodetach:{sim_id},{},{cid},{status}", quote(apn)),
        WoaIndication::WoDisconnect {
            sim_id,
            apn,
            cid,
            cause,
            sub_cause,
        } => format!(
            "+wodisconnect:{sim_id},{},{cid},{cause},{sub_cause}",
            quote(apn)
        ),
        WoaIndication::WoPcscf {
            sim_id,
            apn,
            cid,
            v4,
            v6,
        } => format_addr_list_ind("wopcscf", *sim_id, apn, *cid, v4, v6),
        WoaIndication::WoDns {
            sim_id,
            apn,
            cid,
            v4,
            v6,
        } => format_addr_list_ind("wodns", *sim_id, apn, *cid, v4, v6),
        WoaIndication::WoOos {
            sim_id,
            apn,
            cid,
            oos_flag,
        } => format!("+wooos:{sim_id},{},{cid},{oos_flag}", quote(apn)),
        WoaIndication::WoDpdIntvl {
            sim_id,
            apn,
            cid,
            interval_sec,
        } => format!("+wodpdintvl:{sim_id},{},{cid},{interval_sec}", quote(apn)),
        WoaIndication::WoWdrvKeepalive {
            sim_id,
            enable,
            interval,
            src_ip,
            src_port,
            dst_ip,
            dst_port,
        } => format!(
            "+wowdrvkeepalive:{sim_id},{enable},{interval},{},{src_port},{},{dst_port}",
            quote(src_ip),
            quote(dst_ip)
        ),
        WoaIndication::WoRTimerReset { sim_id, apn, cid } => {
            format!("+wortimerreset:{sim_id},{},{cid}", quote(apn))
        }
        WoaIndication::Raw { verb, args } => format!("+{verb}:{args}"),
    }
}

fn format_addr_list_ind(
    verb: &str,
    sim_id: u32,
    apn: &str,
    cid: u32,
    v4: &[String],
    v6: &[String],
) -> String {
    let mut s = format!(
        "+{verb}:{sim_id},{},{cid},{},{}",
        quote(apn),
        v4.len(),
        v6.len()
    );
    for addr in v4 {
        s.push(',');
        s.push_str(&quote(addr));
    }
    for addr in v6 {
        s.push(',');
        s.push_str(&quote(addr));
    }
    s
}
