/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#![forbid(unsafe_code)]

use mindone_radio_at::Channels;
use mindone_radio_at::engine::{Event};
use mindone_radio_modem::{service::{activity, modem_error, slots, Modem}, types::*};
use mindone_radio_state::model::{Event as StateEvent, Model, Radio, Source, Update};

struct Harness { modem: Modem, model: Model, now: u64, channels: Channels, updates: Vec<(Source, Update)> }

impl Harness {
    fn new() -> Self {
        let mut model = Model::new(1);
        model.apply(StateEvent { generation: 1, observed_ms: 0, source: Source::Transport, update: Update::Radio(Radio::On) });
        Self { modem: Modem::new(), model, now: 0, channels: Channels::new(0, &[1, 3, 6, 8], &["+ESIMS:", "+EUSIM:", "+CPIN:", "+ECPIN:", "+ESLOTSINFO:"]).unwrap(), updates: Vec::new() }
    }
    fn request(&mut self, serial: i32, request: Request) { self.modem.submit(serial, request, self.now, 1000, &mut self.channels, &self.model); }
    fn events(&mut self, channel: u8, events: Vec<Event>) {
        for event in events {
            if let Event::Urc { line, .. } = &event {
                if let Some(update) = mindone_radio_state::observe::line(line) {
                    self.model.apply(StateEvent { generation: 1, observed_ms: self.now, source: Source::Urc, update });
                }
            }
            self.modem.on_event(channel, &event, self.now, &mut self.channels, &self.model);
            while let Some((source, update)) = self.modem.pop_update() {
                self.updates.push((source, update.clone()));
                self.model.apply(StateEvent { generation: 1, observed_ms: self.now, source, update });
            }
        }
    }
    fn write(&mut self, channel: u8) -> String {
        let mut events = Vec::new();
        let engine = self.channels.get_mut(channel).unwrap();
        engine.tick(self.now, |event| events.push(event)).unwrap();
        let write = engine.pending_write().unwrap();
        let text = String::from_utf8(write.bytes.to_vec()).unwrap();
        let (token, len) = (write.token, write.bytes.len());
        engine.accept_written(self.now, token, len, |event| events.push(event)).unwrap();
        self.events(channel, events);
        text
    }
    fn feed(&mut self, channel: u8, bytes: &str) -> Vec<Event> {
        let mut events = Vec::new();
        self.channels.get_mut(channel).unwrap().feed(self.now, bytes.as_bytes(), |event| events.push(event)).unwrap();
        events
    }
    fn receive(&mut self, channel: u8, bytes: &str) {
        let events = self.feed(channel, bytes);
        self.events(channel, events);
    }
    fn response(&mut self, serial: i32) -> Response {
        let result = self.modem.pop_response().unwrap();
        assert_eq!(result.serial, serial);
        result
    }
    fn value(&mut self, serial: i32) -> Value {
        let response = self.response(serial);
        assert_eq!(response.error, RadioError::None);
        response.value.unwrap()
    }
    fn empty(&mut self) { assert_eq!(self.modem.pop_response(), None); }
}

fn power(on: bool) -> Request {
    Request::SetRadioPower { on, for_emergency_call: false, preferred_for_emergency_call: false }
}

fn configured(h: &mut Harness) {
    h.modem.imei_type = ImeiType::Primary;
    h.modem.radio_capability = Some(RadioCapability { session: -1, phase: 3, raf: 0,
        logical_modem_uuid: "modem_sys1_ps0".into(), status: 1 });
    h.modem.phone_capability = Some(PhoneCapability { max_active_data: 1, max_active_internet_data: 1,
        is_internet_lingering_supported: false, logical_modem_ids: vec![0], max_active_voice: -1 });
}

#[test]
fn radio_power_off_on_transcript() {
    let mut h = Harness::new();
    for (serial, on, wire, state) in [(4, false, "AT+EFUN=0\r", Radio::Off), (27, true, "AT+EFUN=1\r", Radio::On)] {
        h.request(serial, power(on));
        assert_eq!(h.write(8), wire);
        h.receive(8, "\r\nOK\r\n");
        assert_eq!(h.value(serial), Value::Void);
        assert_eq!(h.model.radio.value, state);
    }
    h.empty();
}

#[test]
fn failed_power_does_not_change_state() {
    let mut h = Harness::new();
    for (serial, line, error) in [(1, "+CME ERROR: 54", RadioError::OperationNotAllowed),
        (2, "ERROR", RadioError::OemError1), (3, "+CME ERROR: 42", RadioError::OemError1)] {
        h.request(serial, power(false));
        h.write(8);
        h.receive(8, &format!("\r\n{line}\r\n"));
        assert_eq!(h.response(serial).error, error);
        assert_eq!(h.model.radio.value, Radio::On);
    }
}

#[test]
fn emergency_power_wakes_deep_flight_from_off_and_unknown() {
    use mindone_radio_modem::power::{CcciIoctl, ModemPowerState};
    let mut h = Harness::new();
    assert_eq!(h.modem.power().state(), ModemPowerState::Unknown);
    h.request(1, Request::SetRadioPower { on: true, for_emergency_call: true, preferred_for_emergency_call: true });
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOn);
    assert_eq!(h.write(8), "AT+EFUN=1\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::On);

    let mut h_off = Harness::new();
    h_off.modem = Modem::new_with_initial_off(true);
    h_off.request(2, Request::SetRadioPower { on: true, for_emergency_call: true, preferred_for_emergency_call: false });
    assert_eq!(h_off.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h_off.write(8), "AT+EFUN=1\r");
    h_off.receive(8, "\r\nOK\r\n");
    assert_eq!(h_off.value(2), Value::Void);
    assert_eq!(h_off.modem.power().state(), ModemPowerState::On);
}

#[test]
fn baseband_prefixed_and_coalesced() {
    let mut h = Harness::new();
    h.request(18, Request::GetBasebandVersion);
    h.request(19, Request::GetBasebandVersion);
    assert_eq!(h.write(1), "AT+CGMR\r");
    h.receive(1, "\r\n+CGMR: \"MOLY.TEST\"\r\nOK\r\n");
    for serial in [18, 19] { assert_eq!(h.value(serial), Value::Baseband("MOLY.TEST".into())); }
    h.empty();
    assert_eq!(h.channels.get_mut(1).unwrap().queued(), 0);
}

#[test]
fn baseband_raw_fallback_preserves_sim_urc() {
    let mut h = Harness::new();
    h.request(1, Request::GetBasebandVersion);
    h.write(1);
    h.receive(1, "\r\nOK\r\n");
    h.empty();
    assert_eq!(h.write(1), "AT+CGMR\r");
    h.receive(1, "\r\n+ESIMS: 0,0\r\n  MOLY.RAW  \r\nOK\r\n");
    assert_eq!(h.value(1), Value::Baseband("MOLY.RAW".into()));
    h.request(2, Request::GetIccCardStatus);
    assert_eq!(h.value(2), Value::Card(CardStatus::absent()));
}

#[test]
fn imei_and_svn_are_read_from_modem() {
    let mut h = Harness::new();
    configured(&mut h);
    h.request(19, Request::GetImei);
    h.request(20, Request::GetImei);
    assert_eq!(h.write(1), "AT+CGSN\r");
    h.receive(1, "\r\n490154203237518\r\nOK\r\n");
    h.empty();
    assert_eq!(h.write(1), "AT+EGMR=0,9\r");
    h.receive(1, "\r\n+EGMR: \"78\"\r\nOK\r\n");
    for serial in [19, 20] {
        assert_eq!(h.value(serial), Value::Imei(ImeiInfo { kind: ImeiType::Primary,
            imei: "490154203237518".into(), svn: "78".into() }));
    }
    h.empty();
}

