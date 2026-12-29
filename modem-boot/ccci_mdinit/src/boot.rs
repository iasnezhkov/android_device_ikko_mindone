// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::ioctl::{
    CcbCtrlInfo, CcciCcbConfig, CCCI_MDINIT_COMM, MD_BOOT_DATA_LEN, MD_CFG_DUMP_FLAG,
    MD_CFG_MDLOG_MODE, MD_CFG_RAT_CHK_FLAG, MD_CFG_RAT_STR0, MD_CFG_RAT_STR5, MD_CFG_SBP_CODE,
    MD_CFG_SBP_SUB_ID, MD_CFG_WM_IDX, MD_DBG_DUMP_INVALID, MD_IMG_EXIST_LEN, MD_STATE_EXCEPTION,
    MD_STATE_READY,
};
use crate::sysenv_ro::ReadOnlySysenv;
use std::collections::BTreeSet;
use std::time::Duration;

pub const PROP_NVRAM_RESTORE: &str = "vendor.service.nvram_restore";
pub const PROP_USP_SBP_CODE: &str = "persist.vendor.mtk_usp_md_sbp_code";
pub const PROP_PRJ_SBP_CODE: &str = "ro.vendor.mtk_md_sbp_custom_value";
pub const PROP_SBP_SUB_ID: &str = "persist.vendor.operator.subid";
pub const PROP_MD_SBP_OUT: &str = "vendor.mtk.md.sbp";
pub const PROP_RAT_CONFIG: &str = "ro.vendor.mtk_protocol1_rat_config";
pub const PROP_DBG_DUMP: &str = "persist.vendor.ccci.md1.dbg_dump";
pub const PROP_BUILD_TYPE: &str = "ro.build.type";
pub const PROP_MIPC_SUPPORT: &str = "ro.vendor.mtk_mipc_support";
pub const PROP_CTL_START: &str = "ctl.start";
pub const SERVICE_GSM0710MUXD: &str = "vendor.gsm0710muxd";
pub const MD_SBP_NVRAM_PATH: &str = "/mnt/vendor/nvdata/APCFG/APRDCL/MD_SBP";

pub const FIRMWARE_IMG_SUFFIXES: [&str; 6] = ["2g", "3g", "wg", "tg", "lwg", "ltg"];

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct BootConfig {
    pub md_id: u32,
    pub nvram_wait_retries: usize,
    pub nvram_poll_interval: Duration,
    pub ready_wait_retries: usize,
    pub ready_poll_interval: Duration,
}

impl Default for BootConfig {
    fn default() -> Self {
        Self {
            md_id: 0,
            nvram_wait_retries: 100,
            nvram_poll_interval: Duration::from_millis(100),
            ready_wait_retries: 300,
            ready_poll_interval: Duration::from_millis(100),
        }
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum BootError {
    SetCommFailed(i32),
    SetBootDataFailed(i32),
    StartMdFailed(i32),
    ModemException,
    ReadyTimeout { last_state: u32 },
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct BootReport {
    pub nvram_ready_waited: usize,
    pub sbp_code: u32,
    pub sbp_sub_id: u32,
    pub ccb_configs_found: usize,
    pub ccb_users_probed: usize,
    pub img_exist_count: usize,
    pub eng_build: bool,
    pub mux_started: bool,
    pub final_md_state: u32,
}

pub trait BootPlatform {
    fn set_process_name(&mut self, name: &str) -> Result<(), i32>;
    fn get_property(&self, key: &str) -> Option<String>;
    fn set_property(&mut self, key: &str, value: &str) -> bool;
    fn file_exists(&self, path: &str) -> bool;
    fn read_file_ro(&self, path: &str) -> Option<Vec<u8>>;
    fn boottime_secs(&self) -> u64;
    fn sleep(&mut self, duration: Duration);

    fn ccb_get_config_length(&mut self) -> Result<u32, i32>;
    fn ccb_get_config(&mut self, index: u32) -> Result<CcciCcbConfig, i32>;
    fn ccb_get_ctrl_info(&mut self, user_id: u32) -> Result<CcbCtrlInfo, i32>;

    fn ioctl_set_boot_data(&mut self, data: &[u32; MD_BOOT_DATA_LEN]) -> Result<(), i32>;
    fn ioctl_set_md_img_exist(&mut self, exist: &[u32; MD_IMG_EXIST_LEN]) -> Result<(), i32>;
    fn ioctl_ap_eng_build(&mut self, is_eng: u32) -> Result<(), i32>;
    fn ioctl_do_start_md(&mut self) -> Result<(), i32>;
    fn ioctl_do_stop_md(&mut self, flight_mode: u32) -> Result<(), i32>;
    fn ioctl_get_md_state(&mut self) -> Result<u32, i32>;
    fn ioctl_send_battery_info(&mut self) -> Result<(), i32>;
    fn ioctl_sim_lock_random_pattern(&mut self, pattern: u32) -> Result<(), i32>;
}

pub fn md_status_prop_key(md_id: u32) -> String {
    format!("vendor.mtk.md{}.status", md_id + 1)
}

pub fn md_starttime_prop_key(md_id: u32) -> String {
    format!("vendor.mtk.md{}.starttime", md_id + 1)
}

pub fn parse_u32_auto(raw: &str) -> Option<u32> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return None;
    }
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16).ok()
    } else {
        trimmed.parse::<u32>().ok()
    }
}

