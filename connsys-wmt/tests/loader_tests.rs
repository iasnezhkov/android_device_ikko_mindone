// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::{BTreeMap, VecDeque};

use mindone_connsys_wmt::loader::{run_loader, LoaderConfig, LoaderOutcome};
use mindone_connsys_wmt::ops::{Fd, LogLevel, PollOutcome, WmtError, WmtOps};
use mindone_connsys_wmt::protocol::{
    ADIE_MT6631, ADIE_MT6635, CHIP_ID_MT6789, COMBO_IOCTL_CONNSYS_SOC_HW_INIT,
    COMBO_IOCTL_DO_MODULE_INIT, COMBO_IOCTL_GET_ADIE_CHIP_ID, COMBO_IOCTL_GET_SOC_CHIP_ID,
    COMBO_IOCTL_MODULE_CLEANUP, COMBO_IOCTL_SET_CHIP_ID, DEV_WMT_DETECT, PROC_WMT_AEE,
    PROC_WMT_DBG, PROP_ADIE_CHIP_ID, PROP_CHIP_ID, PROP_DRIVER_READY, SHELL_UID, SYSTEM_GID,
};

#[derive(Clone, Debug, PartialEq, Eq)]
enum Event {
    Open(String),
    Close(i32),
    IoctlInt(u32, usize),
    Chown(String, u32, u32),
    SetProp(String, String),
    Sleep(u64),
}

struct MockLoaderOps {
    props: BTreeMap<String, String>,
    open_results: VecDeque<Result<Fd, WmtError>>,
    soc_id_results: VecDeque<Result<i32, WmtError>>,
    hw_init_result: Result<i32, WmtError>,
    cleanup_result: Result<i32, WmtError>,
    module_init_result: Result<i32, WmtError>,
    adie_result: Result<i32, WmtError>,
    chown_error: Option<i32>,
    fail_prop_key: Option<String>,
    events: Vec<Event>,
}

impl MockLoaderOps {
    fn new() -> Self {
        let mut open_results = VecDeque::new();
        open_results.push_back(Ok(Fd(7)));
        let mut soc_id_results = VecDeque::new();
        soc_id_results.push_back(Ok(CHIP_ID_MT6789 as i32));
        Self {
            props: BTreeMap::new(),
            open_results,
            soc_id_results,
            hw_init_result: Ok(0),
            cleanup_result: Ok(0),
            module_init_result: Ok(0),
            adie_result: Ok(ADIE_MT6631 as i32),
            chown_error: None,
            fail_prop_key: None,
            events: Vec::new(),
        }
    }
}

impl WmtOps for MockLoaderOps {
    fn open_rw(&mut self, path: &str) -> Result<Fd, WmtError> {
        self.events.push(Event::Open(path.to_string()));
        self.open_results
            .pop_front()
            .unwrap_or_else(|| Err(WmtError::io("open", 2)))
    }

    fn close(&mut self, fd: Fd) {
        self.events.push(Event::Close(fd.0));
    }

    fn ioctl_int(&mut self, _fd: Fd, req: u32, arg: usize) -> Result<i32, WmtError> {
        self.events.push(Event::IoctlInt(req, arg));
        match req {
            COMBO_IOCTL_CONNSYS_SOC_HW_INIT => self.hw_init_result.clone(),
            COMBO_IOCTL_GET_SOC_CHIP_ID => self
                .soc_id_results
                .pop_front()
                .unwrap_or(Ok(-1)),
            COMBO_IOCTL_SET_CHIP_ID => Ok(0),
            COMBO_IOCTL_MODULE_CLEANUP => self.cleanup_result.clone(),
            COMBO_IOCTL_DO_MODULE_INIT => self.module_init_result.clone(),
            COMBO_IOCTL_GET_ADIE_CHIP_ID => self.adie_result.clone(),
            _ => Err(WmtError::io("unexpected_ioctl", 22)),
        }
    }

    fn ioctl_write_bytes(&mut self, _fd: Fd, _req: u32, _buf: &[u8]) -> Result<i32, WmtError> {
        Err(WmtError::io("unexpected", 22))
    }

    fn ioctl_rw_bytes(&mut self, _fd: Fd, _req: u32, _buf: &mut [u8]) -> Result<i32, WmtError> {
        Err(WmtError::io("unexpected", 22))
    }

    fn poll_readable(&mut self, _fd: Fd, _timeout_ms: i32) -> Result<PollOutcome, WmtError> {
        Ok(PollOutcome::Timeout)
    }