#[test]
fn device_identity_non_c2k_transcript() {
    let mut h = Harness::new();
    h.request(1, Request::GetDeviceIdentity);
    h.write(1);
    h.receive(1, "\r\n490154203237518\r\nOK\r\n");
    h.write(1);
    h.receive(1, "\r\n+EGMR: 78\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Identity(DeviceIdentity { imei: "490154203237518".into(),
        imeisv: "78".into(), esn: String::new(), meid: String::new() }));
}

#[test]
fn malformed_identity_is_never_invented() {
    for input in ["", "123", "49015420323751X", "490154203237518\r\n123"] {
        let mut h = Harness::new();
        h.request(1, Request::GetImei);
        h.write(1);
        h.receive(1, &format!("\r\n{input}\r\nOK\r\n"));
        assert_eq!(h.response(1).error, RadioError::InvalidResponse);
        h.empty();
    }
}

#[test]
fn identity_error_uses_explicit_legacy_empty_record() {
    let mut h = Harness::new();
    h.request(1, Request::GetDeviceIdentity);
    h.write(1);
    h.receive(1, "\r\nERROR\r\n");
    assert_eq!(h.response(1).error, RadioError::EmptyRecord);
}

#[test]
fn activity_transcript_zero_fills_missing_tx_buckets() {
    let mut h = Harness::new();
    h.request(1, Request::GetModemActivityInfo);
    h.request(2, Request::GetModemActivityInfo);
    assert_eq!(h.write(1), "AT+ERFTX=11\r");
    h.receive(1, "\r\n+ERFTX: 11,2,10,20,30,40,50\r\nOK\r\n");
    let expected = Value::Activity(ActivityStatsInfo { sleep_mode_time_ms: 40, idle_mode_time_ms: 50,
        tech_specific_info: vec![ActivityStatsTechSpecificInfo { rat: 0, frequency_range: 0,
            txm_mode_time_ms: [10,20,0,0,0], rx_mode_time_ms: 30 }] });
    assert_eq!(h.value(1), expected);
    assert_eq!(h.value(2), expected);
}

#[test]
fn activity_rejects_bad_tag_count_negative_and_overflow() {
    for line in ["+ERFTX: 12,0,1,2,3", "+ERFTX: 11,6,1,2,3,4,5,6,7,8,9",
        "+ERFTX: 11,-1,1,2,3", "+ERFTX: 11,1,-1,2,3,4", "+ERFTX: 11,0,2147483648,2,3",
        "+ERFTX: 11,2,1,2,3", "+ERFTX: 11,0,1,2,3,4"] {
        assert_eq!(activity(line), Err(RadioError::InvalidResponse));
    }
    assert!(activity("+ERFTX: 11,0,1,2,3").is_ok());
}

#[test]
fn unavailable_modem_control_is_not_faked() {
    let mut h = Harness::new();
    for (serial, request) in [Request::GetModemStackStatus, Request::EnableModem(true), Request::EnableModem(false)].into_iter().enumerate() {
        h.request(serial as i32, request);
        assert_eq!(h.response(serial as i32).error, RadioError::RequestNotSupported);
    }
}

#[test]
fn device_state_matches_donor_for_both_boolean_values() {
    let mut h = Harness::new();
    for (kind, error) in [(DeviceStateType::LowDataExpected, RadioError::None),
        (DeviceStateType::PowerSaveMode, RadioError::RequestNotSupported),
        (DeviceStateType::ChargingState, RadioError::RequestNotSupported)] {
        for value in [true, false] {
            h.request(1, Request::SendDeviceState(kind, value));
            assert_eq!(h.response(1).error, error);
        }
    }
}

#[test]
fn capability_requires_explicit_configuration() {
    let mut h = Harness::new();
    h.request(1, Request::GetRadioCapability);
    assert_eq!(h.response(1).error, RadioError::RequestNotSupported);
    configured(&mut h);
    h.request(2, Request::GetRadioCapability);
    assert_eq!(h.value(2), Value::Capability(h.modem.radio_capability.clone().unwrap()));
}

#[test]
fn sim_absent_cme10_and_identical_status_reads_coalesce() {
    let mut h = Harness::new();
    for serial in [13, 14, 15, 17] { h.request(serial, Request::GetIccCardStatus); }
    assert_eq!(h.write(6), "AT+CPIN?\r");
    h.receive(6, "\r\n+CME ERROR:10\r\n");
    for serial in [13, 14, 15, 17] { assert_eq!(h.value(serial), Value::Card(CardStatus::absent())); }
    h.request(18, Request::GetIccCardStatus);
    assert_eq!(h.value(18), Value::Card(CardStatus::absent()));
    assert_eq!(h.channels.get_mut(6).unwrap().queued(), 0);
    h.empty();
}

#[test]
fn sim_status_is_driven_by_model() {
    let mut h = Harness::new();
    h.receive(6, "\r\n+ESIMS: 0,0\r\n");
    h.request(1, Request::GetIccCardStatus);
    assert_eq!(h.value(1), Value::Card(CardStatus::absent()));
    h.receive(6, "\r\n+EUSIM: 1\r\n");
    h.model.sim.value.card = mindone_radio_state::model::SimCard::Unknown;
    h.request(2, Request::GetIccCardStatus);
    assert_eq!(h.write(6), "AT+CPIN?\r");
    h.receive(6, "\r\n+CPIN: READY\r\nOK\r\n");
    let Value::Card(card) = h.value(2) else { panic!() };
    assert_eq!(card.card_state, CardState::Present);
    assert_eq!(card.gsm_umts_subscription_app_index, 0);
    assert_eq!(card.applications.len(), 1);
    assert_eq!(card.applications[0].app_type, 2);
    assert_eq!(card.applications[0].app_state, 5);
}

#[test]
fn sim_errors_busy_and_ready_never_become_absent() {
    for (line, error) in [("+CME ERROR: 13", RadioError::SimErr), ("+CME ERROR: 14", RadioError::SimBusy),
        ("+CME ERROR: 15", RadioError::SimErr), ("ERROR", RadioError::GenericFailure)] {
        let mut h = Harness::new();
        h.request(1, Request::GetIccCardStatus);
        h.write(6);
        h.receive(6, &format!("\r\n{line}\r\n"));
        assert_eq!(h.response(1).error, error);
        h.request(2, Request::GetIccCardStatus);
        assert_eq!(h.write(6), "AT+CPIN?\r");
    }
    for (cpin, expected_state, expected_pin1) in [
        ("READY", 5, 0),
        ("SIM PIN", 2, 1),
        ("SIM PUK", 3, 4),
        ("NETWORK PIN", 4, 0),
    ] {
        let mut h = Harness::new();
        h.request(1, Request::GetIccCardStatus);
        h.write(6);
        h.receive(6, &format!("\r\n+CPIN: {cpin}\r\nOK\r\n"));
        let Value::Card(card) = h.value(1) else { panic!() };
        assert_eq!(card.card_state, CardState::Present);
        assert_eq!(card.gsm_umts_subscription_app_index, 0);
        assert_eq!(card.applications.len(), 1);
        assert_eq!(card.applications[0].app_state, expected_state);
        assert_eq!(card.applications[0].pin1, expected_pin1);
        h.request(2, Request::GetIccCardStatus);
        assert_eq!(h.write(6), "AT+CPIN?\r");
    }
}

#[test]
fn sim_unsupported_requests_are_explicit() {
    let mut h = Harness::new();
    for request in [Request::GetUiccApplicationsEnablement, Request::AreUiccApplicationsEnabled,
        Request::EnableUiccApplications(true), Request::SetCarrierInfoForImsiEncryption] {
        h.request(1, request);
        assert_eq!(h.response(1).error, RadioError::RequestNotSupported);
    }
}

