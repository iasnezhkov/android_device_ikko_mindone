// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::mem::{align_of, offset_of, size_of};

pub const DEV_WMT_DETECT: &str = "/dev/wmtdetect";
pub const DEV_STP_WMT: &str = "/dev/stpwmt";
pub const PROC_WMT_DBG: &str = "/proc/driver/wmt_dbg";
pub const PROC_WMT_AEE: &str = "/proc/driver/wmt_aee";
pub const DEFAULT_FIRMWARE_DIR: &str = "/vendor/firmware/";
pub const DEFAULT_WMT_CFG_NAME: &str = "WMT_SOC.cfg";

pub const SHELL_UID: u32 = 2000;
pub const SYSTEM_GID: u32 = 1000;

pub const PROP_DRIVER_READY: &str = "vendor.connsys.driver.ready";
pub const PROP_CHIP_ID: &str = "persist.vendor.connsys.chipid";
pub const PROP_ADIE_CHIP_ID: &str = "vendor.connsys.adie.chipid";
pub const PROP_FORMETA_READY: &str = "vendor.connsys.formeta.ready";
pub const PROP_PATCH_VERSION: &str = "persist.vendor.connsys.patch.version";
pub const PROP_WIFI_FW_VER: &str = "persist.vendor.connsys.wifi_fw_ver";
pub const PROP_BT_FW_VER: &str = "vendor.connsys.bt_fw_ver";
pub const PROP_PERSIST_BT_FW_VER: &str = "persist.vendor.connsys.bt_fw_ver";
pub const PROP_FWLOG_STATUS: &str = "persist.vendor.connsys.fwlog.status";
pub const PROP_DYNAMIC_DUMP: &str = "persist.vendor.connsys.dynamic.dump";

pub const CHIP_ID_MT6789: u32 = 0x6789;
pub const ADIE_MT6631: u32 = 0x6631;
pub const ADIE_MT6635: u32 = 0x6635;

pub const WMT_DETECT_IOC_MAGIC: u8 = b'w';
pub const WMT_IOC_MAGIC: u8 = 0xa0;

const IOC_WRITE: u32 = 1;
const IOC_READ: u32 = 2;

const fn ioc(dir: u32, magic: u8, nr: u8, size: usize) -> u32 {
    (dir << 30) | ((size as u32) << 16) | ((magic as u32) << 8) | (nr as u32)
}

const fn ior(magic: u8, nr: u8, size: usize) -> u32 {
    ioc(IOC_READ, magic, nr, size)
}

const fn iow(magic: u8, nr: u8, size: usize) -> u32 {
    ioc(IOC_WRITE, magic, nr, size)
}

const fn iowr(magic: u8, nr: u8, size: usize) -> u32 {
    ioc(IOC_READ | IOC_WRITE, magic, nr, size)
}

pub const COMBO_IOCTL_GET_CHIP_ID: u32 = ior(WMT_DETECT_IOC_MAGIC, 0, size_of::<i32>());
pub const COMBO_IOCTL_SET_CHIP_ID: u32 = iow(WMT_DETECT_IOC_MAGIC, 1, size_of::<i32>());
pub const COMBO_IOCTL_EXT_CHIP_DETECT: u32 = ior(WMT_DETECT_IOC_MAGIC, 2, size_of::<i32>());
pub const COMBO_IOCTL_GET_SOC_CHIP_ID: u32 = ior(WMT_DETECT_IOC_MAGIC, 3, size_of::<i32>());
pub const COMBO_IOCTL_DO_MODULE_INIT: u32 = ior(WMT_DETECT_IOC_MAGIC, 4, size_of::<i32>());
pub const COMBO_IOCTL_MODULE_CLEANUP: u32 = ior(WMT_DETECT_IOC_MAGIC, 5, size_of::<i32>());
pub const COMBO_IOCTL_EXT_CHIP_PWR_ON: u32 = ior(WMT_DETECT_IOC_MAGIC, 6, size_of::<i32>());
pub const COMBO_IOCTL_EXT_CHIP_PWR_OFF: u32 = ior(WMT_DETECT_IOC_MAGIC, 7, size_of::<i32>());
pub const COMBO_IOCTL_DO_SDIO_AUDOK: u32 = ior(WMT_DETECT_IOC_MAGIC, 8, size_of::<i32>());
pub const COMBO_IOCTL_GET_ADIE_CHIP_ID: u32 = ior(WMT_DETECT_IOC_MAGIC, 9, size_of::<i32>());
pub const COMBO_IOCTL_CONNSYS_SOC_HW_INIT: u32 = ior(WMT_DETECT_IOC_MAGIC, 10, size_of::<i32>());