    fn read_cmd(&mut self, _fd: Fd, _buf: &mut [u8]) -> Result<usize, WmtError> {
        Ok(0)
    }

    fn write_resp(&mut self, _fd: Fd, _data: &[u8]) -> Result<usize, WmtError> {
        Ok(0)
    }

    fn chown_path(&mut self, path: &str, uid: u32, gid: u32) -> Result<(), WmtError> {
        self.events.push(Event::Chown(path.to_string(), uid, gid));
        match self.chown_error {
            Some(errno) => Err(WmtError::io("chown", errno)),
            None => Ok(()),
        }
    }

    fn get_property(&mut self, key: &str) -> Option<String> {
        self.props.get(key).cloned()
    }

    fn set_property(&mut self, key: &str, value: &str) -> Result<(), WmtError> {
        self.events
            .push(Event::SetProp(key.to_string(), value.to_string()));
        if self.fail_prop_key.as_deref() == Some(key) {
            return Err(WmtError::io("set_property", 13));
        }
        self.props.insert(key.to_string(), value.to_string());
        Ok(())
    }

    fn list_dir(&mut self, _path: &str) -> Result<Vec<String>, WmtError> {
        Ok(Vec::new())
    }

    fn read_file_capped(&mut self, _path: &str, _max_bytes: usize) -> Result<Vec<u8>, WmtError> {
        Ok(Vec::new())
    }

    fn sleep_ms(&mut self, ms: u64) {
        self.events.push(Event::Sleep(ms));
    }

    fn install_signal_handlers(&mut self) -> Result<(), WmtError> {
        Ok(())
    }

    fn should_stop(&self) -> bool {
        false
    }

    fn spawn_power_on(&mut self, _fd: Fd, _arg: usize) -> Result<(), WmtError> {
        Ok(())
    }

    fn log(&mut self, _level: LogLevel, _tag: &str, _msg: &str) {}
}

#[test]
fn exits_immediately_when_driver_already_ready() {
    let mut ops = MockLoaderOps::new();
    ops.props
        .insert(PROP_DRIVER_READY.to_string(), "yes".to_string());

    let outcome = run_loader(&mut ops, &LoaderConfig::default()).expect("already ready");
    assert_eq!(outcome, LoaderOutcome::AlreadyReady);
    assert!(ops.events.is_empty());
}

#[test]
fn cold_boot_executes_exact_ioctl_and_property_ordering() {
    let mut ops = MockLoaderOps::new();
    let cfg = LoaderConfig::default();

    let outcome = run_loader(&mut ops, &cfg).expect("cold boot must succeed");
    assert_eq!(
        outcome,
        LoaderOutcome::Initialized {
            chip_id: CHIP_ID_MT6789,
            adie_chip_id: ADIE_MT6631,
            chip_id_from_property: false,
        }
    );

    assert_eq!(
        ops.events,
        vec![
            Event::Open(DEV_WMT_DETECT.to_string()),
            Event::IoctlInt(COMBO_IOCTL_CONNSYS_SOC_HW_INIT, 0),
            Event::IoctlInt(COMBO_IOCTL_GET_SOC_CHIP_ID, 0),
            Event::SetProp(PROP_CHIP_ID.to_string(), "0x6789".to_string()),
            Event::IoctlInt(COMBO_IOCTL_SET_CHIP_ID, 0x6789),
            Event::IoctlInt(COMBO_IOCTL_MODULE_CLEANUP, 0x6789),
            Event::IoctlInt(COMBO_IOCTL_DO_MODULE_INIT, 0x6789),
            Event::IoctlInt(COMBO_IOCTL_GET_ADIE_CHIP_ID, 0),
            Event::SetProp(PROP_ADIE_CHIP_ID.to_string(), "0x6631".to_string()),
            Event::Close(7),
            Event::Chown(PROC_WMT_DBG.to_string(), SHELL_UID, SYSTEM_GID),
            Event::Chown(PROC_WMT_AEE.to_string(), SHELL_UID, SYSTEM_GID),
            Event::SetProp(PROP_DRIVER_READY.to_string(), "yes".to_string()),
        ]
    );
}

