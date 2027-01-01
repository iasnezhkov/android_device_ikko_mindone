// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::ops::{Fd, LogLevel, PollOutcome, WmtError, WmtOps};
use crate::patch::{
    chip_requires_adie_suffix, extract_bt_fw_version, legacy_patch_filename_matches, parse_hex_u32,
    rom_patch_adie_suffix, rom_patch_filename_matches, rom_patch_prefix, WmtLegacyPatchHeader,
    WmtRomPatchHeader,
};
use crate::protocol::{
    encode_c_buf, encode_stp_mode, is_valid_chip_id, WmtVendorPatch, CHIP_INFO_CHIPID,
    CHIP_INFO_FWVER, DEFAULT_FIRMWARE_DIR, DEFAULT_WMT_CFG_NAME, DEV_STP_WMT, DYNAMIC_DUMP_BUF_LEN,
    PATCH_NAME_LEN, PROP_ADIE_CHIP_ID, PROP_BT_FW_VER, PROP_CHIP_ID, PROP_DRIVER_READY,
    PROP_DYNAMIC_DUMP, PROP_FORMETA_READY, PROP_FWLOG_STATUS, PROP_PATCH_VERSION,
    PROP_PERSIST_BT_FW_VER, PROP_WIFI_FW_VER, STP_BTIF_FULL, WMTDRV_TYPE_BT, WMTDRV_TYPE_WIFI,
    WMTDRV_TYPE_WMT, WMT_FM_COMM, WMT_IOCTL_DYNAMIC_DUMP_CTRL, WMT_IOCTL_FW_DBGLOG_CTRL,
    WMT_IOCTL_GET_ACTIVE_PATCH_VERSION, WMT_IOCTL_GET_CHIP_INFO, WMT_IOCTL_GET_VENDOR_PATCH_NUM,
    WMT_IOCTL_GET_VENDOR_PATCH_VERSION, WMT_IOCTL_SET_LAUNCHER_KILL, WMT_IOCTL_SET_PATCH_INFO,
    WMT_IOCTL_SET_PATCH_NAME, WMT_IOCTL_SET_PATCH_NUM, WMT_IOCTL_SET_ROM_PATCH_INFO,
    WMT_IOCTL_SET_STP_MODE, WMT_IOCTL_WMT_CFG_NAME, WMT_IOCTL_WMT_QUERY_CHIPID,
    WMT_IOCTL_WMT_TELL_CHIPID, WMT_PATCH_TYPE_RAM, WMT_PATCH_TYPE_ROM, WMT_PATCH_TYPE_WIFI,
};

const TAG: &str = "wmt_launcher";
const CMD_BUF_LEN: usize = 256;
const MAX_EINTR_RETRIES: usize = 64;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LauncherArgs {
    pub firmware_dir: String,
    pub stp_mode: Option<u32>,
    pub fm_mode: u32,
    pub baudrate: u32,
    pub device_node: Option<String>,
    pub patch_name: Option<String>,
    pub boot_power_on: bool,
    pub show_help: bool,
}

impl Default for LauncherArgs {
    fn default() -> Self {
        Self {
            firmware_dir: DEFAULT_FIRMWARE_DIR.to_string(),
            stp_mode: None,
            fm_mode: WMT_FM_COMM,
            baudrate: 0,
            device_node: None,
            patch_name: None,
            boot_power_on: false,
            show_help: false,
        }
    }
}

