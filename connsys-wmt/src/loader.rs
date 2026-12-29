// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::ops::{Fd, LogLevel, WmtError, WmtOps};
use crate::patch::parse_hex_u32;
use crate::protocol::{
    is_valid_chip_id, normalize_loader_chip_id, COMBO_IOCTL_CONNSYS_SOC_HW_INIT,
    COMBO_IOCTL_DO_MODULE_INIT, COMBO_IOCTL_GET_ADIE_CHIP_ID, COMBO_IOCTL_GET_SOC_CHIP_ID,
    COMBO_IOCTL_MODULE_CLEANUP, COMBO_IOCTL_SET_CHIP_ID, DEV_WMT_DETECT, PROC_WMT_AEE,
    PROC_WMT_DBG, PROP_ADIE_CHIP_ID, PROP_CHIP_ID, PROP_DRIVER_READY, SHELL_UID, SYSTEM_GID,
};

const TAG: &str = "wmt_loader";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LoaderConfig {
    pub detect_dev: String,
    pub max_open_retries: u32,
    pub open_retry_delay_ms: u64,
    pub max_detect_retries: u32,
    pub detect_retry_delay_ms: u64,
    pub chown_paths: Vec<String>,
    pub dbg_uid: u32,
    pub dbg_gid: u32,
}