pub const WMT_IOCTL_SET_PATCH_NAME: u32 = iow(WMT_IOC_MAGIC, 4, 8);
pub const WMT_IOCTL_SET_STP_MODE: u32 = iow(WMT_IOC_MAGIC, 5, size_of::<i32>());
pub const WMT_IOCTL_FUNC_ONOFF_CTRL: u32 = iow(WMT_IOC_MAGIC, 6, size_of::<i32>());
pub const WMT_IOCTL_LPBK_POWER_CTRL: u32 = iow(WMT_IOC_MAGIC, 7, size_of::<i32>());
pub const WMT_IOCTL_GET_CHIP_INFO: u32 = ior(WMT_IOC_MAGIC, 12, size_of::<i32>());
pub const WMT_IOCTL_SET_LAUNCHER_KILL: u32 = iow(WMT_IOC_MAGIC, 13, size_of::<i32>());
pub const WMT_IOCTL_SET_PATCH_NUM: u32 = iow(WMT_IOC_MAGIC, 14, size_of::<i32>());
pub const WMT_IOCTL_SET_PATCH_INFO: u32 = iow(WMT_IOC_MAGIC, 15, 8);
pub const WMT_IOCTL_PORT_NAME: u32 = iowr(WMT_IOC_MAGIC, 20, 8);
pub const WMT_IOCTL_WMT_CFG_NAME: u32 = iowr(WMT_IOC_MAGIC, 21, 8);
pub const WMT_IOCTL_WMT_QUERY_CHIPID: u32 = ior(WMT_IOC_MAGIC, 22, size_of::<i32>());
pub const WMT_IOCTL_WMT_TELL_CHIPID: u32 = iow(WMT_IOC_MAGIC, 23, size_of::<i32>());
pub const WMT_IOCTL_FW_DBGLOG_CTRL: u32 = ior(WMT_IOC_MAGIC, 29, size_of::<i32>());
pub const WMT_IOCTL_DYNAMIC_DUMP_CTRL: u32 = ior(WMT_IOC_MAGIC, 30, 8);
pub const WMT_IOCTL_SET_ROM_PATCH_INFO: u32 = iow(WMT_IOC_MAGIC, 31, 8);
pub const WMT_IOCTL_GET_VENDOR_PATCH_NUM: u32 = iow(WMT_IOC_MAGIC, 35, size_of::<i32>());
pub const WMT_IOCTL_GET_VENDOR_PATCH_VERSION: u32 = ior(WMT_IOC_MAGIC, 36, 8);
pub const WMT_IOCTL_GET_CHECK_PATCH_STATUS: u32 = ior(WMT_IOC_MAGIC, 38, size_of::<i32>());
pub const WMT_IOCTL_SET_CHECK_PATCH_STATUS: u32 = iow(WMT_IOC_MAGIC, 39, size_of::<i32>());
pub const WMT_IOCTL_SET_ACTIVE_PATCH_VERSION: u32 = ior(WMT_IOC_MAGIC, 40, 8);
pub const WMT_IOCTL_GET_ACTIVE_PATCH_VERSION: u32 = ior(WMT_IOC_MAGIC, 41, 8);

pub const STP_UART_FULL: u32 = 1;
pub const STP_UART_MAND: u32 = 2;
pub const STP_BTIF_FULL: u32 = 3;
pub const STP_SDIO: u32 = 4;

