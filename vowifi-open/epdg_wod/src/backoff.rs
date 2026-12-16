// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::HashMap;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BackoffConfig {
    pub base_secs: u64,
    pub max_backoff_secs: u64,
    pub max_consecutive_failures: u32,
    pub suppressed_cooldown_secs: u64,
}

impl Default for BackoffConfig {
    fn default() -> Self {
        Self {
            base_secs: 5,
            max_backoff_secs: 600,
            max_consecutive_failures: 6,
            suppressed_cooldown_secs: 3600,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FailureKind {
    DnsUnreachable,
    IkeTimeout,
    AuthRejected,
    PeerUnreachable,
    Other,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ResetReason {
    WifiSsidChanged,
    WifiIpChanged,
    WfcToggled,
    FlightModeExited,
    SimChanged,
    ExplicitTimerReset,
    AttachSucceeded,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BackoffDecision {
    Allowed,
    Delayed {
        remaining_secs: u32,
        consecutive_failures: u32,
        suppressed: bool,
    },
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct EntryState {
    consecutive_failures: u32,
    next_allowed_sec: u64,
    suppressed: bool,
    last_plmn: String,
    last_kind: FailureKind,
}

#[derive(Debug, Clone)]
pub struct RetryBackoffController {
    cfg: BackoffConfig,
    entries: HashMap<(u32, String), EntryState>,
}

impl Default for RetryBackoffController {
    fn default() -> Self {
        Self::new(BackoffConfig::default())
    }
}

impl RetryBackoffController {
    pub fn new(cfg: BackoffConfig) -> Self {
        Self {
            cfg,
            entries: HashMap::new(),
        }
    }

    pub fn check_allowed(&self, sim_id: u32, apn: &str, now_secs: u64) -> BackoffDecision {
        let Some(entry) = self.entries.get(&(sim_id, apn.to_string())) else {
            return BackoffDecision::Allowed;
        };
        if now_secs < entry.next_allowed_sec {
            let rem = (entry.next_allowed_sec - now_secs).min(u64::from(u32::MAX)) as u32;
            return BackoffDecision::Delayed {
                remaining_secs: rem,
                consecutive_failures: entry.consecutive_failures,
                suppressed: entry.suppressed,
            };
        }
        BackoffDecision::Allowed
    }

    pub fn record_failure(
        &mut self,
        sim_id: u32,
        apn: &str,
        plmn: &str,
        kind: FailureKind,
        now_secs: u64,
    ) -> u32 {
        let key = (sim_id, apn.to_string());
        let prev_failures = self
            .entries
            .get(&key)
            .map_or(0, |e| e.consecutive_failures);
        let failures = prev_failures.saturating_add(1);

        let is_suppressed = failures >= self.cfg.max_consecutive_failures;
        let delay = if is_suppressed {
            self.cfg.suppressed_cooldown_secs
        } else {
            let shift = (failures - 1).min(20);
            let mult = 1u64 << shift;
            let raw = self.cfg.base_secs.saturating_mul(mult);
            raw.min(self.cfg.max_backoff_secs)
        };

        let next_allowed_sec = now_secs.saturating_add(delay);
        self.entries.insert(
            key,
            EntryState {
                consecutive_failures: failures,
                next_allowed_sec,
                suppressed: is_suppressed,
                last_plmn: plmn.to_string(),
                last_kind: kind,
            },
        );
        delay.min(u64::from(u32::MAX)) as u32
    }

    pub fn set_explicit_timer(&mut self, sim_id: u32, apn: &str, seconds: u32, now_secs: u64) {
        let key = (sim_id, apn.to_string());
        if seconds == 0 {
            self.entries.remove(&key);
            return;
        }
        let next = now_secs.saturating_add(u64::from(seconds));
        let entry = self.entries.entry(key).or_insert_with(|| EntryState {
            consecutive_failures: 1,
            next_allowed_sec: next,
            suppressed: false,
            last_plmn: String::new(),
            last_kind: FailureKind::Other,
        });
        entry.next_allowed_sec = next;
    }

    pub fn remaining_secs(&self, sim_id: u32, apn: &str, now_secs: u64) -> u32 {
        match self.check_allowed(sim_id, apn, now_secs) {
            BackoffDecision::Allowed => 0,
            BackoffDecision::Delayed { remaining_secs, .. } => remaining_secs,
        }
    }

    pub fn record_success(&mut self, sim_id: u32, apn: &str) {
        let _ = self.reset_apn(sim_id, apn, ResetReason::AttachSucceeded);
    }

    pub fn reset_apn(&mut self, sim_id: u32, apn: &str, _reason: ResetReason) -> bool {
        self.entries.remove(&(sim_id, apn.to_string())).is_some()
    }

    pub fn reset_for_sim(&mut self, sim_id: u32, _reason: ResetReason) -> Vec<String> {
        let keys: Vec<(u32, String)> = self
            .entries
            .keys()
            .filter(|(s, _)| *s == sim_id)
            .cloned()
            .collect();
        let mut apns = Vec::with_capacity(keys.len());
        for k in keys {
            self.entries.remove(&k);
            apns.push(k.1);
        }
        apns
    }

    pub fn failure_count(&self, sim_id: u32, apn: &str) -> u32 {
        self.entries
            .get(&(sim_id, apn.to_string()))
            .map_or(0, |e| e.consecutive_failures)
    }

    pub fn is_suppressed(&self, sim_id: u32, apn: &str) -> bool {
        self.entries
            .get(&(sim_id, apn.to_string()))
            .is_some_and(|e| e.suppressed)
    }
}
