// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub const CCCI_MDINIT_COMM: &str = "ccci_mdinit";

pub const CCCI_DEV_MONITOR: &str = "/dev/ccci_monitor";
pub const CCCI_DEV_IOCTL0: &str = "/dev/ccci_ioctl0";
pub const CCCI_DEV_FS: &str = "/dev/ccci_fs";
pub const CCCI_DEV_IPC_5: &str = "/dev/ccci_ipc_5";
pub const CCCI_DEV_CCB_CTRL: &str = "/dev/ccci_ccb_ctrl";
pub const OTP_LEGACY_DEV: &str = "/dev/otp";
pub const OTP_BLOCK_DEV: &str = "/dev/block/by-name/otp";

pub const CCCI_MAGIC_NUM: u32 = 0xFFFF_FFFF;
pub const CCCI_MONITOR_CH_ID: u32 = 0xF000_0000;
pub const CCCI_FS_RX_CH: u16 = 14;
pub const CCCI_FS_TX_CH: u16 = 15;

pub const CCCI_IOC_MD_RESET: u32 = 0x0000_4300;
pub const CCCI_IOC_GET_MD_STATE: u32 = 0x8004_4301;
pub const CCCI_IOC_FORCE_MD_ASSERT: u32 = 0x0000_4304;
pub const CCCI_IOC_DO_MD_RST: u32 = 0x0000_4306;
pub const CCCI_IOC_SEND_RUNTIME_DATA: u32 = 0x0000_4307;
pub const CCCI_IOC_GET_MD_INFO: u32 = 0x8004_4308;
pub const CCCI_IOC_GET_MD_EX_TYPE: u32 = 0x8004_4309;
pub const CCCI_IOC_SEND_STOP_MD_REQUEST: u32 = 0x0000_430A;
pub const CCCI_IOC_SEND_START_MD_REQUEST: u32 = 0x0000_430B;
pub const CCCI_IOC_DO_STOP_MD: u32 = 0x0000_430C;
pub const CCCI_IOC_DO_START_MD: u32 = 0x0000_430D;
pub const CCCI_IOC_ENTER_DEEP_FLIGHT: u32 = 0x0000_430E;
pub const CCCI_IOC_LEAVE_DEEP_FLIGHT: u32 = 0x0000_430F;
pub const CCCI_IOC_SEND_BATTERY_INFO: u32 = 0x0000_4315;
pub const CCCI_IOC_RELOAD_MD_TYPE: u32 = 0x0000_4319;
pub const CCCI_IOC_SET_MD_IMG_EXIST: u32 = 0x4004_431D;
pub const CCCI_IOC_GET_MD_IMG_EXIST: u32 = 0x8004_431E;
pub const CCCI_IOC_GET_MD_TYPE: u32 = 0x8004_431F;
pub const CCCI_IOC_STORE_MD_TYPE: u32 = 0x4004_4320;
pub const CCCI_IOC_GET_MD_TYPE_SAVING: u32 = 0x8004_4321;
pub const CCCI_IOC_GET_EXT_MD_POST_FIX: u32 = 0x8004_4322;
pub const CCCI_IOC_AP_ENG_BUILD: u32 = 0x4004_4324;
pub const CCCI_IOC_GET_CFG_SETTING: u32 = 0x4004_4327;
pub const CCCI_IOC_RESET_MD1_MD3_PCCIF: u32 = 0x0000_432D;
pub const CCCI_IOC_SIM_LOCK_RANDOM_PATTERN: u32 = 0x4004_432E;
pub const CCCI_IOC_SET_BOOT_DATA: u32 = 0x4040_432F;
pub const CCCI_IOC_GET_MD_BOOT_MODE: u32 = 0x8004_433B;
pub const CCCI_IOC_CCB_CTRL_BASE: u32 = 0x8004_433D;
pub const CCCI_IOC_CCB_CTRL_LEN: u32 = 0x8004_433E;
pub const CCCI_IOC_GET_CCB_CONFIG_LENGTH: u32 = 0x8004_433F;
pub const CCCI_IOC_GET_CCB_CONFIG: u32 = 0xC018_4340;
pub const CCCI_IOC_CCB_CTRL_OFFSET: u32 = 0x8004_4341;
pub const CCCI_IOC_CCB_CTRL_INFO: u32 = 0xC010_4347;

pub const CCCI_IPC_RESET_RECV: u32 = 0x0000_5000;
pub const CCCI_IPC_RESET_SEND: u32 = 0x0000_5001;
pub const CCCI_IPC_WAIT_MD_READY: u32 = 0x0000_5002;
pub const CCCI_IPC_UPDATE_TIME: u32 = 0x0000_5004;
pub const CCCI_IPC_WAIT_TIME_UPDATE: u32 = 0x0000_5005;
pub const CCCI_IPC_UPDATE_TIMEZONE: u32 = 0x0000_5006;

pub const OTP_GET_LENGTH: u32 = 0x4004_6B01;
pub const OTP_READ: u32 = 0x4004_6B02;
pub const OTP_GET_STATUS: u32 = 0x4004_6B05;
pub const OTP_GET_LENGTH_MAGIC: u32 = 0x6963_6363;

pub const MD_BOOT_DATA_LEN: usize = 16;
pub const MD_IMG_EXIST_LEN: usize = 26;

pub const MD_CFG_MDLOG_MODE: usize = 0;
pub const MD_CFG_SBP_CODE: usize = 1;
pub const MD_CFG_DUMP_FLAG: usize = 2;
pub const MD_CFG_SBP_SUB_ID: usize = 3;
pub const MD_CFG_RAT_CHK_FLAG: usize = 4;
pub const MD_CFG_RAT_STR0: usize = 5;
pub const MD_CFG_RAT_STR5: usize = 10;
pub const MD_CFG_WM_IDX: usize = 11;

pub const MD_DBG_DUMP_INVALID: u32 = 0xFFFF_FFFF;

pub const MD_STATE_INVALID: u32 = 0;
pub const MD_STATE_BOOTING: u32 = 1;
pub const MD_STATE_READY: u32 = 2;
pub const MD_STATE_EXCEPTION: u32 = 3;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct CcciCcbConfig {
    pub user_id: u32,
    pub core_id: u8,
    pub dl_page_size: u32,
    pub ul_page_size: u32,
    pub dl_buff_size: u32,
    pub ul_buff_size: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct CcbCtrlInfo {
    pub user_id: u32,
    pub ctrl_offset: u32,
    pub ctrl_addr: u32,
    pub ctrl_length: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct OtpCtl {
    pub q_length: u32,
    pub offset: u32,
    pub length: u32,
    pub buffer_ptr: *mut u8,
    pub status: u32,
}

impl Default for OtpCtl {
    fn default() -> Self {
        Self {
            q_length: 0,
            offset: 0,
            length: 0,
            buffer_ptr: std::ptr::null_mut(),
            status: 0,
        }
    }
}
