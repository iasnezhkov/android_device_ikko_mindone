/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

use crate::power::{CcciIoctl, ModemPowerController, ModemPowerState, PowerAction, POWER_OFF_TIMEOUT_MS};
use crate::types::*;
use mindone_radio_at::engine::{Command, CommandId, Error, Event};
use mindone_radio_at::Channels;
use mindone_radio_state::{model::{Model, Radio, SimCard, Source, Update}, observe, parse};
use std::collections::{BTreeSet, VecDeque};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PowerPolicyAction {
    ResetImsEss,
    ClearImsEssSuppression,
}

#[derive(Clone, Debug, Eq, PartialEq)]
enum Operation {
    Baseband,
    BasebandRaw,
    Imei,
    Identity,
    Svn(bool, String),
    Activity,
    Card,
    Slots,
    CurrentCalls,
    Power(bool),
    ImsCfgFollowup(bool),
    SimpleVoid { channel: u8, command: String },
    ImsRegQuery,
    VopsQuery,
    OemHook { command: String, prefix: String },
    ModemPowerOffEmdt(u64),
    ModemPowerOffEpof(u64),
    SapConnect(i32),
    SapPayload { command: String },
    SapInt { command: String },
    Imsi,
    OpenChannel(String),
    SendSms { tpdu_len: usize, body: String },
}

struct Pending {
    channel: u8,
    id: CommandId,
    request: Request,
    operation: Operation,
    serials: Vec<i32>,
    deadline: u64,
    attempts: u8,
    raw: Vec<String>,
}

pub struct Modem {
    pending: Vec<Pending>,
    responses: VecDeque<Response>,
    serials: BTreeSet<i32>,
    updates: VecDeque<(Source, Update)>,
    ccci_ioctls: VecDeque<CcciIoctl>,
    policy_actions: VecDeque<PowerPolicyAction>,
    power: ModemPowerController,
    power_timeout: Option<(u64, u64)>,
    deferred_radio_on: Vec<(i32, Request, u64)>,
    active_tags: [Option<CommandId>; 9],
    pub tty_mode: i32,
    pub broadcast_config: Vec<GsmBroadcastSmsConfigInfo>,
    pub radio_capability: Option<RadioCapability>,
    pub phone_capability: Option<PhoneCapability>,
    pub imei_type: ImeiType,
    pub reduced_feature_set1: bool,
}

fn engine_error(error: Error) -> RadioError {
    match error {
        Error::Failed | Error::ResyncFailed => RadioError::RadioNotAvailable,
        Error::Timeout => RadioError::GenericFailure,
        _ => RadioError::InternalErr,
    }
}

pub fn modem_error(line: &str) -> RadioError {
    match line {
        "OK" => RadioError::None,
        "ERROR" | "NO CARRIER" => RadioError::GenericFailure,
        value if value.starts_with("+CME ERROR:") || value.starts_with("+CMS ERROR:") => RadioError::ModemErr,
        _ => RadioError::InvalidResponse,
    }
}

fn fields(body: &str) -> Result<Vec<String>, RadioError> {
    let mut fields = Vec::new();
    let mut current = String::new();
    let mut quoted = false;
    for c in body.chars() {
        match c {
            '"' => quoted = !quoted,
            ',' if !quoted => { fields.push(current.trim().into()); current.clear(); }
            _ => current.push(c),
        }
    }
    if quoted { return Err(RadioError::InvalidResponse); }
    fields.push(current.trim().into());
    Ok(fields)
}

fn one(lines: &[String], prefix: &str) -> Result<String, RadioError> {
    if lines.len() != 1 { return Err(RadioError::InvalidResponse); }
    let body = lines[0].strip_prefix(prefix).ok_or(RadioError::InvalidResponse)?;
    let values = fields(body)?;
    if values.len() != 1 || values[0].is_empty() { return Err(RadioError::InvalidResponse); }
    Ok(values[0].clone())
}

fn hex_encode(bytes: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    let mut out = String::with_capacity(bytes.len() * 2);
    for &b in bytes {
        out.push(HEX[(b >> 4) as usize] as char);
        out.push(HEX[(b & 0x0f) as usize] as char);
    }
    out
}

fn hex_decode(text: &str) -> Result<Vec<u8>, RadioError> {
    let clean = text.trim();
    if clean.len() % 2 != 0 || !clean.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err(RadioError::InvalidResponse);
    }
    let mut out = Vec::with_capacity(clean.len() / 2);
    for chunk in clean.as_bytes().chunks_exact(2) {
        let s = std::str::from_utf8(chunk).map_err(|_| RadioError::InvalidResponse)?;
        out.push(u8::from_str_radix(s, 16).map_err(|_| RadioError::InvalidResponse)?);
    }
    Ok(out)
}

fn valid_ascii_token(value: &str, max_len: usize) -> bool {
    !value.is_empty()
        && value.len() <= max_len
        && value.bytes().all(|b| (0x20..=0x7e).contains(&b) && b != b'"' && b != b'\r' && b != b'\n')
}

fn valid_dial_string(value: &str) -> bool {
    !value.is_empty()
        && value.len() <= 80
        && value.bytes().all(|b| b.is_ascii_digit() || matches!(b, b'+' | b'*' | b'#' | b'p' | b'P' | b'w' | b'W' | b','))
}

fn valid_hex_string(value: &str, max_len: usize) -> bool {
    !value.is_empty() && value.len() <= max_len && value.len() % 2 == 0 && value.bytes().all(|b| b.is_ascii_hexdigit())
}

fn allowed_oem_hook_command(command: &str) -> bool {
    if !command.starts_with("AT+") || command.len() > 256
        || command.bytes().any(|b| !(0x20..=0x7e).contains(&b) || b == b';')
    {
        return false;
    }
    const ALLOWLIST: &[&str] = &[
        "AT+EIMSESS=", "AT+ESCREENSTATE=", "AT+EIMSCFG=", "AT+EIMS=", "AT+EIMSDEREG=",
        "AT+CIREG", "AT+CIREP", "AT+EWFCP=", "AT+EIMSPDN=", "AT+ECPI=", "AT+EAIC",
        "AT+EWIFI", "AT+ECFGGET=", "AT+ECFGSET=", "AT+ES3G",
    ];
    ALLOWLIST.iter().any(|prefix| command.starts_with(prefix))
}