pub fn resolve_sbp_code<P: BootPlatform>(platform: &P, sysenv: &ReadOnlySysenv) -> u32 {
    if let Some(val) = platform
        .get_property(PROP_USP_SBP_CODE)
        .and_then(|s| parse_u32_auto(&s))
    {
        if val > 0 {
            return val;
        }
    }
    if let Some(val) = platform
        .get_property(PROP_PRJ_SBP_CODE)
        .and_then(|s| parse_u32_auto(&s))
    {
        if val > 0 {
            return val;
        }
    }
    if let Some(val) = sysenv
        .get("MD_SBP")
        .or_else(|| sysenv.get("md_sbp"))
        .and_then(parse_u32_auto)
    {
        if val > 0 {
            return val;
        }
    }
    if let Some(bytes) = platform.read_file_ro(MD_SBP_NVRAM_PATH) {
        if bytes.len() >= 4 {
            let val = u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
            if val > 0 && val != u32::MAX {
                return val;
            }
        }
    }
    0
}

pub fn build_boot_data(
    sbp_code: u32,
    sbp_sub_id: u32,
    dbg_dump: u32,
    rat_config: Option<&str>,
) -> [u32; MD_BOOT_DATA_LEN] {
    let mut data = [0u32; MD_BOOT_DATA_LEN];
    data[MD_CFG_MDLOG_MODE] = 0;
    data[MD_CFG_SBP_CODE] = sbp_code;
    data[MD_CFG_DUMP_FLAG] = dbg_dump;
    data[MD_CFG_SBP_SUB_ID] = sbp_sub_id;
    data[MD_CFG_RAT_CHK_FLAG] = 0;

    let mut rat_bytes = [0u8; (MD_CFG_RAT_STR5 - MD_CFG_RAT_STR0 + 1) * 4];
    if let Some(rat) = rat_config {
        let src = rat.as_bytes();
        let copy_len = src.len().min(rat_bytes.len().saturating_sub(1));
        rat_bytes[..copy_len].copy_from_slice(&src[..copy_len]);
    }
    for (idx, chunk) in rat_bytes.chunks_exact(4).enumerate() {
        data[MD_CFG_RAT_STR0 + idx] =
            u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
    }
    data[MD_CFG_WM_IDX] = 0;
    data
}

pub fn probe_img_exist<P: BootPlatform>(platform: &P, md_id: u32) -> ([u32; MD_IMG_EXIST_LEN], usize) {
    let mut table = [0u32; MD_IMG_EXIST_LEN];
    let mut count = 0usize;
    for (idx, suffix) in FIRMWARE_IMG_SUFFIXES.iter().enumerate() {
        let path = format!("/vendor/firmware/modem_{}_{}_n.img", md_id + 1, suffix);
        if platform.file_exists(&path) {
            table[count] = (idx as u32) + 1;
            count += 1;
        }
    }
    (table, count)
}

pub fn probe_ccb_ctrl<P: BootPlatform>(platform: &mut P) -> (usize, usize) {
    let Ok(raw_len) = platform.ccb_get_config_length() else {
        return (0, 0);
    };
    let config_len = (raw_len as usize).min(64);
    let mut seen_users = BTreeSet::new();
    let mut valid_configs = 0usize;
    for idx in 0..config_len {
        if let Ok(cfg) = platform.ccb_get_config(idx as u32) {
            valid_configs += 1;
            seen_users.insert(cfg.user_id);
        }
    }
    let mut probed_users = 0usize;
    for user_id in seen_users {
        if platform.ccb_get_ctrl_info(user_id).is_ok() {
            probed_users += 1;
        }
    }
    (valid_configs, probed_users)
}

pub fn wait_for_nvram_restore<P: BootPlatform>(
    platform: &mut P,
    max_retries: usize,
    poll_interval: Duration,
) -> (bool, usize) {
    for attempt in 0..max_retries {
        if let Some(val) = platform.get_property(PROP_NVRAM_RESTORE) {
            if val.eq_ignore_ascii_case("ready") || val == "1" {
                return (true, attempt);
            }
        }
        platform.sleep(poll_interval);
    }
    (false, max_retries)
}

