// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::{HashMap, VecDeque};
use std::io::{Read, Write};
use std::net::IpAddr;

use crate::backoff::{
    BackoffConfig, BackoffDecision, FailureKind, ResetReason, RetryBackoffController,
};
use crate::vici::{
    parse_sa_event, EpdgConnConfig, ViciClient, ViciError, ViciSaEvent, ViciSection,
};
use crate::wire::{
    ChannelTarget, SimField, WifiField, WoaCommand, WoaFrame, WoaIndication, WoaResponse,
};
use crate::xfrm_netlink::{
    is_valid_epdg_ifname, NetlinkError, PolicyRuleSpec, XfrmNetdevOps, AF_INET6_U8, AF_INET_U8,
};

pub const EPDG_ERR_GENERAL: u32 = 1001;
pub const EPDG_ERR_VICI_FAILED: u32 = 1002;
pub const EPDG_ERR_BACKOFF_ACTIVE: u32 = 1003;
pub const EPDG_ERR_XFRM_FAILED: u32 = 1004;
pub const EPDG_DISCONNECT_IKE_DOWN: u32 = 1101;
pub const EPDG_DISCONNECT_DPD_TIMEOUT: u32 = 1102;
pub const EPDG_RAT_WIFI: u32 = 18;
pub const DEFAULT_EPDG_MTU: u32 = 1280;
pub const DEFAULT_DPD_DELAY_SEC: u32 = 120;
pub const DEFAULT_NATT_KEEPALIVE_SEC: u32 = 20;
pub const IKE_NAT_T_PORT: u16 = 4500;
pub const CHARON_NAT_T_LOCAL_PORT: u16 = 14500;
pub const XFRM_IF_ID_BASE: u32 = 0x100;
pub const XFRM_ROUTE_TABLE_BASE: u32 = 1000;
pub const XFRM_RULE_PRIORITY_BASE: u32 = 11_000;
pub const VICI_INITIATE_ASYNC_TIMEOUT_MS: i32 = -1;
pub const DEFAULT_ATTACH_TIMEOUT_SECS: u64 = 30;
pub const SUSTAINED_HEALTHY_SECS: u64 = 60;
const MAX_PENDING_EAUTH: usize = 32;
const MAX_SIM_ID: u32 = 4;
const MAX_CID: u32 = 16;

pub trait ViciBackend {
    fn register_events(&mut self) -> Result<(), ViciError>;
    fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), ViciError>;
    fn unload_conn(&mut self, name: &str) -> Result<(), ViciError>;
    fn initiate(
        &mut self,
        ike: &str,
        child: &str,
        timeout_ms: i32,
    ) -> Result<ViciSection, ViciError>;
    fn terminate(
        &mut self,
        ike: Option<&str>,
        child: Option<&str>,
        force: bool,
    ) -> Result<ViciSection, ViciError>;
    fn list_sas(&mut self, ike: Option<&str>) -> Result<ViciSection, ViciError>;
    fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, ViciError>;
}

impl<S: Read + Write> ViciBackend for ViciClient<S> {
    fn register_events(&mut self) -> Result<(), ViciError> {
        self.register_event("ike-updown")?;
        self.register_event("child-updown")?;
        self.register_event("ike-rekey")?;
        Ok(())
    }

    fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), ViciError> {
        ViciClient::load_conn(self, cfg)
    }

    fn unload_conn(&mut self, name: &str) -> Result<(), ViciError> {
        ViciClient::unload_conn(self, name)
    }

    fn initiate(
        &mut self,
        ike: &str,
        child: &str,
        timeout_ms: i32,
    ) -> Result<ViciSection, ViciError> {
        ViciClient::initiate(self, ike, child, timeout_ms)
    }

    fn terminate(
        &mut self,
        ike: Option<&str>,
        child: Option<&str>,
        force: bool,
    ) -> Result<ViciSection, ViciError> {
        ViciClient::terminate(self, ike, child, force)
    }

    fn list_sas(&mut self, ike: Option<&str>) -> Result<ViciSection, ViciError> {
        ViciClient::list_sas(self, ike)
    }

    fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, ViciError> {
        while let Some((name, msg)) = self.pop_queued_event() {
            if let Some(ev) = parse_sa_event(&name, &msg) {
                return Ok(Some(ev));
            }
        }
        Ok(None)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OutboundFrame {
    pub target: ChannelTarget,
    pub frame: WoaFrame,
    pub sim_peer_id: Option<u64>,
}

impl OutboundFrame {
    pub fn ccci(frame: WoaFrame) -> Self {
        Self {
            target: ChannelTarget::CcciWoa,
            frame,
            sim_peer_id: None,
        }
    }

    pub fn to(target: ChannelTarget, frame: WoaFrame) -> Self {
        Self {
            target,
            frame,
            sim_peer_id: None,
        }
    }

    pub fn to_peer(target: ChannelTarget, sim_peer_id: Option<u64>, frame: WoaFrame) -> Self {
        Self {
            target,
            frame,
            sim_peer_id,
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct SimState {
    pub imsi: String,
    pub imei: String,
    pub impi: String,
    pub plmn: String,
    pub mcc: String,
    pub mnc: String,
    pub sim_type: u32,
    pub sbp_id: u32,
    pub wifi_ifname: String,
    pub wifi_ap_mac: String,
    pub wifi_ssid: String,
    pub wifi_ipv4: String,
    pub wifi_ipv6: String,
    pub last_non_empty_ssid: String,
    pub last_non_empty_ipv4: String,
    pub last_non_empty_ipv6: String,
    pub wifi_enabled: bool,
    pub flight_mode: bool,
    pub roaming: bool,
    pub fast_reauth_id: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SessionState {
    Attaching,
    Established,
}

#[derive(Debug, Clone)]
pub struct PdnSession {
    pub sim_id: u32,
    pub cid: u32,
    pub apn: String,
    pub conn_name: String,
    pub child_name: String,
    pub xfrm_ifname: String,
    pub xfrm_if_id: u32,
    pub xfrm_ifindex: Option<u32>,
    pub is_handover: bool,
    pub state: SessionState,
    pub attach_started_at: u64,
    pub established_at: Option<u64>,
    pub backoff_cleared: bool,
    pub installed_rules: Vec<PolicyRuleSpec>,
    pub mtu: u32,
    pub ipv4: String,
    pub ipv6: String,
    pub pcscf_v4: Vec<String>,
    pub pcscf_v6: Vec<String>,
    pub dns_v4: Vec<String>,
    pub dns_v6: Vec<String>,
    pub ike_unique_id: String,
}

#[derive(Debug, Clone)]
struct PendingEauth {
    sim_id: u32,
    reply_target: ChannelTarget,
    sim_peer_id: Option<u64>,
}

pub struct EpdgWodEngine<V: ViciBackend, X: XfrmNetdevOps> {
    vici: V,
    xfrm: X,
    backoff: RetryBackoffController,
    attach_timeout_secs: u64,
    md_synced: bool,
    sims: HashMap<u32, SimState>,
    sessions: HashMap<(u32, u32), PdnSession>,
    em_overrides: HashMap<(u32, String), String>,
    pending_eauth: VecDeque<PendingEauth>,
}

impl<V: ViciBackend, X: XfrmNetdevOps> EpdgWodEngine<V, X> {
    pub fn new(vici: V, xfrm: X, backoff_cfg: BackoffConfig) -> Self {
        Self {
            vici,
            xfrm,
            backoff: RetryBackoffController::new(backoff_cfg),
            attach_timeout_secs: DEFAULT_ATTACH_TIMEOUT_SECS,
            md_synced: false,
            sims: HashMap::new(),
            sessions: HashMap::new(),
            em_overrides: HashMap::new(),
            pending_eauth: VecDeque::new(),
        }
    }

    pub fn set_attach_timeout_secs(&mut self, secs: u64) {
        self.attach_timeout_secs = secs.max(1);
    }

    pub fn is_md_synced(&self) -> bool {
        self.md_synced
    }

    pub fn vici_mut(&mut self) -> &mut V {
        &mut self.vici
    }

    pub fn xfrm_mut(&mut self) -> &mut X {
        &mut self.xfrm
    }

    pub fn backoff(&self) -> &RetryBackoffController {
        &self.backoff
    }

    pub fn session(&self, sim_id: u32, cid: u32) -> Option<&PdnSession> {
        self.sessions.get(&(sim_id, cid))
    }

    pub fn init_vici_events(&mut self) -> Result<(), ViciError> {
        self.vici.register_events()
    }

    pub fn build_handshake_poll(&self) -> OutboundFrame {
        OutboundFrame::ccci(WoaFrame::Command(WoaCommand::WoStatusGet { flag: 1 }))
    }

    pub fn derive_epdg_fqdn(&self, sim_id: u32) -> String {
        if let Some(custom) = self.em_overrides.get(&(sim_id, "epdg_fqdn".to_string())) {
            if !custom.is_empty() {
                return custom.clone();
            }
        }
        let Some(sim) = self.sims.get(&sim_id) else {
            return "epdg.epc.mnc000.mcc000.pub.3gppnetwork.org".to_string();
        };
        let (mcc, mnc) = extract_mcc_mnc(sim);
        let mnc_padded = if mnc.len() == 2 {
            format!("0{mnc}")
        } else if mnc.len() == 1 {
            format!("00{mnc}")
        } else {
            mnc
        };
        format!("epdg.epc.mnc{mnc_padded}.mcc{mcc}.pub.3gppnetwork.org")
    }

    pub fn handle_frame(
        &mut self,
        source: ChannelTarget,
        frame: WoaFrame,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        self.handle_frame_from_peer(source, None, frame, now_secs)
    }

    pub fn handle_frame_from_peer(
        &mut self,
        source: ChannelTarget,
        sim_peer_id: Option<u64>,
        frame: WoaFrame,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        match frame {
            WoaFrame::Command(cmd) => self.handle_command(source, sim_peer_id, cmd, now_secs),
            WoaFrame::Response(rsp) => {
                if source == ChannelTarget::CcciWoa {
                    self.handle_response(rsp)
                } else {
                    Vec::new()
                }
            }
            WoaFrame::Indication(_) => Vec::new(),
        }
    }

    pub fn cancel_pending_eauth(&mut self, sim_id: u32, sim_peer_id: Option<u64>) -> bool {
        if let Some(pos) = self
            .pending_eauth
            .iter()
            .rposition(|p| p.sim_id == sim_id && p.sim_peer_id == sim_peer_id)
        {
            self.pending_eauth.remove(pos);
            true
        } else {
            false
        }
    }

    pub fn drain_vici_events(&mut self, now_secs: u64) -> Vec<OutboundFrame> {
        let mut out = Vec::new();
        while let Ok(Some(ev)) = self.vici.poll_event() {
            out.extend(self.handle_vici_event(ev, now_secs));
        }
        out
    }

    pub fn next_deadline_secs(&self) -> Option<u64> {
        let mut next: Option<u64> = None;
        for sess in self.sessions.values() {
            let deadline = match sess.state {
                SessionState::Established => {
                    if sess.backoff_cleared {
                        continue;
                    }
                    match sess.established_at {
                        Some(est_at) => est_at.saturating_add(SUSTAINED_HEALTHY_SECS),
                        None => continue,
                    }
                }
                SessionState::Attaching => {
                    sess.attach_started_at.saturating_add(self.attach_timeout_secs)
                }
            };
            next = Some(match next {
                Some(current) if current <= deadline => current,
                _ => deadline,
            });
        }
        next
    }

    pub fn tick(&mut self, now_secs: u64) -> Vec<OutboundFrame> {
        let mut to_clear: Vec<(u32, String, (u32, u32))> = Vec::new();
        let mut timed_out: Vec<(u32, u32)> = Vec::new();

        for (&key, sess) in &self.sessions {
            match sess.state {
                SessionState::Established => {
                    if !sess.backoff_cleared {
                        if let Some(est_at) = sess.established_at {
                            if now_secs.saturating_sub(est_at) >= SUSTAINED_HEALTHY_SECS {
                                to_clear.push((sess.sim_id, sess.apn.clone(), key));
                            }
                        }
                    }
                }
                SessionState::Attaching => {
                    if now_secs.saturating_sub(sess.attach_started_at) >= self.attach_timeout_secs {
                        timed_out.push(key);
                    }
                }
            }
        }

        for (sim_id, apn, key) in to_clear {
            self.backoff.record_success(sim_id, &apn);
            if let Some(sess) = self.sessions.get_mut(&key) {
                sess.backoff_cleared = true;
            }
        }

        let mut out = Vec::new();
        for key in timed_out {
            if let Some(sess) = self.sessions.remove(&key) {
                self.teardown_session(&sess);
                let plmn = self
                    .sims
                    .get(&sess.sim_id)
                    .map(|s| s.plmn.clone())
                    .unwrap_or_default();
                let backoff_sec = self.backoff.record_failure(
                    sess.sim_id,
                    &sess.apn,
                    &plmn,
                    FailureKind::IkeTimeout,
                    now_secs,
                );
                out.push(OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                    sess.is_handover,
                    sess.sim_id,
                    sess.apn,
                    sess.cid,
                    EPDG_ERR_VICI_FAILED,
                    0,
                    backoff_sec,
                ))));
            }
        }
        out
    }

    pub fn handle_vici_event(&mut self, ev: ViciSaEvent, now_secs: u64) -> Vec<OutboundFrame> {
        match ev {
            ViciSaEvent::IkeUpDown {
                conn_name,
                up,
                local_host,
                remote_host,
                local_vips,
                pcscf_v4,
                pcscf_v6,
                dns_v4,
                dns_v6,
            } => {
                let Some(key) = self.find_session_key_by_conn(&conn_name) else {
                    return Vec::new();
                };
                if up {
                    self.handle_ike_up(
                        key,
                        &local_host,
                        &remote_host,
                        &local_vips,
                        pcscf_v4,
                        pcscf_v6,
                        dns_v4,
                        dns_v6,
                        now_secs,
                    )
                } else {
                    self.handle_ike_down(key, EPDG_DISCONNECT_IKE_DOWN, now_secs)
                }
            }
            ViciSaEvent::ChildUpDown {
                ike_name,
                up: false,
                ..
            } => {
                let Some(key) = self.find_session_key_by_conn(&ike_name) else {
                    return Vec::new();
                };
                self.handle_ike_down(key, EPDG_DISCONNECT_IKE_DOWN, now_secs)
            }
            ViciSaEvent::ChildUpDown { up: true, .. } => Vec::new(),
            ViciSaEvent::IkeRekey {
                conn_name,
                new_unique_id,
                ..
            } => {
                if let Some(key) = self.find_session_key_by_conn(&conn_name) {
                    if let Some(sess) = self.sessions.get_mut(&key) {
                        sess.ike_unique_id = new_unique_id;
                    }
                }
                Vec::new()
            }
        }
    }

    fn handle_command(
        &mut self,
        source: ChannelTarget,
        sim_peer_id: Option<u64>,
        cmd: WoaCommand,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        match source {
            ChannelTarget::SimSocket | ChannelTarget::IpsecSocket => {
                if !matches!(
                    cmd,
                    WoaCommand::IpsecEauth { .. } | WoaCommand::IpsecFastReauth { .. }
                ) {
                    return Vec::new();
                }
            }
            ChannelTarget::CcciWoa | ChannelTarget::ActionSocket => {
                if matches!(
                    cmd,
                    WoaCommand::IpsecEauth { .. } | WoaCommand::IpsecFastReauth { .. }
                ) {
                    return Vec::new();
                }
            }
        }
        match cmd {
            WoaCommand::WoStatusGet { flag } => {
                self.md_synced = true;
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoStatusGet {
                        sim_id: flag,
                        ready: 1,
                    },
                ))]
            }
            WoaCommand::WoSim {
                sim_id,
                imsi,
                imei,
                impi,
                plmn,
                sim_type,
            } => {
                let changed = {
                    let sim = self.sims.entry(sim_id).or_default();
                    let c = sim.imsi != imsi || sim.plmn != plmn;
                    sim.imsi = imsi;
                    sim.imei = imei;
                    sim.impi = impi;
                    sim.plmn = plmn;
                    sim.sim_type = sim_type;
                    c
                };
                if changed {
                    self.backoff.reset_for_sim(sim_id, ResetReason::SimChanged);
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wosim".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoSimField {
                sim_id,
                field,
                value,
            } => {
                let mut reset = false;
                {
                    let sim = self.sims.entry(sim_id).or_default();
                    match field {
                        SimField::Imsi => {
                            reset = sim.imsi != value;
                            sim.imsi = value;
                        }
                        SimField::Imei => sim.imei = value,
                        SimField::Impi => sim.impi = value,
                        SimField::Plmn | SimField::Hplmn | SimField::Oplmn => {
                            reset = sim.plmn != value;
                            sim.plmn = value;
                        }
                        SimField::Mcc => {
                            reset = sim.mcc != value;
                            sim.mcc = value;
                        }
                        SimField::Mnc => {
                            reset = sim.mnc != value;
                            sim.mnc = value;
                        }
                    }
                }
                if reset {
                    self.backoff.reset_for_sim(sim_id, ResetReason::SimChanged);
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: field.verb().to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoWifi {
                sim_id,
                ifname,
                ap_mac,
                ssid,
                ipv4,
                ipv6,
            } => {
                let (ssid_changed, ip_changed) = {
                    let sim = self.sims.entry(sim_id).or_default();
                    let sc = !ssid.is_empty() && sim.last_non_empty_ssid != ssid;
                    let ic = (!ipv4.is_empty() && sim.last_non_empty_ipv4 != ipv4)
                        || (!ipv6.is_empty() && sim.last_non_empty_ipv6 != ipv6);
                    sim.wifi_ifname = ifname;
                    sim.wifi_ap_mac = ap_mac;
                    if !ssid.is_empty() {
                        sim.last_non_empty_ssid = ssid.clone();
                    }
                    if !ipv4.is_empty() {
                        sim.last_non_empty_ipv4 = ipv4.clone();
                    }
                    if !ipv6.is_empty() {
                        sim.last_non_empty_ipv6 = ipv6.clone();
                    }
                    sim.wifi_ssid = ssid;
                    sim.wifi_ipv4 = ipv4;
                    sim.wifi_ipv6 = ipv6;
                    (sc, ic)
                };
                if ssid_changed {
                    self.backoff
                        .reset_for_sim(sim_id, ResetReason::WifiSsidChanged);
                } else if ip_changed {
                    self.backoff
                        .reset_for_sim(sim_id, ResetReason::WifiIpChanged);
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wowifi".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoWifiField {
                sim_id,
                field,
                value,
            } => {
                let mut reason = None;
                {
                    let sim = self.sims.entry(sim_id).or_default();
                    match field {
                        WifiField::IfName => sim.wifi_ifname = value,
                        WifiField::ApMac => sim.wifi_ap_mac = value,
                        WifiField::Ssid => {
                            if !value.is_empty() {
                                if sim.last_non_empty_ssid != value {
                                    reason = Some(ResetReason::WifiSsidChanged);
                                }
                                sim.last_non_empty_ssid = value.clone();
                            }
                            sim.wifi_ssid = value;
                        }
                        WifiField::AddrV4 => {
                            if !value.is_empty() {
                                if sim.last_non_empty_ipv4 != value {
                                    reason = Some(ResetReason::WifiIpChanged);
                                }
                                sim.last_non_empty_ipv4 = value.clone();
                            }
                            sim.wifi_ipv4 = value;
                        }
                        WifiField::AddrV6 => {
                            if !value.is_empty() {
                                if sim.last_non_empty_ipv6 != value {
                                    reason = Some(ResetReason::WifiIpChanged);
                                }
                                sim.last_non_empty_ipv6 = value.clone();
                            }
                            sim.wifi_ipv6 = value;
                        }
                    }
                }
                if let Some(r) = reason {
                    self.backoff.reset_for_sim(sim_id, r);
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: field.verb().to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoWifiEn {
                sim_id,
                enable,
                flight_mode,
            } => {
                let (wfc_turned_on, exited_flight) = {
                    let sim = self.sims.entry(sim_id).or_default();
                    let w = !sim.wifi_enabled && enable != 0;
                    let f = sim.flight_mode && flight_mode == 0;
                    sim.wifi_enabled = enable != 0;
                    sim.flight_mode = flight_mode != 0;
                    (w, f)
                };
                if wfc_turned_on {
                    self.backoff.reset_for_sim(sim_id, ResetReason::WfcToggled);
                } else if exited_flight {
                    self.backoff
                        .reset_for_sim(sim_id, ResetReason::FlightModeExited);
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wowifien".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoSbp {
                sim_id,
                sbp_id,
                mcc,
                mnc,
            } => {
                let sim = self.sims.entry(sim_id).or_default();
                sim.sbp_id = sbp_id;
                sim.mcc = mcc;
                sim.mnc = mnc;
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wosbp".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoNwState {
                sim_id,
                roaming,
                plmn,
                ..
            } => {
                let sim = self.sims.entry(sim_id).or_default();
                sim.roaming = roaming != 0;
                if sim.plmn.is_empty() {
                    sim.plmn = plmn;
                }
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wonwstate".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoEmGet { sim_id, key } => {
                let value = self
                    .em_overrides
                    .get(&(sim_id, key.clone()))
                    .cloned()
                    .unwrap_or_default();
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoEmGet { sim_id, key, value },
                ))]
            }
            WoaCommand::WoEmSet { sim_id, key, value } => {
                self.em_overrides.insert((sim_id, key.clone()), value);
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoEmSet {
                        sim_id,
                        key,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoRTimerGet { sim_id, apn, cid } => {
                let seconds = self.backoff.remaining_secs(sim_id, &apn, now_secs);
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoRTimerGet {
                        sim_id,
                        apn,
                        cid,
                        seconds,
                    },
                ))]
            }
            WoaCommand::WoRTimerSet {
                sim_id,
                apn,
                cid,
                seconds,
            } => {
                self.backoff
                    .set_explicit_timer(sim_id, &apn, seconds, now_secs);
                let mut out = vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoRTimerSet {
                        sim_id,
                        apn: apn.clone(),
                        cid,
                        status: 0,
                    },
                ))];
                if seconds == 0 {
                    out.push(OutboundFrame::ccci(WoaFrame::Indication(
                        WoaIndication::WoRTimerReset { sim_id, apn, cid },
                    )));
                }
                out
            }
            WoaCommand::WoAttach {
                sim_id,
                apn,
                cid,
                ifname,
                ip_type,
                ..
            } => self.handle_attach(sim_id, apn, cid, ifname, ip_type, false, None, None, now_secs),
            WoaCommand::WoHol {
                sim_id,
                apn,
                cid,
                ifname,
                ip_type,
                ho_v4,
                ho_v6,
                ..
            } => self.handle_attach(
                sim_id,
                apn,
                cid,
                ifname,
                ip_type,
                true,
                non_empty(ho_v4),
                non_empty(ho_v6),
                now_secs,
            ),
            WoaCommand::WoDetach {
                sim_id, apn, cid, ..
            } => self.handle_detach(sim_id, apn, cid, now_secs),
            WoaCommand::WoDpd { sim_id, cid } => self.handle_dpd(sim_id, cid, now_secs),
            WoaCommand::WoQueryPcscf { sim_id, cid } => {
                let (v4, v6) = self
                    .sessions
                    .get(&(sim_id, cid))
                    .map(|s| (s.pcscf_v4.clone(), s.pcscf_v6.clone()))
                    .unwrap_or_default();
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::WoQueryPcscf {
                        sim_id,
                        cid,
                        v4,
                        v6,
                    },
                ))]
            }
            WoaCommand::WoImsCfg { sim_id, .. } => vec![OutboundFrame::ccci(WoaFrame::Response(
                WoaResponse::SimpleStatus {
                    verb: "woimscfg".to_string(),
                    sim_id,
                    status: 0,
                },
            ))],
            WoaCommand::WoWifiNatt { sim_id, .. } => {
                vec![OutboundFrame::ccci(WoaFrame::Response(
                    WoaResponse::SimpleStatus {
                        verb: "wowifinatt".to_string(),
                        sim_id,
                        status: 0,
                    },
                ))]
            }
            WoaCommand::WoReset => self.handle_reset(),
            WoaCommand::IpsecEauth { imsi, rand, autn } => {
                let sim_id = self.resolve_sim_by_imsi(&imsi);
                let (reply_target, peer_id) = match source {
                    ChannelTarget::SimSocket => (ChannelTarget::SimSocket, sim_peer_id),
                    _ => (ChannelTarget::IpsecSocket, None),
                };
                if self.pending_eauth.len() >= MAX_PENDING_EAUTH {
                    self.pending_eauth.pop_front();
                }
                self.pending_eauth.push_back(PendingEauth {
                    sim_id,
                    reply_target,
                    sim_peer_id: peer_id,
                });
                vec![OutboundFrame::to_peer(
                    ChannelTarget::CcciWoa,
                    peer_id,
                    WoaFrame::Command(WoaCommand::WoSimEauth { sim_id, rand, autn }),
                )]
            }
            WoaCommand::IpsecFastReauth {
                imsi,
                fast_reauth_id,
            } => {
                let sim_id = self.resolve_sim_by_imsi(&imsi);
                self.sims.entry(sim_id).or_default().fast_reauth_id = fast_reauth_id;
                let (reply_target, peer_id) = match source {
                    ChannelTarget::SimSocket => (ChannelTarget::SimSocket, sim_peer_id),
                    _ => (ChannelTarget::IpsecSocket, None),
                };
                vec![OutboundFrame::to_peer(
                    reply_target,
                    peer_id,
                    WoaFrame::Response(WoaResponse::IpsecStatus {
                        verb: "ipsecfastreauth".to_string(),
                        status: 0,
                    }),
                )]
            }
            WoaCommand::WoSimEauth { .. } | WoaCommand::WoNetIfCtl { .. } | WoaCommand::Raw { .. } => {
                Vec::new()
            }
        }
    }

    fn handle_response(&mut self, rsp: WoaResponse) -> Vec<OutboundFrame> {
        match rsp {
            WoaResponse::WoStatusGet { ready, .. } => {
                if ready != 0 {
                    self.md_synced = true;
                }
                Vec::new()
            }
            WoaResponse::WoSimEauth {
                sim_id,
                status,
                len,
                resp_hex,
            } => {
                let Some(pos) = self.pending_eauth.iter().position(|p| p.sim_id == sim_id) else {
                    return Vec::new();
                };
                let Some(pending) = self.pending_eauth.remove(pos) else {
                    return Vec::new();
                };
                vec![OutboundFrame::to_peer(
                    pending.reply_target,
                    pending.sim_peer_id,
                    WoaFrame::Response(WoaResponse::IpsecEauth {
                        status,
                        len,
                        resp_hex,
                    }),
                )]
            }
            _ => Vec::new(),
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn handle_attach(
        &mut self,
        sim_id: u32,
        apn: String,
        cid: u32,
        ifname: String,
        ip_type: u32,
        is_handover: bool,
        ho_v4: Option<String>,
        ho_v6: Option<String>,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        let Some(slot_offset) = checked_slot_offset(sim_id, cid) else {
            return vec![
                OutboundFrame::ccci(WoaFrame::Response(if is_handover {
                    WoaResponse::WoHol {
                        sim_id,
                        apn: apn.clone(),
                        cid,
                        status: -1,
                    }
                } else {
                    WoaResponse::WoAttach {
                        sim_id,
                        apn: apn.clone(),
                        cid,
                        status: -1,
                    }
                })),
                OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                    is_handover,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_XFRM_FAILED,
                    0,
                    0,
                ))),
            ];
        };

        let xfrm_ifname = if ifname.is_empty() {
            format!("epdg{cid}")
        } else {
            ifname
        };

        if !is_valid_apn(&apn) || !is_valid_epdg_ifname(&xfrm_ifname) {
            return vec![
                OutboundFrame::ccci(WoaFrame::Response(if is_handover {
                    WoaResponse::WoHol {
                        sim_id,
                        apn: apn.clone(),
                        cid,
                        status: -1,
                    }
                } else {
                    WoaResponse::WoAttach {
                        sim_id,
                        apn: apn.clone(),
                        cid,
                        status: -1,
                    }
                })),
                OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                    is_handover,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_XFRM_FAILED,
                    0,
                    0,
                ))),
            ];
        }

        let mut out = vec![OutboundFrame::ccci(WoaFrame::Response(if is_handover {
            WoaResponse::WoHol {
                sim_id,
                apn: apn.clone(),
                cid,
                status: 0,
            }
        } else {
            WoaResponse::WoAttach {
                sim_id,
                apn: apn.clone(),
                cid,
                status: 0,
            }
        }))];

        if let BackoffDecision::Delayed { remaining_secs, .. } =
            self.backoff.check_allowed(sim_id, &apn, now_secs)
        {
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                make_attach_fail(
                    is_handover,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_BACKOFF_ACTIVE,
                    0,
                    remaining_secs,
                ),
            )));
            return out;
        }

        let conn_name = format!("epdg_sim{sim_id}_cid{cid}");
        let child_name = format!("child_sim{sim_id}_cid{cid}");
        let xfrm_if_id = XFRM_IF_ID_BASE + slot_offset;

        let sim = self.sims.get(&sim_id).cloned().unwrap_or_default();
        let remote_fqdn = self.derive_epdg_fqdn(sim_id);
        let local_addr = if !sim.wifi_ipv4.is_empty() {
            sim.wifi_ipv4.clone()
        } else if !sim.wifi_ipv6.is_empty() {
            sim.wifi_ipv6.clone()
        } else {
            "%any".to_string()
        };

        let local_id = if !sim.impi.is_empty() {
            sim.impi.clone()
        } else if !sim.imsi.is_empty() {
            let (mcc, mnc) = extract_mcc_mnc(&sim);
            format!("0{}@nai.epc.mnc{mnc:0>3}.mcc{mcc:0>3}.3gppnetwork.org", sim.imsi)
        } else {
            format!("sim{sim_id}@epdg.local")
        };

        let mut vips = Vec::new();
        if let Some(v4) = ho_v4 {
            vips.push(v4);
        } else if ip_type == 1 || ip_type == 3 || ip_type == 0 {
            vips.push("0.0.0.0".to_string());
        }
        if let Some(v6) = ho_v6 {
            vips.push(v6);
        } else if ip_type == 2 || ip_type == 3 {
            vips.push("::".to_string());
        }

        let dpd_delay_sec = self
            .em_overrides
            .get(&(sim_id, "dpd_delay".to_string()))
            .and_then(|s| s.parse::<u32>().ok())
            .unwrap_or(DEFAULT_DPD_DELAY_SEC);
        let mtu = self
            .em_overrides
            .get(&(sim_id, "mtu".to_string()))
            .and_then(|s| s.parse::<u32>().ok())
            .unwrap_or(DEFAULT_EPDG_MTU);

        let eap_method = if sim.sim_type == 1 {
            "eap-sim".to_string()
        } else {
            "eap-aka".to_string()
        };

        let cfg = EpdgConnConfig {
            conn_name: conn_name.clone(),
            child_name: child_name.clone(),
            local_addr,
            remote_addr: remote_fqdn,
            local_id,
            remote_id: apn.clone(),
            eap_method,
            vips,
            dpd_delay_sec,
            if_id_in: xfrm_if_id,
            if_id_out: xfrm_if_id,
            ike_proposals: vec![
                "aes256gcm16-prfsha384-ecp384".to_string(),
                "aes256-sha256-modp2048".to_string(),
                "aes128-sha256-modp2048".to_string(),
            ],
            esp_proposals: vec![
                "aes256gcm16".to_string(),
                "aes256-sha256".to_string(),
                "aes128-sha256".to_string(),
            ],
            mobike: true,
            encap: true,
        };

        if let Some(existing) = self.sessions.remove(&(sim_id, cid)) {
            self.teardown_session(&existing);
        }

        if self.vici.load_conn(&cfg).is_err() {
            let plmn = sim.plmn.clone();
            let backoff_sec = self.backoff.record_failure(
                sim_id,
                &apn,
                &plmn,
                FailureKind::DnsUnreachable,
                now_secs,
            );
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                make_attach_fail(
                    is_handover,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_VICI_FAILED,
                    0,
                    backoff_sec,
                ),
            )));
            return out;
        }

        self.sessions.insert(
            (sim_id, cid),
            PdnSession {
                sim_id,
                cid,
                apn: apn.clone(),
                conn_name: conn_name.clone(),
                child_name: child_name.clone(),
                xfrm_ifname,
                xfrm_if_id,
                xfrm_ifindex: None,
                is_handover,
                state: SessionState::Attaching,
                attach_started_at: now_secs,
                established_at: None,
                backoff_cleared: false,
                installed_rules: Vec::new(),
                mtu,
                ipv4: String::new(),
                ipv6: String::new(),
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
                ike_unique_id: String::new(),
            },
        );

        if self
            .vici
            .initiate(&conn_name, &child_name, VICI_INITIATE_ASYNC_TIMEOUT_MS)
            .is_err()
        {
            if let Some(removed) = self.sessions.remove(&(sim_id, cid)) {
                self.teardown_session(&removed);
            } else {
                let _ = self.vici.unload_conn(&conn_name);
            }
            let plmn = sim.plmn.clone();
            let backoff_sec = self.backoff.record_failure(
                sim_id,
                &apn,
                &plmn,
                FailureKind::DnsUnreachable,
                now_secs,
            );
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                make_attach_fail(
                    is_handover,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_VICI_FAILED,
                    0,
                    backoff_sec,
                ),
            )));
            return out;
        }

        out.extend(self.drain_vici_events(now_secs));
        out
    }

    #[allow(clippy::too_many_arguments)]
    fn handle_ike_up(
        &mut self,
        key: (u32, u32),
        local_host: &str,
        remote_host: &str,
        local_vips: &[String],
        pcscf_v4: Vec<String>,
        pcscf_v6: Vec<String>,
        dns_v4: Vec<String>,
        dns_v6: Vec<String>,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        let Some(sess_snap) = self.sessions.get(&key).cloned() else {
            return Vec::new();
        };

        let phys_ifname = self
            .sims
            .get(&sess_snap.sim_id)
            .map(|s| s.wifi_ifname.clone())
            .filter(|s| !s.is_empty());

        let sim_id = sess_snap.sim_id;
        let cid = sess_snap.cid;
        let apn = sess_snap.apn.clone();
        let ifname = sess_snap.xfrm_ifname.clone();
        let conn_name = sess_snap.conn_name.clone();
        let mtu = sess_snap.mtu;
        let is_ho = sess_snap.is_handover;
        let xfrm_if_id = sess_snap.xfrm_if_id;
        let plmn = self
            .sims
            .get(&sim_id)
            .map(|s| s.plmn.clone())
            .unwrap_or_default();

        let ifindex = match self.xfrm.create_xfrm_link(
            &ifname,
            xfrm_if_id,
            phys_ifname.as_deref(),
        ) {
            Ok(idx) => idx,
            Err(_) => {
                self.sessions.remove(&key);
                let _ = self.vici.terminate(Some(&conn_name), None, true);
                let _ = self.vici.unload_conn(&conn_name);
                let backoff_sec = self.backoff.record_failure(
                    sim_id,
                    &apn,
                    &plmn,
                    FailureKind::Other,
                    now_secs,
                );
                return vec![OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                    is_ho,
                    sim_id,
                    apn,
                    cid,
                    EPDG_ERR_XFRM_FAILED,
                    0,
                    backoff_sec,
                )))];
            }
        };

        let mut installed_rules: Vec<PolicyRuleSpec> = Vec::new();
        let mut ipv4 = String::new();
        let mut ipv6 = String::new();
        let Some(slot_offset) = checked_slot_offset(sim_id, cid) else {
            self.sessions.remove(&key);
            let _ = self.xfrm.delete_xfrm_link(&ifname);
            let _ = self.vici.terminate(Some(&conn_name), None, true);
            let _ = self.vici.unload_conn(&conn_name);
            let backoff_sec = self.backoff.record_failure(
                sim_id,
                &apn,
                &plmn,
                FailureKind::Other,
                now_secs,
            );
            return vec![OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                is_ho,
                sim_id,
                apn,
                cid,
                EPDG_ERR_XFRM_FAILED,
                0,
                backoff_sec,
            )))];
        };
        let table = XFRM_ROUTE_TABLE_BASE + slot_offset;
        let prio = XFRM_RULE_PRIORITY_BASE + slot_offset;
        let mut has_v4_rule = false;
        let mut has_v6_rule = false;

        let setup_res = (|| -> Result<(), crate::xfrm_netlink::NetlinkError> {
            self.xfrm.set_link_up_mtu(ifindex, mtu)?;
            for vip in local_vips {
                let Ok(ip) = vip.parse::<IpAddr>() else {
                    continue;
                };
                if !is_valid_epdg_vip(ip) {
                    continue;
                }
                match ip {
                    IpAddr::V4(_) => {
                        if !ipv4.is_empty() {
                            continue;
                        }
                        ipv4 = vip.clone();
                        self.xfrm.add_address(ifindex, ip, 32)?;
                        self.xfrm.add_default_route(ifindex, table, AF_INET_U8)?;
                        if !has_v4_rule {
                            let rule = PolicyRuleSpec {
                                add: true,
                                family: AF_INET_U8,
                                priority: prio,
                                table,
                                fwmark: Some((xfrm_if_id, 0xffff_ffff)),
                                iifname: None,
                            };
                            self.xfrm.add_policy_rule(&rule)?;
                            installed_rules.push(rule);
                            has_v4_rule = true;
                        }
                    }
                    IpAddr::V6(_) => {
                        if !ipv6.is_empty() {
                            continue;
                        }
                        ipv6 = vip.clone();
                        self.xfrm.add_address(ifindex, ip, 128)?;
                        self.xfrm.add_default_route(ifindex, table, AF_INET6_U8)?;
                        if !has_v6_rule {
                            let rule = PolicyRuleSpec {
                                add: true,
                                family: AF_INET6_U8,
                                priority: prio,
                                table,
                                fwmark: Some((xfrm_if_id, 0xffff_ffff)),
                                iifname: None,
                            };
                            self.xfrm.add_policy_rule(&rule)?;
                            installed_rules.push(rule);
                            has_v6_rule = true;
                        }
                    }
                }
            }
            if !local_vips.is_empty() && ipv4.is_empty() && ipv6.is_empty() {
                return Err(NetlinkError::FamilyMismatch);
            }
            Ok(())
        })();

        if setup_res.is_err() {
            for rule in &installed_rules {
                let mut del = rule.clone();
                del.add = false;
                let _ = self.xfrm.delete_policy_rule(&del);
            }
            let _ = self.xfrm.delete_xfrm_link(&ifname);
            let _ = self.vici.terminate(Some(&conn_name), None, true);
            let _ = self.vici.unload_conn(&conn_name);
            self.sessions.remove(&key);
            let backoff_sec = self.backoff.record_failure(
                sim_id,
                &apn,
                &plmn,
                FailureKind::Other,
                now_secs,
            );
            return vec![OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                is_ho,
                sim_id,
                apn,
                cid,
                EPDG_ERR_XFRM_FAILED,
                0,
                backoff_sec,
            )))];
        }

        if let Some(sess) = self.sessions.get_mut(&key) {
            sess.xfrm_ifindex = Some(ifindex);
            sess.state = SessionState::Established;
            sess.established_at = Some(now_secs);
            sess.backoff_cleared = false;
            sess.installed_rules = installed_rules;
            sess.ipv4 = ipv4.clone();
            sess.ipv6 = ipv6.clone();
            sess.pcscf_v4 = pcscf_v4.clone();
            sess.pcscf_v6 = pcscf_v6.clone();
            sess.dns_v4 = dns_v4.clone();
            sess.dns_v6 = dns_v6.clone();
        }

        let mut out = vec![OutboundFrame::ccci(WoaFrame::Indication(if is_ho {
            WoaIndication::WoHolOk {
                sim_id,
                apn: apn.clone(),
                cid,
                ipv4,
                ipv6,
                ifname,
                mtu,
                epdg_rat: EPDG_RAT_WIFI,
                sub_err: 0,
            }
        } else {
            WoaIndication::WoAttachOk {
                sim_id,
                apn: apn.clone(),
                cid,
                ipv4,
                ipv6,
                ifname,
                mtu,
                epdg_rat: EPDG_RAT_WIFI,
                sub_err: 0,
            }
        }))];

        if !pcscf_v4.is_empty() || !pcscf_v6.is_empty() {
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                WoaIndication::WoPcscf {
                    sim_id,
                    apn: apn.clone(),
                    cid,
                    v4: pcscf_v4,
                    v6: pcscf_v6,
                },
            )));
        }
        if !dns_v4.is_empty() || !dns_v6.is_empty() {
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                WoaIndication::WoDns {
                    sim_id,
                    apn,
                    cid,
                    v4: dns_v4,
                    v6: dns_v6,
                },
            )));
        }
        if !local_host.is_empty() && !remote_host.is_empty() {
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                WoaIndication::WoWdrvKeepalive {
                    sim_id,
                    enable: 1,
                    interval: DEFAULT_NATT_KEEPALIVE_SEC,
                    src_ip: local_host.to_string(),
                    src_port: CHARON_NAT_T_LOCAL_PORT,
                    dst_ip: remote_host.to_string(),
                    dst_port: IKE_NAT_T_PORT,
                },
            )));
        }

        out
    }

    fn teardown_session(&mut self, sess: &PdnSession) {
        let _ = self.vici.terminate(Some(&sess.conn_name), None, true);
        let _ = self.vici.unload_conn(&sess.conn_name);
        for rule in &sess.installed_rules {
            let mut del = rule.clone();
            del.add = false;
            let _ = self.xfrm.delete_policy_rule(&del);
        }
        if sess.xfrm_ifindex.is_some() {
            let _ = self.xfrm.delete_xfrm_link(&sess.xfrm_ifname);
        }
    }

    fn handle_ike_down(
        &mut self,
        key: (u32, u32),
        cause: u32,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        let Some(sess) = self.sessions.remove(&key) else {
            return Vec::new();
        };
        for rule in &sess.installed_rules {
            let mut del = rule.clone();
            del.add = false;
            let _ = self.xfrm.delete_policy_rule(&del);
        }
        if sess.xfrm_ifindex.is_some() {
            let _ = self.xfrm.delete_xfrm_link(&sess.xfrm_ifname);
        }
        let _ = self.vici.unload_conn(&sess.conn_name);

        let plmn = self
            .sims
            .get(&sess.sim_id)
            .map(|s| s.plmn.clone())
            .unwrap_or_default();

        if sess.state == SessionState::Attaching {
            let backoff_sec = self.backoff.record_failure(
                sess.sim_id,
                &sess.apn,
                &plmn,
                FailureKind::IkeTimeout,
                now_secs,
            );
            vec![OutboundFrame::ccci(WoaFrame::Indication(make_attach_fail(
                sess.is_handover,
                sess.sim_id,
                sess.apn,
                sess.cid,
                EPDG_ERR_GENERAL,
                cause,
                backoff_sec,
            )))]
        } else {
            let healthy_enough = sess
                .established_at
                .is_some_and(|t| now_secs.saturating_sub(t) >= SUSTAINED_HEALTHY_SECS);
            if healthy_enough {
                if !sess.backoff_cleared {
                    self.backoff.record_success(sess.sim_id, &sess.apn);
                }
            } else {
                let _ = self.backoff.record_failure(
                    sess.sim_id,
                    &sess.apn,
                    &plmn,
                    FailureKind::PeerUnreachable,
                    now_secs,
                );
            }
            vec![OutboundFrame::ccci(WoaFrame::Indication(
                WoaIndication::WoDisconnect {
                    sim_id: sess.sim_id,
                    apn: sess.apn,
                    cid: sess.cid,
                    cause,
                    sub_cause: 0,
                },
            ))]
        }
    }

    fn handle_detach(
        &mut self,
        sim_id: u32,
        apn: String,
        cid: u32,
        now_secs: u64,
    ) -> Vec<OutboundFrame> {
        if checked_slot_offset(sim_id, cid).is_none() {
            return vec![OutboundFrame::ccci(WoaFrame::Response(
                WoaResponse::WoDetach {
                    sim_id,
                    apn,
                    cid,
                    status: -1,
                },
            ))];
        }
        let mut out = vec![OutboundFrame::ccci(WoaFrame::Response(
            WoaResponse::WoDetach {
                sim_id,
                apn: apn.clone(),
                cid,
                status: 0,
            },
        ))];

        if let Some(sess) = self.sessions.remove(&(sim_id, cid)) {
            if sess.state == SessionState::Established
                && !sess.backoff_cleared
                && sess
                    .established_at
                    .is_some_and(|t| now_secs.saturating_sub(t) >= SUSTAINED_HEALTHY_SECS)
            {
                self.backoff.record_success(sess.sim_id, &sess.apn);
            }
            self.teardown_session(&sess);
        }

        out.push(OutboundFrame::ccci(WoaFrame::Indication(
            WoaIndication::WoDetach {
                sim_id,
                apn,
                cid,
                status: 0,
            },
        )));
        out
    }

    fn handle_dpd(&mut self, sim_id: u32, cid: u32, now_secs: u64) -> Vec<OutboundFrame> {
        if checked_slot_offset(sim_id, cid).is_none() {
            return vec![OutboundFrame::ccci(WoaFrame::Response(WoaResponse::WoDpd {
                sim_id,
                cid,
                status: -1,
            }))];
        }
        let Some(sess) = self.sessions.get(&(sim_id, cid)).cloned() else {
            return vec![OutboundFrame::ccci(WoaFrame::Response(WoaResponse::WoDpd {
                sim_id,
                cid,
                status: -1,
            }))];
        };

        match self.vici.list_sas(Some(&sess.conn_name)) {
            Ok(sas) if sas.get_section(&sess.conn_name).is_some() => vec![
                OutboundFrame::ccci(WoaFrame::Response(WoaResponse::WoDpd {
                    sim_id,
                    cid,
                    status: 0,
                })),
                OutboundFrame::ccci(WoaFrame::Indication(WoaIndication::WoDpdIntvl {
                    sim_id,
                    apn: sess.apn,
                    cid,
                    interval_sec: DEFAULT_DPD_DELAY_SEC,
                })),
            ],
            _ => {
                let mut out = vec![OutboundFrame::ccci(WoaFrame::Response(WoaResponse::WoDpd {
                    sim_id,
                    cid,
                    status: -1,
                }))];
                out.extend(self.handle_ike_down(
                    (sim_id, cid),
                    EPDG_DISCONNECT_DPD_TIMEOUT,
                    now_secs,
                ));
                out
            }
        }
    }

    fn handle_reset(&mut self) -> Vec<OutboundFrame> {
        let drained: Vec<PdnSession> = self.sessions.drain().map(|(_, s)| s).collect();
        let mut out = Vec::new();
        for sess in drained {
            self.teardown_session(&sess);
            out.push(OutboundFrame::ccci(WoaFrame::Indication(
                WoaIndication::WoDisconnect {
                    sim_id: sess.sim_id,
                    apn: sess.apn,
                    cid: sess.cid,
                    cause: EPDG_DISCONNECT_IKE_DOWN,
                    sub_cause: 0,
                },
            )));
        }
        self.pending_eauth.clear();
        self.md_synced = false;
        out
    }

    fn find_session_key_by_conn(&self, conn_name: &str) -> Option<(u32, u32)> {
        self.sessions
            .iter()
            .find(|(_, s)| s.conn_name == conn_name)
            .map(|(k, _)| *k)
    }

    fn resolve_sim_by_imsi(&self, imsi: &str) -> u32 {
        for (&sim_id, sim) in &self.sims {
            if !sim.imsi.is_empty() && sim.imsi == imsi {
                return sim_id;
            }
        }
        0
    }
}