pub fn activity(line: &str) -> Result<ActivityStatsInfo, RadioError> {
    let values = fields(line.strip_prefix("+ERFTX:").ok_or(RadioError::InvalidResponse)?)?
        .iter().map(|v| v.parse::<i32>().map_err(|_| RadioError::InvalidResponse)).collect::<Result<Vec<_>, _>>()?;
    if values.len() < 5 || values[0] != 11 || !(0..=5).contains(&values[1]) {
        return Err(RadioError::InvalidResponse);
    }
    let count = values[1] as usize;
    if values.len() != count + 5 || values[2..].iter().any(|v| *v < 0) { return Err(RadioError::InvalidResponse); }
    let mut tx = [0; 5];
    tx[..count].copy_from_slice(&values[2..2 + count]);
    Ok(ActivityStatsInfo {
        sleep_mode_time_ms: values[count + 3],
        idle_mode_time_ms: values[count + 4],
        tech_specific_info: vec![ActivityStatsTechSpecificInfo {
            rat: 0,
            frequency_range: 0,
            txm_mode_time_ms: tx,
            rx_mode_time_ms: values[count + 2],
        }],
    })
}

pub fn slots(line: &str) -> Result<Vec<SimSlotStatus>, RadioError> {
    let values = fields(line.strip_prefix("+ESLOTSINFO:").ok_or(RadioError::InvalidResponse)?)?;
    let count = values[0].parse::<usize>().map_err(|_| RadioError::InvalidResponse)?;
    if count == 0 || count > 8 || values.len() != 1 + 6 * count { return Err(RadioError::InvalidResponse); }
    values[1..].chunks_exact(6).map(|v| {
        if v[0].contains("+CME ERROR:14") || v[0].contains("+CME ERROR: 14") { return Err(RadioError::SimBusy); }
        let logical_slot_id = v[1].parse().map_err(|_| RadioError::InvalidResponse)?;
        let port_active = match v[2].as_str() { "0" => false, "1" => true, _ => return Err(RadioError::InvalidResponse) };
        let card_state = if v[0].contains("+CPIN: CARD_RESTRICTED") { CardState::Restricted }
            else if !v[4].is_empty() || !v[5].is_empty() { CardState::Present } else { CardState::Absent };
        Ok(SimSlotStatus {
            card_state,
            atr: v[3].clone(),
            eid: v[5].to_ascii_uppercase(),
            port_info: vec![SimPortInfo { icc_id: v[4].clone(), logical_slot_id, port_active }],
            supported_mep_mode: 0,
        })
    }).collect()
}

pub fn card_status(lines: &[String]) -> Result<CardStatus, RadioError> {
    let state = one(lines, "+CPIN:")?;
    let (app_state, perso_substate, pin1, pin2) = match state.as_str() {
        "READY" => (5, 0, 0, 0),
        "SIM PIN" | "SIM PIN-DEFER" => (2, 0, 1, 0),
        "SIM PUK" => (3, 0, 4, 0),
        "SIM PIN2" => (5, 0, 0, 1),
        "SIM PUK2" => (5, 0, 0, 4),
        "NETWORK PIN" | "PH-NET PIN" => (4, 3, 0, 0),
        "NETWORK PUK" | "PH-NET PUK" => (4, 8, 0, 0),
        "PH-NETSUB PIN" => (4, 4, 0, 0),
        "PH-NETSUB PUK" => (4, 9, 0, 0),
        "PH-CORP PIN" => (4, 5, 0, 0),
        "PH-CORP PUK" => (4, 10, 0, 0),
        "PH-SP PIN" => (4, 6, 0, 0),
        "PH-SP PUK" => (4, 11, 0, 0),
        "PH-SIM PIN" | "PH-FSIM PIN" | "PH-SIMC PIN" => (4, 7, 0, 0),
        "PH-FSIM PUK" | "PH-SIMC PUK" => (4, 12, 0, 0),
        "PH-NSSP PIN" | "PH-NSSP PUK" => (4, 0, 0, 0),
        "CARD_RESTRICTED" => {
            return Ok(CardStatus {
                card_state: CardState::Restricted,
                universal_pin_state: 0,
                gsm_umts_subscription_app_index: -1,
                cdma_subscription_app_index: -1,
                ims_subscription_app_index: -1,
                applications: Vec::new(),
                atr: String::new(),
                iccid: String::new(),
                eid: String::new(),
                slot_map: SlotPortMapping { physical_slot_id: 0, port_id: 0 },
                supported_mep_mode: 0,
            });
        }
        "EMPTY_EUICC" => {
            return Ok(CardStatus {
                card_state: CardState::Present,
                universal_pin_state: 0,
                gsm_umts_subscription_app_index: -1,
                cdma_subscription_app_index: -1,
                ims_subscription_app_index: -1,
                applications: Vec::new(),
                atr: String::new(),
                iccid: String::new(),
                eid: String::new(),
                slot_map: SlotPortMapping { physical_slot_id: 0, port_id: 0 },
                supported_mep_mode: 0,
            });
        }
        "CARD_REBOOT" => return Err(RadioError::SimBusy),
        _ => return Err(RadioError::InvalidResponse),
    };
    Ok(CardStatus {
        card_state: CardState::Present,
        universal_pin_state: pin1,
        gsm_umts_subscription_app_index: 0,
        cdma_subscription_app_index: -1,
        ims_subscription_app_index: -1,
        applications: vec![AppStatus {
            app_type: 2,
            app_state,
            perso_substate,
            aid_ptr: String::new(),
            app_label_ptr: String::new(),
            pin1_replaced: false,
            pin1,
            pin2,
        }],
        atr: String::new(),
        iccid: String::new(),
        eid: String::new(),
        slot_map: SlotPortMapping { physical_slot_id: 0, port_id: 0 },
        supported_mep_mode: 0,
    })
}

