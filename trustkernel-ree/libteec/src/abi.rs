// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::ffi::c_void;

pub const TEEC_CONFIG_PAYLOAD_REF_COUNT: usize = 4;
pub const TEEC_DEVNAME_LEN: usize = 256;
pub const TEEC_DEFAULT_DEVICE: &[u8] = b"/dev/tkcoredrv\0";

pub const TEEC_SUCCESS: u32 = 0x0000_0000;
pub const TEEC_ERROR_GENERIC: u32 = 0xFFFF_0000;
pub const TEEC_ERROR_ACCESS_DENIED: u32 = 0xFFFF_0001;
pub const TEEC_ERROR_CANCEL: u32 = 0xFFFF_0002;
pub const TEEC_ERROR_ACCESS_CONFLICT: u32 = 0xFFFF_0003;
pub const TEEC_ERROR_EXCESS_DATA: u32 = 0xFFFF_0004;
pub const TEEC_ERROR_BAD_FORMAT: u32 = 0xFFFF_0005;
pub const TEEC_ERROR_BAD_PARAMETERS: u32 = 0xFFFF_0006;
pub const TEEC_ERROR_BAD_STATE: u32 = 0xFFFF_0007;
pub const TEEC_ERROR_ITEM_NOT_FOUND: u32 = 0xFFFF_0008;
pub const TEEC_ERROR_NOT_IMPLEMENTED: u32 = 0xFFFF_0009;
pub const TEEC_ERROR_NOT_SUPPORTED: u32 = 0xFFFF_000A;
pub const TEEC_ERROR_NO_DATA: u32 = 0xFFFF_000B;
pub const TEEC_ERROR_OUT_OF_MEMORY: u32 = 0xFFFF_000C;
pub const TEEC_ERROR_BUSY: u32 = 0xFFFF_000D;
pub const TEEC_ERROR_COMMUNICATION: u32 = 0xFFFF_000E;
pub const TEEC_ERROR_SECURITY: u32 = 0xFFFF_000F;
pub const TEEC_ERROR_SHORT_BUFFER: u32 = 0xFFFF_0010;
pub const TEEC_ERROR_TARGET_DEAD: u32 = 0xFFFF_3024;

pub const TEEC_ORIGIN_API: u32 = 0x0000_0001;
pub const TEEC_ORIGIN_COMMS: u32 = 0x0000_0002;
pub const TEEC_ORIGIN_TEE: u32 = 0x0000_0003;
pub const TEEC_ORIGIN_TRUSTED_APP: u32 = 0x0000_0004;

pub const TEEC_MEM_INPUT: u32 = 0x0000_0001;
pub const TEEC_MEM_OUTPUT: u32 = 0x0000_0002;
pub const TEEC_MEMREF_PERMANENT: u32 = 0x0000_0008;
pub const TEEC_MEM_DMABUF: u32 = 0x0001_0000;
pub const TEEC_MEM_KAPI: u32 = 0x0002_0000;
pub const TEEC_MEM_NONSECURE: u32 = 0x0004_0000;

pub const TEEC_NONE: u32 = 0x0000_0000;
pub const TEEC_VALUE_INPUT: u32 = 0x0000_0001;
pub const TEEC_VALUE_OUTPUT: u32 = 0x0000_0002;
pub const TEEC_VALUE_INOUT: u32 = 0x0000_0003;
pub const TEEC_MEMREF_TEMP_INPUT: u32 = 0x0000_0005;
pub const TEEC_MEMREF_TEMP_OUTPUT: u32 = 0x0000_0006;
pub const TEEC_MEMREF_TEMP_INOUT: u32 = 0x0000_0007;
pub const TEEC_MEMREF_WHOLE: u32 = 0x0000_000C;
pub const TEEC_MEMREF_PARTIAL_INPUT: u32 = 0x0000_000D;
pub const TEEC_MEMREF_PARTIAL_OUTPUT: u32 = 0x0000_000E;
pub const TEEC_MEMREF_PARTIAL_INOUT: u32 = 0x0000_000F;

pub const TEEC_LOGIN_PUBLIC: u32 = 0x0000_0000;
pub const TEEC_LOGIN_USER: u32 = 0x0000_0001;
pub const TEEC_LOGIN_GROUP: u32 = 0x0000_0002;
pub const TEEC_LOGIN_APPLICATION: u32 = 0x0000_0004;
pub const TEEC_LOGIN_USER_APPLICATION: u32 = 0x0000_0005;
pub const TEEC_LOGIN_GROUP_APPLICATION: u32 = 0x0000_0006;

pub const TEE_OPEN_SESSION_IOC: u32 = 0xC030_74A1;
pub const TEE_INVOKE_COMMAND_IOC: u32 = 0xC030_74A3;
pub const TEE_REQUEST_CANCELLATION_IOC: u32 = 0xC030_74A4;
pub const TEE_ALLOC_SHM_IOC: u32 = 0xC018_74A5;
pub const TEE_ALLOC_SHM_PERM_IOC: u32 = 0xC018_74A6;
pub const TEE_GET_FD_FOR_RPC_SHM_IOC: u32 = 0xC018_74A7;
pub const TEE_TUI_OPEN_SESSION_IOC: u32 = 0xC030_74A8;
pub const TEE_TUI_CLOSE_SESSION_IOC: u32 = 0xC030_74A9;
pub const TEE_INSTALL_TA_IOC: u32 = 0xC018_74AE;
pub const TEE_INSTALL_TA_RESP_IOC: u32 = 0x0000_74AF;
pub const TEE_DELETE_TA_IOC: u32 = 0xC010_74B0;
pub const TEE_QUERY_DRV_FEATURE_IOC: u32 = 0x8004_74B7;

