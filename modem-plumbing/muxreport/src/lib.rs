// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub const CCCI_IOC_MAGIC: u32 = b'C' as u32;
pub const CCCI_IOC_MD_RESET: u32 = CCCI_IOC_MAGIC << 8;
pub const CCCI_IOC_FORCE_MD_ASSERT: u32 = (CCCI_IOC_MAGIC << 8) | 4;
pub const CCCI_IOC_SEND_STOP_MD_REQUEST: u32 = (CCCI_IOC_MAGIC << 8) | 10;
pub const CCCI_IOC_SEND_START_MD_REQUEST: u32 = (CCCI_IOC_MAGIC << 8) | 11;
pub const CCCI_IOC_RELOAD_MD_TYPE: u32 = (CCCI_IOC_MAGIC << 8) | 25;

pub const PROP_MUXREPORT: &str = "vendor.ril.muxreport";
pub const PROP_MUXREPORT_RUN: &str = "vendor.ril.muxreport.run";
pub const PROP_MUX_REPORT_CASE: &str = "vendor.ril.mux.report.case";
pub const PROP_MD1_RAT_CONFIG: &str = "ro.vendor.mtk_protocol1_rat_config";
pub const PROP_MD2_SUPPORT: &str = "ro.vendor.mtk_md2_support";
pub const PROP_MD5_SUPPORT: &str = "ro.vendor.mtk_md5_support";
pub const CCCI_VERSION_PATH: &str = "/sys/kernel/ccci/version";