pub fn current_calls(lines: &[String]) -> Result<Vec<Call>, RadioError> {
    let mut calls = Vec::with_capacity(lines.len());
    for line in lines {
        let body = line.strip_prefix("+CLCC:").ok_or(RadioError::InvalidResponse)?;
        let vals = fields(body)?;
        if vals.len() < 5 { return Err(RadioError::InvalidResponse); }
        let index = vals[0].parse::<i32>().map_err(|_| RadioError::InvalidResponse)?;
        let dir = vals[1].parse::<i32>().map_err(|_| RadioError::InvalidResponse)?;
        let state = vals[2].parse::<i32>().map_err(|_| RadioError::InvalidResponse)?;
        let mode = vals[3].parse::<i32>().map_err(|_| RadioError::InvalidResponse)?;
        let mpty = vals[4].parse::<i32>().map_err(|_| RadioError::InvalidResponse)?;
        if !(1..=32).contains(&index) || !(0..=1).contains(&dir) || !(0..=5).contains(&state)
            || mode < 0 || !(0..=1).contains(&mpty)
        {
            return Err(RadioError::InvalidResponse);
        }
        let number = vals.get(5).cloned().unwrap_or_default();
        let toa = match vals.get(6).map(String::as_str) {
            None | Some("") => if number.starts_with('+') { 145 } else { 129 },
            Some(raw) => raw.parse::<i32>().map_err(|_| RadioError::InvalidResponse)?,
        };
        let name = vals.get(7).cloned().unwrap_or_default();
        let number_presentation = match vals.get(9).map(String::as_str) {
            Some("0") => 0,
            Some("1") => 1,
            Some("2") => 2,
            _ => if number.is_empty() { 2 } else { 0 },
        };
        let name_presentation = if name.is_empty() { 2 } else { 0 };
        calls.push(Call {
            state,
            index,
            toa,
            is_mpty: mpty == 1,
            is_mt: dir == 1,
            als: 0,
            is_voice: mode == 0,
            is_voice_privacy: false,
            number,
            number_presentation,
            name,
            name_presentation,
            uus_info: Vec::new(),
            audio_quality: 0,
            forwarded_number: String::new(),
        });
    }
    Ok(calls)
}

impl Modem {
    pub fn new() -> Self {
        Self::new_with_initial_off(false)
    }

    pub fn new_with_initial_off(initial_modem_off: bool) -> Self {
        Self {
            pending: Vec::new(),
            responses: VecDeque::new(),
            serials: BTreeSet::new(),
            updates: VecDeque::new(),
            ccci_ioctls: VecDeque::new(),
            policy_actions: VecDeque::new(),
            power: ModemPowerController::new(initial_modem_off),
            power_timeout: None,
            deferred_radio_on: Vec::new(),
            active_tags: [None; 9],
            tty_mode: 0,
            broadcast_config: Vec::new(),
            radio_capability: None,
            phone_capability: None,
            imei_type: ImeiType::Invalid,
            reduced_feature_set1: true,
        }
    }

    pub fn power(&self) -> &ModemPowerController { &self.power }
    pub fn power_mut(&mut self) -> &mut ModemPowerController { &mut self.power }
    pub fn pop_ccci_ioctl(&mut self) -> Option<CcciIoctl> { self.ccci_ioctls.pop_front() }
    pub fn pop_policy_action(&mut self) -> Option<PowerPolicyAction> { self.policy_actions.pop_front() }
    pub fn next_deadline(&self) -> Option<u64> { self.pending.iter().map(|pending| pending.deadline).min() }
    pub fn power_timeout_deadline(&self) -> Option<u64> { self.power_timeout.map(|(_, deadline)| deadline) }
    pub fn pop_update(&mut self) -> Option<(Source, Update)> { self.updates.pop_front() }

    fn flush_deferred_radio_on(&mut self, now: u64, channels: &mut Channels) {
        const DEFERRED_RADIO_ON_CMD_TIMEOUT_MS: u64 = 5_000;
        let queued = std::mem::take(&mut self.deferred_radio_on);
        for (serial, request, deadline) in queued {
            let cmd_deadline = now.saturating_add(DEFERRED_RADIO_ON_CMD_TIMEOUT_MS).min(deadline);
            self.start(request, Operation::Power(true), vec![serial], cmd_deadline, 0, channels);
        }
    }

    pub fn on_boot_ready(&mut self, now: u64, channels: &mut Channels) {
        let actions = self.power.on_modem_boot_ready();
        if self.power.active_generation() == 0 {
            self.power_timeout = None;
        }
        self.apply_power_actions(actions, now, channels);
        if !self.power.should_report_radio_off() && !self.deferred_radio_on.is_empty() {
            self.flush_deferred_radio_on(now, channels);
        }
    }

    pub fn on_power_timeout(&mut self, now: u64, channels: &mut Channels) -> bool {
        let Some((generation, deadline)) = self.power_timeout else { return false; };
        if now < deadline { return false; }
        self.power_timeout = None;
        let actions = self.power.on_timeout(generation);
        let entered_off = actions.iter().any(|a| matches!(a, PowerAction::Ioctl(CcciIoctl::EnterDeepFlightEnhanced)));
        self.apply_power_actions(actions, now, channels);
        if entered_off || self.power.state() == ModemPowerState::Off {
            self.updates.push_back((Source::PowerResponse, Update::Radio(Radio::Off)));
        }
        if !self.power.should_report_radio_off() && !self.deferred_radio_on.is_empty() {
            self.flush_deferred_radio_on(now, channels);
        }
        true
    }

    pub fn pop_response(&mut self) -> Option<Response> {
        let response = self.responses.pop_front()?;
        self.serials.remove(&response.serial);
        Some(response)
    }

    fn respond(&mut self, serial: i32, result: Result<Value, RadioError>) {
        let (error, value) = match result { Ok(value) => (RadioError::None, Some(value)), Err(error) => (error, None) };
        self.responses.push_back(Response { serial, error, value });
    }