#[test]
fn slot_status_uses_six_string_fields_and_iccid_evidence() {
    let mut h = Harness::new();
    h.request(16, Request::GetSimSlotsStatus);
    h.request(17, Request::GetSimSlotsStatus);
    assert_eq!(h.write(6), "AT+ESLOTSINFO?\r");
    h.receive(6, "\r\n+ESLOTSINFO: 2,\"+CME ERROR: 10\",0,1,\"\",\"\",\"\",\"+CPIN: READY\",1,0,\"3B00\",\"8900\",\"ab12\"\r\nOK\r\n");
    for serial in [16, 17] {
        let Value::Slots(slots) = h.value(serial) else { panic!() };
        assert_eq!(slots[0].card_state, CardState::Absent);
        assert_eq!(slots[1].card_state, CardState::Present);
        assert_eq!(slots[1].eid, "AB12");
        assert_eq!(slots[0].port_info[0].logical_slot_id, 0);
        assert!(!slots[1].port_info[0].port_active);
    }
}

#[test]
fn malformed_slots_and_restricted_card() {
    for line in ["+ESLOTSINFO: 0", "+ESLOTSINFO: 9", "+ESLOTSINFO: 1,0,0,1,\"\",\"\"",
        "+ESLOTSINFO: 1,0,0,2,\"\",\"\",\"\"", "+ESLOTSINFO: 1,\"unterminated"] {
        assert_eq!(slots(line), Err(RadioError::InvalidResponse));
    }
    assert_eq!(slots("+ESLOTSINFO: 1,\"+CPIN: CARD_RESTRICTED\",0,1,\"\",\"\",\"\"").unwrap()[0].card_state, CardState::Restricted);
}

#[test]
fn slot_busy_retries_thirty_times_then_sim_error() {
    let mut h = Harness::new();
    h.request(1, Request::GetSimSlotsStatus);
    for attempt in 0..30 {
        assert_eq!(h.write(6), "AT+ESLOTSINFO?\r");
        h.receive(6, "\r\n+ESLOTSINFO: 1,\"+CME ERROR:14\",0,1,\"\",\"\",\"\"\r\nOK\r\n");
        if attempt != 29 { h.empty(); }
    }
    assert_eq!(h.response(1).error, RadioError::SimErr);
    h.empty();
}

#[test]
fn radio_config_local_queries_and_preferred_data_modem() {
    let mut h = Harness::new();
    h.request(10, Request::GetHalDeviceCapabilities);
    assert_eq!(h.value(10), Value::ReducedFeatureSet1(true));
    h.request(54, Request::GetPhoneCapability);
    assert_eq!(h.response(54).error, RadioError::RequestNotSupported);
    configured(&mut h);
    h.request(54, Request::GetPhoneCapability);
    assert_eq!(h.value(54), Value::Phone(h.modem.phone_capability.clone().unwrap()));
    h.request(55, Request::SetPreferredDataModem(0));
    assert_eq!(h.value(55), Value::Void);
    h.request(63, Request::SetPreferredDataModem(1));
    assert_eq!(h.response(63).error, RadioError::InvalidArguments);
    for request in [Request::GetNumOfLiveModems, Request::SetNumOfLiveModems(1)] {
        h.request(1, request);
        assert_eq!(h.response(1).error, RadioError::RequestNotSupported);
    }
}

