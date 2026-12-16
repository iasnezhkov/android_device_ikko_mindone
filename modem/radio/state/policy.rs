/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

pub const SIGNAL_STRENGTH: u32 = 1;
pub const FULL_NETWORK_STATE: u32 = 2;
pub const DATA_CALL_DORMANCY: u32 = 4;
pub const LINK_CAPACITY: u32 = 8;
pub const PHYSICAL_CHANNEL_CONFIG: u32 = 16;
pub const REGISTRATION_FAILURE: u32 = 32;
pub const BARRING_INFO: u32 = 64;
pub const KNOWN_BITS: u32 = 127;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Input { pub filter: u32 }

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Control { Signal, Cs, Ps, Screen, ImsEss }

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Step {
    pub id: u64,
    pub channel: u8,
    pub command: String,
    pub control: Control,
    pub enabled: bool,
    pub fallback_on_error: Option<String>,
    pub optional_on_error: bool,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PolicyError { UnexpectedCompletion, IdExhausted }

#[derive(Default)]
pub struct Policy {
    pub desired: Option<Input>,
    pub device_screen_muted: bool,
    applied: [Option<bool>; 5],
    suppressed: [Option<bool>; 5],
    pending: Vec<Step>,
    next_id: u64,
    pub failed: Vec<Step>,
}

impl Policy {
    pub fn unknown_bits(&self) -> u32 { self.desired.map_or(0, |input| input.filter & !KNOWN_BITS) }
    pub fn registration_failure_enabled(&self) -> bool {
        self.desired.is_some_and(|input| input.filter & REGISTRATION_FAILURE != 0)
    }
    pub fn applied(&self, control: Control) -> Option<bool> { self.applied[control as usize] }

    pub fn set_device_screen_muted(&mut self, muted: bool) -> Result<Vec<Step>, PolicyError> {
        self.device_screen_muted = muted;
        self.suppressed[Control::Screen as usize] = None;
        self.suppressed[Control::ImsEss as usize] = None;
        if let Some(input) = self.desired {
            return self.reconcile(input);
        }
        if !self.pending.is_empty() { return Ok(Vec::new()); }
        let enabled = !muted;
        let controls = [
            (Control::Screen, enabled, "ESCREENSTATE", 3, false),
            (Control::ImsEss, enabled, "EIMSESS", 3, true),
        ];
        let needed = controls.iter().filter(|(control, target, _, _, _)| {
            self.applied[*control as usize] != Some(*target) && self.suppressed[*control as usize] != Some(*target)
        }).count();
        self.next_id.checked_add(needed as u64).ok_or(PolicyError::IdExhausted)?;
        for (control, target, name, channel, optional_on_error) in controls {
            if self.applied[control as usize] == Some(target) || self.suppressed[control as usize] == Some(target) {
                continue;
            }
            self.next_id += 1;
            self.pending.push(Step {
                id: self.next_id, channel, command: format!("AT+{name}={}", u8::from(target)),
                control, enabled: target, fallback_on_error: None, optional_on_error,
            });
        }
        Ok(self.pending.clone())
    }

    pub fn clear_ims_ess_suppression(&mut self) {
        self.suppressed[Control::ImsEss as usize] = None;
    }

    pub fn reset_ims_ess_on_power_off(&mut self) {
        self.applied[Control::ImsEss as usize] = None;
        self.suppressed[Control::ImsEss as usize] = None;
    }

    pub fn reconcile(&mut self, input: Input) -> Result<Vec<Step>, PolicyError> {
        self.desired = Some(input);
        if !self.pending.is_empty() { return Ok(Vec::new()); }
        let signal = input.filter & SIGNAL_STRENGTH != 0;
        let network = input.filter & FULL_NETWORK_STATE != 0;
        let reporting = (signal || network) && !self.device_screen_muted;
        let eimsess = network && !self.device_screen_muted;
        let controls = [
            (Control::Signal, signal, "ECSQ", 1, false),
            (Control::Cs, network, "EREG", 1, false),
            (Control::Ps, network, "EGREG", 1, false),
            (Control::Screen, reporting, "ESCREENSTATE", 3, false),
            (Control::ImsEss, eimsess, "EIMSESS", 3, true),
        ];
        let needed = controls.iter().filter(|(control, enabled, _, _, _)| {
            self.applied[*control as usize] != Some(*enabled) && self.suppressed[*control as usize] != Some(*enabled)
        }).count();
        self.next_id.checked_add(needed as u64).ok_or(PolicyError::IdExhausted)?;
        for (control, enabled, name, channel, optional_on_error) in controls {
            if self.applied[control as usize] == Some(enabled) || self.suppressed[control as usize] == Some(enabled) {
                continue;
            }
            let registration = matches!(control, Control::Cs | Control::Ps);
            let mode = if registration { if enabled { 3 } else { 9 } } else { u8::from(enabled) };
            self.next_id += 1;
            self.pending.push(Step {
                id: self.next_id, channel, command: format!("AT+{name}={mode}"), control, enabled,
                fallback_on_error: (registration && !enabled).then(|| format!("AT+{name}=5")),
                optional_on_error,
            });
        }
        Ok(self.pending.clone())
    }

    pub fn complete(&mut self, id: u64, success: bool) -> Result<Option<Step>, PolicyError> {
        if self.pending.first().map(|step| step.id) != Some(id) { return Err(PolicyError::UnexpectedCompletion); }
        if !success && self.pending[0].fallback_on_error.is_some() {
            let next_id = self.next_id.checked_add(1).ok_or(PolicyError::IdExhausted)?;
            self.next_id = next_id;
            let step = &mut self.pending[0];
            step.command = step.fallback_on_error.take().unwrap();
            step.id = next_id;
            return Ok(Some(step.clone()));
        }
        let step = self.pending.remove(0);
        if success {
            self.applied[step.control as usize] = Some(step.enabled);
            self.suppressed[step.control as usize] = None;
        } else {
            if step.optional_on_error {
                self.suppressed[step.control as usize] = Some(step.enabled);
            }
            self.failed.push(step);
        }
        Ok(None)
    }

    pub fn reconnect(&mut self) {
        self.applied = [None; 5];
        self.suppressed = [None; 5];
        self.pending.clear();
    }
}
