// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::{BTreeMap, VecDeque};

use mindone_connsys_wmt::launcher::{run_launcher, LauncherArgs, LauncherConfig};
use mindone_connsys_wmt::ops::{Fd, LogLevel, PollOutcome, WmtError, WmtOps};
use mindone_connsys_wmt::protocol::{
    c_bytes_to_str, encode_c_buf, WmtPatchInfo, WmtRomPatchInfo, WmtVendorPatch, CHIP_ID_MT6789,
    CHIP_INFO_CHIPID, CHIP_INFO_FWVER, DEFAULT_SOC_STP_MODE_ARG, DEFAULT_WMT_CFG_NAME, DEV_STP_WMT,
    PROP_ADIE_CHIP_ID, PROP_BT_FW_VER, PROP_CHIP_ID, PROP_DRIVER_READY, PROP_DYNAMIC_DUMP,
    PROP_FORMETA_READY, PROP_FWLOG_STATUS, PROP_PATCH_VERSION, PROP_PERSIST_BT_FW_VER,
    PROP_WIFI_FW_VER, VENDOR_PATCH_NAME_LEN, VENDOR_PATCH_VER_LEN, WMTDRV_TYPE_BT,
    WMTDRV_TYPE_WIFI, WMTDRV_TYPE_WMT, WMT_IOCTL_DYNAMIC_DUMP_CTRL, WMT_IOCTL_FW_DBGLOG_CTRL,
    WMT_IOCTL_GET_ACTIVE_PATCH_VERSION, WMT_IOCTL_GET_CHIP_INFO, WMT_IOCTL_GET_VENDOR_PATCH_NUM,
    WMT_IOCTL_GET_VENDOR_PATCH_VERSION, WMT_IOCTL_SET_LAUNCHER_KILL, WMT_IOCTL_SET_PATCH_INFO,
    WMT_IOCTL_SET_PATCH_NAME, WMT_IOCTL_SET_PATCH_NUM, WMT_IOCTL_SET_ROM_PATCH_INFO,
    WMT_IOCTL_SET_STP_MODE, WMT_IOCTL_WMT_CFG_NAME, WMT_IOCTL_WMT_QUERY_CHIPID,
    WMT_IOCTL_WMT_TELL_CHIPID, WMT_PATCH_TYPE_RAM, WMT_PATCH_TYPE_WIFI,
};

const HDR_BT_1D_1: [u8; 48] = [
    0x32, 0x30, 0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x37, 0x35, 0x32, 0x00, 0x00,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x17, 0xf0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xee,
];

const HDR_BT_1E_1: [u8; 48] = [
    0x32, 0x30, 0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x33, 0x32, 0x35, 0x39, 0x00, 0x00,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x17, 0xf0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfa, 0xcb,
];

const HDR_MCU_1D_1: [u8; 48] = [
    0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x32, 0x32, 0x37, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5f, 0x32,
];

const HDR_MCU_1E_1: [u8; 48] = [
    0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x32, 0x39, 0x30, 0x36, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x6c, 0xef,
];

const HDR_WIFI_1D_1: [u8; 48] = [
    0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x32, 0x32, 0x37, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x2a, 0xf0, 0x00, 0x00, 0x00, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa1, 0xbc,
];

const HDR_WIFI_1E_1: [u8; 48] = [
    0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x32, 0x39, 0x30, 0x36, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x2a, 0xf0, 0x00, 0x00, 0x00, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa0, 0xa4,
];

#[derive(Clone, Debug, PartialEq, Eq)]
enum Trace {
    InstallSignals,
    Open(String),
    Close(i32),
    IoctlInt(u32, usize),
    CfgName(String),
    PatchName(String),
    DynamicDump(String),
    RomPatch(WmtRomPatchInfo),
    LegacyPatch(WmtPatchInfo),
    SpawnPowerOn(usize),
    WriteResp(String),
}