pub const WMT_FM_INVALID: u32 = 0;
pub const WMT_FM_I2C: u32 = 1;
pub const WMT_FM_COMM: u32 = 2;

pub const fn encode_stp_mode(stp_mode: u32, fm_mode: u32, baud_code: u32) -> u32 {
    ((baud_code & 0x00ff_ffff) << 8) | ((fm_mode & 0x0f) << 4) | (stp_mode & 0x0f)
}

pub const DEFAULT_SOC_STP_MODE_ARG: u32 = encode_stp_mode(STP_BTIF_FULL, WMT_FM_COMM, 0);

pub const CHIP_INFO_CHIPID: usize = 0;
pub const CHIP_INFO_HWVER: usize = 1;
pub const CHIP_INFO_FWVER: usize = 2;
pub const CHIP_INFO_IPVER: usize = 3;
pub const CHIP_INFO_TYPE: usize = 4;

pub const WMT_CHIP_TYPE_COMBO: i32 = 0;
pub const WMT_CHIP_TYPE_SOC: i32 = 1;

pub const WMTDRV_TYPE_BT: u32 = 0;
pub const WMTDRV_TYPE_FM: u32 = 1;
pub const WMTDRV_TYPE_GPS: u32 = 2;
pub const WMTDRV_TYPE_WIFI: u32 = 3;
pub const WMTDRV_TYPE_WMT: u32 = 4;
pub const WMTDRV_TYPE_ANT: u32 = 5;

pub const WMT_PATCH_TYPE_ROM: i32 = 0;
pub const WMT_PATCH_TYPE_RAM: i32 = 1;
pub const WMT_PATCH_TYPE_WIFI: i32 = 2;

pub const MAX_PATCH_NUM: u32 = 10;
pub const PATCH_NAME_LEN: usize = 256;
pub const DYNAMIC_DUMP_BUF_LEN: usize = 110;
pub const VENDOR_PATCH_NAME_LEN: usize = 51;
pub const VENDOR_PATCH_VER_LEN: usize = 15;

pub const KNOWN_VALID_CHIP_IDS: &[u32] = &[
    0x0279, 0x0321, 0x0326, 0x0335, 0x0337, 0x0507, 0x0551, 0x0690, 0x0713, 0x0788, 0x6571,
    0x6572, 0x6580, 0x6582, 0x6592, 0x6620, 0x6628, 0x6630, 0x6632, 0x6735, 0x6739, 0x6752,
    0x6755, 0x6757, 0x6758, 0x6759, 0x6761, 0x6763, 0x6765, 0x6768, 0x6771, 0x6775, 0x6779,
    0x6781, 0x6785, 0x6789, 0x6797, 0x6833, 0x6853, 0x6855, 0x6873, 0x8127, 0x8163, 0x8167,
    0x8168,
];

pub fn is_valid_chip_id(chip_id: u32) -> bool {
    KNOWN_VALID_CHIP_IDS.contains(&chip_id)
}

pub fn is_combo_chip_id(chip_id: u32) -> bool {
    matches!(chip_id, 0x6620 | 0x6628 | 0x6630 | 0x6632)
}