impl Default for LoaderConfig {
    fn default() -> Self {
        Self {
            detect_dev: DEV_WMT_DETECT.to_string(),
            max_open_retries: 200,
            open_retry_delay_ms: 200,
            max_detect_retries: 20,
            detect_retry_delay_ms: 200,
            chown_paths: vec![PROC_WMT_DBG.to_string(), PROC_WMT_AEE.to_string()],
            dbg_uid: SHELL_UID,
            dbg_gid: SYSTEM_GID,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LoaderOutcome {
    AlreadyReady,
    Initialized {
        chip_id: u32,
        adie_chip_id: u32,
        chip_id_from_property: bool,
    },
}

pub fn run_loader<O: WmtOps>(ops: &mut O, cfg: &LoaderConfig) -> Result<LoaderOutcome, WmtError> {
    if ops.get_property(PROP_DRIVER_READY).as_deref() == Some("yes") {
        ops.log(LogLevel::Info, TAG, "WMT driver has been ready");
        return Ok(LoaderOutcome::AlreadyReady);
    }

    let fd = open_detect_with_retry(ops, cfg)?;
    let init_result = run_detect_sequence(ops, cfg, fd);
    ops.close(fd);

    let outcome = init_result?;

    for path in &cfg.chown_paths {
        if let Err(err) = ops.chown_path(path, cfg.dbg_uid, cfg.dbg_gid) {
            ops.log(
                LogLevel::Warn,
                TAG,
                &format!("chown {path} ({}:{}) failed: {err}", cfg.dbg_uid, cfg.dbg_gid),
            );
        }
    }

    ops.set_property(PROP_DRIVER_READY, "yes")?;
    ops.log(LogLevel::Info, TAG, "connsys driver ready");
    Ok(outcome)
}

fn open_detect_with_retry<O: WmtOps>(ops: &mut O, cfg: &LoaderConfig) -> Result<Fd, WmtError> {
    let attempts = cfg.max_open_retries.max(1);
    let mut last_err = WmtError::io("open", 2);
    for attempt in 0..attempts {
        match ops.open_rw(&cfg.detect_dev) {
            Ok(fd) => return Ok(fd),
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
        &format!("failed to open {}: {last_err}", cfg.detect_dev),
    );
    Err(last_err)
}

fn run_detect_sequence<O: WmtOps>(
    ops: &mut O,
    cfg: &LoaderConfig,
    fd: Fd,
) -> Result<LoaderOutcome, WmtError> {
    let hw_ret = ops.ioctl_int(fd, COMBO_IOCTL_CONNSYS_SOC_HW_INIT, 0)?;
    if hw_ret != 0 {
        ops.log(
            LogLevel::Error,
            TAG,
            &format!("CONNSYS_SOC_HW_INIT returned {hw_ret}"),
        );
        return Err(WmtError::io("COMBO_IOCTL_CONNSYS_SOC_HW_INIT", hw_ret));
    }

    let (chip_id, chip_id_from_property) = resolve_chip_id(ops, cfg, fd)?;
    ops.ioctl_int(fd, COMBO_IOCTL_SET_CHIP_ID, chip_id as usize)?;

    let module_chip_id = normalize_loader_chip_id(chip_id);
    let cleanup_ret = ops.ioctl_int(fd, COMBO_IOCTL_MODULE_CLEANUP, module_chip_id as usize)?;
    if cleanup_ret != 0 {
        ops.log(
            LogLevel::Error,
            TAG,
            &format!("COMBO_IOCTL_MODULE_CLEANUP returned {cleanup_ret}"),
        );
        return Err(WmtError::io("COMBO_IOCTL_MODULE_CLEANUP", cleanup_ret));
    }

    let init_ret = ops.ioctl_int(fd, COMBO_IOCTL_DO_MODULE_INIT, module_chip_id as usize)?;
    if init_ret != 0 {
        ops.log(
            LogLevel::Error,
            TAG,
            &format!("COMBO_IOCTL_DO_MODULE_INIT returned {init_ret}"),
        );
        return Err(WmtError::io("COMBO_IOCTL_DO_MODULE_INIT", init_ret));
    }

    let adie_raw = ops.ioctl_int(fd, COMBO_IOCTL_GET_ADIE_CHIP_ID, 0)?;
    if adie_raw <= 0 {
        ops.log(
            LogLevel::Error,
            TAG,
            &format!("invalid A-die chip id: {adie_raw}"),
        );
        return Err(WmtError::InvalidAdieId(adie_raw));
    }
    let adie_chip_id = adie_raw as u32;
    let adie_str = format!("0x{adie_chip_id:04x}");
    if let Err(err) = ops.set_property(PROP_ADIE_CHIP_ID, &adie_str) {
        ops.log(
            LogLevel::Warn,
            TAG,
            &format!("failed to set {PROP_ADIE_CHIP_ID}={adie_str}: {err}"),
        );
    }
    ops.log(
        LogLevel::Info,
        TAG,
        &format!("chipid=0x{chip_id:04x} adie={adie_str}"),
    );

    Ok(LoaderOutcome::Initialized {
        chip_id,
        adie_chip_id,
        chip_id_from_property,
    })
}

fn resolve_chip_id<O: WmtOps>(
    ops: &mut O,
    cfg: &LoaderConfig,
    fd: Fd,
) -> Result<(u32, bool), WmtError> {
    if let Some(prop) = ops.get_property(PROP_CHIP_ID) {
        if let Some(id) = parse_hex_u32(&prop) {
            if is_valid_chip_id(id) {
                ops.log(
                    LogLevel::Info,
                    TAG,
                    &format!("using persisted chipid 0x{id:04x}"),
                );
                return Ok((id, true));
            }
        }
    }

    let attempts = cfg.max_detect_retries.max(1);
    let mut last_raw = -1;
    for attempt in 0..attempts {
        match ops.ioctl_int(fd, COMBO_IOCTL_GET_SOC_CHIP_ID, 0) {
            Ok(raw) if raw > 0 && is_valid_chip_id(raw as u32) => {
                let chip_id = raw as u32;
                let chip_str = format!("0x{chip_id:04x}");
                if let Err(err) = ops.set_property(PROP_CHIP_ID, &chip_str) {
                    ops.log(
                        LogLevel::Warn,
                        TAG,
                        &format!("failed to persist {PROP_CHIP_ID}={chip_str}: {err}"),
                    );
                }
                return Ok((chip_id, false));
            }
            Ok(raw) => {
                last_raw = raw;
            }
            Err(err) => {
                ops.log(
                    LogLevel::Warn,
                    TAG,
                    &format!("GET_SOC_CHIP_ID attempt {} failed: {err}", attempt + 1),
                );
                if attempt + 1 >= attempts {
                    return Err(err);
                }
            }
        }
        if attempt + 1 < attempts {
            ops.sleep_ms(cfg.detect_retry_delay_ms);
        }
    }

    Err(WmtError::InvalidChipId(last_raw))
}