struct MockLauncherOps {
    props: BTreeMap<String, String>,
    ready_after_polls: u32,
    ready_polls_seen: u32,
    stop_after_ready_polls: Option<u32>,
    stop_flag: bool,
    chip_id: u32,
    fw_ver: u32,
    files: BTreeMap<String, Vec<u8>>,
    polls: VecDeque<Result<PollOutcome, WmtError>>,
    reads: VecDeque<Result<Vec<u8>, WmtError>>,
    write_errors: VecDeque<Option<WmtError>>,
    vendor_patches: Vec<WmtVendorPatch>,
    fail_active_patch_version: bool,
    trace: Vec<Trace>,
}

impl MockLauncherOps {
    fn mindone_with_all_six_headers(adie_prop: &str) -> Self {
        let mut ops = Self {
            props: BTreeMap::new(),
            ready_after_polls: 0,
            ready_polls_seen: 0,
            stop_after_ready_polls: None,
            stop_flag: false,
            chip_id: CHIP_ID_MT6789,
            fw_ver: 0x8a00,
            files: BTreeMap::new(),
            polls: VecDeque::new(),
            reads: VecDeque::new(),
            write_errors: VecDeque::new(),
            vendor_patches: Vec::new(),
            fail_active_patch_version: false,
            trace: Vec::new(),
        };
        ops.props
            .insert(PROP_DRIVER_READY.to_string(), "yes".to_string());
        ops.props
            .insert(PROP_CHIP_ID.to_string(), "0x6789".to_string());
        ops.props
            .insert(PROP_ADIE_CHIP_ID.to_string(), adie_prop.to_string());

        let mut bt_1d = HDR_BT_1D_1.to_vec();
        bt_1d.extend_from_slice(
            b"BABEFACEBABEFACE_NEPTUNE_BORA_CI_BUILD_TAG_INFO_ = t-neptune-sp-soc2_2-2218-tc10sp-MOET_SOC2_2_E1_MT6631_ASIC_MINIROM-20260716093227\n\x00DEADBEEFDEADBEEF",
        );
        let mut bt_1e = HDR_BT_1E_1.to_vec();
        bt_1e.extend_from_slice(
            b"BABEFACEBABEFACE_NEPTUNE_BORA_CI_BUILD_TAG_INFO_ = t-neptune-main-soc2_2-2118-MOET_SOC2_2_E1_MT6635_ASIC_MINIROM-20250526112906\nDEADBEEFDEADBEEF",
        );

        ops.files
            .insert("/vendor/firmware/soc2_2_ram_bt_1d_1_hdr.bin".into(), bt_1d);
        ops.files
            .insert("/vendor/firmware/soc2_2_ram_bt_1e_1_hdr.bin".into(), bt_1e);
        ops.files.insert(
            "/vendor/firmware/soc2_2_ram_mcu_1d_1_hdr.bin".into(),
            HDR_MCU_1D_1.to_vec(),
        );
        ops.files.insert(
            "/vendor/firmware/soc2_2_ram_mcu_1e_1_hdr.bin".into(),
            HDR_MCU_1E_1.to_vec(),
        );
        ops.files.insert(
            "/vendor/firmware/soc2_2_ram_wifi_1d_1_hdr.bin".into(),
            HDR_WIFI_1D_1.to_vec(),
        );
        ops.files.insert(
            "/vendor/firmware/soc2_2_ram_wifi_1e_1_hdr.bin".into(),
            HDR_WIFI_1E_1.to_vec(),
        );
        ops.files
            .insert("/vendor/firmware/WMT_SOC.cfg".into(), b"coex=1\n".to_vec());
        ops
    }

    fn push_cmd(&mut self, cmd: &str) {
        self.polls.push_back(Ok(PollOutcome::Readable));
        self.reads.push_back(Ok(cmd.as_bytes().to_vec()));
    }
}

impl WmtOps for MockLauncherOps {
    fn open_rw(&mut self, path: &str) -> Result<Fd, WmtError> {
        self.trace.push(Trace::Open(path.to_string()));
        Ok(Fd(12))
    }