impl LauncherArgs {
    pub fn parse<I, S>(args: I) -> Result<Self, WmtError>
    where
        I: IntoIterator<Item = S>,
        S: AsRef<str>,
    {
        let mut parsed = Self::default();
        let items: Vec<String> = args.into_iter().map(|s| s.as_ref().to_string()).collect();
        let mut idx = 0usize;
        while idx < items.len() {
            let arg = items[idx].as_str();
            match arg {
                "-h" | "--help" => {
                    parsed.show_help = true;
                }
                "-o" => {
                    parsed.boot_power_on = true;
                }
                "-p" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-p requires a path".into()))?;
                    parsed.firmware_dir = normalize_dir(val);
                }
                "-m" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-m requires a mode".into()))?;
                    parsed.stp_mode = Some(parse_u32_arg("-m", val)?);
                }
                "-c" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-c requires an fm mode".into()))?;
                    parsed.fm_mode = parse_u32_arg("-c", val)?;
                }
                "-b" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-b requires a baudrate".into()))?;
                    parsed.baudrate = parse_u32_arg("-b", val)?;
                }
                "-d" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-d requires a device".into()))?;
                    parsed.device_node = Some(val.clone());
                }
                "-n" => {
                    idx += 1;
                    let val = items
                        .get(idx)
                        .ok_or_else(|| WmtError::InvalidArgument("-n requires a patch name".into()))?;
                    parsed.patch_name = Some(val.clone());
                }
                _ if arg.starts_with("-p") && arg.len() > 2 => {
                    parsed.firmware_dir = normalize_dir(&arg[2..]);
                }
                _ if arg.starts_with("-m") && arg.len() > 2 => {
                    parsed.stp_mode = Some(parse_u32_arg("-m", &arg[2..])?);
                }
                _ if arg.starts_with("-c") && arg.len() > 2 => {
                    parsed.fm_mode = parse_u32_arg("-c", &arg[2..])?;
                }
                _ if arg.starts_with("-b") && arg.len() > 2 => {
                    parsed.baudrate = parse_u32_arg("-b", &arg[2..])?;
                }
                _ if arg.starts_with("-d") && arg.len() > 2 => {
                    parsed.device_node = Some(arg[2..].to_string());
                }
                _ if arg.starts_with("-n") && arg.len() > 2 => {
                    parsed.patch_name = Some(arg[2..].to_string());
                }
                other => {
                    return Err(WmtError::InvalidArgument(format!(
                        "unknown option: {other}"
                    )));
                }
            }
            idx += 1;
        }
        Ok(parsed)
    }

    pub fn usage() -> &'static str {
        "Usage: wmt_launcher [-m mode] [-c fm_mode] [-b baudrate] [-d uart_dev] [-n patch_name] [-o] -p firmware_dir"
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LauncherConfig {
    pub stpwmt_dev: String,
    pub wmt_cfg_name: String,
    pub ready_poll_interval_ms: u64,
    pub max_ready_polls: Option<u32>,
    pub max_open_retries: u32,
    pub open_retry_delay_ms: u64,
    pub poll_timeout_ms: i32,
    pub max_header_bytes: usize,
    pub max_bt_file_bytes: usize,
    pub max_events: Option<u64>,
}

