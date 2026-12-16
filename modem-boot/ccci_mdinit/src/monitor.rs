// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::ioctl::{CCCI_MAGIC_NUM, CCCI_MONITOR_CH_ID};
use std::time::{Duration, Instant};

pub const MONITOR_RECORD_BYTES: usize = 16;
pub const DEFAULT_STORM_WINDOW: Duration = Duration::from_secs(300);

pub const CCCI_MD_MSG_FORCE_STOP_REQUEST: u32 = 0xFAF5_0001;
pub const CCCI_MD_MSG_FLIGHT_STOP_REQUEST: u32 = 0xFAF5_0002;
pub const CCCI_MD_MSG_FORCE_START_REQUEST: u32 = 0xFAF5_0003;
pub const CCCI_MD_MSG_FLIGHT_START_REQUEST: u32 = 0xFAF5_0004;
pub const CCCI_MD_MSG_RESET_REQUEST: u32 = 0xFAF5_0005;
pub const CCCI_MD_MSG_EXCEPTION: u32 = 0xFAF5_0006;
pub const CCCI_MD_MSG_SEND_BATTERY_INFO: u32 = 0xFAF5_0007;
pub const CCCI_MD_MSG_STORE_NVRAM_MD_TYPE: u32 = 0xFAF5_0008;
pub const CCCI_MD_MSG_CFG_UPDATE: u32 = 0xFAF5_0009;
pub const CCCI_MD_MSG_RANDOM_PATTERN: u32 = 0xFAF5_000A;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MonitorParseError {
    RecordLength(usize),
    Magic(u32),
    MonitorChannel(u32),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MonitorEventKind {
    ForceStopRequest,
    FlightStopRequest,
    ForceStartRequest,
    FlightStartRequest,
    ResetRequest,
    Exception,
    SendBatteryInfo,
    StoreNvramMdType,
    CfgUpdate,
    RandomPattern,
    Unsupported(u32),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MonitorMessage {
    pub id: u32,
    pub reserved: u32,
}

impl MonitorMessage {
    pub fn parse(raw: &[u8]) -> Result<Self, MonitorParseError> {
        if raw.len() != MONITOR_RECORD_BYTES {
            return Err(MonitorParseError::RecordLength(raw.len()));
        }
        let magic = u32::from_le_bytes([raw[0], raw[1], raw[2], raw[3]]);
        if magic != CCCI_MAGIC_NUM {
            return Err(MonitorParseError::Magic(magic));
        }
        let id = u32::from_le_bytes([raw[4], raw[5], raw[6], raw[7]]);
        let ch = u32::from_le_bytes([raw[8], raw[9], raw[10], raw[11]]);
        if ch != CCCI_MONITOR_CH_ID {
            return Err(MonitorParseError::MonitorChannel(ch));
        }
        let reserved = u32::from_le_bytes([raw[12], raw[13], raw[14], raw[15]]);
        Ok(Self { id, reserved })
    }

    pub fn encode(self) -> [u8; MONITOR_RECORD_BYTES] {
        let mut out = [0u8; MONITOR_RECORD_BYTES];
        out[0..4].copy_from_slice(&CCCI_MAGIC_NUM.to_le_bytes());
        out[4..8].copy_from_slice(&self.id.to_le_bytes());
        out[8..12].copy_from_slice(&CCCI_MONITOR_CH_ID.to_le_bytes());
        out[12..16].copy_from_slice(&self.reserved.to_le_bytes());
        out
    }

    pub fn kind(self) -> MonitorEventKind {
        match self.id {
            CCCI_MD_MSG_FORCE_STOP_REQUEST => MonitorEventKind::ForceStopRequest,
            CCCI_MD_MSG_FLIGHT_STOP_REQUEST => MonitorEventKind::FlightStopRequest,
            CCCI_MD_MSG_FORCE_START_REQUEST => MonitorEventKind::ForceStartRequest,
            CCCI_MD_MSG_FLIGHT_START_REQUEST => MonitorEventKind::FlightStartRequest,
            CCCI_MD_MSG_RESET_REQUEST => MonitorEventKind::ResetRequest,
            CCCI_MD_MSG_EXCEPTION => MonitorEventKind::Exception,
            CCCI_MD_MSG_SEND_BATTERY_INFO => MonitorEventKind::SendBatteryInfo,
            CCCI_MD_MSG_STORE_NVRAM_MD_TYPE => MonitorEventKind::StoreNvramMdType,
            CCCI_MD_MSG_CFG_UPDATE => MonitorEventKind::CfgUpdate,
            CCCI_MD_MSG_RANDOM_PATTERN => MonitorEventKind::RandomPattern,
            other => MonitorEventKind::Unsupported(other),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ResetBackoff {
    base_ms: u64,
    max_ms: u64,
    max_consecutive_resets: u32,
    consecutive_resets: u32,
}

impl ResetBackoff {
    pub const DEFAULT_BASE_MS: u64 = 500;
    pub const DEFAULT_MAX_MS: u64 = 30_000;
    pub const DEFAULT_MAX_CONSECUTIVE: u32 = 8;

    pub const fn new(base_ms: u64, max_ms: u64, max_consecutive_resets: u32) -> Self {
        Self {
            base_ms,
            max_ms,
            max_consecutive_resets,
            consecutive_resets: 0,
        }
    }

    pub fn next_delay(&mut self) -> Option<Duration> {
        if self.consecutive_resets >= self.max_consecutive_resets {
            return None;
        }
        let shift = self.consecutive_resets.min(16);
        let delay_ms = self
            .base_ms
            .saturating_mul(1u64 << shift)
            .min(self.max_ms);
        self.consecutive_resets = self.consecutive_resets.saturating_add(1);
        Some(Duration::from_millis(delay_ms))
    }

    pub fn record_healthy(&mut self) {
        self.consecutive_resets = 0;
    }

    pub fn consecutive_resets(&self) -> u32 {
        self.consecutive_resets
    }
}

impl Default for ResetBackoff {
    fn default() -> Self {
        Self::new(
            Self::DEFAULT_BASE_MS,
            Self::DEFAULT_MAX_MS,
            Self::DEFAULT_MAX_CONSECUTIVE,
        )
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MonitorAction {
    StopModem { flight_mode: bool },
    StartModem { flight_mode: bool },
    RestartModem { delay: Duration },
    ResetStormHalted { consecutive: u32 },
    MarkException,
    SendBatteryInfo,
    StoreNvramMdType { md_type_hint: u32 },
    ConfigUpdate { need_reset: bool },
    SendRandomPattern { pattern: u32 },
    Ignored(u32),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MonitorIoError {
    Interrupted,
    Eof,
    Os(i32),
}

pub trait MonitorSource {
    fn read_record(&mut self, buf: &mut [u8; MONITOR_RECORD_BYTES]) -> Result<usize, MonitorIoError>;
}

pub trait MonitorSink {
    fn stop_modem(&mut self, flight_mode: bool) -> Result<(), i32>;
    fn start_modem(&mut self, flight_mode: bool) -> Result<(), i32>;
    fn mark_exception(&mut self);
    fn send_battery_info(&mut self) -> Result<(), i32>;
    fn handle_store_md_type(&mut self, reserved: u32);
    fn handle_cfg_update(&mut self, need_reset: bool) -> Result<(), i32>;
    fn send_random_pattern(&mut self, pattern: u32) -> Result<(), i32>;
    fn sleep_backoff(&mut self, duration: Duration);
}

#[derive(Clone, Debug)]
pub struct MonitorDispatcher {
    backoff: ResetBackoff,
    storm_window: Duration,
    healthy_since: Option<Instant>,
}

impl Default for MonitorDispatcher {
    fn default() -> Self {
        Self::new(ResetBackoff::default())
    }
}

impl MonitorDispatcher {
    pub fn new(backoff: ResetBackoff) -> Self {
        Self::with_storm_window(backoff, DEFAULT_STORM_WINDOW)
    }

    pub fn with_storm_window(backoff: ResetBackoff, storm_window: Duration) -> Self {
        Self {
            backoff,
            storm_window,
            healthy_since: None,
        }
    }

    pub fn backoff(&self) -> &ResetBackoff {
        &self.backoff
    }

    pub fn mark_modem_ready(&mut self) {
        self.mark_modem_ready_at(Instant::now());
    }

    pub fn mark_modem_ready_at(&mut self, now: Instant) {
        self.backoff.record_healthy();
        self.healthy_since = Some(now);
    }

    fn maybe_reset_backoff_at(&mut self, now: Instant) {
        if let Some(since) = self.healthy_since {
            if now.saturating_duration_since(since) >= self.storm_window {
                self.backoff.record_healthy();
            }
        }
    }

    pub fn classify(&mut self, msg: MonitorMessage) -> MonitorAction {
        self.classify_at(msg, Instant::now())
    }

    pub fn classify_at(&mut self, msg: MonitorMessage, now: Instant) -> MonitorAction {
        match msg.kind() {
            MonitorEventKind::ForceStopRequest => {
                self.healthy_since = None;
                MonitorAction::StopModem { flight_mode: false }
            }
            MonitorEventKind::FlightStopRequest => {
                self.healthy_since = None;
                MonitorAction::StopModem { flight_mode: true }
            }
            MonitorEventKind::ForceStartRequest => {
                self.backoff.record_healthy();
                MonitorAction::StartModem { flight_mode: false }
            }
            MonitorEventKind::FlightStartRequest => {
                self.backoff.record_healthy();
                MonitorAction::StartModem { flight_mode: true }
            }
            MonitorEventKind::ResetRequest => {
                self.maybe_reset_backoff_at(now);
                self.healthy_since = None;
                match self.backoff.next_delay() {
                    Some(delay) => MonitorAction::RestartModem { delay },
                    None => MonitorAction::ResetStormHalted {
                        consecutive: self.backoff.consecutive_resets(),
                    },
                }
            }
            MonitorEventKind::Exception => {
                self.healthy_since = None;
                MonitorAction::MarkException
            }
            MonitorEventKind::SendBatteryInfo => {
                self.maybe_reset_backoff_at(now);
                MonitorAction::SendBatteryInfo
            }
            MonitorEventKind::StoreNvramMdType => {
                self.maybe_reset_backoff_at(now);
                MonitorAction::StoreNvramMdType {
                    md_type_hint: msg.reserved,
                }
            }
            MonitorEventKind::CfgUpdate => {
                self.maybe_reset_backoff_at(now);
                MonitorAction::ConfigUpdate {
                    need_reset: msg.reserved != 0,
                }
            }
            MonitorEventKind::RandomPattern => {
                self.maybe_reset_backoff_at(now);
                MonitorAction::SendRandomPattern {
                    pattern: msg.reserved,
                }
            }
            MonitorEventKind::Unsupported(raw) => MonitorAction::Ignored(raw),
        }
    }

    pub fn dispatch_message<S: MonitorSink>(
        &mut self,
        msg: MonitorMessage,
        sink: &mut S,
    ) -> MonitorAction {
        self.dispatch_message_with_clock(msg, sink, Instant::now)
    }

    pub fn dispatch_message_at<S: MonitorSink>(
        &mut self,
        msg: MonitorMessage,
        sink: &mut S,
        now: Instant,
    ) -> MonitorAction {
        self.dispatch_message_with_clock(msg, sink, || now)
    }

    fn dispatch_message_with_clock<S, C>(
        &mut self,
        msg: MonitorMessage,
        sink: &mut S,
        mut clock: C,
    ) -> MonitorAction
    where
        S: MonitorSink,
        C: FnMut() -> Instant,
    {
        let action = self.classify_at(msg, clock());
        match action {
            MonitorAction::StopModem { flight_mode } => {
                self.healthy_since = None;
                let _ = sink.stop_modem(flight_mode);
            }
            MonitorAction::StartModem { flight_mode } => {
                if sink.start_modem(flight_mode).is_ok() {
                    self.backoff.record_healthy();
                    self.healthy_since = Some(clock());
                } else {
                    self.healthy_since = None;
                }
            }
            MonitorAction::RestartModem { delay } => {
                let _ = sink.stop_modem(false);
                sink.sleep_backoff(delay);
                if sink.start_modem(false).is_ok() {
                    self.healthy_since = Some(clock());
                } else {
                    self.healthy_since = None;
                }
            }
            MonitorAction::ResetStormHalted { .. } => {
                self.healthy_since = None;
                sink.mark_exception();
            }
            MonitorAction::MarkException => {
                self.healthy_since = None;
                sink.mark_exception();
            }
            MonitorAction::SendBatteryInfo => {
                let _ = sink.send_battery_info();
            }
            MonitorAction::StoreNvramMdType { md_type_hint } => {
                sink.handle_store_md_type(md_type_hint);
            }
            MonitorAction::ConfigUpdate { need_reset } => {
                let _ = sink.handle_cfg_update(need_reset);
            }
            MonitorAction::SendRandomPattern { pattern } => {
                let _ = sink.send_random_pattern(pattern);
            }
            MonitorAction::Ignored(_) => {}
        }
        action
    }

    pub fn run_until<R, S, F>(
        &mut self,
        source: &mut R,
        sink: &mut S,
        mut should_stop: F,
    ) -> Result<usize, MonitorIoError>
    where
        R: MonitorSource,
        S: MonitorSink,
        F: FnMut() -> bool,
    {
        let mut handled = 0usize;
        let mut buf = [0u8; MONITOR_RECORD_BYTES];
        while !should_stop() {
            match source.read_record(&mut buf) {
                Ok(n) if n == MONITOR_RECORD_BYTES => {
                    if let Ok(msg) = MonitorMessage::parse(&buf) {
                        self.dispatch_message(msg, sink);
                        handled += 1;
                    }
                }
                Ok(_) => {}
                Err(MonitorIoError::Interrupted) => continue,
                Err(MonitorIoError::Eof) => return Ok(handled),
                Err(err) => return Err(err),
            }
        }
        Ok(handled)
    }
}