    fn close(&mut self, fd: Fd) {
        self.trace.push(Trace::Close(fd.0));
    }

    fn ioctl_int(&mut self, _fd: Fd, req: u32, arg: usize) -> Result<i32, WmtError> {
        self.trace.push(Trace::IoctlInt(req, arg));
        match req {
            WMT_IOCTL_SET_LAUNCHER_KILL
            | WMT_IOCTL_WMT_TELL_CHIPID
            | WMT_IOCTL_SET_STP_MODE
            | WMT_IOCTL_FW_DBGLOG_CTRL
            | WMT_IOCTL_SET_PATCH_NUM => Ok(0),
            WMT_IOCTL_WMT_QUERY_CHIPID => Ok(self.chip_id as i32),
            WMT_IOCTL_GET_CHIP_INFO => match arg {
                CHIP_INFO_CHIPID => Ok(self.chip_id as i32),
                CHIP_INFO_FWVER => Ok(self.fw_ver as i32),
                _ => Ok(0),
            },
            WMT_IOCTL_GET_VENDOR_PATCH_NUM => Ok(self.vendor_patches.len() as i32),
            _ => Err(WmtError::io("unexpected_ioctl_int", 22)),
        }
    }

    fn ioctl_write_bytes(&mut self, _fd: Fd, req: u32, buf: &[u8]) -> Result<i32, WmtError> {
        match req {
            WMT_IOCTL_SET_PATCH_NAME => {
                self.trace
                    .push(Trace::PatchName(c_bytes_to_str(buf).to_string()));
                Ok(0)
            }
            WMT_IOCTL_SET_ROM_PATCH_INFO => {
                let info = WmtRomPatchInfo::from_bytes(buf).expect("valid rom patch struct");
                self.trace.push(Trace::RomPatch(info));
                Ok(0)
            }
            WMT_IOCTL_SET_PATCH_INFO => {
                let info = WmtPatchInfo::from_bytes(buf).expect("valid legacy patch struct");
                self.trace.push(Trace::LegacyPatch(info));
                Ok(0)
            }
            _ => Err(WmtError::io("unexpected_ioctl_write", 22)),
        }
    }

    fn ioctl_rw_bytes(&mut self, _fd: Fd, req: u32, buf: &mut [u8]) -> Result<i32, WmtError> {
        match req {
            WMT_IOCTL_WMT_CFG_NAME => {
                self.trace
                    .push(Trace::CfgName(c_bytes_to_str(buf).to_string()));
                Ok(0)
            }
            WMT_IOCTL_DYNAMIC_DUMP_CTRL => {
                self.trace
                    .push(Trace::DynamicDump(c_bytes_to_str(buf).to_string()));
                Ok(0)
            }
            WMT_IOCTL_GET_ACTIVE_PATCH_VERSION => {
                if self.fail_active_patch_version {
                    return Err(WmtError::io("active_patch_ver", 14));
                }
                let q = WmtVendorPatch::from_bytes(buf).expect("vendor query");
                let entry = self
                    .vendor_patches
                    .get(q.id_or_type as usize)
                    .copied()
                    .ok_or_else(|| WmtError::io("range", 14))?;
                buf.copy_from_slice(&entry.to_bytes());
                Ok(0)
            }
            WMT_IOCTL_GET_VENDOR_PATCH_VERSION => {
                let q = WmtVendorPatch::from_bytes(buf).expect("vendor query");
                let entry = self
                    .vendor_patches
                    .get(q.id_or_type as usize)
                    .copied()
                    .ok_or_else(|| WmtError::io("range", 14))?;
                buf.copy_from_slice(&entry.to_bytes());
                Ok(0)
            }
            _ => Err(WmtError::io("unexpected_ioctl_rw", 22)),
        }
    }

    fn poll_readable(&mut self, _fd: Fd, _timeout_ms: i32) -> Result<PollOutcome, WmtError> {
        self.polls
            .pop_front()
            .unwrap_or(Ok(PollOutcome::StopRequested))
    }

