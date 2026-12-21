/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

pub const POWER_OFF_TIMEOUT_MS: u64 = 15_000;
pub const POWER_ON_TIMEOUT_MS: u64 = 3_000;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum CcciIoctl {
    SetEfun(u32),
    RildPowerOffMd,
    EnterDeepFlightEnhanced,
    LeaveDeepFlightEnhanced,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ModemPowerState {
    On,
    PoweringOff,
    Off,
    PoweringOn,
    Unknown,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PowerAction {
    Ioctl(CcciIoctl),
    SendAt { channel: u8, command: &'static str },
    ArmTimeout { generation: u64, timeout_ms: u64 },
    ResetImsEss,
    ClearImsEssSuppression,
}

pub struct ModemPowerController {
    state: ModemPowerState,
    airplane_mode_on: bool,
    wfc_enabled: bool,
    radio_off_requested: bool,
    radio_on_pending: bool,
    airplane_powered_off: bool,
    predicate_dirty: bool,
    next_generation: u64,
    active_generation: u64,
    last_synthetic_generation: u64,
}

impl ModemPowerController {
    pub fn new(initial_modem_off: bool) -> Self {
        Self {
            state: if initial_modem_off { ModemPowerState::Off } else { ModemPowerState::Unknown },
            airplane_mode_on: false,
            wfc_enabled: false,
            radio_off_requested: false,
            radio_on_pending: false,
            airplane_powered_off: false,
            predicate_dirty: false,
            next_generation: 0,
            active_generation: 0,
            last_synthetic_generation: 0,
        }
    }

    pub fn state(&self) -> ModemPowerState { self.state }
    pub fn should_power_off_for_airplane(&self) -> bool { self.airplane_mode_on && !self.wfc_enabled }
    pub fn should_report_radio_off(&self) -> bool {
        matches!(self.state, ModemPowerState::PoweringOff | ModemPowerState::Off)
    }
    pub fn active_generation(&self) -> u64 { self.active_generation }

    pub fn reset_in_flight(&mut self) {
        self.active_generation = 0;
        self.predicate_dirty = false;
        self.radio_on_pending = false;
        if matches!(self.state, ModemPowerState::PoweringOff | ModemPowerState::PoweringOn) {
            self.state = ModemPowerState::Unknown;
            self.airplane_powered_off = false;
        }
    }

    fn reconcile_predicate(&mut self) -> Vec<PowerAction> {
        if (!self.predicate_dirty && !self.radio_on_pending)
            || self.active_generation != 0
            || matches!(self.state, ModemPowerState::PoweringOff | ModemPowerState::PoweringOn)
        {
            return Vec::new();
        }
        if self.radio_on_pending {
            self.radio_on_pending = false;
            self.predicate_dirty = false;
            if matches!(self.state, ModemPowerState::Off | ModemPowerState::Unknown) {
                return self.start_power_on();
            }
            return Vec::new();
        }
        self.predicate_dirty = false;
        if self.should_power_off_for_airplane() {
            if self.radio_off_requested
                && matches!(self.state, ModemPowerState::On | ModemPowerState::Unknown)
            {
                return self.start_power_off(true);
            }
        } else if self.state == ModemPowerState::Off && self.airplane_powered_off {
            return self.start_power_on();
        }
        Vec::new()
    }

    fn start_power_off(&mut self, airplane_triggered: bool) -> Vec<PowerAction> {
        self.next_generation = self.next_generation.saturating_add(1);
        let gen = self.next_generation;
        self.active_generation = gen;
        self.last_synthetic_generation = gen;
        self.state = ModemPowerState::PoweringOff;
        self.airplane_powered_off = airplane_triggered;
        vec![
            PowerAction::ArmTimeout { generation: gen, timeout_ms: POWER_OFF_TIMEOUT_MS },
            PowerAction::Ioctl(CcciIoctl::RildPowerOffMd),
            PowerAction::SendAt { channel: 8, command: "AT+EMDT=0" },
            PowerAction::SendAt { channel: 8, command: "AT+EPOF" },
        ]
    }

    fn start_power_on(&mut self) -> Vec<PowerAction> {
        self.next_generation = self.next_generation.saturating_add(1);
        let gen = self.next_generation;
        self.active_generation = gen;
        self.last_synthetic_generation = gen;
        self.state = ModemPowerState::PoweringOn;
        self.airplane_powered_off = false;
        vec![
            PowerAction::ArmTimeout { generation: gen, timeout_ms: POWER_ON_TIMEOUT_MS },
            PowerAction::Ioctl(CcciIoctl::LeaveDeepFlightEnhanced),
        ]
    }

    pub fn on_radio_power_request(&mut self, on: bool) -> Vec<PowerAction> {
        if !on {
            self.radio_off_requested = true;
            self.radio_on_pending = false;
            return Vec::new();
        }
        self.radio_off_requested = false;
        if self.state == ModemPowerState::PoweringOff {
            self.radio_on_pending = true;
            return Vec::new();
        }
        self.radio_on_pending = false;
        if matches!(self.state, ModemPowerState::Off | ModemPowerState::Unknown) {
            return self.start_power_on();
        }
        Vec::new()
    }

    pub fn on_radio_power_complete(&mut self, on: bool, success: bool) -> Vec<PowerAction> {
        let mut actions = Vec::new();
        if !success {
            return actions;
        }
        actions.push(PowerAction::Ioctl(CcciIoctl::SetEfun(u32::from(on))));
        if on {
            self.state = ModemPowerState::On;
            self.active_generation = 0;
            self.airplane_powered_off = false;
            actions.push(PowerAction::ClearImsEssSuppression);
            actions.extend(self.reconcile_predicate());
        } else if self.should_power_off_for_airplane()
            && matches!(self.state, ModemPowerState::On | ModemPowerState::Unknown)
            && self.active_generation == 0
        {
            self.predicate_dirty = false;
            actions.extend(self.start_power_off(true));
        } else if self.should_power_off_for_airplane()
            && self.state == ModemPowerState::PoweringOn
        {
            self.predicate_dirty = true;
        } else {
            actions.extend(self.reconcile_predicate());
        }
        actions
    }

    pub fn on_explicit_modem_power(&mut self, on: bool) -> Vec<PowerAction> {
        if !on {
            self.radio_on_pending = false;
            self.predicate_dirty = false;
            return self.start_power_off(false);
        }
        self.radio_off_requested = false;
        self.radio_on_pending = false;
        self.predicate_dirty = false;
        self.start_power_on()
    }

    pub fn on_epof_complete(&mut self, success: bool) -> Vec<PowerAction> {
        if self.state != ModemPowerState::PoweringOff {
            return Vec::new();
        }
        self.active_generation = 0;
        let mut actions = if success {
            self.state = ModemPowerState::Off;
            vec![
                PowerAction::Ioctl(CcciIoctl::EnterDeepFlightEnhanced),
                PowerAction::ResetImsEss,
            ]
        } else {
            self.state = ModemPowerState::Unknown;
            vec![PowerAction::ClearImsEssSuppression]
        };
        actions.extend(self.reconcile_predicate());
        actions
    }

    pub fn on_modem_boot_ready(&mut self) -> Vec<PowerAction> {
        if self.state == ModemPowerState::PoweringOn || self.state == ModemPowerState::Unknown {
            self.active_generation = 0;
            self.state = ModemPowerState::On;
            let mut actions = vec![PowerAction::ClearImsEssSuppression];
            actions.extend(self.reconcile_predicate());
            return actions;
        }
        Vec::new()
    }

    pub fn on_predicate_changed(&mut self, airplane_mode_on: bool, wfc_enabled: bool) -> Vec<PowerAction> {
        self.airplane_mode_on = airplane_mode_on;
        self.wfc_enabled = wfc_enabled;
        if self.active_generation != 0 {
            self.predicate_dirty = true;
            return Vec::new();
        }
        self.predicate_dirty = false;
        if self.should_power_off_for_airplane() {
            if !self.radio_off_requested
                || !matches!(self.state, ModemPowerState::On | ModemPowerState::Unknown)
            {
                return Vec::new();
            }
            return self.start_power_off(true);
        }
        if self.state == ModemPowerState::Off && self.airplane_powered_off {
            return self.start_power_on();
        }
        Vec::new()
    }

    pub fn on_timeout(&mut self, generation: u64) -> Vec<PowerAction> {
        if generation == 0 || generation != self.active_generation {
            return Vec::new();
        }
        self.active_generation = 0;
        let mut actions = match self.state {
            ModemPowerState::PoweringOff => {
                self.state = ModemPowerState::Off;
                vec![
                    PowerAction::Ioctl(CcciIoctl::EnterDeepFlightEnhanced),
                    PowerAction::ResetImsEss,
                ]
            }
            ModemPowerState::PoweringOn => {
                self.state = ModemPowerState::Unknown;
                vec![PowerAction::ClearImsEssSuppression]
            }
            _ => Vec::new(),
        };
        actions.extend(self.reconcile_predicate());
        actions
    }
}