pub fn normalize_loader_chip_id(chip_id: u32) -> u32 {
    match chip_id {
        0x0279 => 0x6797,
        0x0321 | 0x0335 | 0x0337 => 0x6735,
        0x0326 => 0x6755,
        0x0507 => 0x6759,
        0x0551 => 0x6757,
        0x0690 => 0x6763,
        0x0713 => 0x6775,
        0x0788 => 0x6771,
        other => other,
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WmtRomPatchInfo {
    pub patch_type: u32,
    pub address: [u8; 4],
    pub patch_name: [u8; PATCH_NAME_LEN],
}

impl WmtRomPatchInfo {
    pub fn to_bytes(&self) -> [u8; size_of::<Self>()] {
        let mut out = [0u8; size_of::<Self>()];
        out[0..4].copy_from_slice(&self.patch_type.to_ne_bytes());
        out[4..8].copy_from_slice(&self.address);
        out[8..264].copy_from_slice(&self.patch_name);
        out
    }

    pub fn from_bytes(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < size_of::<Self>() {
            return None;
        }
        let patch_type = u32::from_ne_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
        let address = [bytes[4], bytes[5], bytes[6], bytes[7]];
        let mut patch_name = [0u8; PATCH_NAME_LEN];
        patch_name.copy_from_slice(&bytes[8..264]);
        Some(Self {
            patch_type,
            address,
            patch_name,
        })
    }

    pub fn patch_name_str(&self) -> &str {
        c_bytes_to_str(&self.patch_name)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WmtPatchInfo {
    pub download_seq: u32,
    pub address: [u8; 4],
    pub patch_name: [u8; PATCH_NAME_LEN],
}

impl WmtPatchInfo {
    pub fn to_bytes(&self) -> [u8; size_of::<Self>()] {
        let mut out = [0u8; size_of::<Self>()];
        out[0..4].copy_from_slice(&self.download_seq.to_ne_bytes());
        out[4..8].copy_from_slice(&self.address);
        out[8..264].copy_from_slice(&self.patch_name);
        out
    }

    pub fn from_bytes(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < size_of::<Self>() {
            return None;
        }
        let download_seq = u32::from_ne_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
        let address = [bytes[4], bytes[5], bytes[6], bytes[7]];
        let mut patch_name = [0u8; PATCH_NAME_LEN];
        patch_name.copy_from_slice(&bytes[8..264]);
        Some(Self {
            download_seq,
            address,
            patch_name,
        })
    }

    pub fn patch_name_str(&self) -> &str {
        c_bytes_to_str(&self.patch_name)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WmtVendorPatch {
    pub id_or_type: i32,
    pub file_name: [u8; VENDOR_PATCH_NAME_LEN],
    pub version: [u8; VENDOR_PATCH_VER_LEN],
}

impl WmtVendorPatch {
    pub fn new_query(id: i32) -> Self {
        Self {
            id_or_type: id,
            file_name: [0u8; VENDOR_PATCH_NAME_LEN],
            version: [0u8; VENDOR_PATCH_VER_LEN],
        }
    }

    pub fn to_bytes(&self) -> [u8; size_of::<Self>()] {
        let mut out = [0u8; size_of::<Self>()];
        out[0..4].copy_from_slice(&self.id_or_type.to_ne_bytes());
        out[4..55].copy_from_slice(&self.file_name);
        out[55..70].copy_from_slice(&self.version);
        out
    }

    pub fn from_bytes(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < size_of::<Self>() {
            return None;
        }
        let id_or_type = i32::from_ne_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
        let mut file_name = [0u8; VENDOR_PATCH_NAME_LEN];
        file_name.copy_from_slice(&bytes[4..55]);
        let mut version = [0u8; VENDOR_PATCH_VER_LEN];
        version.copy_from_slice(&bytes[55..70]);
        Some(Self {
            id_or_type,
            file_name,
            version,
        })
    }

    pub fn file_name_str(&self) -> &str {
        c_bytes_to_str(&self.file_name)
    }

    pub fn version_str(&self) -> &str {
        c_bytes_to_str(&self.version)
    }
}

pub fn encode_c_buf<const N: usize>(s: &str) -> [u8; N] {
    let mut out = [0u8; N];
    if N == 0 {
        return out;
    }
    let max_len = N - 1;
    let raw = s.as_bytes();
    let copy_len = raw.len().min(max_len);
    out[..copy_len].copy_from_slice(&raw[..copy_len]);
    out
}

pub fn c_bytes_to_str(buf: &[u8]) -> &str {
    let end = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    core::str::from_utf8(&buf[..end]).unwrap_or("")
}

const _: () = {
    assert!(COMBO_IOCTL_GET_CHIP_ID == 0x8004_7700);
    assert!(COMBO_IOCTL_SET_CHIP_ID == 0x4004_7701);
    assert!(COMBO_IOCTL_EXT_CHIP_DETECT == 0x8004_7702);
    assert!(COMBO_IOCTL_GET_SOC_CHIP_ID == 0x8004_7703);
    assert!(COMBO_IOCTL_DO_MODULE_INIT == 0x8004_7704);
    assert!(COMBO_IOCTL_MODULE_CLEANUP == 0x8004_7705);
    assert!(COMBO_IOCTL_EXT_CHIP_PWR_ON == 0x8004_7706);
    assert!(COMBO_IOCTL_EXT_CHIP_PWR_OFF == 0x8004_7707);
    assert!(COMBO_IOCTL_DO_SDIO_AUDOK == 0x8004_7708);
    assert!(COMBO_IOCTL_GET_ADIE_CHIP_ID == 0x8004_7709);
    assert!(COMBO_IOCTL_CONNSYS_SOC_HW_INIT == 0x8004_770a);

    assert!(WMT_IOCTL_SET_PATCH_NAME == 0x4008_a004);
    assert!(WMT_IOCTL_SET_STP_MODE == 0x4004_a005);
    assert!(WMT_IOCTL_FUNC_ONOFF_CTRL == 0x4004_a006);
    assert!(WMT_IOCTL_LPBK_POWER_CTRL == 0x4004_a007);
    assert!(WMT_IOCTL_GET_CHIP_INFO == 0x8004_a00c);
    assert!(WMT_IOCTL_SET_LAUNCHER_KILL == 0x4004_a00d);
    assert!(WMT_IOCTL_SET_PATCH_NUM == 0x4004_a00e);
    assert!(WMT_IOCTL_SET_PATCH_INFO == 0x4008_a00f);
    assert!(WMT_IOCTL_PORT_NAME == 0xc008_a014);
    assert!(WMT_IOCTL_WMT_CFG_NAME == 0xc008_a015);
    assert!(WMT_IOCTL_WMT_QUERY_CHIPID == 0x8004_a016);
    assert!(WMT_IOCTL_WMT_TELL_CHIPID == 0x4004_a017);
    assert!(WMT_IOCTL_FW_DBGLOG_CTRL == 0x8004_a01d);
    assert!(WMT_IOCTL_DYNAMIC_DUMP_CTRL == 0x8008_a01e);
    assert!(WMT_IOCTL_SET_ROM_PATCH_INFO == 0x4008_a01f);
    assert!(WMT_IOCTL_GET_VENDOR_PATCH_NUM == 0x4004_a023);
    assert!(WMT_IOCTL_GET_VENDOR_PATCH_VERSION == 0x8008_a024);
    assert!(WMT_IOCTL_GET_CHECK_PATCH_STATUS == 0x8004_a026);
    assert!(WMT_IOCTL_SET_CHECK_PATCH_STATUS == 0x4004_a027);
    assert!(WMT_IOCTL_SET_ACTIVE_PATCH_VERSION == 0x8008_a028);
    assert!(WMT_IOCTL_GET_ACTIVE_PATCH_VERSION == 0x8008_a029);

    assert!(DEFAULT_SOC_STP_MODE_ARG == 0x23);

    assert!(size_of::<WmtRomPatchInfo>() == 264);
    assert!(align_of::<WmtRomPatchInfo>() == 4);
    assert!(offset_of!(WmtRomPatchInfo, patch_type) == 0);
    assert!(offset_of!(WmtRomPatchInfo, address) == 4);
    assert!(offset_of!(WmtRomPatchInfo, patch_name) == 8);

    assert!(size_of::<WmtPatchInfo>() == 264);
    assert!(align_of::<WmtPatchInfo>() == 4);
    assert!(offset_of!(WmtPatchInfo, download_seq) == 0);
    assert!(offset_of!(WmtPatchInfo, address) == 4);
    assert!(offset_of!(WmtPatchInfo, patch_name) == 8);

    assert!(size_of::<WmtVendorPatch>() == 72);
    assert!(align_of::<WmtVendorPatch>() == 4);
    assert!(offset_of!(WmtVendorPatch, id_or_type) == 0);
    assert!(offset_of!(WmtVendorPatch, file_name) == 4);
    assert!(offset_of!(WmtVendorPatch, version) == 55);
};