    fn read_cmd(&mut self, _fd: Fd, buf: &mut [u8]) -> Result<usize, WmtError> {
        match self.reads.pop_front().unwrap_or(Ok(Vec::new())) {
            Ok(data) => {
                let n = data.len().min(buf.len());
                buf[..n].copy_from_slice(&data[..n]);
                Ok(n)
            }
            Err(err) => Err(err),
        }
    }

    fn write_resp(&mut self, _fd: Fd, data: &[u8]) -> Result<usize, WmtError> {
        if let Some(Some(err)) = self.write_errors.pop_front() {
            return Err(err);
        }
        let text = core::str::from_utf8(data).unwrap_or("").to_string();
        self.trace.push(Trace::WriteResp(text));
        Ok(data.len())
    }

    fn chown_path(&mut self, _path: &str, _uid: u32, _gid: u32) -> Result<(), WmtError> {
        Ok(())
    }

    fn get_property(&mut self, key: &str) -> Option<String> {
        if key == PROP_DRIVER_READY {
            self.ready_polls_seen += 1;
            if let Some(stop_at) = self.stop_after_ready_polls {
                if self.ready_polls_seen >= stop_at {
                    self.stop_flag = true;
                }
            }
            if self.ready_polls_seen <= self.ready_after_polls {
                return None;
            }
        }
        self.props.get(key).cloned()
    }

    fn set_property(&mut self, key: &str, value: &str) -> Result<(), WmtError> {
        self.props.insert(key.to_string(), value.to_string());
        Ok(())
    }

    fn list_dir(&mut self, path: &str) -> Result<Vec<String>, WmtError> {
        let prefix = if path.ends_with('/') {
            path.to_string()
        } else {
            format!("{path}/")
        };
        let mut names = Vec::new();
        for key in self.files.keys() {
            if let Some(rest) = key.strip_prefix(&prefix) {
                if !rest.contains('/') {
                    names.push(rest.to_string());
                }
            }
        }
        Ok(names)
    }

    fn read_file_capped(&mut self, path: &str, max_bytes: usize) -> Result<Vec<u8>, WmtError> {
        let data = self
            .files
            .get(path)
            .ok_or_else(|| WmtError::io("open_file", 2))?;
        let n = data.len().min(max_bytes);
        Ok(data[..n].to_vec())
    }

    fn sleep_ms(&mut self, _ms: u64) {}

    fn install_signal_handlers(&mut self) -> Result<(), WmtError> {
        self.trace.push(Trace::InstallSignals);
        Ok(())
    }

    fn should_stop(&self) -> bool {
        self.stop_flag
    }

    fn spawn_power_on(&mut self, _fd: Fd, arg: usize) -> Result<(), WmtError> {
        self.trace.push(Trace::SpawnPowerOn(arg));
        Ok(())
    }

    fn log(&mut self, _level: LogLevel, _tag: &str, _msg: &str) {}
}

#[test]
fn parses_cli_arguments() {
    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).expect("init rc args");
    assert_eq!(args.firmware_dir, "/vendor/firmware/");
    assert_eq!(args.stp_mode, None);
    assert!(!args.boot_power_on);

    let full = LauncherArgs::parse([
        "-p/vendor/firmware",
        "-m",
        "3",
        "-c",
        "2",
        "-b",
        "4000000",
        "-d",
        "/dev/ttyMT2",
        "-n",
        "custom.bin",
        "-o",
    ])
    .expect("full args");
    assert_eq!(full.firmware_dir, "/vendor/firmware/");
    assert_eq!(full.stp_mode, Some(3));
    assert_eq!(full.fm_mode, 2);
    assert_eq!(full.baudrate, 4_000_000);
    assert_eq!(full.device_node.as_deref(), Some("/dev/ttyMT2"));
    assert_eq!(full.patch_name.as_deref(), Some("custom.bin"));
    assert!(full.boot_power_on);

    assert!(LauncherArgs::parse(["-x"]).is_err());
    assert!(LauncherArgs::parse(["-p"]).is_err());
}