impl Default for LauncherConfig {
    fn default() -> Self {
        Self {
            stpwmt_dev: DEV_STP_WMT.to_string(),
            wmt_cfg_name: DEFAULT_WMT_CFG_NAME.to_string(),
            ready_poll_interval_ms: 200,
            max_ready_polls: Some(150),
            max_open_retries: 100,
            open_retry_delay_ms: 200,
            poll_timeout_ms: -1,
            max_header_bytes: 64,
            max_bt_file_bytes: 4 * 1024 * 1024,
            max_events: None,
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct LauncherStats {
    pub chip_id: u32,
    pub stp_mode_arg: u32,
    pub commands_handled: u64,
    pub rom_patch_scans: u64,
    pub legacy_patch_scans: u64,
    pub version_updates: u64,
    pub unknown_commands: u64,
    pub eintr_retries: u64,
    pub clean_shutdown: bool,
}

pub fn run_launcher<O: WmtOps>(
    ops: &mut O,
    args: &LauncherArgs,
    cfg: &LauncherConfig,
) -> Result<LauncherStats, WmtError> {
    ops.install_signal_handlers()?;

    if !wait_for_driver_ready(ops, cfg)? {
        return Ok(LauncherStats {
            clean_shutdown: true,
            ..LauncherStats::default()
        });
    }

    let Some(fd) = open_stpwmt_with_retry(ops, cfg)? else {
        return Ok(LauncherStats {
            clean_shutdown: true,
            ..LauncherStats::default()
        });
    };

    let result = run_launcher_session(ops, args, cfg, fd);
    if let Err(err) = ops.ioctl_int(fd, WMT_IOCTL_SET_LAUNCHER_KILL, 1) {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("WMT_IOCTL_SET_LAUNCHER_KILL(1) failed: {err}"),
        );
    }
    ops.close(fd);
    result
}

fn wait_for_driver_ready<O: WmtOps>(ops: &mut O, cfg: &LauncherConfig) -> Result<bool, WmtError> {
    let mut polls: u32 = 0;
    loop {
        if ops.should_stop() {
            return Ok(false);
        }
        if ops.get_property(PROP_DRIVER_READY).as_deref() == Some("yes") {
            return Ok(true);
        }
        polls = polls.saturating_add(1);
        if let Some(limit) = cfg.max_ready_polls {
            if polls >= limit {
                ops.log(LogLevel::Error, TAG, "timed out waiting for driver ready");
                return Err(WmtError::DriverNotReady);
            }
        }
        ops.sleep_ms(cfg.ready_poll_interval_ms);
    }
}

fn open_stpwmt_with_retry<O: WmtOps>(
    ops: &mut O,
    cfg: &LauncherConfig,
) -> Result<Option<Fd>, WmtError> {
    let attempts = cfg.max_open_retries.max(1);
    let mut last_err = WmtError::io("open", 2);
    for attempt in 0..attempts {
        if ops.should_stop() {
            return Ok(None);
        }
        match ops.open_rw(&cfg.stpwmt_dev) {
            Ok(fd) => return Ok(Some(fd)),
            Err(err) => {
                last_err = err;
                if attempt + 1 < attempts {
                    ops.sleep_ms(cfg.open_retry_delay_ms);
                }
            }
        }
    }
    ops.log(
        LogLevel::Error,
        TAG,
        &format!("failed to open {}: {last_err}", cfg.stpwmt_dev),
    );
    Err(last_err)
}

fn run_launcher_session<O: WmtOps>(
    ops: &mut O,
    args: &LauncherArgs,
    cfg: &LauncherConfig,
    fd: Fd,
) -> Result<LauncherStats, WmtError> {
    let mut stats = LauncherStats::default();

    ops.ioctl_int(fd, WMT_IOCTL_SET_LAUNCHER_KILL, 0)?;

    let chip_id = query_chip_id(ops, fd)?;
    stats.chip_id = chip_id;
    ops.ioctl_int(fd, WMT_IOCTL_WMT_TELL_CHIPID, chip_id as usize)?;

    let mut cfg_buf = encode_c_buf::<PATCH_NAME_LEN>(&cfg.wmt_cfg_name);
    ops.ioctl_rw_bytes(fd, WMT_IOCTL_WMT_CFG_NAME, &mut cfg_buf)?;

    if let Some(ref patch_name) = args.patch_name {
        let name_buf = encode_c_buf::<PATCH_NAME_LEN>(patch_name);
        ops.ioctl_write_bytes(fd, WMT_IOCTL_SET_PATCH_NAME, &name_buf)?;
    }

    let stp_mode = args.stp_mode.unwrap_or(STP_BTIF_FULL);
    let baud_code = if stp_mode == STP_BTIF_FULL {
        0
    } else {
        args.baudrate / 100
    };
    let stp_mode_arg = encode_stp_mode(stp_mode, args.fm_mode, baud_code);
    stats.stp_mode_arg = stp_mode_arg;
    ops.ioctl_int(fd, WMT_IOCTL_SET_STP_MODE, stp_mode_arg as usize)?;

    apply_optional_debug_controls(ops, fd);

    if let Err(err) = ops.set_property(PROP_FORMETA_READY, "yes") {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("failed to set {PROP_FORMETA_READY}: {err}"),
        );
    }

    let pwr_arg = if args.boot_power_on { 2 } else { 1 };
    if let Err(err) = ops.spawn_power_on(fd, pwr_arg) {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("spawn power-on helper failed: {err}"),
        );
    }