#[test]
fn current_calls_empty_and_tty_stored() {
    let mut h = Harness::new();
    h.request(59, Request::GetCurrentCalls);
    assert_eq!(h.write(8), "AT+CLCC\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(59), Value::CurrentCalls(Vec::new()));
    for mode in 0..=3 {
        h.request(12, Request::SetTtyMode(mode));
        assert_eq!(h.value(12), Value::Void);
        assert_eq!(h.modem.tty_mode, mode);
    }
    h.request(12, Request::SetTtyMode(4));
    assert_eq!(h.response(12).error, RadioError::InvalidArguments);
    assert_eq!(h.modem.tty_mode, 3);
}

#[test]
fn broadcast_config_stored_with_captured_generic_failure() {
    let mut h = Harness::new();
    let config = vec![GsmBroadcastSmsConfigInfo { from_service_id: 0, to_service_id: 10,
        from_code_scheme: 0, to_code_scheme: 255, selected: true }];
    h.request(56, Request::SetGsmBroadcastConfig(config.clone()));
    assert_eq!(h.response(56).error, RadioError::GenericFailure);
    assert_eq!(h.modem.broadcast_config, config);
}

#[test]
fn remaining_boot_responses_match_capture() {
    let mut h = Harness::new();
    for request in [Request::SetNullCipherAndIntegrityEnabled(false), Request::SetSecurityAlgorithmsUpdatedEnabled(false),
        Request::SetCellularIdentifierDisclosedEnabled(false)] {
        h.request(1, request);
        assert_eq!(h.response(1).error, RadioError::ModemErr);
    }
    for request in [Request::IsSatelliteEnabledForCarrier, Request::GetBarringInfo] {
        h.request(1, request);
        assert_eq!(h.response(1).error, RadioError::RequestNotSupported);
    }
    h.request(74, Request::SetDataProfile { profile_count: 0 });
    assert_eq!(h.value(74), Value::Void);
    h.request(60, Request::GetVoiceRadioTechnology);
    assert_eq!(h.value(60), Value::VoiceRadioTechnology(1));
}

#[test]
fn transport_down_overrides_every_request_and_drains_reads_once() {
    let mut h = Harness::new();
    h.request(1, Request::GetImei);
    h.request(2, Request::GetImei);
    h.request(3, Request::GetSimSlotsStatus);
    h.modem.reset();
    h.model.radio.value = Radio::Unavailable;
    for serial in 1..=3 { assert_eq!(h.response(serial).error, RadioError::RadioNotAvailable); }
    for request in [Request::GetCurrentCalls, Request::GetHalDeviceCapabilities, Request::GetBarringInfo,
        Request::SendDeviceState(DeviceStateType::LowDataExpected, true), power(true)] {
        h.request(4, request);
        assert_eq!(h.response(4).error, RadioError::RadioNotAvailable);
    }
    h.channels = Channels::new(h.now, &[1, 6, 8], &["+ESIMS:", "+EUSIM:", "+CPIN:", "+ECPIN:", "+ESLOTSINFO:"]).unwrap();
    h.model.radio.value = Radio::On;
    h.request(5, Request::GetImei);
    assert_eq!(h.write(1), "AT+CGSN\r");
    h.empty();
}

#[test]
fn unavailable_model_overrides_local_handlers() {
    let mut h = Harness::new();
    h.model.apply(StateEvent { generation: 1, observed_ms: 0, source: Source::Transport, update: Update::Radio(Radio::Unavailable) });
    h.request(1, Request::SetTtyMode(0));
    assert_eq!(h.response(1).error, RadioError::RadioNotAvailable);
}

#[test]
fn duplicate_serial_and_replayed_completion_produce_one_response() {
    let mut h = Harness::new();
    h.request(1, Request::GetBasebandVersion);
    h.request(1, Request::GetBasebandVersion);
    h.write(1);
    let mut events = h.feed(1, "\r\n+CGMR: TEST\r\nOK\r\n");
    let Event::Completed(response) = events.pop().unwrap() else { panic!() };
    let replay = Event::Completed(mindone_radio_at::engine::Response { id: response.id,
        intermediates: response.intermediates.clone(), result: response.result.clone() });
    h.events(1, vec![Event::Completed(response), replay]);
    assert_eq!(h.value(1), Value::Baseband("TEST".into()));
    h.empty();
}

#[test]
fn timeout_and_fatal_engine_error_are_explicit() {
    let mut h = Harness::new();
    h.request(1, Request::GetModemActivityInfo);
    h.write(1);
    h.now = 1000;
    let mut events = Vec::new();
    h.channels.get_mut(1).unwrap().tick(h.now, |e| events.push(e)).unwrap();
    h.events(1, events);
    assert_eq!(h.response(1).error, RadioError::GenericFailure);
    h.request(2, Request::GetSimSlotsStatus);
    h.events(1, vec![Event::Error(mindone_radio_at::engine::Error::Failed)]);
    assert_eq!(h.response(2).error, RadioError::RadioNotAvailable);
    h.empty();
}

#[test]
fn final_errors_are_not_integer_casts() {
    assert_eq!(modem_error("OK"), RadioError::None);
    assert_eq!(modem_error("ERROR"), RadioError::GenericFailure);
    assert_eq!(modem_error("+CME ERROR: 501"), RadioError::ModemErr);
    assert_eq!(modem_error("+CMS ERROR: 42"), RadioError::ModemErr);
    assert_eq!(modem_error("unexpected"), RadioError::InvalidResponse);
}

#[test]
fn c53_boot_request_order_with_modem_confirmed_absence() {
    let mut h = Harness::new();
    configured(&mut h);
    let mut previous_line = 0;
    let mut handled = 0;
    let mut card_observed_absent = false;
    let mut network = 0;
    for row in include_str!("c53-boot.tsv").lines() {
        let columns: Vec<_> = row.split('\t').collect();
        let line: usize = columns[0].parse().unwrap();
        assert!(line > previous_line);
        previous_line = line;
        let serial: i32 = columns[1].parse().unwrap();
        let request = match columns[2] {
            "RADIO_POWER" => power(columns[3] == "true"),
            "GET_HAL_DEVICE_CAPABILITIES" => Request::GetHalDeviceCapabilities,
            "SET_TTY_MODE" => Request::SetTtyMode(0),
            "GET_SIM_STATUS" => Request::GetIccCardStatus,
            "GET_SLOT_STATUS" => Request::GetSimSlotsStatus,
            "BASEBAND_VERSION" => Request::GetBasebandVersion,
            "DEVICE_IMEI" => Request::GetImei,
            "GET_RADIO_CAPABILITY" => Request::GetRadioCapability,
            "GET_UICC_APPLICATIONS_ENABLEMENT" => Request::GetUiccApplicationsEnablement,
            "SET_NULL_CIPHER_AND_INTEGRITY_ENABLED" => Request::SetNullCipherAndIntegrityEnabled(false),
            "SET_CELLULAR_IDENTIFIER_DISCLOSED_ENABLED" => Request::SetCellularIdentifierDisclosedEnabled(false),
            "SET_SECURITY_ALGORITHMS_UPDATED_ENABLED" => Request::SetSecurityAlgorithmsUpdatedEnabled(false),
            "SEND_DEVICE_STATE" => Request::SendDeviceState(match &columns[3][..1] {
                "0" => DeviceStateType::PowerSaveMode, "1" => DeviceStateType::ChargingState,
                "2" => DeviceStateType::LowDataExpected, _ => panic!(),
            }, columns[3].ends_with("true")),
            "GET_MODEM_STATUS" => Request::GetModemStackStatus,
            "GET_PHONE_CAPABILITY" => Request::GetPhoneCapability,
            "SET_PREFERRED_DATA_MODEM" => Request::SetPreferredDataModem(0),
            "GSM_SET_BROADCAST_CONFIG" => Request::SetGsmBroadcastConfig(Vec::new()),
            "GET_CURRENT_CALLS" => Request::GetCurrentCalls,
            "VOICE_RADIO_TECH" => Request::GetVoiceRadioTechnology,
            "GET_BARRING_INFO" => Request::GetBarringInfo,
            "IS_SATELLITE_ENABLED_FOR_CARRIER" => Request::IsSatelliteEnabledForCarrier,
            "SET_DATA_PROFILE" => Request::SetDataProfile { profile_count: 0 },
            "GET_ACTIVITY_INFO" => Request::GetModemActivityInfo,
            "SIGNAL_STRENGTH" | "SET_SIGNAL_STRENGTH_REPORTING_CRITERIA" | "OPERATOR"
                | "QUERY_NETWORK_SELECTION_MODE" | "SET_UNSOLICITED_RESPONSE_FILTER"
                | "SET_LINK_CAPACITY_REPORTING_CRITERIA" | "GET_CELL_INFO_LIST"
                | "DATA_REGISTRATION_STATE" | "VOICE_REGISTRATION_STATE" => { network += 1; continue; }
            value => panic!("unhandled capture request {value}"),
        };
        let expected_error = match request {
            Request::GetUiccApplicationsEnablement | Request::GetModemStackStatus | Request::GetBarringInfo
                | Request::IsSatelliteEnabledForCarrier
                | Request::SendDeviceState(DeviceStateType::PowerSaveMode | DeviceStateType::ChargingState, _) => RadioError::RequestNotSupported,
            Request::SetNullCipherAndIntegrityEnabled(_) | Request::SetCellularIdentifierDisclosedEnabled(_)
                | Request::SetSecurityAlgorithmsUpdatedEnabled(_) => RadioError::ModemErr,
            Request::SetGsmBroadcastConfig(_) => RadioError::GenericFailure,
            _ => RadioError::None,
        };
        h.request(serial, request.clone());
        match request {
            Request::SetRadioPower { on, .. } => { assert_eq!(h.write(8), if on { "AT+EFUN=1\r" } else { "AT+EFUN=0\r" }); h.receive(8, "\r\nOK\r\n"); }
            Request::GetIccCardStatus if !card_observed_absent => {
                assert_eq!(h.write(6), "AT+CPIN?\r"); h.receive(6, "\r\n+CME ERROR: 10\r\n");
                card_observed_absent = true;
            }
            Request::GetSimSlotsStatus => {
                assert_eq!(h.write(6), "AT+ESLOTSINFO?\r");
                h.receive(6, "\r\n+ESLOTSINFO: 1,\"+CME ERROR: 10\",0,1,\"\",\"\",\"\"\r\nOK\r\n");
            }
            Request::GetBasebandVersion => { assert_eq!(h.write(1), "AT+CGMR\r"); h.receive(1, "\r\n+CGMR: TEST\r\nOK\r\n"); }
            Request::GetImei => {
                assert_eq!(h.write(1), "AT+CGSN\r"); h.receive(1, "\r\n490154203237518\r\nOK\r\n");
                assert_eq!(h.write(1), "AT+EGMR=0,9\r"); h.receive(1, "\r\n+EGMR: 78\r\nOK\r\n");
            }
            Request::GetModemActivityInfo => { assert_eq!(h.write(1), "AT+ERFTX=11\r"); h.receive(1, "\r\n+ERFTX: 11,0,0,0,0\r\nOK\r\n"); }
            Request::GetCurrentCalls => { assert_eq!(h.write(8), "AT+CLCC\r"); h.receive(8, "\r\nOK\r\n"); }
            _ => (),
        }
        assert_eq!(h.response(serial).error, expected_error, "capture line {line}");
        h.empty();
        handled += 1;
    }
    assert_eq!((handled, network), (40, 77));
}

#[test]
fn nonempty_profiles_are_not_silently_accepted() {
    let mut h = Harness::new();
    h.request(1, Request::SetDataProfile { profile_count: 1 });
    assert_eq!(h.response(1).error, RadioError::RequestNotSupported);
}

#[test]
fn read_final_failures_match_donor_mapping() {
    for (request, channel, expected) in [
        (Request::GetBasebandVersion, 1, RadioError::GenericFailure),
        (Request::GetModemActivityInfo, 1, RadioError::GenericFailure),
        (Request::GetImei, 1, RadioError::EmptyRecord),
        (Request::GetDeviceIdentity, 1, RadioError::EmptyRecord),
        (Request::GetSimSlotsStatus, 6, RadioError::RequestNotSupported),
    ] {
        let mut h = Harness::new();
        h.request(1, request.clone());
        h.request(2, request);
        h.write(channel);
        h.receive(channel, "\r\n+CME ERROR: 42\r\n");
        for serial in [1, 2] { assert_eq!(h.response(serial).error, expected); }
        h.empty();
    }
}

#[test]
fn svn_failure_and_missing_baseband_return_no_identity() {
    let mut h = Harness::new();
    h.request(1, Request::GetImei);
    h.write(1);
    h.receive(1, "\r\n490154203237518\r\nOK\r\n");
    h.write(1);
    h.receive(1, "\r\nERROR\r\n");
    assert_eq!(h.response(1).error, RadioError::EmptyRecord);
    h.request(2, Request::GetBasebandVersion);
    h.write(1);
    h.receive(1, "\r\nOK\r\n");
    h.write(1);
    h.receive(1, "\r\nOK\r\n");
    assert_eq!(h.response(2).error, RadioError::InvalidResponse);
}

#[test]
fn queue_full_is_internal_error_and_disconnect_completes_queued_power() {
    let mut h = Harness::new();
    for serial in 0..65 { h.request(serial, power(false)); }
    assert_eq!(h.response(64).error, RadioError::InternalErr);
    h.modem.reset();
    h.model.radio.value = Radio::Unavailable;
    for serial in 0..64 { assert_eq!(h.response(serial).error, RadioError::RadioNotAvailable); }
    h.empty();
}


#[test]
fn command_updates_are_queued_with_sources_without_writing_model() {
    let mut h = Harness::new();
    for on in [false, true] {
        h.request(1, power(on));
        h.write(8);
        for event in h.feed(8, "OK\r\n") {
            h.modem.on_event(8, &event, 0, &mut h.channels, &h.model);
        }
        assert_eq!(h.model.radio.value, Radio::On);
        assert_eq!(h.modem.pop_update(), Some((Source::PowerResponse, Update::Radio(if on { Radio::On } else { Radio::Off }))));
        assert_eq!(h.modem.pop_update(), None);
        assert_eq!(h.value(1), Value::Void);
    }
    for (wire, report, error) in [
        ("+CPIN: READY\r\nOK\r\n", mindone_radio_state::parse::SimReport::Cpin(mindone_radio_state::parse::SimApp::Ready), RadioError::None),
        ("+CME ERROR: 10\r\n", mindone_radio_state::parse::SimReport::Absent, RadioError::None),
        ("+CME ERROR: 13\r\n", mindone_radio_state::parse::SimReport::Failure, RadioError::SimErr),
        ("+CME ERROR: 14\r\n", mindone_radio_state::parse::SimReport::Busy, RadioError::SimBusy),
        ("+CME ERROR: 15\r\n", mindone_radio_state::parse::SimReport::Failure, RadioError::SimErr),
    ] {
        h.request(2, Request::GetIccCardStatus);
        assert_eq!(h.write(6), "AT+CPIN?\r");
        for event in h.feed(6, wire) {
            h.modem.on_event(6, &event, 0, &mut h.channels, &h.model);
        }
        assert_eq!(h.model.sim.value.card, mindone_radio_state::model::SimCard::Unknown);
        assert_eq!(h.modem.pop_update(), Some((Source::Query, Update::Sim(report))));
        assert_eq!(h.modem.pop_update(), None);
        assert_eq!(h.response(2).error, error);
    }
}

#[test]
fn modem_urcs_do_not_create_query_updates_or_private_absence() {
    let mut h = Harness::new();
    h.modem.on_event(6, &Event::Urc { line: "+ESIMS: 0,0".into(), registered: true }, 0, &mut h.channels, &h.model);
    assert_eq!(h.modem.pop_update(), None);
    h.request(1, Request::GetIccCardStatus);
    assert_eq!(h.write(6), "AT+CPIN?\r");
}

#[test]
fn main_protocol_fix_all_outcomes() {
    use mindone_radio_modem::main_protocol::*;
    let ok = |lines: &[&str]| AtReply { status: AtReplyStatus::Ok, lines: lines.iter().map(|s| (*s).into()).collect() };
    let err = || AtReply { status: AtReplyStatus::Error, lines: Vec::new() };
    let io_err = || AtReply { status: AtReplyStatus::IoError, lines: Vec::new() };

    let mut switch_val = String::new();
    let skip = ensure_single_sim_main_protocol(false, |_| panic!(), |v| switch_val = v.into());
    assert_eq!(skip.outcome, MainProtocolFixOutcome::SkippedNonSingleSim);
    assert!(switch_val.is_empty());

    let mut cmds = Vec::new();
    let already = ensure_single_sim_main_protocol(true, |cmd| {
        cmds.push(cmd.to_string());
        ok(&["+ES3G: 1,7"])
    }, |v| switch_val = v.into());
    assert_eq!(already.outcome, MainProtocolFixOutcome::AlreadySlot1);
    assert_eq!(already.initial_mask, 1);
    assert_eq!(switch_val, "1");
    assert_eq!(cmds, ["AT+ES3G?"]);

    cmds.clear();
    switch_val.clear();
    let mut queries = 0;
    let direct = ensure_single_sim_main_protocol(true, |cmd| {
        cmds.push(cmd.to_string());
        match cmd {
            "AT+ES3G?" => {
                queries += 1;
                ok(&[if queries == 1 { "+ES3G: 2,7" } else { "+ES3G: 1,7" }])
            }
            "AT+ES3G = 1,7" => ok(&[]),
            _ => err(),
        }
    }, |v| switch_val = v.into());
    assert_eq!(direct.outcome, MainProtocolFixOutcome::FixedImmediate);
    assert_eq!((direct.initial_mask, direct.final_mask), (2, 1));
    assert_eq!(cmds, ["AT+ES3G?", "AT+ES3G = 1,7", "AT+ES3G?"]);
    assert_eq!(switch_val, "1");

    cmds.clear();
    let mut queries = 0;
    let fallback = ensure_single_sim_main_protocol(true, |cmd| {
        cmds.push(cmd.to_string());
        match cmd {
            "AT+ES3G?" => {
                queries += 1;
                ok(&[if queries == 1 { "+ES3G: 2,3" } else { "+ES3G: 1,7" }])
            }
            "AT+ES3G = 1,7" => err(),
            "AT+EFUN=0,3" | "AT+EBOOT=1" | "AT+ESIMMAP=1" | "AT+EPSMAP=1,7" => ok(&[]),
            _ => err(),
        }
    }, |v| switch_val = v.into());
    assert_eq!(fallback.outcome, MainProtocolFixOutcome::FixedImmediate);
    assert_eq!(cmds, ["AT+ES3G?", "AT+ES3G = 1,7", "AT+EFUN=0,3", "AT+EBOOT=1", "AT+ESIMMAP=1", "AT+EPSMAP=1,7", "AT+ES3G?"]);

    let pending = ensure_single_sim_main_protocol(true, |cmd| {
        if cmd == "AT+ES3G?" { ok(&["+ES3G: 2,7"]) } else { io_err() }
    }, |v| switch_val = v.into());
    assert_eq!(pending.outcome, MainProtocolFixOutcome::FixedPendingReboot);
    assert_eq!(switch_val, "1");
}

#[test]
fn modem_power_controller_airplane_deep_flight_and_resume() {
    use mindone_radio_modem::power::*;
    let mut h = Harness::new();
    h.modem.on_power_predicate_changed(true, false, 1000, &mut h.channels);
    assert_eq!(h.modem.pop_ccci_ioctl(), None);

    h.request(1, power(false));
    assert_eq!(h.write(8), "AT+EFUN=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::SetEfun(0)));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::RildPowerOffMd));
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::EnterDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::Off);
    assert!(h.modem.power().should_report_radio_off());

    h.modem.on_power_predicate_changed(false, false, 2000, &mut h.channels);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOn);

    h.request(2, Request::SetModemPower(false));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::RildPowerOffMd));
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(2), Value::Void);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::EnterDeepFlightEnhanced));

    h.request(3, Request::SetModemPower(true));
    assert_eq!(h.value(3), Value::Void);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
}