#[test]
fn startup_srh_rom_patch_mt6631_and_clean_signal_shutdown() {
    let mut ops = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    ops.ready_after_polls = 2;
    ops.push_cmd("srh_rom_patch");
    ops.polls.push_back(Ok(PollOutcome::StopRequested));

    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();
    let cfg = LauncherConfig {
        ready_poll_interval_ms: 1,
        max_ready_polls: Some(10),
        ..LauncherConfig::default()
    };

    let stats = run_launcher(&mut ops, &args, &cfg).expect("launcher run");
    assert_eq!(stats.chip_id, CHIP_ID_MT6789);
    assert_eq!(stats.stp_mode_arg, DEFAULT_SOC_STP_MODE_ARG);
    assert_eq!(stats.commands_handled, 1);
    assert_eq!(stats.rom_patch_scans, 1);
    assert!(stats.clean_shutdown);

    assert_eq!(ops.trace[0], Trace::InstallSignals);
    assert_eq!(ops.trace[1], Trace::Open(DEV_STP_WMT.to_string()));
    assert_eq!(
        ops.trace[2],
        Trace::IoctlInt(WMT_IOCTL_SET_LAUNCHER_KILL, 0)
    );
    assert_eq!(
        ops.trace[3],
        Trace::IoctlInt(WMT_IOCTL_WMT_QUERY_CHIPID, 0)
    );
    assert_eq!(
        ops.trace[4],
        Trace::IoctlInt(WMT_IOCTL_WMT_TELL_CHIPID, 0x6789)
    );
    assert_eq!(
        ops.trace[5],
        Trace::CfgName(DEFAULT_WMT_CFG_NAME.to_string())
    );
    assert_eq!(ops.trace[6], Trace::IoctlInt(WMT_IOCTL_SET_STP_MODE, 0x23));
    assert_eq!(ops.trace[7], Trace::IoctlInt(WMT_IOCTL_FW_DBGLOG_CTRL, 0));
    assert_eq!(ops.trace[8], Trace::SpawnPowerOn(1));

    let rom_patches: Vec<WmtRomPatchInfo> = ops
        .trace
        .iter()
        .filter_map(|t| match t {
            Trace::RomPatch(info) => Some(*info),
            _ => None,
        })
        .collect();
    assert_eq!(rom_patches.len(), 3);
    assert_eq!(rom_patches[0].patch_name_str(), "soc2_2_ram_bt_1d_1_hdr.bin");
    assert_eq!(rom_patches[0].patch_type, WMTDRV_TYPE_BT);
    assert_eq!(rom_patches[0].address, [0x00, 0x00, 0x17, 0xf0]);
    assert_eq!(
        rom_patches[1].patch_name_str(),
        "soc2_2_ram_mcu_1d_1_hdr.bin"
    );
    assert_eq!(rom_patches[1].patch_type, WMTDRV_TYPE_WMT);
    assert_eq!(rom_patches[1].address, [0x00, 0x00, 0x00, 0xf0]);
    assert_eq!(
        rom_patches[2].patch_name_str(),
        "soc2_2_ram_wifi_1d_1_hdr.bin"
    );
    assert_eq!(rom_patches[2].patch_type, WMTDRV_TYPE_WIFI);
    assert_eq!(rom_patches[2].address, [0x00, 0x00, 0x2a, 0xf0]);

    assert_eq!(
        ops.props.get(PROP_FORMETA_READY).map(String::as_str),
        Some("yes")
    );
    assert_eq!(
        ops.props.get(PROP_PATCH_VERSION).map(String::as_str),
        Some("260716093227000")
    );
    assert_eq!(
        ops.props.get(PROP_WIFI_FW_VER).map(String::as_str),
        Some("260716093227000")
    );
    assert_eq!(
        ops.props.get(PROP_BT_FW_VER).map(String::as_str),
        Some("t-neptune-sp-soc2_2-2218-tc10sp-MOET_SOC2_2_E1_MT6631_ASIC_MINIROM-20260716093227")
    );

    let len = ops.trace.len();
    assert_eq!(ops.trace[len - 3], Trace::WriteResp("ok".to_string()));
    assert_eq!(
        ops.trace[len - 2],
        Trace::IoctlInt(WMT_IOCTL_SET_LAUNCHER_KILL, 1)
    );
    assert_eq!(ops.trace[len - 1], Trace::Close(12));
}