    let mut cmd_buf = [0u8; CMD_BUF_LEN];
    loop {
        if ops.should_stop() {
            break;
        }
        if let Some(limit) = cfg.max_events {
            if stats.commands_handled >= limit {
                break;
            }
        }

        match ops.poll_readable(fd, cfg.poll_timeout_ms) {
            Ok(PollOutcome::StopRequested) => break,
            Ok(PollOutcome::Interrupted) => {
                stats.eintr_retries += 1;
                continue;
            }
            Ok(PollOutcome::Timeout) => continue,
            Ok(PollOutcome::Hangup) => {
                ops.log(LogLevel::Warn, TAG, "/dev/stpwmt poll hangup");
                break;
            }
            Ok(PollOutcome::Readable) => {
                let n = match read_cmd_retry(ops, fd, &mut cmd_buf, &mut stats) {
                    Ok(n) => n,
                    Err(err) => {
                        ops.log(LogLevel::Error, TAG, &format!("read_cmd failed: {err}"));
                        return Err(err);
                    }
                };
                if n == 0 {
                    continue;
                }
                let raw = core::str::from_utf8(&cmd_buf[..n]).unwrap_or("");
                let cmd = raw.trim_end_matches(['\0', '\r', '\n']);
                if cmd.is_empty() {
                    continue;
                }

                let resp = dispatch_command(ops, args, cfg, fd, chip_id, cmd, &mut stats);
                stats.commands_handled += 1;
                ops.log(LogLevel::Info, TAG, &format!("cmd({cmd}) resp({resp})"));

                if let Err(err) = write_resp_retry(ops, fd, resp.as_bytes(), &mut stats) {
                    ops.log(LogLevel::Error, TAG, &format!("write_resp failed: {err}"));
                    return Err(err);
                }
            }
            Err(err) if err.is_eintr() => {
                stats.eintr_retries += 1;
                continue;
            }
            Err(err) => {
                ops.log(LogLevel::Error, TAG, &format!("poll failed: {err}"));
                return Err(err);
            }
        }
    }

    stats.clean_shutdown = true;
    Ok(stats)
}

fn query_chip_id<O: WmtOps>(ops: &mut O, fd: Fd) -> Result<u32, WmtError> {
    if let Ok(raw) = ops.ioctl_int(fd, WMT_IOCTL_WMT_QUERY_CHIPID, 0) {
        if raw > 0 && is_valid_chip_id(raw as u32) {
            return Ok(raw as u32);
        }
    }
    if let Some(prop) = ops.get_property(PROP_CHIP_ID) {
        if let Some(id) = parse_hex_u32(&prop) {
            if is_valid_chip_id(id) {
                return Ok(id);
            }
        }
    }
    Err(WmtError::InvalidChipId(-1))
}

fn apply_optional_debug_controls<O: WmtOps>(ops: &mut O, fd: Fd) {
    let fwlog_arg = usize::from(ops.get_property(PROP_FWLOG_STATUS).as_deref() == Some("yes"));
    if let Err(err) = ops.ioctl_int(fd, WMT_IOCTL_FW_DBGLOG_CTRL, fwlog_arg) {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("WMT_IOCTL_FW_DBGLOG_CTRL({fwlog_arg}) failed: {err}"),
        );
    }

    if let Some(raw_dump) = ops.get_property(PROP_DYNAMIC_DUMP) {
        let trimmed = raw_dump.trim();
        if !trimmed.is_empty() && trimmed != "0" {
            let mut dump_buf = encode_c_buf::<DYNAMIC_DUMP_BUF_LEN>(trimmed);
            if let Err(err) = ops.ioctl_rw_bytes(fd, WMT_IOCTL_DYNAMIC_DUMP_CTRL, &mut dump_buf) {
                ops.log(
                    LogLevel::Warn,
                    TAG,
                    &format!("WMT_IOCTL_DYNAMIC_DUMP_CTRL failed: {err}"),
                );
            }
        }
    }
}

