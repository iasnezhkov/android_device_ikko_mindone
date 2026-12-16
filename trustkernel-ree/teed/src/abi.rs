// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt::Write;

pub const TEE_SUCCESS: u32 = 0x0000_0000;
pub const TEE_ERROR_GENERIC: u32 = 0xFFFF_0000;
pub const TEE_ERROR_ACCESS_DENIED: u32 = 0xFFFF_0001;
pub const TEE_ERROR_BAD_PARAMETERS: u32 = 0xFFFF_0006;
pub const TEE_ERROR_BAD_STATE: u32 = 0xFFFF_0007;
pub const TEE_ERROR_ITEM_NOT_FOUND: u32 = 0xFFFF_0008;
pub const TEE_ERROR_NOT_SUPPORTED: u32 = 0xFFFF_000A;
pub const TEE_ERROR_OUT_OF_MEMORY: u32 = 0xFFFF_000C;
pub const TEE_ERROR_SHORT_BUFFER: u32 = 0xFFFF_0010;

pub const TEE_RPC_BUFFER_NUMBER: usize = 5;
pub const TEE_RPC_BUFFER: u32 = 0x0000_0001;
pub const TEE_RPC_VALUE: u32 = 0x0000_0002;
pub const TEE_RPC_BUFFER_NONSECURE: u32 = 0x0004_0000;

pub const TEE_RPC_LOAD_TA: u32 = 0x1000_0001;
pub const TEE_RPC_FREE_SHM: u32 = 0x1000_0009;
pub const TEE_RPC_RPMB_CMD: u32 = 0x1000_000A;
pub const TEE_RPC_FS: u32 = 0x1000_0010;
pub const TEE_RPC_GET_TIME: u32 = 0x1000_0011;
pub const TEE_RPC_SDRPMB: u32 = 0x1000_0012;
pub const TEE_RPC_INSTALL_TA: u32 = 0x1000_0013;
pub const TEE_RPC_DELETE_TA: u32 = 0x1000_0014;
pub const TEE_RPC_INSTALL_SYS_TA: u32 = 0x1000_0020;

pub const TEE_ALLOC_SHM_IOC: u64 = 0xC018_74A5;
pub const TEE_GET_FD_FOR_RPC_SHM_IOC: u64 = 0xC018_74A7;
pub const TEE_INSTALL_TA_RESP_IOC: u64 = 0x0000_74AF;

pub const TEEC_MEM_INPUT: u32 = 0x0000_0001;
pub const TEEC_MEM_OUTPUT: u32 = 0x0000_0002;
pub const TEE_SHM_MAPPED: u32 = 0x0000_0001;
pub const TEE_SHM_TEMP: u32 = 0x0000_0002;
pub const TEE_SHM_FROM_RPC: u32 = 0x0000_0003;
pub const TEE_SHM_NONSECURE: u32 = 0x0004_0000;

pub fn rpc_shm_flags(cmd_type: u32) -> u32 {
    (TEEC_MEM_INPUT | TEEC_MEM_OUTPUT) | (cmd_type & TEE_SHM_NONSECURE)
}

pub const TEE_RPMB_GET_DEV_INFO: u16 = 0x0010;
pub const TEE_RPMB_PROGRAM_KEY: u16 = 0x0011;
pub const TEE_RPMB_GET_WRITE_COUNTER: u16 = 0x0012;
pub const TEE_RPMB_WRITE_DATA: u16 = 0x0013;
pub const TEE_RPMB_READ_DATA: u16 = 0x0014;

pub const RPMB_MSG_PROGRAM_KEY: u16 = 0x0001;
pub const RPMB_MSG_GET_WRITE_COUNTER: u16 = 0x0002;
pub const RPMB_MSG_WRITE_DATA: u16 = 0x0003;
pub const RPMB_MSG_READ_DATA: u16 = 0x0004;
pub const RPMB_MSG_RESULT_READ: u16 = 0x0005;

pub const RPMB_FRAME_SIZE: usize = 512;
pub const RPMB_REQ_HEADER_SIZE: usize = 12;
pub const RPMB_DEV_INFO_SIZE: usize = 19;

pub const MINDONE_TK_RPMB_IOCTL_WRITE_DATA: u64 = 10;
pub const MINDONE_TK_RPMB_IOCTL_READ_DATA: u64 = 11;
pub const MINDONE_TK_RPMB_IOCTL_GET_WC: u64 = 12;
pub const RPMB_IOCTL_GET_RELIABLE_WR_COUNT: u64 = 13;
pub const MTK_RPMB_MMC_IOC_CMD: u64 = 0xC048_B300;
pub const MMC_IOC_MULTI_CMD: u64 = 0xC008_B301;

