// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::ffi::c_void;

use crate::abi::{TeeCmdIo, TeeShmIo, TeeSptaInstDesc, TeecUuid};

pub trait TeecTransport {
    fn open_device(&self, path: &[u8]) -> Result<i32, i32>;
    fn close_fd(&self, fd: i32) -> i32;
    fn ioctl_cmd(&self, fd: i32, req: u32, cmd: &mut TeeCmdIo) -> Result<(), i32>;
    fn ioctl_shm(&self, fd: i32, req: u32, shm: &mut TeeShmIo) -> Result<(), i32>;
    fn ioctl_install_ta(&self, fd: i32, req: u32, desc: &mut TeeSptaInstDesc) -> Result<(), i32>;
    fn ioctl_delete_ta(&self, fd: i32, req: u32, uuid: &mut TeecUuid) -> Result<(), i32>;
    fn ioctl_query_feature(&self, fd: i32, req: u32) -> Result<u32, i32>;
    fn mmap_shm(&self, fd: i32, len: usize) -> Result<*mut c_void, i32>;
    unsafe fn munmap_shm(&self, ptr: *mut c_void, len: usize) -> i32;
}

pub(crate) fn map_ioctl_rc(rc: i32, get_errno: impl FnOnce() -> i32) -> Result<(), i32> {
    if rc == 0 {
        Ok(())
    } else if rc < 0 {
        Err(get_errno())
    } else {
        Err(rc)
    }
}

#[cfg(not(test))]
extern "C" {
    fn mindone_teec_sys_open(path: *const u8) -> i32;
    fn mindone_teec_sys_close(fd: i32) -> i32;
    fn mindone_teec_sys_ioctl(fd: i32, req: u32, arg: *mut c_void) -> i32;
    fn mindone_teec_sys_mmap(fd: i32, len: usize) -> *mut c_void;
    fn mindone_teec_sys_munmap(ptr: *mut c_void, len: usize) -> i32;
    fn mindone_teec_sys_errno() -> i32;
}

#[cfg(not(test))]
pub struct OsTeecTransport;

#[cfg(not(test))]
impl TeecTransport for OsTeecTransport {
    fn open_device(&self, path: &[u8]) -> Result<i32, i32> {
        let fd = unsafe { mindone_teec_sys_open(path.as_ptr()) };
        if fd < 0 {
            Err(unsafe { mindone_teec_sys_errno() })
        } else {
            Ok(fd)
        }
    }

    fn close_fd(&self, fd: i32) -> i32 {
        unsafe { mindone_teec_sys_close(fd) }
    }

    fn ioctl_cmd(&self, fd: i32, req: u32, cmd: &mut TeeCmdIo) -> Result<(), i32> {
        let rc = unsafe { mindone_teec_sys_ioctl(fd, req, (cmd as *mut TeeCmdIo).cast()) };
        map_ioctl_rc(rc, || unsafe { mindone_teec_sys_errno() })
    }

    fn ioctl_shm(&self, fd: i32, req: u32, shm: &mut TeeShmIo) -> Result<(), i32> {
        let rc = unsafe { mindone_teec_sys_ioctl(fd, req, (shm as *mut TeeShmIo).cast()) };
        map_ioctl_rc(rc, || unsafe { mindone_teec_sys_errno() })
    }

    fn ioctl_install_ta(&self, fd: i32, req: u32, desc: &mut TeeSptaInstDesc) -> Result<(), i32> {
        let rc = unsafe { mindone_teec_sys_ioctl(fd, req, (desc as *mut TeeSptaInstDesc).cast()) };
        map_ioctl_rc(rc, || unsafe { mindone_teec_sys_errno() })
    }

    fn ioctl_delete_ta(&self, fd: i32, req: u32, uuid: &mut TeecUuid) -> Result<(), i32> {
        let rc = unsafe { mindone_teec_sys_ioctl(fd, req, (uuid as *mut TeecUuid).cast()) };
        map_ioctl_rc(rc, || unsafe { mindone_teec_sys_errno() })
    }

    fn ioctl_query_feature(&self, fd: i32, req: u32) -> Result<u32, i32> {
        let mut feature: u32 = 0;
        let rc = unsafe { mindone_teec_sys_ioctl(fd, req, (&mut feature as *mut u32).cast()) };
        map_ioctl_rc(rc, || unsafe { mindone_teec_sys_errno() }).map(|()| feature)
    }

    fn mmap_shm(&self, fd: i32, len: usize) -> Result<*mut c_void, i32> {
        let ptr = unsafe { mindone_teec_sys_mmap(fd, len) };
        if ptr.is_null() || ptr as isize == -1 {
            Err(unsafe { mindone_teec_sys_errno() })
        } else {
            Ok(ptr)
        }
    }

    unsafe fn munmap_shm(&self, ptr: *mut c_void, len: usize) -> i32 {
        unsafe { mindone_teec_sys_munmap(ptr, len) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ioctl_rc_rejects_negative_and_positive_rpc_fail() {
        assert_eq!(map_ioctl_rc(0, || 22), Ok(()));
        assert_eq!(map_ioctl_rc(-1, || 22), Err(22));
        assert_eq!(map_ioctl_rc(1, || 0), Err(1));
    }
}