#[test]
fn selects_1e_1_patches_for_mt6635_adie() {
    let mut ops = MockLauncherOps::mindone_with_all_six_headers("0x6635");
    ops.push_cmd("srh_rom_patch");
    ops.polls.push_back(Ok(PollOutcome::StopRequested));

    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();
    let stats = run_launcher(&mut ops, &args, &LauncherConfig::default()).expect("mt6635 run");
    assert_eq!(stats.rom_patch_scans, 1);

    let names: Vec<String> = ops
        .trace
        .iter()
        .filter_map(|t| match t {
            Trace::RomPatch(info) => Some(info.patch_name_str().to_string()),
            _ => None,
        })
        .collect();
    assert_eq!(
        names,
        vec![
            "soc2_2_ram_bt_1e_1_hdr.bin",
            "soc2_2_ram_mcu_1e_1_hdr.bin",
            "soc2_2_ram_wifi_1e_1_hdr.bin",
        ]
    );
    assert_eq!(
        ops.props.get(PROP_PATCH_VERSION).map(String::as_str),
        Some("250526112906000")
    );
    assert_eq!(
        ops.props.get(PROP_BT_FW_VER).map(String::as_str),
        Some("t-neptune-main-soc2_2-2118-MOET_SOC2_2_E1_MT6635_ASIC_MINIROM-20250526112906")
    );
}

#[test]
fn survives_eintr_and_whole_chip_reset_rescan() {
    let mut ops = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    ops.polls.push_back(Ok(PollOutcome::Interrupted));
    ops.polls.push_back(Err(WmtError::io("poll", 4)));
    ops.polls.push_back(Ok(PollOutcome::Readable));
    ops.reads.push_back(Err(WmtError::io("read", 4)));
    ops.reads.push_back(Ok(b"srh_rom_patch\0".to_vec()));
    ops.write_errors.push_back(Some(WmtError::io("write", 4)));
    ops.write_errors.push_back(None);

    ops.push_cmd("srh_rom_patch");
    ops.polls.push_back(Ok(PollOutcome::StopRequested));

    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();
    let stats = run_launcher(&mut ops, &args, &LauncherConfig::default()).expect("reset run");
    assert_eq!(stats.rom_patch_scans, 2);
    assert_eq!(stats.commands_handled, 2);
    assert_eq!(stats.eintr_retries, 4);

    let rom_count = ops
        .trace
        .iter()
        .filter(|t| matches!(t, Trace::RomPatch(_)))
        .count();
    assert_eq!(rom_count, 6);

    let ok_resps = ops
        .trace
        .iter()
        .filter(|t| **t == Trace::WriteResp("ok".to_string()))
        .count();
    assert_eq!(ok_resps, 2);
}