fn dispatch_command<O: WmtOps>(
    ops: &mut O,
    args: &LauncherArgs,
    cfg: &LauncherConfig,
    fd: Fd,
    default_chip_id: u32,
    cmd: &str,
    stats: &mut LauncherStats,
) -> &'static str {
    match cmd {
        "srh_rom_patch" => {
            stats.rom_patch_scans += 1;
            match handle_srh_rom_patch(ops, args, cfg, fd, default_chip_id) {
                Ok(()) => "ok",
                Err(err) => {
                    ops.log(LogLevel::Error, TAG, &format!("srh_rom_patch failed: {err}"));
                    "srh_rom_patch fail"
                }
            }
        }
        "srh_patch" => {
            stats.legacy_patch_scans += 1;
            match handle_srh_patch(ops, args, cfg, fd, default_chip_id) {
                Ok(()) => "ok",
                Err(err) => {
                    ops.log(LogLevel::Error, TAG, &format!("srh_patch failed: {err}"));
                    "srh_patch fail"
                }
            }
        }
        "update_patch_version" => {
            stats.version_updates += 1;
            match handle_update_patch_version(ops, fd) {
                Ok(()) => "ok",
                Err(err) => {
                    ops.log(
                        LogLevel::Warn,
                        TAG,
                        &format!("update_patch_version failed: {err}"),
                    );
                    "ok"
                }
            }
        }
        _ => {
            stats.unknown_commands += 1;
            ops.log(LogLevel::Warn, TAG, &format!("unknown command: {cmd}"));
            "cmd not found"
        }
    }
}

fn handle_srh_rom_patch<O: WmtOps>(
    ops: &mut O,
    args: &LauncherArgs,
    cfg: &LauncherConfig,
    fd: Fd,
    default_chip_id: u32,
) -> Result<(), WmtError> {
    let chip_id = match ops.ioctl_int(fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_CHIPID) {
        Ok(raw) if raw > 0 => raw as u32,
        _ => default_chip_id,
    };
    let fw_ver = ops.ioctl_int(fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_FWVER)? as u32;
    let Some(adie_id) = ops
        .get_property(PROP_ADIE_CHIP_ID)
        .and_then(|s| parse_hex_u32(&s))
    else {
        return Err(WmtError::InvalidAdieId(-1));
    };

    let prefix = rom_patch_prefix(chip_id);
    let adie_suffix = rom_patch_adie_suffix(chip_id, Some(adie_id));
    if chip_requires_adie_suffix(chip_id) && adie_suffix.is_none() {
        return Err(WmtError::InvalidAdieId(adie_id as i32));
    }

    let mut entries = ops.list_dir(&args.firmware_dir)?;
    entries.sort();

    let mut installed = 0usize;
    for name in entries {
        if !rom_patch_filename_matches(&name, prefix, adie_suffix) {
            continue;
        }
        let full_path = join_dir_file(&args.firmware_dir, &name);
        let header_bytes = match ops.read_file_capped(&full_path, cfg.max_header_bytes) {
            Ok(bytes) => bytes,
            Err(err) => {
                ops.log(
                    LogLevel::Warn,
                    TAG,
                    &format!("read header {full_path} failed: {err}"),
                );
                continue;
            }
        };
        let header = match WmtRomPatchHeader::parse(&header_bytes) {
            Ok(h) => h,
            Err(err) => {
                ops.log(
                    LogLevel::Warn,
                    TAG,
                    &format!("skip {name}: {err}"),
                );
                continue;
            }
        };
        if !header.matches_rom_version(fw_ver) {
            ops.log(
                LogLevel::Debug,
                TAG,
                &format!(
                    "skip {name}: sw_ver=0x{:04x} != kernel fw_ver=0x{fw_ver:04x}",
                    header.sw_ver
                ),
            );
            continue;
        }

        let info = header.to_rom_patch_info(&name)?;
        let raw_info = info.to_bytes();
        ops.ioctl_write_bytes(fd, WMT_IOCTL_SET_ROM_PATCH_INFO, &raw_info)?;
        installed += 1;

        update_rom_patch_properties(ops, cfg, &full_path, &name, &header);
    }

    if installed == 0 {
        return Err(WmtError::PatchNotFound);
    }
    Ok(())
}