pub type TeecResult = u32;
pub type TeecNsCallback = extern "C" fn(cmd: u32, buf: *mut c_void, len: usize);

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct TeecUuid {
    pub time_low: u32,
    pub time_mid: u16,
    pub time_hi_and_version: u16,
    pub clock_seq_and_node: [u8; 8],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub union TeecContextHandle {
    pub ctx: *mut c_void,
    pub fd: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TeecContext {
    pub devname: [u8; TEEC_DEVNAME_LEN],
    pub handle: TeecContextHandle,
}

impl Default for TeecContext {
    fn default() -> Self {
        Self {
            devname: [0u8; TEEC_DEVNAME_LEN],
            handle: TeecContextHandle { fd: -1 },
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TeecSession {
    pub fd: i32,
}

impl Default for TeecSession {
    fn default() -> Self {
        Self { fd: -1 }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub union TeecShmDescriptor {
    pub fd: i32,
    pub ptr: *mut c_void,
    pub padding_d: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TeecSharedMemory {
    pub buffer: *mut c_void,
    pub size: usize,
    pub flags: u32,
    pub reserved: u32,
    pub d: TeecShmDescriptor,
    pub registered: u64,
}

impl Default for TeecSharedMemory {
    fn default() -> Self {
        Self {
            buffer: core::ptr::null_mut(),
            size: 0,
            flags: 0,
            reserved: 0,
            d: TeecShmDescriptor { padding_d: 0 },
            registered: 0,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TeecTempMemoryReference {
    pub buffer: *mut c_void,
    pub size: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TeecRegisteredMemoryReference {
    pub parent: *mut TeecSharedMemory,
    pub size: usize,
    pub offset: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeecValue {
    pub a: u32,
    pub b: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub union TeecParameter {
    pub tmpref: TeecTempMemoryReference,
    pub memref: TeecRegisteredMemoryReference,
    pub value: TeecValue,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TeecOperation {
    pub started: u32,
    pub param_types: u32,
    pub params: [TeecParameter; TEEC_CONFIG_PAYLOAD_REF_COUNT],
    pub session: *mut TeecSession,
    pub mem_refs: [TeecSharedMemory; TEEC_CONFIG_PAYLOAD_REF_COUNT],
    pub flags: u64,
}

impl Default for TeecOperation {
    fn default() -> Self {
        Self {
            started: 0,
            param_types: 0,
            params: [TeecParameter {
                value: TeecValue { a: 0, b: 0 },
            }; TEEC_CONFIG_PAYLOAD_REF_COUNT],
            session: core::ptr::null_mut(),
            mem_refs: [TeecSharedMemory::default(); TEEC_CONFIG_PAYLOAD_REF_COUNT],
            flags: 0,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeCmdIo {
    pub err: TeecResult,
    pub origin: u32,
    pub cmd: u32,
    pub fd_sess: i32,
    pub uuid_u64: u64,
    pub data_u64: u64,
    pub op_u64: u64,
    pub data_size: u32,
    pub reserved: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeShmIo {
    pub buffer_u64: u64,
    pub size: u32,
    pub flags: u32,
    pub fd_shm: i32,
    pub registered: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TeeSptaInstDesc {
    pub ta_binary_u64: u64,
    pub ta_size: u32,
    pub pad: u32,
    pub response_len_u64: u64,
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::mem::{offset_of, size_of};

    #[test]
    fn verify_abi_sizes_and_offsets() {
        assert_eq!(size_of::<TeecUuid>(), 16);
        assert_eq!(size_of::<TeecContext>(), 264);
        assert_eq!(offset_of!(TeecContext, handle), 256);
        assert_eq!(size_of::<TeecSession>(), 4);
        assert_eq!(size_of::<TeecSharedMemory>(), 40);
        assert_eq!(offset_of!(TeecSharedMemory, flags), 16);
        assert_eq!(offset_of!(TeecSharedMemory, d), 24);
        assert_eq!(offset_of!(TeecSharedMemory, registered), 32);
        assert_eq!(size_of::<TeecParameter>(), 24);
        assert_eq!(size_of::<TeecOperation>(), 280);
        assert_eq!(offset_of!(TeecOperation, session), 104);
        assert_eq!(offset_of!(TeecOperation, mem_refs), 112);
        assert_eq!(offset_of!(TeecOperation, flags), 272);
        assert_eq!(size_of::<TeeCmdIo>(), 48);
        assert_eq!(offset_of!(TeeCmdIo, fd_sess), 12);
        assert_eq!(offset_of!(TeeCmdIo, uuid_u64), 16);
        assert_eq!(offset_of!(TeeCmdIo, data_u64), 24);
        assert_eq!(offset_of!(TeeCmdIo, op_u64), 32);
        assert_eq!(offset_of!(TeeCmdIo, data_size), 40);
        assert_eq!(size_of::<TeeShmIo>(), 24);
        assert_eq!(offset_of!(TeeShmIo, size), 8);
        assert_eq!(offset_of!(TeeShmIo, flags), 12);
        assert_eq!(offset_of!(TeeShmIo, fd_shm), 16);
        assert_eq!(offset_of!(TeeShmIo, registered), 20);
        assert_eq!(size_of::<TeeSptaInstDesc>(), 24);
        assert_eq!(offset_of!(TeeSptaInstDesc, ta_size), 8);
        assert_eq!(offset_of!(TeeSptaInstDesc, response_len_u64), 16);
    }
}