#[test]
fn handles_legacy_srh_patch_update_version_unknown_and_debug_controls() {
    let mut ops = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    ops.props
        .insert(PROP_FWLOG_STATUS.to_string(), "yes".to_string());
    ops.props
        .insert(PROP_DYNAMIC_DUMP.to_string(), "0x10,0x20".to_string());

    let mut legacy1 = [0u8; 28];
    legacy1[0..14].copy_from_slice(b"20260716010101");
    legacy1[16..20].copy_from_slice(b"ALPS");
    legacy1[20..22].copy_from_slice(&0x8a00u16.to_be_bytes());
    legacy1[22..24].copy_from_slice(&0x8a00u16.to_be_bytes());
    legacy1[24..28].copy_from_slice(&[0x21, 0x00, 0x10, 0xf0]);

    let mut legacy2 = legacy1;
    legacy2[24..28].copy_from_slice(&[0x22, 0x00, 0x20, 0xf0]);

    ops.files.insert(
        "/vendor/firmware/mt6789_patch_e1_1_hdr.bin".into(),
        legacy1.to_vec(),
    );
    ops.files.insert(
        "/vendor/firmware/mt6789_patch_e1_2_hdr.bin".into(),
        legacy2.to_vec(),
    );

    ops.fail_active_patch_version = true;
    ops.vendor_patches.push(WmtVendorPatch {
        id_or_type: WMT_PATCH_TYPE_RAM,
        file_name: encode_c_buf::<VENDOR_PATCH_NAME_LEN>("soc2_2_ram_mcu_1d_1_hdr.bin"),
        version: encode_c_buf::<VENDOR_PATCH_VER_LEN>("26080112000000"),
    });
    ops.vendor_patches.push(WmtVendorPatch {
        id_or_type: WMT_PATCH_TYPE_WIFI,
        file_name: encode_c_buf::<VENDOR_PATCH_NAME_LEN>("soc2_2_ram_wifi_1d_1_hdr.bin"),
        version: encode_c_buf::<VENDOR_PATCH_VER_LEN>("26080112000001"),
    });

    ops.push_cmd("srh_patch");
    ops.push_cmd("update_patch_version");
    ops.push_cmd("unknown_vendor_cmd");
    ops.polls.push_back(Ok(PollOutcome::StopRequested));

    let args = LauncherArgs::parse(["-p", "/vendor/firmware/", "-n", "mt6789.bin", "-o"]).unwrap();
    let stats = run_launcher(&mut ops, &args, &LauncherConfig::default()).expect("full features");
    assert_eq!(stats.legacy_patch_scans, 1);
    assert_eq!(stats.version_updates, 1);
    assert_eq!(stats.unknown_commands, 1);
    assert_eq!(stats.commands_handled, 3);

    assert!(ops
        .trace
        .contains(&Trace::PatchName("mt6789.bin".to_string())));
    assert!(ops
        .trace
        .contains(&Trace::IoctlInt(WMT_IOCTL_FW_DBGLOG_CTRL, 1)));
    assert!(ops
        .trace
        .contains(&Trace::DynamicDump("0x10,0x20".to_string())));
    assert!(ops.trace.contains(&Trace::SpawnPowerOn(2)));
    assert!(ops
        .trace
        .contains(&Trace::IoctlInt(WMT_IOCTL_SET_PATCH_NUM, 2)));

    let legacy_patches: Vec<WmtPatchInfo> = ops
        .trace
        .iter()
        .filter_map(|t| match t {
            Trace::LegacyPatch(info) => Some(*info),
            _ => None,
        })
        .collect();
    assert_eq!(legacy_patches.len(), 2);
    assert_eq!(legacy_patches[0].download_seq, 1);
    assert_eq!(legacy_patches[0].address, [0x00, 0x00, 0x10, 0xf0]);
    assert_eq!(legacy_patches[1].download_seq, 2);
    assert_eq!(legacy_patches[1].address, [0x00, 0x00, 0x20, 0xf0]);

    assert_eq!(
        ops.props.get(PROP_PATCH_VERSION).map(String::as_str),
        Some("26080112000000")
    );
    assert_eq!(
        ops.props.get(PROP_WIFI_FW_VER).map(String::as_str),
        Some("26080112000001")
    );
    assert!(ops
        .trace
        .contains(&Trace::WriteResp("cmd not found".to_string())));
}