fn make_attach_fail(
    is_handover: bool,
    sim_id: u32,
    apn: String,
    cid: u32,
    err: u32,
    sub_err: u32,
    backoff_sec: u32,
) -> WoaIndication {
    if is_handover {
        WoaIndication::WoHolFail {
            sim_id,
            apn,
            cid,
            err,
            sub_err,
            backoff_sec,
        }
    } else {
        WoaIndication::WoAttachFail {
            sim_id,
            apn,
            cid,
            err,
            sub_err,
            backoff_sec,
        }
    }
}

fn non_empty(s: String) -> Option<String> {
    if s.is_empty() {
        None
    } else {
        Some(s)
    }
}

fn checked_slot_offset(sim_id: u32, cid: u32) -> Option<u32> {
    if sim_id >= MAX_SIM_ID || cid >= MAX_CID {
        return None;
    }
    sim_id.checked_mul(MAX_CID)?.checked_add(cid)
}

fn is_valid_apn(apn: &str) -> bool {
    !apn.is_empty()
        && apn.len() <= 100
        && !apn.starts_with('.')
        && !apn.ends_with('.')
        && !apn.contains("..")
        && apn
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.')
}

fn is_valid_epdg_vip(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(v4) => {
            v4.octets()[0] != 0
                && !v4.is_loopback()
                && !v4.is_multicast()
                && !v4.is_broadcast()
                && !v4.is_link_local()
        }
        IpAddr::V6(v6) => {
            if v6.to_ipv4_mapped().is_some() {
                return false;
            }
            let seg0 = v6.segments()[0];
            let is_link_local = (seg0 & 0xffc0) == 0xfe80;
            !v6.is_unspecified() && !v6.is_loopback() && !v6.is_multicast() && !is_link_local
        }
    }
}

fn extract_mcc_mnc(sim: &SimState) -> (String, String) {
    if !sim.mcc.is_empty()
        && !sim.mnc.is_empty()
        && sim.mcc.bytes().all(|b| b.is_ascii_digit())
        && sim.mnc.bytes().all(|b| b.is_ascii_digit())
    {
        return (sim.mcc.clone(), sim.mnc.clone());
    }
    if sim.plmn.is_ascii() && sim.plmn.len() >= 5 && sim.plmn.bytes().all(|b| b.is_ascii_digit()) {
        return (sim.plmn[..3].to_string(), sim.plmn[3..].to_string());
    }
    if sim.imsi.is_ascii() && sim.imsi.len() >= 5 && sim.imsi.bytes().all(|b| b.is_ascii_digit()) {
        return (sim.imsi[..3].to_string(), sim.imsi[3..5].to_string());
    }
    ("000".to_string(), "000".to_string())
}