#[test]
fn mtk_ims_voice_modem_at_dispatch() {
    let mut h = Harness::new();
    h.request(1, Request::SetImsCfg(ImsConfig { volte: true, vilte: false, vowifi: true, viwifi: false, sms: true, eims: true }));
    assert_eq!(h.write(8), "AT+EIMSCFG=1,0,1,0,1,1\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EIMS=1\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);

    h.request(2, Request::SetImsRegistrationReport);
    assert_eq!(h.write(8), "AT+CIREG=2\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(2), Value::Void);

    h.request(3, Request::GetImsRegistrationState);
    assert_eq!(h.write(8), "AT+CIREG?\r");
    h.receive(8, "\r\n+CIREG: 2,1,000f\r\nOK\r\n");
    assert_eq!(h.value(3), Value::ImsRegistration(ImsRegState { registered: true, ext_info: 0x0f }));

    h.request(4, Request::SetWfcProfile(2));
    assert_eq!(h.write(8), "AT+EWFCP=2\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(4), Value::Void);

    h.request(5, Request::SetImsBearerNotification(true));
    assert_eq!(h.write(3), "AT+EIMSPDN= \"onoff\", 1\r");
    h.receive(3, "\r\nOK\r\n");
    assert_eq!(h.value(5), Value::Void);

    h.request(6, Request::ImsBearerStateConfirm { aid: 1, action: 1, status: 0 });
    assert_eq!(h.write(3), "AT+EIMSPDN= \"confirm\", 1, 0\r");
    h.receive(3, "\r\nOK\r\n");
    assert_eq!(h.value(6), Value::Void);

    h.request(7, Request::SetCallIndication { mode: 0, call_id: 1, seq_number: 7, cause: 0 });
    assert_eq!(h.write(8), "AT+EAIC=0,1,7\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(7), Value::Void);

    h.request(8, Request::SetCallIndication { mode: 1, call_id: 2, seq_number: 8, cause: 21 });
    assert_eq!(h.write(8), "AT+EAIC=1,2,8,21\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(8), Value::Void);

    h.request(9, Request::NotifyEpdgScreenState(0));
    assert_eq!(h.write(3), "AT+ESCREENSTATE=0\r");
    h.receive(3, "\r\nOK\r\n");
    assert_eq!(h.value(9), Value::Void);

    h.request(10, Request::SendOemHookStrings(vec!["AT+EIMSESS=0".into(), "".into()]));
    assert_eq!(h.write(8), "AT+EIMSESS=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(10), Value::Strings(Vec::new()));

    h.request(11, Request::SendOemHookStrings(vec!["AT+UNKNOWN=1".into()]));
    assert_eq!(h.response(11).error, RadioError::RequestNotSupported);

    h.request(12, Request::SendOemHookStrings(vec!["AT+EIMSESS=0;+CFUN=0".into()]));
    assert_eq!(h.response(12).error, RadioError::RequestNotSupported);
}

#[test]
fn sap_and_core_telephony_at_dispatch() {
    let mut h = Harness::new();
    h.request(1, Request::SapConnect(1024));
    assert_eq!(h.write(6), "AT+EBTSAP=1\r");
    h.receive(6, "\r\n+EBTSAP: 0\r\nOK\r\n");
    assert_eq!(h.value(1), Value::SapConnect(SapConnectResult { result_code: 0, max_msg_size: 1024 }));

    h.request(2, Request::SapApdu(vec![0x00, 0xa4, 0x04, 0x00]));
    assert_eq!(h.write(6), "AT+EBTSAP=5,0,\"00A40400\"\r");
    h.receive(6, "\r\n+EBTSAP: 9000\r\nOK\r\n");
    assert_eq!(h.value(2), Value::SapPayload(SapPayloadResult { result_code: 0, bytes: vec![0x90, 0x00] }));

    h.request(3, Request::SapTransferAtr);
    assert_eq!(h.write(6), "AT+EBTSAP=4,0\r");
    h.receive(6, "\r\n+EBTSAP: 3B00\r\nOK\r\n");
    assert_eq!(h.value(3), Value::SapPayload(SapPayloadResult { result_code: 0, bytes: vec![0x3b, 0x00] }));

    h.request(4, Request::SapPower(false));
    assert_eq!(h.write(6), "AT+EBTSAP=2,0\r");
    h.receive(6, "\r\n+EBTSAP: 0\r\nOK\r\n");
    assert_eq!(h.value(4), Value::Integer(0));

    h.request(5, Request::SapResetSim);
    assert_eq!(h.write(6), "AT+EBTSAP=3\r");
    h.receive(6, "\r\nOK\r\n");
    assert_eq!(h.value(5), Value::Integer(0));

    h.request(6, Request::SapDisconnect);
    assert_eq!(h.write(6), "AT+EBTSAP=0\r");
    h.receive(6, "\r\nOK\r\n");
    assert_eq!(h.value(6), Value::Void);

    h.request(7, Request::GetImsiForApp);
    assert_eq!(h.write(6), "AT+CIMI\r");
    h.receive(6, "\r\n440201234567890\r\nOK\r\n");
    assert_eq!(h.value(7), Value::Text("440201234567890".into()));

    h.request(8, Request::Dial { address: "+819012345678".into(), clir: 0 });
    assert_eq!(h.write(8), "ATD+819012345678;\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(8), Value::Void);

    h.request(9, Request::Answer);
    assert_eq!(h.write(8), "ATA\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(9), Value::Void);

    h.request(10, Request::Hangup(1));
    assert_eq!(h.write(8), "AT+CHLD=11\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(10), Value::Void);

    h.request(11, Request::DeactivateDataCall { cid: 1, reason: 0 });
    assert_eq!(h.write(3), "AT+CGACT=0,1\r");
    h.receive(3, "\r\nOK\r\n");
    assert_eq!(h.value(11), Value::Void);

    h.request(12, Request::SendSms { smsc_pdu: String::new(), pdu: "01000491214300000141".into() });
    assert_eq!(h.write(6), "AT+CMGS=10\r");
    h.receive(6, "\r\n> ");
    assert_eq!(h.write(6), "0001000491214300000141\x1a");
    h.receive(6, "\r\n+CMGS: 42\r\nOK\r\n");
    assert_eq!(h.value(12), Value::Integer(42));
}

#[test]
fn modem_power_controller_wfc_gate_and_timeouts() {
    use mindone_radio_modem::power::*;
    let mut ctrl = ModemPowerController::new(false);
    assert!(ctrl.on_radio_power_request(false).is_empty());
    let wfc_blocked = ctrl.on_predicate_changed(true, true);
    assert!(wfc_blocked.is_empty());
    assert_eq!(ctrl.state(), ModemPowerState::Unknown);

    let off_actions = ctrl.on_predicate_changed(true, false);
    assert_eq!(ctrl.state(), ModemPowerState::PoweringOff);
    let gen_off = ctrl.active_generation();
    assert_ne!(gen_off, 0);
    assert!(off_actions.contains(&PowerAction::Ioctl(CcciIoctl::RildPowerOffMd)));
    assert!(off_actions.contains(&PowerAction::SendAt { channel: 8, command: "AT+EPOF" }));

    assert!(ctrl.on_timeout(gen_off + 99).is_empty());
    assert_eq!(ctrl.state(), ModemPowerState::PoweringOff);

    let timeout_off = ctrl.on_timeout(gen_off);
    assert_eq!(ctrl.state(), ModemPowerState::Off);
    assert_eq!(timeout_off, [
        PowerAction::Ioctl(CcciIoctl::EnterDeepFlightEnhanced),
        PowerAction::ResetImsEss,
    ]);

    let on_actions = ctrl.on_predicate_changed(false, false);
    assert_eq!(ctrl.state(), ModemPowerState::PoweringOn);
    let gen_on = ctrl.active_generation();
    assert!(on_actions.contains(&PowerAction::Ioctl(CcciIoctl::LeaveDeepFlightEnhanced)));

    let timeout_on = ctrl.on_timeout(gen_on);
    assert_eq!(ctrl.state(), ModemPowerState::Unknown);
    assert_eq!(timeout_on, [PowerAction::ClearImsEssSuppression]);
}

#[test]
fn main_protocol_fix_3g_retry_and_write_failed() {
    use mindone_radio_modem::main_protocol::*;
    let ok = |lines: &[&str]| AtReply { status: AtReplyStatus::Ok, lines: lines.iter().map(|s| (*s).into()).collect() };
    let err = || AtReply { status: AtReplyStatus::Error, lines: Vec::new() };

    let mut switch_set = false;
    let mut cmds = Vec::new();
    let retry_3g = ensure_single_sim_main_protocol(true, |cmd| {
        cmds.push(cmd.to_string());
        match cmd {
            "AT+ES3G?" => ok(&["+ES3G: 2,7"]),
            "AT+ES3G = 1,3" | "AT+EFUN=0,3" | "AT+EBOOT=1" => ok(&[]),
            _ => err(),
        }
    }, |_| switch_set = true);
    assert_eq!(retry_3g.outcome, MainProtocolFixOutcome::FixedPendingReboot);
    assert!(switch_set);
    assert!(cmds.contains(&"AT+ES3G = 1,3".to_string()));

    switch_set = false;
    let failed = ensure_single_sim_main_protocol(true, |cmd| {
        if cmd == "AT+ES3G?" { ok(&["+ES3G: 2,7"]) } else { err() }
    }, |_| switch_set = true);
    assert_eq!(failed.outcome, MainProtocolFixOutcome::WriteFailed);
    assert!(!switch_set);
}

#[test]
fn card_status_parses_ready_pin_puk_perso_restricted_and_absent() {
    let mut h = Harness::new();
    for (cpin, state, app_state, perso, pin1, app_index) in [
        ("READY", CardState::Present, 5, 0, 0, 0),
        ("SIM PIN", CardState::Present, 2, 0, 1, 0),
        ("SIM PUK", CardState::Present, 3, 0, 4, 0),
        ("NETWORK PIN", CardState::Present, 4, 3, 0, 0),
        ("PH-NET PIN", CardState::Present, 4, 3, 0, 0),
    ] {
        h.request(1, Request::GetIccCardStatus);
        assert_eq!(h.write(6), "AT+CPIN?\r");
        h.receive(6, &format!("\r\n+CPIN: {cpin}\r\nOK\r\n"));
        let Value::Card(card) = h.value(1) else { panic!() };
        assert_eq!(card.card_state, state);
        assert_eq!(card.gsm_umts_subscription_app_index, app_index);
        assert_eq!(card.applications.len(), 1);
        assert_eq!(card.applications[0].app_type, 2);
        assert_eq!(card.applications[0].app_state, app_state);
        assert_eq!(card.applications[0].perso_substate, perso);
        assert_eq!(card.applications[0].pin1, pin1);
        assert_eq!(card.universal_pin_state, pin1);
    }
    h.request(2, Request::GetIccCardStatus);
    assert_eq!(h.write(6), "AT+CPIN?\r");
    h.receive(6, "\r\n+CPIN: CARD_RESTRICTED\r\nOK\r\n");
    let Value::Card(restricted) = h.value(2) else { panic!() };
    assert_eq!(restricted.card_state, CardState::Restricted);
    assert!(restricted.applications.is_empty());
    assert_eq!(restricted.gsm_umts_subscription_app_index, -1);

    h.request(3, Request::GetIccCardStatus);
    assert_eq!(h.write(6), "AT+CPIN?\r");
    h.receive(6, "\r\n+CME ERROR: 10\r\n");
    assert_eq!(h.value(3), Value::Card(CardStatus::absent()));
}

#[test]
fn current_calls_parses_clcc_and_send_sms_prepends_explicit_smsc() {
    let mut h = Harness::new();
    h.request(1, Request::GetCurrentCalls);
    assert_eq!(h.write(8), "AT+CLCC\r");
    h.receive(8, "\r\n+CLCC: 1,0,0,0,0,\"+819012345678\",145,\"Alice\"\r\n+CLCC: 2,1,4,0,1,\"\",129\r\nOK\r\n");
    let Value::CurrentCalls(calls) = h.value(1) else { panic!() };
    assert_eq!(calls.len(), 2);
    assert_eq!((calls[0].index, calls[0].is_mt, calls[0].state, calls[0].is_voice, calls[0].is_mpty), (1, false, 0, true, false));
    assert_eq!((calls[0].number.as_str(), calls[0].toa, calls[0].name.as_str()), ("+819012345678", 145, "Alice"));
    assert_eq!((calls[0].number_presentation, calls[0].name_presentation), (0, 0));
    assert_eq!((calls[1].index, calls[1].is_mt, calls[1].state, calls[1].is_mpty), (2, true, 4, true));
    assert_eq!((calls[1].number_presentation, calls[1].name_presentation), (2, 2));

    h.request(2, Request::GetCurrentCalls);
    assert_eq!(h.write(8), "AT+CLCC\r");
    h.receive(8, "\r\n+CLCC: 99,0,0,0,0\r\nOK\r\n");
    assert_eq!(h.response(2).error, RadioError::InvalidResponse);

    h.request(3, Request::SendSms { smsc_pdu: "07911326040000F0".into(), pdu: "01000491214300000141".into() });
    assert_eq!(h.write(6), "AT+CMGS=10\r");
    h.receive(6, "\r\n> ");
    assert_eq!(h.write(6), "07911326040000F001000491214300000141\x1a");
    h.receive(6, "\r\n+CMGS: 7\r\nOK\r\n");
    assert_eq!(h.value(3), Value::Integer(7));
}

#[test]
fn raw_unprefixed_lines_do_not_pollute_queued_imei_command() {
    let mut h = Harness::new();
    h.request(1, Request::GetModemActivityInfo);
    h.request(2, Request::GetImei);
    assert_eq!(h.write(1), "AT+ERFTX=11\r");
    h.receive(1, "\r\nSTRAY_RAW_NOISE\r\n+ERFTX: 11,0,1,2,3\r\nOK\r\n");
    assert!(matches!(h.value(1), Value::Activity(_)));
    assert_eq!(h.write(1), "AT+CGSN\r");
    h.receive(1, "\r\n490154203237518\r\nOK\r\n");
    assert_eq!(h.write(1), "AT+EGMR=0,9\r");
    h.receive(1, "\r\n+EGMR: 78\r\nOK\r\n");
    assert_eq!(h.value(2), Value::Imei(ImeiInfo { kind: ImeiType::Invalid, imei: "490154203237518".into(), svn: "78".into() }));
}

#[test]
fn power_off_deadlines_timeout_reset_wedge_and_initial_off() {
    use mindone_radio_modem::power::*;
    use mindone_radio_modem::service::PowerPolicyAction;

    let mut h = Harness::new();
    h.modem = Modem::new_with_initial_off(true);
    assert_eq!(h.modem.power().state(), ModemPowerState::Off);
    assert!(h.modem.power().should_report_radio_off());

    h.now = 100;
    h.request(1, power(true));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOn);
    assert_eq!(h.modem.power_timeout_deadline(), Some(100 + POWER_ON_TIMEOUT_MS));
    assert_eq!(h.write(8), "AT+EFUN=1\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::On);
    assert_eq!(h.modem.power_timeout_deadline(), None);
    assert_eq!(h.modem.pop_policy_action(), Some(PowerPolicyAction::ClearImsEssSuppression));

    h.modem.on_power_predicate_changed(true, false, 200, &mut h.channels);
    h.now = 500;
    h.modem.submit(2, power(false), 500, 900, &mut h.channels, &h.model);
    assert_eq!(h.write(8), "AT+EFUN=0\r");
    h.now = 850;
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(2), Value::Void);
    assert_eq!(h.modem.power_timeout_deadline(), Some(850 + POWER_OFF_TIMEOUT_MS));
    assert_eq!(h.modem.next_deadline(), Some(850 + POWER_OFF_TIMEOUT_MS));
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.now = 2000;
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.modem.next_deadline(), Some(2000 + POWER_OFF_TIMEOUT_MS));

    h.modem.reset();
    assert_eq!(h.modem.power().state(), ModemPowerState::Unknown);
    assert_eq!(h.modem.power().active_generation(), 0);
    assert_eq!(h.modem.power_timeout_deadline(), None);
}

#[test]
fn modem_power_controller_reconciles_dirty_predicate_during_inflight_transitions() {
    use mindone_radio_modem::power::*;
    let mut h = Harness::new();
    h.modem.on_power_predicate_changed(true, false, 100, &mut h.channels);
    h.request(1, power(false));
    assert_eq!(h.write(8), "AT+EFUN=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOff);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::SetEfun(0)));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::RildPowerOffMd));

    h.modem.on_power_predicate_changed(true, true, 150, &mut h.channels);
    assert_eq!(h.modem.pop_ccci_ioctl(), None);

    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::EnterDeepFlightEnhanced));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOn);

    h.modem.on_power_predicate_changed(true, false, 200, &mut h.channels);
    assert_eq!(h.modem.pop_ccci_ioctl(), None);

    h.modem.on_boot_ready(250, &mut h.channels);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::RildPowerOffMd));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOff);
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nERROR\r\n");
    assert_eq!(h.modem.power().state(), ModemPowerState::Unknown);
    assert_eq!(h.modem.pop_ccci_ioctl(), None);
}

#[test]
fn emergency_radio_on_during_powering_off_and_stale_epof_timeout_guard() {
    use mindone_radio_modem::power::*;
    let mut h = Harness::new();
    h.modem.on_power_predicate_changed(true, false, 100, &mut h.channels);
    h.request(1, power(false));
    assert_eq!(h.write(8), "AT+EFUN=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOff);
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::SetEfun(0)));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::RildPowerOffMd));

    h.request(2, Request::SetRadioPower { on: true, for_emergency_call: true, preferred_for_emergency_call: true });
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOff);
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::EnterDeepFlightEnhanced));
    assert_eq!(h.modem.pop_ccci_ioctl(), Some(CcciIoctl::LeaveDeepFlightEnhanced));
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOn);
    assert_eq!(h.write(8), "AT+EFUN=1\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(2), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::On);

    let mut h2 = Harness::new();
    h2.modem.on_power_predicate_changed(true, false, 100, &mut h2.channels);
    h2.request(10, power(false));
    assert_eq!(h2.write(8), "AT+EFUN=0\r");
    h2.receive(8, "\r\nOK\r\n");
    assert_eq!(h2.write(8), "AT+EMDT=0\r");
    h2.receive(8, "\r\nOK\r\n");
    assert_eq!(h2.write(8), "AT+EPOF\r");
    h2.modem.on_power_predicate_changed(true, true, 500, &mut h2.channels);
    let dl = h2.modem.power_timeout_deadline().unwrap();
    assert!(h2.modem.on_power_timeout(dl, &mut h2.channels));
    assert_eq!(h2.modem.power().state(), ModemPowerState::PoweringOn);
    let power_on_dl = h2.modem.power_timeout_deadline();
    assert!(power_on_dl.is_some());
    h2.receive(8, "\r\nOK\r\n");
    assert_eq!(h2.modem.power().state(), ModemPowerState::PoweringOn);
    assert_eq!(h2.modem.power_timeout_deadline(), power_on_dl);
}