pub const DEFAULT_IOCTL_ARG: u32 = u32::MAX;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ModemTarget {
    Md1,
    Md2,
    Md5,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum MuxCase {
    Md1ForceAssert,
    Md1Reset,
    Md1Stop,
    Md1Start,
    Md2Or5ForceAssert,
    Md2Or5Reset,
    Md2Or5Stop,
    Md2Or5Start,
    Md1ReloadType(u32),
}

impl MuxCase {
    pub fn from_code(code: i32, reload_type: u32) -> Option<Self> {
        match code {
            1 => Some(Self::Md1ForceAssert),
            2 => Some(Self::Md1Reset),
            3 => Some(Self::Md1Stop),
            4 => Some(Self::Md1Start),
            5 => Some(Self::Md2Or5ForceAssert),
            6 => Some(Self::Md2Or5Reset),
            7 => Some(Self::Md2Or5Stop),
            8 => Some(Self::Md2Or5Start),
            9 => Some(Self::Md1ReloadType(reload_type)),
            _ => None,
        }
    }

    pub fn code(self) -> i32 {
        match self {
            Self::Md1ForceAssert => 1,
            Self::Md1Reset => 2,
            Self::Md1Stop => 3,
            Self::Md1Start => 4,
            Self::Md2Or5ForceAssert => 5,
            Self::Md2Or5Reset => 6,
            Self::Md2Or5Stop => 7,
            Self::Md2Or5Start => 8,
            Self::Md1ReloadType(_) => 9,
        }
    }

    pub fn requires_trm_guard(self) -> bool {
        matches!(
            self,
            Self::Md1ForceAssert | Self::Md1Reset | Self::Md2Or5ForceAssert | Self::Md2Or5Reset
        )
    }

    pub fn ioctl_request(self) -> u32 {
        match self {
            Self::Md1ForceAssert | Self::Md2Or5ForceAssert => CCCI_IOC_FORCE_MD_ASSERT,
            Self::Md1Reset | Self::Md2Or5Reset => CCCI_IOC_MD_RESET,
            Self::Md1Stop | Self::Md2Or5Stop => CCCI_IOC_SEND_STOP_MD_REQUEST,
            Self::Md1Start | Self::Md2Or5Start => CCCI_IOC_SEND_START_MD_REQUEST,
            Self::Md1ReloadType(_) => CCCI_IOC_RELOAD_MD_TYPE,
        }
    }

    pub fn ioctl_arg(self) -> u32 {
        match self {
            Self::Md1ReloadType(md_type) => md_type,
            _ => DEFAULT_IOCTL_ARG,
        }
    }

    pub fn is_secondary_modem(self) -> bool {
        matches!(
            self,
            Self::Md2Or5ForceAssert | Self::Md2Or5Reset | Self::Md2Or5Stop | Self::Md2Or5Start
        )
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ModemSupport {
    pub md1: bool,
    pub md2: bool,
    pub md5: bool,
}

impl ModemSupport {
    pub fn any(self) -> bool {
        self.md1 || self.md2 || self.md5
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum IoctlError {
    OpenBusy,
    OpenNotFound,
    OpenFailed(i32),
    IoctlFailed(i32),
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum RunOutcome {
    Dispatched {
        case: MuxCase,
        target: ModemTarget,
        device: &'static str,
        request: u32,
        arg: u32,
    },
    SkippedAlreadyRunning {
        case_code: i32,
    },
    WifiOnly {
        case_code: i32,
    },
    UnsupportedCase {
        case_code: i32,
    },
    InvalidCase {
        case_code: i32,
    },
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum RunError {
    NoSupportedModemForTarget(ModemTarget),
    AllDevicesUnavailable {
        target: ModemTarget,
        last_error: IoctlError,
    },
    IoctlFailed {
        device: &'static str,
        request: u32,
        errno: i32,
    },
}

pub trait PropertyStore {
    fn get(&self, key: &str) -> Option<String>;
    fn set(&mut self, key: &str, value: &str) -> bool;
}

pub trait ModemIoctl {
    fn read_ccci_version(&self) -> Option<u8>;
    fn issue_ioctl(&mut self, device: &str, request: u32, arg: u32) -> Result<(), IoctlError>;
}

pub fn parse_c_int(raw: &str) -> i32 {
    let trimmed = raw.trim_start();
    if trimmed.is_empty() {
        return 0;
    }
    let bytes = trimmed.as_bytes();
    let mut idx = 0usize;
    let neg = if bytes[0] == b'-' {
        idx = 1;
        true
    } else if bytes[0] == b'+' {
        idx = 1;
        false
    } else {
        false
    };
    let mut acc: i64 = 0;
    let mut any = false;
    while idx < bytes.len() && bytes[idx].is_ascii_digit() {
        any = true;
        acc = acc.saturating_mul(10).saturating_add(i64::from(bytes[idx] - b'0'));
        if acc > i64::from(i32::MAX) + 1 {
            break;
        }
        idx += 1;
    }
    if !any {
        return 0;
    }
    if neg {
        acc.saturating_neg().clamp(i64::from(i32::MIN), i64::from(i32::MAX)) as i32
    } else {
        acc.min(i64::from(i32::MAX)) as i32
    }
}

pub fn detect_modem_support(props: &dyn PropertyStore) -> ModemSupport {
    let md1 = props
        .get(PROP_MD1_RAT_CONFIG)
        .map(|val| !val.is_empty() && val != "no")
        .unwrap_or(false);
    let md2 = props
        .get(PROP_MD2_SUPPORT)
        .map(|val| parse_c_int(&val) > 0)
        .unwrap_or(false);
    let md5 = props
        .get(PROP_MD5_SUPPORT)
        .map(|val| parse_c_int(&val) > 0)
        .unwrap_or(false);
    ModemSupport { md1, md2, md5 }
}

pub fn device_candidates(target: ModemTarget, ccci_version: Option<u8>) -> &'static [&'static str] {
    match target {
        ModemTarget::Md1 => match ccci_version {
            Some(b'1') | Some(b'4') => &[
                "/dev/ccci_uem_tx",
                "/dev/ccci_ioctl0",
                "/dev/ccci_ioctl1",
                "/dev/ccci_ioctl2",
                "/dev/ccci_ioctl3",
                "/dev/ccci_ioctl4",
            ],
            _ => &[
                "/dev/ccci_ioctl0",
                "/dev/ccci_ioctl1",
                "/dev/ccci_ioctl2",
                "/dev/ccci_ioctl3",
                "/dev/ccci_ioctl4",
            ],
        },
        ModemTarget::Md2 => &[
            "/dev/ccci2_ioctl0",
            "/dev/ccci2_ioctl1",
            "/dev/ccci2_ioctl2",
            "/dev/ccci2_ioctl4",
        ],
        ModemTarget::Md5 => match ccci_version {
            Some(b'5') => &["/dev/emd_ctl1", "/dev/eemcs_muxrp"],
            _ => &["/dev/eemcs_muxrp", "/dev/emd_ctl1"],
        },
    }
}

fn parse_invocation(args: &[String], props: &dyn PropertyStore) -> (i32, u32) {
    if args.len() >= 2 {
        let arg1 = args[1].trim();
        if arg1.eq_ignore_ascii_case("reload") {
            let md_type = args
                .get(2)
                .map(|s| parse_c_int(s).max(0) as u32)
                .unwrap_or(0);
            return (9, md_type);
        }
        let code = parse_c_int(arg1);
        let md_type = if code == 9 {
            args.get(2)
                .map(|s| parse_c_int(s).max(0) as u32)
                .unwrap_or(0)
        } else {
            0
        };
        return (code, md_type);
    }
    let code = props
        .get(PROP_MUX_REPORT_CASE)
        .map(|val| parse_c_int(&val))
        .unwrap_or(0);
    (code, 0)
}

fn dispatch_to_target(
    target: ModemTarget,
    case: MuxCase,
    modem: &mut dyn ModemIoctl,
) -> Result<RunOutcome, RunError> {
    let ccci_version = modem.read_ccci_version();
    let request = case.ioctl_request();
    let arg = case.ioctl_arg();
    let candidates = device_candidates(target, ccci_version);
    let mut last_error = IoctlError::OpenNotFound;
    for &device in candidates {
        match modem.issue_ioctl(device, request, arg) {
            Ok(()) => {
                return Ok(RunOutcome::Dispatched {
                    case,
                    target,
                    device,
                    request,
                    arg,
                });
            }
            Err(IoctlError::OpenBusy) => {
                last_error = IoctlError::OpenBusy;
            }
            Err(IoctlError::OpenNotFound) => {
                last_error = IoctlError::OpenNotFound;
            }
            Err(IoctlError::OpenFailed(err)) => {
                last_error = IoctlError::OpenFailed(err);
            }
            Err(IoctlError::IoctlFailed(errno)) => {
                return Err(RunError::IoctlFailed {
                    device,
                    request,
                    errno,
                });
            }
        }
    }
    Err(RunError::AllDevicesUnavailable { target, last_error })
}

pub fn run(
    args: &[String],
    props: &mut dyn PropertyStore,
    modem: &mut dyn ModemIoctl,
) -> Result<RunOutcome, RunError> {
    let result = run_inner(args, props, modem);
    let _ = props.set(PROP_MUXREPORT, "0");
    result
}

fn run_inner(
    args: &[String],
    props: &mut dyn PropertyStore,
    modem: &mut dyn ModemIoctl,
) -> Result<RunOutcome, RunError> {
    let (case_code, reload_type) = parse_invocation(args, props);
    let Some(case) = MuxCase::from_code(case_code, reload_type) else {
        return Ok(RunOutcome::InvalidCase { case_code });
    };

    if case.requires_trm_guard() {
        let running = props
            .get(PROP_MUXREPORT_RUN)
            .map(|val| val == "1")
            .unwrap_or(false);
        if running {
            return Ok(RunOutcome::SkippedAlreadyRunning { case_code });
        }
    }

    let support = detect_modem_support(props);
    if !support.any() {
        return Ok(RunOutcome::WifiOnly { case_code });
    }

    if case == MuxCase::Md2Or5ForceAssert && !support.md2 && !support.md5 {
        return Ok(RunOutcome::UnsupportedCase { case_code });
    }

    let target = if case.is_secondary_modem() {
        if support.md2 {
            ModemTarget::Md2
        } else if support.md5 {
            ModemTarget::Md5
        } else {
            return Err(RunError::NoSupportedModemForTarget(ModemTarget::Md2));
        }
    } else if support.md1 {
        ModemTarget::Md1
    } else if support.md5 {
        ModemTarget::Md5
    } else {
        return Err(RunError::NoSupportedModemForTarget(ModemTarget::Md1));
    };

    if case.requires_trm_guard() {
        let _ = props.set(PROP_MUXREPORT_RUN, "1");
    }

    if case == MuxCase::Md2Or5Reset {
        let _ = props.set(PROP_MUX_REPORT_CASE, "6");
    }

    let result = dispatch_to_target(target, case, modem);
    if result.is_err() && case.requires_trm_guard() {
        let _ = props.set(PROP_MUXREPORT_RUN, "0");
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;

    #[derive(Default)]
    struct MockProps {
        map: BTreeMap<String, String>,
        writes: Vec<(String, String)>,
    }

    impl MockProps {
        fn with_md1() -> Self {
            let mut props = Self::default();
            props
                .map
                .insert(PROP_MD1_RAT_CONFIG.to_string(), "Lf/Lt/W/G".to_string());
            props
                .map
                .insert(PROP_MUXREPORT.to_string(), "1".to_string());
            props
        }
    }

    impl PropertyStore for MockProps {
        fn get(&self, key: &str) -> Option<String> {
            self.map.get(key).cloned()
        }

        fn set(&mut self, key: &str, value: &str) -> bool {
            self.writes.push((key.to_string(), value.to_string()));
            self.map.insert(key.to_string(), value.to_string());
            true
        }
    }

    struct MockModem {
        version: Option<u8>,
        busy_devices: Vec<String>,
        missing_devices: Vec<String>,
        ioctl_errno: Option<i32>,
        calls: Vec<(String, u32, u32)>,
    }

    impl Default for MockModem {
        fn default() -> Self {
            Self {
                version: Some(b'6'),
                busy_devices: Vec::new(),
                missing_devices: Vec::new(),
                ioctl_errno: None,
                calls: Vec::new(),
            }
        }
    }

    impl ModemIoctl for MockModem {
        fn read_ccci_version(&self) -> Option<u8> {
            self.version
        }

        fn issue_ioctl(&mut self, device: &str, request: u32, arg: u32) -> Result<(), IoctlError> {
            if self.busy_devices.iter().any(|d| d == device) {
                return Err(IoctlError::OpenBusy);
            }
            if self.missing_devices.iter().any(|d| d == device) {
                return Err(IoctlError::OpenNotFound);
            }
            self.calls.push((device.to_string(), request, arg));
            if let Some(err) = self.ioctl_errno {
                return Err(IoctlError::IoctlFailed(err));
            }
            Ok(())
        }
    }

    fn argv(items: &[&str]) -> Vec<String> {
        items.iter().map(|s| (*s).to_string()).collect()
    }

    #[test]
    fn ioctl_numbers_match_kernel_header() {
        assert_eq!(CCCI_IOC_MD_RESET, 0x4300);
        assert_eq!(CCCI_IOC_FORCE_MD_ASSERT, 0x4304);
        assert_eq!(CCCI_IOC_SEND_STOP_MD_REQUEST, 0x430A);
        assert_eq!(CCCI_IOC_SEND_START_MD_REQUEST, 0x430B);
        assert_eq!(CCCI_IOC_RELOAD_MD_TYPE, 0x4319);
    }

    #[test]
    fn case_1_md1_force_assert_sets_run_and_clears_trigger() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "1"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1ForceAssert,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_FORCE_MD_ASSERT,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
        assert_eq!(props.get(PROP_MUXREPORT_RUN).as_deref(), Some("1"));
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
        assert_eq!(
            modem.calls,
            vec![(
                "/dev/ccci_ioctl0".to_string(),
                CCCI_IOC_FORCE_MD_ASSERT,
                DEFAULT_IOCTL_ARG
            )]
        );
    }

    #[test]
    fn case_2_from_property_triggers_md_reset() {
        let mut props = MockProps::with_md1();
        props
            .map
            .insert(PROP_MUX_REPORT_CASE.to_string(), "2".to_string());
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Reset,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_MD_RESET,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
        assert_eq!(props.get(PROP_MUXREPORT_RUN).as_deref(), Some("1"));
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn case_3_and_4_stop_and_start_skip_trm_guard() {
        let mut props = MockProps::with_md1();
        props
            .map
            .insert(PROP_MUXREPORT_RUN.to_string(), "1".to_string());
        let mut modem = MockModem::default();

        let stop = run(&argv(&["muxreport", "3"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            stop,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Stop,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_SEND_STOP_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );

        let start = run(&argv(&["muxreport", "4"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            start,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Start,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_SEND_START_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn trm_guard_blocks_concurrent_reset_and_assert() {
        let mut props = MockProps::with_md1();
        props
            .map
            .insert(PROP_MUXREPORT_RUN.to_string(), "1".to_string());
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "2"]), &mut props, &mut modem).unwrap();
        assert_eq!(out, RunOutcome::SkippedAlreadyRunning { case_code: 2 });
        assert!(modem.calls.is_empty());
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn case_5_unsupported_without_md2_or_md5() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "5"]), &mut props, &mut modem).unwrap();
        assert_eq!(out, RunOutcome::UnsupportedCase { case_code: 5 });
        assert!(modem.calls.is_empty());
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn cases_5_through_8_route_to_md2_or_md5() {
        let mut props = MockProps::with_md1();
        props
            .map
            .insert(PROP_MD2_SUPPORT.to_string(), "1".to_string());
        let mut modem = MockModem::default();

        let out5 = run(&argv(&["muxreport", "5"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out5,
            RunOutcome::Dispatched {
                case: MuxCase::Md2Or5ForceAssert,
                target: ModemTarget::Md2,
                device: "/dev/ccci2_ioctl0",
                request: CCCI_IOC_FORCE_MD_ASSERT,
                arg: DEFAULT_IOCTL_ARG,
            }
        );

        props.map.insert(PROP_MUXREPORT_RUN.to_string(), "0".to_string());
        let out6 = run(&argv(&["muxreport", "6"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out6,
            RunOutcome::Dispatched {
                case: MuxCase::Md2Or5Reset,
                target: ModemTarget::Md2,
                device: "/dev/ccci2_ioctl0",
                request: CCCI_IOC_MD_RESET,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
        assert_eq!(props.get(PROP_MUX_REPORT_CASE).as_deref(), Some("6"));

        let out7 = run(&argv(&["muxreport", "7"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out7,
            RunOutcome::Dispatched {
                case: MuxCase::Md2Or5Stop,
                target: ModemTarget::Md2,
                device: "/dev/ccci2_ioctl0",
                request: CCCI_IOC_SEND_STOP_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );

        let out8 = run(&argv(&["muxreport", "8"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out8,
            RunOutcome::Dispatched {
                case: MuxCase::Md2Or5Start,
                target: ModemTarget::Md2,
                device: "/dev/ccci2_ioctl0",
                request: CCCI_IOC_SEND_START_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
    }

    #[test]
    fn md5_device_switches_on_ccci_version_5() {
        let mut props = MockProps::default();
        props
            .map
            .insert(PROP_MD5_SUPPORT.to_string(), "1".to_string());
        let mut modem = MockModem {
            version: Some(b'5'),
            ..MockModem::default()
        };
        let out = run(&argv(&["muxreport", "7"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md2Or5Stop,
                target: ModemTarget::Md5,
                device: "/dev/emd_ctl1",
                request: CCCI_IOC_SEND_STOP_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
    }

    #[test]
    fn reload_md_type_cli_and_numeric_case_9() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "reload", "6"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1ReloadType(6),
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_RELOAD_MD_TYPE,
                arg: 6,
            }
        );

        let out9 = run(&argv(&["muxreport", "9", "5"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out9,
            RunOutcome::Dispatched {
                case: MuxCase::Md1ReloadType(5),
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_RELOAD_MD_TYPE,
                arg: 5,
            }
        );
    }

    #[test]
    fn falls_back_across_ccci_ioctl0_to_4_when_busy_or_missing() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem {
            busy_devices: vec!["/dev/ccci_ioctl0".to_string(), "/dev/ccci_ioctl1".to_string()],
            missing_devices: vec!["/dev/ccci_ioctl2".to_string()],
            ..MockModem::default()
        };
        let out = run(&argv(&["muxreport", "2"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Reset,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl3",
                request: CCCI_IOC_MD_RESET,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
    }

    #[test]
    fn wifi_only_project_returns_without_ioctl() {
        let mut props = MockProps::default();
        props
            .map
            .insert(PROP_MD1_RAT_CONFIG.to_string(), "no".to_string());
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "2"]), &mut props, &mut modem).unwrap();
        assert_eq!(out, RunOutcome::WifiOnly { case_code: 2 });
        assert!(modem.calls.is_empty());
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn invalid_case_and_ioctl_error_still_clear_muxreport_trigger() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem::default();
        let invalid = run(&argv(&["muxreport", "99"]), &mut props, &mut modem).unwrap();
        assert_eq!(invalid, RunOutcome::InvalidCase { case_code: 99 });
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));

        props.map.insert(PROP_MUXREPORT.to_string(), "1".to_string());
        modem.ioctl_errno = Some(libc::EIO);
        let err = run(&argv(&["muxreport", "3"]), &mut props, &mut modem).unwrap_err();
        assert_eq!(
            err,
            RunError::IoctlFailed {
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_SEND_STOP_MD_REQUEST,
                errno: libc::EIO,
            }
        );
        assert_eq!(props.get(PROP_MUXREPORT).as_deref(), Some("0"));
    }

    #[test]
    fn cli_takes_precedence_over_property() {
        let mut props = MockProps::with_md1();
        props
            .map
            .insert(PROP_MUX_REPORT_CASE.to_string(), "2".to_string());
        let mut modem = MockModem::default();
        let out = run(&argv(&["muxreport", "3"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Stop,
                target: ModemTarget::Md1,
                device: "/dev/ccci_ioctl0",
                request: CCCI_IOC_SEND_STOP_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
    }

    #[test]
    fn ccci_v1_prefers_uem_tx_node() {
        let mut props = MockProps::with_md1();
        let mut modem = MockModem {
            version: Some(b'1'),
            ..MockModem::default()
        };
        let out = run(&argv(&["muxreport", "4"]), &mut props, &mut modem).unwrap();
        assert_eq!(
            out,
            RunOutcome::Dispatched {
                case: MuxCase::Md1Start,
                target: ModemTarget::Md1,
                device: "/dev/ccci_uem_tx",
                request: CCCI_IOC_SEND_START_MD_REQUEST,
                arg: DEFAULT_IOCTL_ARG,
            }
        );
    }

    #[test]
    fn trm_run_guard_not_set_on_validation_failure_and_rolled_back_on_dispatch_error() {
        let mut wifi_props = MockProps::default();
        wifi_props
            .map
            .insert(PROP_MD1_RAT_CONFIG.to_string(), "no".to_string());
        let mut modem = MockModem::default();
        assert_eq!(
            run(&argv(&["muxreport", "2"]), &mut wifi_props, &mut modem).unwrap(),
            RunOutcome::WifiOnly { case_code: 2 }
        );
        assert_eq!(wifi_props.get(PROP_MUXREPORT_RUN), None);

        let mut no_md2 = MockProps::with_md1();
        assert_eq!(
            run(&argv(&["muxreport", "5"]), &mut no_md2, &mut modem).unwrap(),
            RunOutcome::UnsupportedCase { case_code: 5 }
        );
        assert_eq!(no_md2.get(PROP_MUXREPORT_RUN), None);

        let mut no_md2_reset = MockProps::with_md1();
        assert_eq!(
            run(&argv(&["muxreport", "6"]), &mut no_md2_reset, &mut modem).unwrap_err(),
            RunError::NoSupportedModemForTarget(ModemTarget::Md2)
        );
        assert_eq!(no_md2_reset.get(PROP_MUXREPORT_RUN), None);

        let mut fail_props = MockProps::with_md1();
        let mut failing_modem = MockModem {
            ioctl_errno: Some(libc::EIO),
            ..MockModem::default()
        };
        assert!(run(&argv(&["muxreport", "2"]), &mut fail_props, &mut failing_modem).is_err());
        assert_eq!(fail_props.get(PROP_MUXREPORT_RUN).as_deref(), Some("0"));

        failing_modem.ioctl_errno = None;
        let retry = run(&argv(&["muxreport", "2"]), &mut fail_props, &mut failing_modem).unwrap();
        assert!(matches!(retry, RunOutcome::Dispatched { .. }));
        assert_eq!(fail_props.get(PROP_MUXREPORT_RUN).as_deref(), Some("1"));
    }
}