#[test]
fn warm_boot_uses_persisted_chipid_and_handles_secondary_adie() {
    let mut ops = MockLoaderOps::new();
    ops.props
        .insert(PROP_CHIP_ID.to_string(), "0x6789".to_string());
    ops.adie_result = Ok(ADIE_MT6635 as i32);

    let outcome = run_loader(&mut ops, &LoaderConfig::default()).expect("warm boot");
    assert_eq!(
        outcome,
        LoaderOutcome::Initialized {
            chip_id: CHIP_ID_MT6789,
            adie_chip_id: ADIE_MT6635,
            chip_id_from_property: true,
        }
    );
    assert!(!ops
        .events
        .contains(&Event::IoctlInt(COMBO_IOCTL_GET_SOC_CHIP_ID, 0)));
    assert_eq!(
        ops.props.get(PROP_ADIE_CHIP_ID).map(String::as_str),
        Some("0x6635")
    );
    assert_eq!(
        ops.props.get(PROP_DRIVER_READY).map(String::as_str),
        Some("yes")
    );
}

#[test]
fn retries_open_and_chip_detect_and_tolerates_chown_failure() {
    let mut ops = MockLoaderOps::new();
    ops.open_results.clear();
    ops.open_results.push_back(Err(WmtError::io("open", 2)));
    ops.open_results.push_back(Err(WmtError::io("open", 2)));
    ops.open_results.push_back(Ok(Fd(11)));

    ops.soc_id_results.clear();
    ops.soc_id_results.push_back(Ok(-1));
    ops.soc_id_results.push_back(Ok(CHIP_ID_MT6789 as i32));
    ops.chown_error = Some(1);

    let cfg = LoaderConfig {
        max_open_retries: 5,
        open_retry_delay_ms: 10,
        max_detect_retries: 3,
        detect_retry_delay_ms: 15,
        ..LoaderConfig::default()
    };

    let outcome = run_loader(&mut ops, &cfg).expect("retries must succeed");
    assert_eq!(
        outcome,
        LoaderOutcome::Initialized {
            chip_id: CHIP_ID_MT6789,
            adie_chip_id: ADIE_MT6631,
            chip_id_from_property: false,
        }
    );
    assert_eq!(
        ops.events.iter().filter(|e| matches!(e, Event::Sleep(10))).count(),
        2
    );
    assert_eq!(
        ops.events.iter().filter(|e| matches!(e, Event::Sleep(15))).count(),
        1
    );
    assert_eq!(
        ops.props.get(PROP_DRIVER_READY).map(String::as_str),
        Some("yes")
    );
}

#[test]
fn closes_fd_and_never_sets_driver_ready_on_hw_init_or_adie_failure() {
    let mut ops = MockLoaderOps::new();
    ops.hw_init_result = Ok(-1);
    let err = run_loader(&mut ops, &LoaderConfig::default()).unwrap_err();
    assert_eq!(err, WmtError::io("COMBO_IOCTL_CONNSYS_SOC_HW_INIT", -1));
    assert!(ops.events.contains(&Event::Close(7)));
    assert!(!ops.props.contains_key(PROP_DRIVER_READY));

    let mut ops2 = MockLoaderOps::new();
    ops2.adie_result = Ok(-1);
    let err2 = run_loader(&mut ops2, &LoaderConfig::default()).unwrap_err();
    assert_eq!(err2, WmtError::InvalidAdieId(-1));
    assert!(ops2.events.contains(&Event::Close(7)));
    assert!(!ops2.props.contains_key(PROP_DRIVER_READY));
    assert!(!ops2.props.contains_key(PROP_ADIE_CHIP_ID));

    let mut ops3 = MockLoaderOps::new();
    ops3.module_init_result = Ok(-5);
    let err3 = run_loader(&mut ops3, &LoaderConfig::default()).unwrap_err();
    assert_eq!(err3, WmtError::io("COMBO_IOCTL_DO_MODULE_INIT", -5));
    assert!(ops3.events.contains(&Event::Close(7)));
    assert!(!ops3
        .events
        .contains(&Event::IoctlInt(COMBO_IOCTL_GET_ADIE_CHIP_ID, 0)));
    assert!(!ops3.props.contains_key(PROP_DRIVER_READY));
}

#[test]
fn warns_and_completes_when_adie_property_write_is_denied() {
    let mut ops = MockLoaderOps::new();
    ops.fail_prop_key = Some(PROP_ADIE_CHIP_ID.to_string());
    let outcome = run_loader(&mut ops, &LoaderConfig::default()).expect("soft-fail adie prop");
    assert_eq!(
        outcome,
        LoaderOutcome::Initialized {
            chip_id: CHIP_ID_MT6789,
            adie_chip_id: ADIE_MT6631,
            chip_id_from_property: false,
        }
    );
    assert!(!ops.props.contains_key(PROP_ADIE_CHIP_ID));
    assert_eq!(
        ops.props.get(PROP_DRIVER_READY).map(String::as_str),
        Some("yes")
    );
}