#[test]
fn radio_off_cancels_deferred_radio_on_and_stale_emdt_or_cross_gen_epof_is_ignored() {
    use mindone_radio_modem::power::*;

    let mut h = Harness::new();
    h.modem.on_power_predicate_changed(true, false, 100, &mut h.channels);
    h.request(1, power(false));
    assert_eq!(h.write(8), "AT+EFUN=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.value(1), Value::Void);
    assert_eq!(h.modem.power().state(), ModemPowerState::PoweringOff);

    h.request(2, power(true));
    h.request(3, power(false));
    assert_eq!(h.response(2).error, RadioError::GenericFailure);
    assert_eq!(h.value(3), Value::Void);
    assert_eq!(h.write(8), "AT+EMDT=0\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.write(8), "AT+EPOF\r");
    h.receive(8, "\r\nOK\r\n");
    assert_eq!(h.modem.power().state(), ModemPowerState::Off);
    assert!(h.channels.get_mut(8).unwrap().pending_write().is_none());

    let mut h2 = Harness::new();
    h2.modem.on_power_predicate_changed(true, false, 100, &mut h2.channels);
    h2.request(1, power(false));
    assert_eq!(h2.write(8), "AT+EFUN=0\r");
    h2.receive(8, "\r\nOK\r\n");
    assert_eq!(h2.write(8), "AT+EMDT=0\r");
    h2.modem.on_power_predicate_changed(true, true, 500, &mut h2.channels);
    let dl = h2.modem.power_timeout_deadline().unwrap();
    assert!(h2.modem.on_power_timeout(dl, &mut h2.channels));
    assert_eq!(h2.modem.power().state(), ModemPowerState::PoweringOn);
    h2.receive(8, "\r\nOK\r\n");
    assert!(h2.channels.get_mut(8).unwrap().pending_write().is_none());

    let mut h3 = Harness::new();
    h3.modem.on_power_predicate_changed(true, false, 100, &mut h3.channels);
    h3.request(1, power(false));
    assert_eq!(h3.write(8), "AT+EFUN=0\r");
    h3.receive(8, "\r\nOK\r\n");
    assert_eq!(h3.write(8), "AT+EMDT=0\r");
    h3.receive(8, "\r\nOK\r\n");
    assert_eq!(h3.write(8), "AT+EPOF\r");
    let dl1 = h3.modem.power_timeout_deadline().unwrap();
    assert!(h3.modem.on_power_timeout(dl1, &mut h3.channels));
    assert_eq!(h3.modem.power().state(), ModemPowerState::Off);
    h3.request(2, Request::SetModemPower(false));
    assert_eq!(h3.modem.power().state(), ModemPowerState::PoweringOff);
    let gen2_dl = h3.modem.power_timeout_deadline();
    h3.receive(8, "\r\nOK\r\n");
    assert_eq!(h3.modem.power().state(), ModemPowerState::PoweringOff);
    assert_eq!(h3.modem.power_timeout_deadline(), gen2_dl);
}