    pub fn reset(&mut self) {
        let serials: Vec<_> = self.pending.drain(..).flat_map(|pending| pending.serials).collect();
        for serial in serials { self.respond(serial, Err(RadioError::RadioNotAvailable)); }
        for (serial, _, _) in std::mem::take(&mut self.deferred_radio_on) {
            self.respond(serial, Err(RadioError::RadioNotAvailable));
        }
        self.updates.clear();
        self.active_tags.fill(None);
        self.power_timeout = None;
        self.power.reset_in_flight();
    }

    fn record_power_actions(&mut self, actions: &[PowerAction], now: u64) -> (bool, bool) {
        let mut saw_emdt = false;
        let mut saw_epof = false;
        for &action in actions {
            match action {
                PowerAction::Ioctl(ioctl) => self.ccci_ioctls.push_back(ioctl),
                PowerAction::SendAt { command: "AT+EMDT=0", .. } => saw_emdt = true,
                PowerAction::SendAt { command: "AT+EPOF", .. } => saw_epof = true,
                PowerAction::ArmTimeout { generation, timeout_ms } => {
                    self.power_timeout = Some((generation, now.saturating_add(timeout_ms)));
                }
                PowerAction::ResetImsEss => self.policy_actions.push_back(PowerPolicyAction::ResetImsEss),
                PowerAction::ClearImsEssSuppression => self.policy_actions.push_back(PowerPolicyAction::ClearImsEssSuppression),
                PowerAction::SendAt { .. } => (),
            }
        }
        (saw_emdt, saw_epof)
    }

    fn apply_power_actions(&mut self, actions: Vec<PowerAction>, now: u64, channels: &mut Channels) {
        let (saw_emdt, saw_epof) = self.record_power_actions(&actions, now);
        if saw_emdt && saw_epof {
            let gen = self.power.active_generation();
            let power_deadline = now.saturating_add(POWER_OFF_TIMEOUT_MS);
            self.start(Request::SetModemPower(false), Operation::ModemPowerOffEmdt(gen), Vec::new(), power_deadline, 0, channels);
        }
    }

    pub fn on_power_predicate_changed(&mut self, airplane_mode_on: bool, wfc_enabled: bool, now: u64, channels: &mut Channels) {
        let actions = self.power.on_predicate_changed(airplane_mode_on, wfc_enabled);
        self.apply_power_actions(actions, now, channels);
    }