fn update_rom_patch_properties<O: WmtOps>(
    ops: &mut O,
    cfg: &LauncherConfig,
    full_path: &str,
    name: &str,
    header: &WmtRomPatchHeader,
) {
    if name.contains("ram_mcu") || header.patch_type == WMTDRV_TYPE_WMT {
        let ver = header.date_time_str();
        set_property_if_changed(ops, PROP_PATCH_VERSION, &ver);
    } else if name.contains("ram_wifi") || header.patch_type == WMTDRV_TYPE_WIFI {
        let ver = header.date_time_str();
        set_property_if_changed(ops, PROP_WIFI_FW_VER, &ver);
    } else if name.contains("ram_bt") || header.patch_type == WMTDRV_TYPE_BT {
        if let Ok(bt_bytes) = ops.read_file_capped(full_path, cfg.max_bt_file_bytes) {
            if let Some(bt_ver) = extract_bt_fw_version(&bt_bytes) {
                sync_bt_fw_version(ops, &bt_ver);
            }
        }
    }
}

fn sync_bt_fw_version<O: WmtOps>(ops: &mut O, bt_ver: &str) {
    set_property_if_changed(ops, PROP_BT_FW_VER, bt_ver);
    set_property_if_changed(ops, PROP_PERSIST_BT_FW_VER, bt_ver);
}

fn handle_srh_patch<O: WmtOps>(
    ops: &mut O,
    args: &LauncherArgs,
    cfg: &LauncherConfig,
    fd: Fd,
    default_chip_id: u32,
) -> Result<(), WmtError> {
    let chip_id = match ops.ioctl_int(fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_CHIPID) {
        Ok(raw) if raw > 0 => raw as u32,
        _ => default_chip_id,
    };
    let fw_ver = ops.ioctl_int(fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_FWVER)? as u32;

    let mut entries = ops.list_dir(&args.firmware_dir)?;
    entries.sort();

    let mut patch_num_set = false;
    let mut installed = 0usize;
    for name in entries {
        if !legacy_patch_filename_matches(&name, chip_id) {
            continue;
        }
        let full_path = join_dir_file(&args.firmware_dir, &name);
        let header_bytes = match ops.read_file_capped(&full_path, cfg.max_header_bytes) {
            Ok(bytes) => bytes,
            Err(_) => continue,
        };
        let header = match WmtLegacyPatchHeader::parse(&header_bytes) {
            Ok(h) => h,
            Err(_) => continue,
        };
        if !header.matches_rom_version(fw_ver) {
            continue;
        }
        if !patch_num_set {
            ops.ioctl_int(fd, WMT_IOCTL_SET_PATCH_NUM, header.patch_num as usize)?;
            patch_num_set = true;
            let ver = header.date_time_str();
            set_property_if_changed(ops, PROP_PATCH_VERSION, &ver);
        }
        let info = header.to_patch_info(&name)?;
        let raw_info = info.to_bytes();
        ops.ioctl_write_bytes(fd, WMT_IOCTL_SET_PATCH_INFO, &raw_info)?;
        installed += 1;
    }

    if installed == 0 {
        return Err(WmtError::PatchNotFound);
    }
    Ok(())
}