pub const TEE_FS_OPEN: i32 = 1;
pub const TEE_FS_CLOSE: i32 = 2;
pub const TEE_FS_READ: i32 = 3;
pub const TEE_FS_WRITE: i32 = 4;
pub const TEE_FS_SEEK: i32 = 5;
pub const TEE_FS_UNLINK: i32 = 6;
pub const TEE_FS_RENAME: i32 = 7;
pub const TEE_FS_TRUNC: i32 = 8;
pub const TEE_FS_MKDIR: i32 = 9;
pub const TEE_FS_OPENDIR: i32 = 10;
pub const TEE_FS_CLOSEDIR: i32 = 11;
pub const TEE_FS_READDIR: i32 = 12;
pub const TEE_FS_RMDIR: i32 = 13;
pub const TEE_FS_ACCESS: i32 = 14;
pub const TEE_FS_LINK: i32 = 15;
pub const TEE_FS_BLK_RQ: i32 = 16;
pub const TEE_FS_RMDIR_RECUR: i32 = 17;
pub const TEE_FS_LINK_BLOCKS: i32 = 18;

pub const TEE_FS_FLAG_PREBUILT: i32 = 0x0400;
pub const TEE_FS_FLAG_PROT: i32 = 0x0800;

pub const TEE_FS_BLK_WR_DATA: u32 = 0;
pub const TEE_FS_BLK_WR_META: u32 = 1;

pub const USERINIT_TA_UUID: TeecUuid = TeecUuid {
    time_low: 0x4DD8_8BA0,
    time_mid: 0x4C11,
    time_hi_and_version: 0x5669,
    clock_seq_and_node: [0xDD, 0xC3, 0x26, 0x24, 0xBF, 0x84, 0xA4, 0xE0],
};

pub const TA_MGMT_TA_UUID: TeecUuid = TeecUuid {
    time_low: 0x0799_A943,
    time_mid: 0x84A2,
    time_hi_and_version: 0xDEAD,
    clock_seq_and_node: [0x0E, 0x3F, 0x8C, 0x88, 0xAD, 0x72, 0x50, 0x7F],
};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeecUuid {
    pub time_low: u32,
    pub time_mid: u16,
    pub time_hi_and_version: u16,
    pub clock_seq_and_node: [u8; 8],
}

impl TeecUuid {
    pub fn from_le_bytes(b: &[u8]) -> Option<Self> {
        if b.len() < 16 {
            return None;
        }
        let mut node = [0u8; 8];
        node.copy_from_slice(&b[8..16]);
        Some(Self {
            time_low: u32::from_le_bytes([b[0], b[1], b[2], b[3]]),
            time_mid: u16::from_le_bytes([b[4], b[5]]),
            time_hi_and_version: u16::from_le_bytes([b[6], b[7]]),
            clock_seq_and_node: node,
        })
    }

    pub fn to_le_bytes(self) -> [u8; 16] {
        let mut out = [0u8; 16];
        out[0..4].copy_from_slice(&self.time_low.to_le_bytes());
        out[4..6].copy_from_slice(&self.time_mid.to_le_bytes());
        out[6..8].copy_from_slice(&self.time_hi_and_version.to_le_bytes());
        out[8..16].copy_from_slice(&self.clock_seq_and_node);
        out
    }

    pub fn ta_filename(&self) -> String {
        let mut s = String::with_capacity(40);
        let _ = write!(
            s,
            "{:08x}-{:04x}-{:04x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}.ta",
            self.time_low,
            self.time_mid,
            self.time_hi_and_version,
            self.clock_seq_and_node[0],
            self.clock_seq_and_node[1],
            self.clock_seq_and_node[2],
            self.clock_seq_and_node[3],
            self.clock_seq_and_node[4],
            self.clock_seq_and_node[5],
            self.clock_seq_and_node[6],
            self.clock_seq_and_node[7],
        );
        s
    }

