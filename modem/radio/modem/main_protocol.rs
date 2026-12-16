/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

use mindone_radio_state::parse;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum AtReplyStatus {
    Ok,
    Error,
    Timeout,
    IoError,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct AtReply {
    pub status: AtReplyStatus,
    pub lines: Vec<String>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MainProtocolFixOutcome {
    SkippedNonSingleSim,
    QueryFailed,
    AlreadySlot1,
    FixedImmediate,
    FixedPendingReboot,
    WriteFailed,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MainProtocolFixReport {
    pub outcome: MainProtocolFixOutcome,
    pub initial_mask: i32,
    pub final_mask: i32,
}

pub fn parse_es3g_mask(lines: &[String]) -> Option<i32> {
    lines.iter().find_map(|line| parse::es3g_mask(line).ok())
}

fn is_transport_fatal(status: AtReplyStatus) -> bool {
    matches!(status, AtReplyStatus::IoError | AtReplyStatus::Timeout)
}

pub fn ensure_single_sim_main_protocol(
    single_sim: bool,
    mut send_at: impl FnMut(&str) -> AtReply,
    mut set_sim_switch: impl FnMut(&str),
) -> MainProtocolFixReport {
    let mut repair = MainProtocolRepair::new(single_sim);
    while let Some(command) = repair.next_command() {
        let reply = send_at(command);
        if let Some(report) = repair.on_reply(&reply) {
            if repair.should_set_sim_switch() {
                set_sim_switch("1");
            }
            return report;
        }
    }
    let report = repair.report().unwrap_or(MainProtocolFixReport {
        outcome: MainProtocolFixOutcome::SkippedNonSingleSim,
        initial_mask: 0,
        final_mask: 0,
    });
    if repair.should_set_sim_switch() {
        set_sim_switch("1");
    }
    report
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Step {
    QueryInitial,
    WriteEs3gLte,
    VerifyAfterDirect,
    FallbackEfun,
    FallbackEboot,
    FallbackEsimmap,
    FallbackEpsmap,
    RetryEs3gLte,
    RetryEs3g3g,
    VerifyFinal,
    Done,
}

pub struct MainProtocolRepair {
    step: Step,
    initial_mask: i32,
    final_mask: i32,
    any_write_ok: bool,
    sim_switch_needed: bool,
    report: Option<MainProtocolFixReport>,
}

impl MainProtocolRepair {
    pub fn new(single_sim: bool) -> Self {
        if !single_sim {
            return Self {
                step: Step::Done,
                initial_mask: 0,
                final_mask: 0,
                any_write_ok: false,
                sim_switch_needed: false,
                report: Some(MainProtocolFixReport {
                    outcome: MainProtocolFixOutcome::SkippedNonSingleSim,
                    initial_mask: 0,
                    final_mask: 0,
                }),
            };
        }
        Self {
            step: Step::QueryInitial,
            initial_mask: 0,
            final_mask: 0,
            any_write_ok: false,
            sim_switch_needed: false,
            report: None,
        }
    }

    pub fn report(&self) -> Option<MainProtocolFixReport> { self.report }
    pub fn should_set_sim_switch(&self) -> bool { self.sim_switch_needed }

    pub fn next_command(&self) -> Option<&'static str> {
        match self.step {
            Step::QueryInitial | Step::VerifyAfterDirect | Step::VerifyFinal => Some("AT+ES3G?"),
            Step::WriteEs3gLte | Step::RetryEs3gLte => Some("AT+ES3G = 1,7"),
            Step::FallbackEfun => Some("AT+EFUN=0,3"),
            Step::FallbackEboot => Some("AT+EBOOT=1"),
            Step::FallbackEsimmap => Some("AT+ESIMMAP=1"),
            Step::FallbackEpsmap => Some("AT+EPSMAP=1,7"),
            Step::RetryEs3g3g => Some("AT+ES3G = 1,3"),
            Step::Done => None,
        }
    }

    fn finish(&mut self, outcome: MainProtocolFixOutcome, set_switch: bool) -> Option<MainProtocolFixReport> {
        self.step = Step::Done;
        self.sim_switch_needed = set_switch;
        let report = MainProtocolFixReport {
            outcome,
            initial_mask: self.initial_mask,
            final_mask: self.final_mask,
        };
        self.report = Some(report);
        Some(report)
    }

    pub fn on_reply(&mut self, reply: &AtReply) -> Option<MainProtocolFixReport> {
        match self.step {
            Step::QueryInitial => {
                if reply.status != AtReplyStatus::Ok {
                    return self.finish(MainProtocolFixOutcome::QueryFailed, false);
                }
                let Some(mask) = parse_es3g_mask(&reply.lines) else {
                    return self.finish(MainProtocolFixOutcome::QueryFailed, false);
                };
                self.initial_mask = mask;
                self.final_mask = mask;
                if mask == 1 {
                    return self.finish(MainProtocolFixOutcome::AlreadySlot1, true);
                }
                self.step = Step::WriteEs3gLte;
                None
            }
            Step::WriteEs3gLte => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::FixedPendingReboot, true);
                }
                if reply.status == AtReplyStatus::Ok {
                    self.step = Step::VerifyAfterDirect;
                } else {
                    self.step = Step::FallbackEfun;
                }
                None
            }
            Step::VerifyAfterDirect => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::FixedPendingReboot, true);
                }
                if reply.status == AtReplyStatus::Ok {
                    if let Some(mask) = parse_es3g_mask(&reply.lines) {
                        self.final_mask = mask;
                        if mask == 1 {
                            return self.finish(MainProtocolFixOutcome::FixedImmediate, true);
                        }
                    }
                }
                self.finish(MainProtocolFixOutcome::FixedPendingReboot, true)
            }
            Step::FallbackEfun => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::WriteFailed, false);
                }
                self.step = Step::FallbackEboot;
                None
            }
            Step::FallbackEboot => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::WriteFailed, false);
                }
                self.step = Step::FallbackEsimmap;
                None
            }
            Step::FallbackEsimmap => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::WriteFailed, false);
                }
                if reply.status == AtReplyStatus::Ok {
                    self.any_write_ok = true;
                }
                self.step = Step::FallbackEpsmap;
                None
            }
            Step::FallbackEpsmap => {
                if is_transport_fatal(reply.status) {
                    let outcome = if self.any_write_ok {
                        MainProtocolFixOutcome::FixedPendingReboot
                    } else {
                        MainProtocolFixOutcome::WriteFailed
                    };
                    return self.finish(outcome, self.any_write_ok);
                }
                if reply.status == AtReplyStatus::Ok {
                    self.any_write_ok = true;
                    self.step = Step::VerifyFinal;
                } else {
                    self.step = Step::RetryEs3gLte;
                }
                None
            }
            Step::RetryEs3gLte => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::FixedPendingReboot, true);
                }
                if reply.status == AtReplyStatus::Ok {
                    self.any_write_ok = true;
                    self.step = Step::VerifyFinal;
                } else {
                    self.step = Step::RetryEs3g3g;
                }
                None
            }
            Step::RetryEs3g3g => {
                if is_transport_fatal(reply.status) {
                    return self.finish(MainProtocolFixOutcome::FixedPendingReboot, true);
                }
                if reply.status == AtReplyStatus::Ok {
                    self.any_write_ok = true;
                }
                self.step = Step::VerifyFinal;
                None
            }
            Step::VerifyFinal => {
                if reply.status == AtReplyStatus::Ok {
                    if let Some(mask) = parse_es3g_mask(&reply.lines) {
                        self.final_mask = mask;
                        if mask == 1 {
                            return self.finish(MainProtocolFixOutcome::FixedImmediate, true);
                        }
                    }
                }
                if self.any_write_ok {
                    return self.finish(MainProtocolFixOutcome::FixedPendingReboot, true);
                }
                self.finish(MainProtocolFixOutcome::WriteFailed, false)
            }
            Step::Done => self.report,
        }
    }
}