    pub fn submit(&mut self, serial: i32, request: Request, now: u64, deadline: u64, channels: &mut Channels, model: &Model) {
        if !self.serials.insert(serial) { return; }
        if matches!(request, Request::SetModemPower(true)) {
            let actions = self.power.on_explicit_modem_power(true);
            self.apply_power_actions(actions, now, channels);
            if !self.power.should_report_radio_off() && !self.deferred_radio_on.is_empty() {
                self.flush_deferred_radio_on(now, channels);
            }
            self.respond(serial, Ok(Value::Void));
            return;
        }
        if model.radio.value == Radio::Unavailable {
            self.respond(serial, Err(RadioError::RadioNotAvailable));
            return;
        }
        let operation = match &request {
            Request::SetRadioPower { on, .. } => {
                let on_val = *on;
                let actions = self.power.on_radio_power_request(on_val);
                self.apply_power_actions(actions, now, channels);
                if !on_val {
                    for (deferred_serial, _, _) in std::mem::take(&mut self.deferred_radio_on) {
                        self.respond(deferred_serial, Err(RadioError::GenericFailure));
                    }
                    if self.power.should_report_radio_off() {
                        self.updates.push_back((Source::PowerResponse, Update::Radio(Radio::Off)));
                        self.respond(serial, Ok(Value::Void));
                        return;
                    }
                } else if self.power.state() == ModemPowerState::PoweringOff {
                    self.deferred_radio_on.push((serial, request, deadline));
                    return;
                }
                Some(Operation::Power(on_val))
            }
            Request::GetBasebandVersion => Some(Operation::Baseband),
            Request::GetImei => Some(Operation::Imei),
            Request::GetDeviceIdentity => Some(Operation::Identity),
            Request::GetModemActivityInfo => Some(Operation::Activity),
            Request::GetIccCardStatus if model.sim.value.card != SimCard::Absent => Some(Operation::Card),
            Request::GetSimSlotsStatus => Some(Operation::Slots),
            Request::GetCurrentCalls => Some(Operation::CurrentCalls),
            Request::SetImsCfg(cfg) => {
                let any = cfg.volte || cfg.vilte || cfg.vowifi || cfg.viwifi || cfg.sms || cfg.eims;
                let cmd = format!(
                    "AT+EIMSCFG={},{},{},{},{},{}",
                    u8::from(cfg.volte), u8::from(cfg.vilte), u8::from(cfg.vowifi),
                    u8::from(cfg.viwifi), u8::from(cfg.sms), u8::from(cfg.eims),
                );
                let result = Command::new(&cmd, None, 0, deadline)
                    .and_then(|command| channels.get_mut(8).ok_or(Error::Configuration)?.enqueue(command));
                match result {
                    Ok(id) => self.pending.push(Pending {
                        channel: 8, id, request, operation: Operation::ImsCfgFollowup(any),
                        serials: vec![serial], deadline, attempts: 0, raw: Vec::new(),
                    }),
                    Err(error) => self.respond(serial, Err(engine_error(error))),
                }
                return;
            }
            Request::SetImsEnabled(on) => Some(Operation::SimpleVoid {
                channel: 8,
                command: format!("AT+EIMS={}", u8::from(*on)),
            }),
            Request::SetImsRegistrationReport => Some(Operation::SimpleVoid {
                channel: 8,
                command: "AT+CIREG=2".into(),
            }),
            Request::GetImsRegistrationState => Some(Operation::ImsRegQuery),
            Request::SetWfcProfile(profile) if (0..=4).contains(profile) => Some(Operation::SimpleVoid {
                channel: 8,
                command: format!("AT+EWFCP={profile}"),
            }),
            Request::SetWfcProfile(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SetImsBearerNotification(on) => Some(Operation::SimpleVoid {
                channel: 3,
                command: format!("AT+EIMSPDN= \"onoff\", {}", u8::from(*on)),
            }),
            Request::ImsBearerStateConfirm { aid, status, .. } if *aid >= 0 && *status >= 0 => {
                Some(Operation::SimpleVoid {
                    channel: 3,
                    command: format!("AT+EIMSPDN= \"confirm\", {aid}, {status}"),
                })
            }
            Request::ImsBearerStateConfirm { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::QueryVopsStatus => Some(Operation::VopsQuery),
            Request::ControlCall { call_id, mode } if *call_id >= 0 && (0..=16).contains(mode) => {
                Some(Operation::SimpleVoid {
                    channel: 8,
                    command: format!("AT+ECCTRL={call_id},{mode}"),
                })
            }
            Request::ControlCall { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::ForceReleaseCall(call_id) if *call_id > 0 && *call_id <= 32 => {
                Some(Operation::SimpleVoid {
                    channel: 8,
                    command: format!("AT+ECHLD=1{call_id}"),
                })
            }
            Request::ForceReleaseCall(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::NotifyEpdgScreenState(state) if *state == 0 || *state == 1 => {
                Some(Operation::SimpleVoid {
                    channel: 3,
                    command: format!("AT+ESCREENSTATE={state}"),
                })
            }
            Request::NotifyEpdgScreenState(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SetWifiEnabled { ifname, enabled, is_flight_mode }
                if valid_ascii_token(ifname, 32) && (*enabled == 0 || *enabled == 1) && (*is_flight_mode == 0 || *is_flight_mode == 1) => {
                Some(Operation::SimpleVoid {
                    channel: 3,
                    command: format!("AT+EWIFIEN=\"{ifname}\",{enabled},{is_flight_mode}"),
                })
            }
            Request::SetWifiEnabled { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SetWifiSignalLevel { rssi, snr } if (-150..=0).contains(rssi) && (-50..=100).contains(snr) => {
                Some(Operation::SimpleVoid {
                    channel: 3,
                    command: format!("AT+EWIFISIGLVL={rssi},{snr}"),
                })
            }
            Request::SetWifiSignalLevel { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SetCallIndication { mode, call_id, seq_number, cause }
                if (0..=1).contains(mode) && *call_id > 0 && *seq_number >= 0 => {
                let command = if *mode == 1 && *cause > 0 {
                    format!("AT+EAIC={mode},{call_id},{seq_number},{cause}")
                } else {
                    format!("AT+EAIC={mode},{call_id},{seq_number}")
                };
                Some(Operation::SimpleVoid { channel: 8, command })
            }
            Request::SetCallIndication { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::HangupAll => Some(Operation::SimpleVoid { channel: 8, command: "AT+ECHUP".into() }),
            Request::HangupWithReason { call_id, cause } if *call_id > 0 && *cause >= 0 => {
                Some(Operation::SimpleVoid {
                    channel: 8,
                    command: format!("AT+ECHLD=1{call_id},{cause}"),
                })
            }
            Request::HangupWithReason { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SetModemPower(false) => {
                for (deferred_serial, _, _) in std::mem::take(&mut self.deferred_radio_on) {
                    self.respond(deferred_serial, Err(RadioError::RadioNotAvailable));
                }
                let actions = self.power.on_explicit_modem_power(false);
                self.record_power_actions(&actions, now);
                Some(Operation::ModemPowerOffEmdt(self.power.active_generation()))
            }
            Request::SendOemHookStrings(strings) => {
                let Some(cmd) = strings.first() else {
                    self.respond(serial, Err(RadioError::InvalidArguments));
                    return;
                };
                if !allowed_oem_hook_command(cmd) {
                    self.respond(serial, Err(RadioError::RequestNotSupported));
                    return;
                }
                let prefix = strings.get(1).cloned().unwrap_or_default();
                if !prefix.is_empty() && !valid_ascii_token(&prefix, 64) {
                    self.respond(serial, Err(RadioError::InvalidArguments));
                    return;
                }
                Some(Operation::OemHook { command: cmd.clone(), prefix })
            }
            Request::SapConnect(max_size) if *max_size > 0 => Some(Operation::SapConnect(*max_size)),
            Request::SapConnect(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SapDisconnect => Some(Operation::SimpleVoid { channel: 6, command: "AT+EBTSAP=0".into() }),
            Request::SapApdu(bytes) if !bytes.is_empty() && bytes.len() <= 512 => {
                Some(Operation::SapPayload { command: format!("AT+EBTSAP=5,0,\"{}\"", hex_encode(bytes)) })
            }
            Request::SapApdu(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SapTransferAtr => Some(Operation::SapPayload { command: "AT+EBTSAP=4,0".into() }),
            Request::SapPower(on) => Some(Operation::SapInt { command: format!("AT+EBTSAP=2,{}", u8::from(*on)) }),
            Request::SapResetSim => Some(Operation::SapInt { command: "AT+EBTSAP=3".into() }),
            Request::SapTransferCardReaderStatus => Some(Operation::SapInt { command: "AT+EBTSAP=4,1".into() }),
            Request::GetImsiForApp => Some(Operation::Imsi),
            Request::IccOpenLogicalChannel(aid) if valid_hex_string(aid, 64) => Some(Operation::OpenChannel(aid.clone())),
            Request::IccOpenLogicalChannel(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::IccCloseLogicalChannel(ch) if *ch > 0 => {
                Some(Operation::SimpleVoid { channel: 6, command: format!("AT+CCHC={ch}") })
            }
            Request::IccCloseLogicalChannel(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::Dial { address, .. } if valid_dial_string(address) => {
                Some(Operation::SimpleVoid { channel: 8, command: format!("ATD{address};") })
            }
            Request::Dial { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::Answer => Some(Operation::SimpleVoid { channel: 8, command: "ATA".into() }),
            Request::Hangup(index) if *index > 0 && *index <= 32 => {
                Some(Operation::SimpleVoid { channel: 8, command: format!("AT+CHLD=1{index}") })
            }
            Request::Hangup(_) => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::DeactivateDataCall { cid, .. } if *cid > 0 => {
                Some(Operation::SimpleVoid { channel: 3, command: format!("AT+CGACT=0,{cid}") })
            }
            Request::DeactivateDataCall { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::SendSms { smsc_pdu, pdu }
                if valid_hex_string(pdu, 512)
                    && (smsc_pdu.is_empty() || valid_hex_string(smsc_pdu, 128)) =>
            {
                let tpdu_len = pdu.len() / 2;
                let smsc = if smsc_pdu.is_empty() { "00" } else { smsc_pdu.as_str() };
                Some(Operation::SendSms { tpdu_len, body: format!("{smsc}{pdu}") })
            }
            Request::SendSms { .. } => { self.respond(serial, Err(RadioError::InvalidArguments)); return; }
            Request::AcknowledgeLastIncomingGsmSms { success, cause } => {
                let command = if *success {
                    "AT+CNMA=1, 2, \"0000\"".into()
                } else {
                    format!("AT+CNMA=2, 3, \"00{:02X}00\"", (*cause & 0xff) as u8)
                };
                Some(Operation::SimpleVoid { channel: 6, command })
            }
            _ => None,
        };
        if let Some(operation) = operation {
            if matches!(
                operation,
                Operation::Baseband | Operation::Imei | Operation::Identity | Operation::Activity | Operation::Card | Operation::Slots | Operation::CurrentCalls
            ) {
                if let Some(pending) = self.pending.iter_mut().find(|pending| pending.request == request) {
                    pending.serials.push(serial);
                    return;
                }
            }
            let effective_deadline = if matches!(operation, Operation::ModemPowerOffEmdt(_)) {
                now.saturating_add(POWER_OFF_TIMEOUT_MS)
            } else {
                deadline
            };
            self.start(request, operation, vec![serial], effective_deadline, 0, channels);
            return;
        }
        let result = match request {
            Request::SendDeviceState(DeviceStateType::LowDataExpected, _) => Ok(Value::Void),
            Request::GetRadioCapability => self.radio_capability.clone().map(Value::Capability).ok_or(RadioError::RequestNotSupported),
            Request::GetPhoneCapability => self.phone_capability.clone().map(Value::Phone).ok_or(RadioError::RequestNotSupported),
            Request::GetHalDeviceCapabilities => Ok(Value::ReducedFeatureSet1(self.reduced_feature_set1)),
            Request::GetIccCardStatus => Ok(Value::Card(CardStatus::absent())),
            Request::SetTtyMode(mode) if (0..=3).contains(&mode) => { self.tty_mode = mode; Ok(Value::Void) }
            Request::SetTtyMode(_) => Err(RadioError::InvalidArguments),
            Request::SetGsmBroadcastConfig(config) => {
                self.broadcast_config = config;
                Err(RadioError::GenericFailure)
            }
            Request::SetDataProfile { profile_count: 0 } => Ok(Value::Void),
            Request::SetNullCipherAndIntegrityEnabled(_) | Request::SetSecurityAlgorithmsUpdatedEnabled(_)
                | Request::SetCellularIdentifierDisclosedEnabled(_) => Err(RadioError::ModemErr),
            Request::SetPreferredDataModem(0) => Ok(Value::Void),
            Request::SetPreferredDataModem(_) => Err(RadioError::InvalidArguments),
            Request::GetVoiceRadioTechnology => Ok(Value::VoiceRadioTechnology(1)),
            _ => Err(RadioError::RequestNotSupported),
        };
        self.respond(serial, result);
    }

    fn start(&mut self, request: Request, operation: Operation, serials: Vec<i32>, deadline: u64, attempts: u8, channels: &mut Channels) {
        let (channel, text, prefix): (u8, String, String) = match &operation {
            Operation::Baseband => (1, "AT+CGMR".into(), "+CGMR:".into()),
            Operation::BasebandRaw => (1, "AT+CGMR".into(), String::new()),
            Operation::Imei | Operation::Identity => (1, "AT+CGSN".into(), String::new()),
            Operation::Svn(_, _) => (1, "AT+EGMR=0,9".into(), "+EGMR:".into()),
            Operation::Activity => (1, "AT+ERFTX=11".into(), "+ERFTX:".into()),
            Operation::Card => (6, "AT+CPIN?".into(), "+CPIN:".into()),
            Operation::Slots => (6, "AT+ESLOTSINFO?".into(), "+ESLOTSINFO:".into()),
            Operation::CurrentCalls => (8, "AT+CLCC".into(), "+CLCC:".into()),
            Operation::Power(true) => (8, "AT+EFUN=1".into(), String::new()),
            Operation::Power(false) => (8, "AT+EFUN=0".into(), String::new()),
            Operation::ImsCfgFollowup(on) => (8, format!("AT+EIMS={}", u8::from(*on)), String::new()),
            Operation::SimpleVoid { channel, command } => (*channel, command.clone(), String::new()),
            Operation::ImsRegQuery => (8, "AT+CIREG?".into(), "+CIREG:".into()),
            Operation::VopsQuery => (8, "AT+CIREP?".into(), "+CIREP:".into()),
            Operation::OemHook { command, prefix } => (8, command.clone(), prefix.clone()),
            Operation::ModemPowerOffEmdt(_) => (8, "AT+EMDT=0".into(), String::new()),
            Operation::ModemPowerOffEpof(_) => (8, "AT+EPOF".into(), String::new()),
            Operation::SapConnect(_) => (6, "AT+EBTSAP=1".into(), "+EBTSAP:".into()),
            Operation::SapPayload { command } => (6, command.clone(), "+EBTSAP:".into()),
            Operation::SapInt { command } => (6, command.clone(), "+EBTSAP:".into()),
            Operation::Imsi => (6, "AT+CIMI".into(), String::new()),
            Operation::OpenChannel(aid) => (6, format!("AT+CCHO=\"{aid}\""), "+CCHO:".into()),
            Operation::SendSms { tpdu_len, .. } => (6, format!("AT+CMGS={tpdu_len}"), "+CMGS:".into()),
        };
        let raw_capture = matches!(
            operation,
            Operation::BasebandRaw | Operation::Imei | Operation::Identity | Operation::Imsi
        );
        let pdu_body = match &operation {
            Operation::SendSms { body, .. } => Some(body.as_str()),
            _ => None,
        };
        let result = Command::new(&text, (!prefix.is_empty()).then_some(prefix.as_str()), 32, deadline)
            .and_then(|command| {
                let command = if raw_capture { command.with_raw_intermediates() } else { command };
                match pdu_body {
                    Some(body) => command.with_pdu_body(body),
                    None => Ok(command),
                }
            })
            .and_then(|command| channels.get_mut(channel).ok_or(Error::Configuration)?.enqueue(command));
        match result {
            Ok(id) => self.pending.push(Pending { channel, id, request, operation, serials, deadline, attempts, raw: Vec::new() }),
            Err(error) => { for serial in serials { self.respond(serial, Err(engine_error(error))); } }
        }
    }

    pub fn on_event(&mut self, channel: u8, event: &Event, now: u64, channels: &mut Channels, _model: &Model) {
        match event {
            Event::Urc { line, registered } => {
                let active = channels.get(channel).and_then(|engine| engine.active_id());
                if let Some(slot) = self.active_tags.get_mut(channel as usize) {
                    *slot = active;
                }
                if !*registered && !line.starts_with('+') {
                    if let Some(active_id) = active {
                        if let Some(pending) = self.pending.iter_mut().find(|p| p.channel == channel && p.id == active_id) {
                            if matches!(
                                pending.operation,
                                Operation::BasebandRaw | Operation::Imei | Operation::Identity | Operation::Imsi
                            ) && pending.raw.len() < 33
                            {
                                pending.raw.push(line.clone());
                            }
                        }
                    }
                }
            }
            Event::Completed(response) => {
                if let Some(slot) = self.active_tags.get_mut(channel as usize) {
                    if *slot == Some(response.id) {
                        *slot = None;
                    }
                }
                let Some(position) = self.pending.iter().position(|p| p.channel == channel && p.id == response.id) else { return; };
                let pending = self.pending.remove(position);
                let mut lines = response.intermediates.clone();
                lines.extend(pending.raw.iter().cloned());
                if matches!(pending.operation, Operation::BasebandRaw | Operation::Imei | Operation::Identity | Operation::Imsi | Operation::Power(_)) {
                    lines.retain(|line| !["+ESIMS:", "+EUSIM:", "+ECPIN:", "+CPIN:"].iter().any(|prefix| line.starts_with(prefix)));
                }
                let error = match &response.result { Ok(ref line) => modem_error(line), Err(error) => engine_error(*error) };
                let final_line = response.result.as_ref().map(String::as_str).unwrap_or("");
                let cme = final_line.strip_prefix("+CME ERROR:").and_then(|v| v.trim().parse::<i32>().ok());
                if error == RadioError::None {
                    for line in &lines {
                        if let Some(update) = observe::line(line) { self.updates.push_back((Source::Query, update)); }
                    }
                }
                if let Some(update) = observe::line(final_line) { self.updates.push_back((Source::Query, update)); }
                if error == RadioError::None && pending.operation == Operation::Baseband && lines.is_empty() {
                    self.start(pending.request, Operation::BasebandRaw, pending.serials, pending.deadline, pending.attempts, channels);
                    return;
                }
                if let Operation::ImsCfgFollowup(on) = pending.operation {
                    if error == RadioError::None {
                        self.start(
                            pending.request,
                            Operation::SimpleVoid { channel: 8, command: format!("AT+EIMS={}", u8::from(on)) },
                            pending.serials,
                            pending.deadline,
                            pending.attempts,
                            channels,
                        );
                        return;
                    }
                }
                if let Operation::ModemPowerOffEmdt(gen) = pending.operation {
                    if gen != 0
                        && gen == self.power.active_generation()
                        && self.power.state() == ModemPowerState::PoweringOff
                    {
                        let power_deadline = now.saturating_add(POWER_OFF_TIMEOUT_MS);
                        self.start(pending.request, Operation::ModemPowerOffEpof(gen), pending.serials, power_deadline, pending.attempts, channels);
                    } else {
                        for serial in pending.serials {
                            self.respond(serial, Err(RadioError::GenericFailure));
                        }
                    }
                    return;
                }
                if let Operation::ModemPowerOffEpof(gen) = pending.operation {
                    let gen_matches = gen != 0
                        && gen == self.power.active_generation()
                        && self.power.state() == ModemPowerState::PoweringOff;
                    if gen_matches {
                        let actions = self.power.on_epof_complete(error == RadioError::None);
                        if self.power.active_generation() == 0 {
                            self.power_timeout = None;
                        }
                        self.apply_power_actions(actions, now, channels);
                        if error == RadioError::None {
                            self.updates.push_back((Source::PowerResponse, Update::Radio(Radio::Off)));
                        }
                        if !self.power.should_report_radio_off() && !self.deferred_radio_on.is_empty() {
                            self.flush_deferred_radio_on(now, channels);
                        }
                    }
                    let result = if gen_matches && error == RadioError::None {
                        Ok(Value::Void)
                    } else if error != RadioError::None {
                        Err(error)
                    } else {
                        Err(RadioError::GenericFailure)
                    };
                    for serial in pending.serials { self.respond(serial, result.clone()); }
                    return;
                }
                let result = if pending.operation == Operation::Card && cme == Some(10) {
                    Ok(Value::Card(CardStatus::absent()))
                } else if error != RadioError::None {
                    Err(match (&pending.operation, cme) {
                        (Operation::Power(_), Some(54)) => RadioError::OperationNotAllowed,
                        (Operation::Card, Some(14)) => RadioError::SimBusy,
                        (Operation::Card, Some(13 | 15)) => RadioError::SimErr,
                        _ if error == RadioError::RadioNotAvailable => error,
                        (Operation::Power(_), _) => RadioError::OemError1,
                        (Operation::Baseband | Operation::BasebandRaw | Operation::Activity, _) => RadioError::GenericFailure,
                        (Operation::Imei | Operation::Identity | Operation::Svn(_, _), _) => RadioError::EmptyRecord,
                        (Operation::Slots, _) => RadioError::RequestNotSupported,
                        _ => error,
                    })
                } else {
                    match &pending.operation {
                        Operation::Baseband => one(&lines, "+CGMR:").map(Value::Baseband),
                        Operation::BasebandRaw => one(&lines, "").map(Value::Baseband),
                        Operation::Imei | Operation::Identity => match one(&lines, "") {
                            Ok(imei) if imei.len() == 15 && imei.bytes().all(|v| v.is_ascii_digit()) => {
                                let identity = pending.operation == Operation::Identity;
                                self.start(pending.request, Operation::Svn(identity, imei), pending.serials, pending.deadline, pending.attempts, channels);
                                return;
                            }
                            _ => Err(RadioError::InvalidResponse),
                        },
                        Operation::Svn(identity, imei) => one(&lines, "+EGMR:").and_then(|svn| {
                            if svn.len() != 2 || !svn.bytes().all(|v| v.is_ascii_digit()) { return Err(RadioError::InvalidResponse); }
                            Ok(if *identity {
                                Value::Identity(DeviceIdentity { imei: imei.clone(), imeisv: svn, esn: String::new(), meid: String::new() })
                            } else {
                                Value::Imei(ImeiInfo { kind: self.imei_type, imei: imei.clone(), svn })
                            })
                        }),
                        Operation::Activity if lines.len() == 1 => activity(&lines[0]).map(Value::Activity),
                        Operation::Slots if lines.len() == 1 => slots(&lines[0]).map(Value::Slots),
                        Operation::CurrentCalls => current_calls(&lines).map(Value::CurrentCalls),
                        Operation::Card => card_status(&lines).map(Value::Card),
                        Operation::Power(on) => {
                            self.updates.push_back((Source::PowerResponse, Update::Radio(if *on { Radio::On } else { Radio::Off })));
                            let actions = self.power.on_radio_power_complete(*on, true);
                            if self.power.active_generation() == 0 {
                                self.power_timeout = None;
                            }
                            self.apply_power_actions(actions, now, channels);
                            Ok(Value::Void)
                        }
                        Operation::SimpleVoid { .. } => Ok(Value::Void),
                        Operation::ImsRegQuery if lines.len() == 1 => parse::cireg(&lines[0], parse::Context::Solicited)
                            .map_err(|_| RadioError::InvalidResponse)
                            .map(|reg| {
                                self.updates.push_back((Source::Query, Update::ImsRegistration(reg)));
                                Value::ImsRegistration(ImsRegState { registered: reg.registered, ext_info: reg.ext_info })
                            }),
                        Operation::VopsQuery if lines.len() == 1 => {
                            let body = lines[0].strip_prefix("+CIREP:").ok_or(RadioError::InvalidResponse);
                            body.and_then(fields).and_then(|vals| {
                                let idx = if vals.len() >= 2 { 1 } else { 0 };
                                vals.get(idx)
                                    .and_then(|v| v.parse::<i32>().ok())
                                    .map(Value::Integer)
                                    .ok_or(RadioError::InvalidResponse)
                            })
                        }
                        Operation::OemHook { .. } => Ok(Value::Strings(lines)),
                        Operation::SapConnect(max_size) => {
                            let result_code = lines.first()
                                .and_then(|l| l.strip_prefix("+EBTSAP:"))
                                .and_then(|b| fields(b).ok())
                                .and_then(|v| v.first().and_then(|n| n.parse::<i32>().ok()))
                                .unwrap_or(0);
                            Ok(Value::SapConnect(SapConnectResult { result_code, max_msg_size: *max_size }))
                        }
                        Operation::SapPayload { .. } => (|| -> Result<Value, RadioError> {
                            let bytes = if let Some(line) = lines.first() {
                                let body = line.strip_prefix("+EBTSAP:").ok_or(RadioError::InvalidResponse)?;
                                let vals = fields(body)?;
                                let hex = vals.last().map(String::as_str).unwrap_or("");
                                if hex.is_empty() { Vec::new() } else { hex_decode(hex)? }
                            } else {
                                Vec::new()
                            };
                            Ok(Value::SapPayload(SapPayloadResult { result_code: 0, bytes }))
                        })(),
                        Operation::SapInt { .. } => {
                            let code = lines.first()
                                .and_then(|l| l.strip_prefix("+EBTSAP:"))
                                .and_then(|b| fields(b).ok())
                                .and_then(|v| v.last().and_then(|n| n.parse::<i32>().ok()))
                                .unwrap_or(0);
                            Ok(Value::Integer(code))
                        }
                        Operation::Imsi => one(&lines, "").and_then(|imsi| {
                            if (14..=15).contains(&imsi.len()) && imsi.bytes().all(|b| b.is_ascii_digit()) {
                                Ok(Value::Text(imsi))
                            } else {
                                Err(RadioError::InvalidResponse)
                            }
                        }),
                        Operation::OpenChannel(_) => one(&lines, "+CCHO:")
                            .and_then(|v| v.parse::<i32>().map(Value::Integer).map_err(|_| RadioError::InvalidResponse)),
                        Operation::SendSms { .. } => one(&lines, "+CMGS:")
                            .and_then(|v| v.parse::<i32>().map(Value::Integer).map_err(|_| RadioError::InvalidResponse)),
                        _ => Err(RadioError::InvalidResponse),
                    }
                };
                if pending.operation == Operation::Slots && result == Err(RadioError::SimBusy) {
                    if pending.attempts < 29 {
                        self.start(pending.request, pending.operation, pending.serials, pending.deadline, pending.attempts + 1, channels);
                        return;
                    }
                    for serial in pending.serials { self.respond(serial, Err(RadioError::SimErr)); }
                } else {
                    for serial in pending.serials { self.respond(serial, result.clone()); }
                }
            }
            Event::Error(Error::Failed | Error::ResyncFailed) => { self.reset(); }
            _ => (),
        }
    }
}