    pub fn from_dashed_str(text: &str) -> Option<Self> {
        let parts: Vec<&str> = text.trim().split('-').collect();
        if parts.len() == 4
            && parts[0].len() == 8
            && parts[1].len() == 4
            && parts[2].len() == 4
            && parts[3].len() == 16
        {
            let time_low = u32::from_str_radix(parts[0], 16).ok()?;
            let time_mid = u16::from_str_radix(parts[1], 16).ok()?;
            let time_hi = u16::from_str_radix(parts[2], 16).ok()?;
            let mut node = [0u8; 8];
            for (i, slot) in node.iter_mut().enumerate() {
                *slot = u8::from_str_radix(&parts[3][i * 2..i * 2 + 2], 16).ok()?;
            }
            return Some(Self {
                time_low,
                time_mid,
                time_hi_and_version: time_hi,
                clock_seq_and_node: node,
            });
        }
        if parts.len() == 5
            && parts[0].len() == 8
            && parts[1].len() == 4
            && parts[2].len() == 4
            && parts[3].len() == 4
            && parts[4].len() == 12
        {
            let combined = format!("{}{}", parts[3], parts[4]);
            let rebuilt = format!("{}-{}-{}-{}", parts[0], parts[1], parts[2], combined);
            return Self::from_dashed_str(&rebuilt);
        }
        None
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeRpcCmd {
    pub buffer: u64,
    pub size: u32,
    pub r#type: u32,
    pub fd: i32,
    pub reserved: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeRpcInvoke {
    pub cmd: u32,
    pub res: u32,
    pub nbr_bf: u32,
    pub reserved: u32,
    pub cmds: [TeeRpcCmd; TEE_RPC_BUFFER_NUMBER],
}

impl TeeRpcInvoke {
    pub fn wire_len(&self) -> Option<usize> {
        let count = self.nbr_bf as usize;
        if count > TEE_RPC_BUFFER_NUMBER {
            return None;
        }
        Some(16 + count * std::mem::size_of::<TeeRpcCmd>())
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeShmIo {
    pub buffer: u64,
    pub size: u32,
    pub flags: u32,
    pub fd_shm: i32,
    pub registered: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeFsRpc {
    pub op: i32,
    pub flags: i32,
    pub arg: i32,
    pub fd: i32,
    pub len: u32,
    pub res: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeFsBlkRq {
    pub r#type: u32,
    pub flags: u32,
    pub pad: u64,
    pub fn_len: u32,
    pub data_len: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TkRpmbArg {
    pub blk_cnt: u32,
    pub pad: u32,
    pub buf: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MmcIocCmd {
    pub write_flag: i32,
    pub is_acmd: i32,
    pub opcode: u32,
    pub arg: u32,
    pub response: [u32; 4],
    pub flags: u32,
    pub blksz: u32,
    pub blocks: u32,
    pub postsleep_min_us: u32,
    pub postsleep_max_us: u32,
    pub data_timeout_ns: u32,
    pub cmd_timeout_ms: u32,
    pub data_ptr: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RpmbDevInfo {
    pub cid: [u8; 16],
    pub rpmb_size_mult: u8,
    pub rel_wr_sec_c: u8,
    pub ret_code: u8,
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    #[test]
    fn verify_rpc_and_fs_abi_layouts() {
        assert_eq!(size_of::<TeecUuid>(), 16);
        assert_eq!(size_of::<TeeRpcCmd>(), 24);
        assert_eq!(offset_of!(TeeRpcCmd, size), 8);
        assert_eq!(offset_of!(TeeRpcCmd, r#type), 12);
        assert_eq!(offset_of!(TeeRpcCmd, fd), 16);
        assert_eq!(size_of::<TeeRpcInvoke>(), 136);
        assert_eq!(offset_of!(TeeRpcInvoke, cmds), 16);
        assert_eq!(size_of::<TeeShmIo>(), 24);
        assert_eq!(size_of::<TeeFsRpc>(), 24);
        assert_eq!(size_of::<TeeFsBlkRq>(), 24);
        assert_eq!(size_of::<TkRpmbArg>(), 16);
        assert_eq!(size_of::<MmcIocCmd>(), 72);
        assert_eq!(offset_of!(MmcIocCmd, data_ptr), 64);
        assert_eq!(size_of::<RpmbDevInfo>(), 19);
    }

    #[test]
    fn verify_uuid_formatting_and_parsing() {
        assert_eq!(
            USERINIT_TA_UUID.ta_filename(),
            "4dd88ba0-4c11-5669-ddc32624bf84a4e0.ta"
        );
        assert_eq!(
            TA_MGMT_TA_UUID.ta_filename(),
            "0799a943-84a2-dead-0e3f8c88ad72507f.ta"
        );
        let parsed = TeecUuid::from_dashed_str("02662e8e-e126-11e5-b86d9a79f06e9478").unwrap();
        assert_eq!(
            parsed.ta_filename(),
            "02662e8e-e126-11e5-b86d9a79f06e9478.ta"
        );
        let parsed_5 =
            TeecUuid::from_dashed_str("02662e8e-e126-11e5-b86d-9a79f06e9478").unwrap();
        assert_eq!(parsed, parsed_5);
        let raw = parsed.to_le_bytes();
        assert_eq!(TeecUuid::from_le_bytes(&raw), Some(parsed));
    }

    #[test]
    fn verify_rpc_shm_flags_always_sets_in_out_and_preserves_nonsecure() {
        assert_eq!(rpc_shm_flags(0), 0x0000_0003);
        assert_eq!(rpc_shm_flags(TEE_RPC_BUFFER), 0x0000_0003);
        assert_eq!(
            rpc_shm_flags(TEE_RPC_BUFFER | TEE_RPC_BUFFER_NONSECURE),
            0x0004_0003
        );
    }
}