#[test]
fn stops_cleanly_during_driver_ready_wait_and_reports_missing_patches() {
    let mut waiting = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    waiting.ready_after_polls = 100;
    waiting.stop_after_ready_polls = Some(2);
    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();
    let stats = run_launcher(&mut waiting, &args, &LauncherConfig::default()).expect("early stop");
    assert!(stats.clean_shutdown);
    assert!(!waiting.trace.iter().any(|t| matches!(t, Trace::Open(_))));

    let mut empty = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    empty.files.clear();
    empty.files.insert(
        "/vendor/firmware/soc2_2_ram_mcu_1d_1_hdr.bin".into(),
        b"corrupt_header".to_vec(),
    );
    empty.push_cmd("srh_rom_patch");
    empty.polls.push_back(Ok(PollOutcome::StopRequested));

    let stats2 = run_launcher(&mut empty, &args, &LauncherConfig::default()).expect("missing patch");
    assert_eq!(stats2.rom_patch_scans, 1);
    assert!(empty
        .trace
        .contains(&Trace::WriteResp("srh_rom_patch fail".to_string())));
}

#[test]
fn syncs_bt_fw_ver_across_cold_reboot_and_fw_change() {
    let expected_ver =
        "t-neptune-sp-soc2_2-2218-tc10sp-MOET_SOC2_2_E1_MT6631_ASIC_MINIROM-20260716093227";
    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();

    let mut cold = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    cold.props
        .insert(PROP_PERSIST_BT_FW_VER.to_string(), expected_ver.to_string());
    cold.props.remove(PROP_BT_FW_VER);
    cold.push_cmd("srh_rom_patch");
    cold.polls.push_back(Ok(PollOutcome::StopRequested));

    run_launcher(&mut cold, &args, &LauncherConfig::default()).expect("cold reboot run");
    assert_eq!(
        cold.props.get(PROP_BT_FW_VER).map(String::as_str),
        Some(expected_ver)
    );
    assert_eq!(
        cold.props.get(PROP_PERSIST_BT_FW_VER).map(String::as_str),
        Some(expected_ver)
    );

    let mut upgraded = MockLauncherOps::mindone_with_all_six_headers("0x6631");
    upgraded
        .props
        .insert(PROP_BT_FW_VER.to_string(), "old-bt-fw".to_string());
    upgraded
        .props
        .insert(PROP_PERSIST_BT_FW_VER.to_string(), "old-bt-fw".to_string());
    upgraded.push_cmd("srh_rom_patch");
    upgraded.polls.push_back(Ok(PollOutcome::StopRequested));

    run_launcher(&mut upgraded, &args, &LauncherConfig::default()).expect("upgrade run");
    assert_eq!(
        upgraded.props.get(PROP_BT_FW_VER).map(String::as_str),
        Some(expected_ver)
    );
    assert_eq!(
        upgraded.props.get(PROP_PERSIST_BT_FW_VER).map(String::as_str),
        Some(expected_ver)
    );
}

#[test]
fn fails_rom_patch_lookup_when_adie_chipid_missing_or_unparseable() {
    let args = LauncherArgs::parse(["-p", "/vendor/firmware/"]).unwrap();

    for bad_adie in [None, Some(""), Some("not_hex"), Some("0x9999")] {
        let mut ops = MockLauncherOps::mindone_with_all_six_headers("0x6631");
        match bad_adie {
            Some(val) => {
                ops.props
                    .insert(PROP_ADIE_CHIP_ID.to_string(), val.to_string());
            }
            None => {
                ops.props.remove(PROP_ADIE_CHIP_ID);
            }
        }
        ops.push_cmd("srh_rom_patch");
        ops.polls.push_back(Ok(PollOutcome::StopRequested));

        let stats = run_launcher(&mut ops, &args, &LauncherConfig::default()).expect("bad adie");
        assert_eq!(stats.rom_patch_scans, 1);
        assert!(ops
            .trace
            .contains(&Trace::WriteResp("srh_rom_patch fail".to_string())));
        assert!(!ops.trace.iter().any(|t| matches!(t, Trace::RomPatch(_))));
    }
}