fn handle_update_patch_version<O: WmtOps>(ops: &mut O, fd: Fd) -> Result<(), WmtError> {
    let count = ops.ioctl_int(fd, WMT_IOCTL_GET_VENDOR_PATCH_NUM, 0)?;
    if count <= 0 {
        return Ok(());
    }
    for id in 0..count {
        let mut active_buf = WmtVendorPatch::new_query(id).to_bytes();
        let queried = if ops
            .ioctl_rw_bytes(fd, WMT_IOCTL_GET_ACTIVE_PATCH_VERSION, &mut active_buf)
            .is_ok()
        {
            WmtVendorPatch::from_bytes(&active_buf)
        } else {
            let mut vendor_buf = WmtVendorPatch::new_query(id).to_bytes();
            if ops
                .ioctl_rw_bytes(fd, WMT_IOCTL_GET_VENDOR_PATCH_VERSION, &mut vendor_buf)
                .is_ok()
            {
                WmtVendorPatch::from_bytes(&vendor_buf)
            } else {
                None
            }
        };

        if let Some(patch) = queried {
            let ver = patch.version_str();
            if ver.is_empty() {
                continue;
            }
            let file_name = patch.file_name_str();
            if file_name.contains("ram_bt") {
                sync_bt_fw_version(ops, ver);
            } else if patch.id_or_type == WMT_PATCH_TYPE_WIFI || file_name.contains("ram_wifi") {
                set_property_if_changed(ops, PROP_WIFI_FW_VER, ver);
            } else if patch.id_or_type == WMT_PATCH_TYPE_ROM
                || patch.id_or_type == WMT_PATCH_TYPE_RAM
                || file_name.contains("ram_mcu")
            {
                set_property_if_changed(ops, PROP_PATCH_VERSION, ver);
            }
        }
    }
    Ok(())
}

fn set_property_if_changed<O: WmtOps>(ops: &mut O, key: &str, value: &str) {
    if value.is_empty() {
        return;
    }
    if ops.get_property(key).as_deref() == Some(value) {
        return;
    }
    if let Err(err) = ops.set_property(key, value) {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("failed to set {key}={value}: {err}"),
        );
    }
}

fn read_cmd_retry<O: WmtOps>(
    ops: &mut O,
    fd: Fd,
    buf: &mut [u8],
    stats: &mut LauncherStats,
) -> Result<usize, WmtError> {
    for _ in 0..MAX_EINTR_RETRIES {
        match ops.read_cmd(fd, buf) {
            Ok(n) => return Ok(n),
            Err(err) if err.is_eintr() => {
                stats.eintr_retries += 1;
                if ops.should_stop() {
                    return Ok(0);
                }
            }
            Err(err) => return Err(err),
        }
    }
    Err(WmtError::io("read", 4))
}

fn write_resp_retry<O: WmtOps>(
    ops: &mut O,
    fd: Fd,
    data: &[u8],
    stats: &mut LauncherStats,
) -> Result<usize, WmtError> {
    for _ in 0..MAX_EINTR_RETRIES {
        match ops.write_resp(fd, data) {
            Ok(n) => return Ok(n),
            Err(err) if err.is_eintr() => {
                stats.eintr_retries += 1;
            }
            Err(err) => return Err(err),
        }
    }
    Err(WmtError::io("write", 4))
}

fn normalize_dir(path: &str) -> String {
    if path.is_empty() {
        return DEFAULT_FIRMWARE_DIR.to_string();
    }
    if path.ends_with('/') {
        path.to_string()
    } else {
        format!("{path}/")
    }
}

fn join_dir_file(dir: &str, file: &str) -> String {
    if dir.ends_with('/') {
        format!("{dir}{file}")
    } else {
        format!("{dir}/{file}")
    }
}

fn parse_u32_arg(flag: &str, value: &str) -> Result<u32, WmtError> {
    value
        .parse::<u32>()
        .map_err(|_| WmtError::InvalidArgument(format!("invalid numeric value for {flag}: {value}")))
}