pub fn execute_boot_sequence<P: BootPlatform>(
    platform: &mut P,
    sysenv: &ReadOnlySysenv,
    cfg: &BootConfig,
) -> Result<BootReport, BootError> {
    platform
        .set_process_name(CCCI_MDINIT_COMM)
        .map_err(BootError::SetCommFailed)?;

    let status_key = md_status_prop_key(cfg.md_id);
    platform.set_property(&status_key, "invalid");

    let (_nvram_ok, nvram_waited) =
        wait_for_nvram_restore(platform, cfg.nvram_wait_retries, cfg.nvram_poll_interval);

    let sbp_code = resolve_sbp_code(platform, sysenv);
    let sbp_sub_id = platform
        .get_property(PROP_SBP_SUB_ID)
        .and_then(|s| parse_u32_auto(&s))
        .unwrap_or(0);
    let dbg_dump = platform
        .get_property(PROP_DBG_DUMP)
        .and_then(|s| parse_u32_auto(&s))
        .unwrap_or(MD_DBG_DUMP_INVALID);
    let rat_cfg = platform.get_property(PROP_RAT_CONFIG);

    platform.set_property(PROP_MD_SBP_OUT, &sbp_code.to_string());

    let (ccb_configs_found, ccb_users_probed) = probe_ccb_ctrl(platform);

    let boot_data = build_boot_data(sbp_code, sbp_sub_id, dbg_dump, rat_cfg.as_deref());
    platform
        .ioctl_set_boot_data(&boot_data)
        .map_err(BootError::SetBootDataFailed)?;

    let (img_exist, img_exist_count) = probe_img_exist(platform, cfg.md_id);
    let _ = platform.ioctl_set_md_img_exist(&img_exist);

    let eng_build = platform
        .get_property(PROP_BUILD_TYPE)
        .map(|v| v == "eng")
        .unwrap_or(false);
    let _ = platform.ioctl_ap_eng_build(u32::from(eng_build));

    platform
        .ioctl_do_start_md()
        .map_err(BootError::StartMdFailed)?;

    let mut last_state = 0u32;
    for _ in 0..cfg.ready_wait_retries {
        if let Ok(state) = platform.ioctl_get_md_state() {
            last_state = state;
            if state == MD_STATE_READY {
                break;
            }
            if state == MD_STATE_EXCEPTION {
                platform.set_property(&status_key, "exception");
                return Err(BootError::ModemException);
            }
        }
        platform.sleep(cfg.ready_poll_interval);
    }

    if last_state != MD_STATE_READY {
        return Err(BootError::ReadyTimeout { last_state });
    }

    platform.set_property(&status_key, "ready");
    let starttime_key = md_starttime_prop_key(cfg.md_id);
    platform.set_property(&starttime_key, &platform.boottime_secs().to_string());

    let mipc_enabled = platform
        .get_property(PROP_MIPC_SUPPORT)
        .map(|v| v == "1")
        .unwrap_or(false);
    let mux_started = if !mipc_enabled {
        platform.set_property(PROP_CTL_START, SERVICE_GSM0710MUXD)
    } else {
        false
    };

    Ok(BootReport {
        nvram_ready_waited: nvram_waited,
        sbp_code,
        sbp_sub_id,
        ccb_configs_found,
        ccb_users_probed,
        img_exist_count,
        eng_build,
        mux_started,
        final_md_state: last_state,
    })
}

pub fn boot_or_attach_modem<P: BootPlatform>(
    platform: &mut P,
    sysenv: &ReadOnlySysenv,
    cfg: &BootConfig,
) -> Result<BootReport, BootError> {
    if matches!(platform.ioctl_get_md_state(), Ok(MD_STATE_READY)) {
        platform
            .set_process_name(CCCI_MDINIT_COMM)
            .map_err(BootError::SetCommFailed)?;
        let status_key = md_status_prop_key(cfg.md_id);
        platform.set_property(&status_key, "ready");
        let sbp_code = resolve_sbp_code(platform, sysenv);
        let sbp_sub_id = platform
            .get_property(PROP_SBP_SUB_ID)
            .and_then(|s| parse_u32_auto(&s))
            .unwrap_or(0);
        let mipc_enabled = platform
            .get_property(PROP_MIPC_SUPPORT)
            .map(|v| v == "1")
            .unwrap_or(false);
        let mux_started = if !mipc_enabled {
            platform.set_property(PROP_CTL_START, SERVICE_GSM0710MUXD)
        } else {
            false
        };
        return Ok(BootReport {
            nvram_ready_waited: 0,
            sbp_code,
            sbp_sub_id,
            ccb_configs_found: 0,
            ccb_users_probed: 0,
            img_exist_count: 0,
            eng_build: false,
            mux_started,
            final_md_state: MD_STATE_READY,
        });
    }
    execute_boot_sequence(platform, sysenv, cfg)
}

pub fn start_and_wait_md_ready<P: BootPlatform, F: FnMut() -> bool>(
    platform: &mut P,
    cfg: &BootConfig,
    mut should_stop: F,
) -> Result<(), i32> {
    platform.ioctl_do_start_md()?;
    let status_key = md_status_prop_key(cfg.md_id);
    for _ in 0..cfg.ready_wait_retries {
        if should_stop() {
            return Err(libc::EINTR);
        }
        if let Ok(state) = platform.ioctl_get_md_state() {
            if state == MD_STATE_READY {
                platform.set_property(&status_key, "ready");
                let starttime_key = md_starttime_prop_key(cfg.md_id);
                platform.set_property(&starttime_key, &platform.boottime_secs().to_string());
                return Ok(());
            }
            if state == MD_STATE_EXCEPTION {
                platform.set_property(&status_key, "exception");
                return Err(libc::EIO);
            }
        }
        platform.sleep(cfg.ready_poll_interval);
    }
    Err(libc::ETIMEDOUT)
}
