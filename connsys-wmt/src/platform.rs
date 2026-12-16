// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fs::File;
use std::io::Read;
use std::thread;
use std::time::Duration;

use crate::ops::{Fd, LogLevel, PollOutcome, WmtError, WmtOps};

#[cfg(target_os = "android")]
mod ffi {
    use core::ffi::{c_char, c_int, c_uint, c_ulong, c_void};

    extern "C" {
        pub fn wmt_sys_open_rw(path: *const c_char, out_errno: *mut c_int) -> c_int;
        pub fn wmt_sys_close(fd: c_int);
        pub fn wmt_sys_ioctl_int(
            fd: c_int,
            req: c_uint,
            arg: c_ulong,
            out_errno: *mut c_int,
        ) -> c_int;
        pub fn wmt_sys_ioctl_buf(
            fd: c_int,
            req: c_uint,
            buf: *mut c_void,
            out_errno: *mut c_int,
        ) -> c_int;
        pub fn wmt_sys_poll_readable(
            fd: c_int,
            timeout_ms: c_int,
            out_errno: *mut c_int,
        ) -> c_int;
        pub fn wmt_sys_read(
            fd: c_int,
            buf: *mut u8,
            len: usize,
            out_errno: *mut c_int,
        ) -> isize;
        pub fn wmt_sys_write(
            fd: c_int,
            buf: *const u8,
            len: usize,
            out_errno: *mut c_int,
        ) -> isize;
        pub fn wmt_sys_chown(
            path: *const c_char,
            uid: c_uint,
            gid: c_uint,
            out_errno: *mut c_int,
        ) -> c_int;
        pub fn wmt_sys_get_prop(
            key: *const c_char,
            out_buf: *mut c_char,
            out_len: usize,
        ) -> c_int;
        pub fn wmt_sys_set_prop(key: *const c_char, value: *const c_char) -> c_int;
        pub fn wmt_sys_install_signals(out_errno: *mut c_int) -> c_int;
        pub fn wmt_sys_should_stop() -> c_int;
        pub fn wmt_sys_spawn_power_on(
            fd: c_int,
            arg: c_ulong,
            out_errno: *mut c_int,
        ) -> c_int;
        pub fn wmt_sys_log(prio: c_int, tag: *const c_char, msg: *const c_char);
    }
}

#[derive(Default)]
pub struct AndroidWmtOps;

impl AndroidWmtOps {
    pub fn new() -> Self {
        Self
    }
}

#[cfg(target_os = "android")]
fn to_cstring(s: &str) -> Result<std::ffi::CString, WmtError> {
    std::ffi::CString::new(s)
        .map_err(|_| WmtError::InvalidArgument("string contains interior nul".into()))
}

impl WmtOps for AndroidWmtOps {
    #[cfg(target_os = "android")]
    fn open_rw(&mut self, path: &str) -> Result<Fd, WmtError> {
        let c_path = to_cstring(path)?;
        let mut err = 0;
        let fd = unsafe { ffi::wmt_sys_open_rw(c_path.as_ptr(), &mut err) };
        if fd < 0 {
            Err(WmtError::io("open", err))
        } else {
            Ok(Fd(fd))
        }
    }

    #[cfg(not(target_os = "android"))]
    fn open_rw(&mut self, _path: &str) -> Result<Fd, WmtError> {
        Err(WmtError::io("open", 38))
    }

    #[cfg(target_os = "android")]
    fn close(&mut self, fd: Fd) {
        unsafe { ffi::wmt_sys_close(fd.0) };
    }

    #[cfg(not(target_os = "android"))]
    fn close(&mut self, _fd: Fd) {}

    #[cfg(target_os = "android")]
    fn ioctl_int(&mut self, fd: Fd, req: u32, arg: usize) -> Result<i32, WmtError> {
        let mut err = 0;
        let ret = unsafe {
            ffi::wmt_sys_ioctl_int(fd.0, req, arg as core::ffi::c_ulong, &mut err)
        };
        if ret < 0 && err != 0 {
            Err(WmtError::io("ioctl", err))
        } else {
            Ok(ret)
        }
    }

    #[cfg(not(target_os = "android"))]
    fn ioctl_int(&mut self, _fd: Fd, _req: u32, _arg: usize) -> Result<i32, WmtError> {
        Err(WmtError::io("ioctl", 38))
    }

    #[cfg(target_os = "android")]
    fn ioctl_write_bytes(&mut self, fd: Fd, req: u32, buf: &[u8]) -> Result<i32, WmtError> {
        let mut copy = buf.to_vec();
        self.ioctl_rw_bytes(fd, req, &mut copy)
    }

    #[cfg(not(target_os = "android"))]
    fn ioctl_write_bytes(&mut self, _fd: Fd, _req: u32, _buf: &[u8]) -> Result<i32, WmtError> {
        Err(WmtError::io("ioctl", 38))
    }

    #[cfg(target_os = "android")]
    fn ioctl_rw_bytes(&mut self, fd: Fd, req: u32, buf: &mut [u8]) -> Result<i32, WmtError> {
        let mut err = 0;
        let ret = unsafe {
            ffi::wmt_sys_ioctl_buf(
                fd.0,
                req,
                buf.as_mut_ptr().cast::<core::ffi::c_void>(),
                &mut err,
            )
        };
        if ret < 0 && err != 0 {
            Err(WmtError::io("ioctl", err))
        } else {
            Ok(ret)
        }
    }

    #[cfg(not(target_os = "android"))]
    fn ioctl_rw_bytes(&mut self, _fd: Fd, _req: u32, _buf: &mut [u8]) -> Result<i32, WmtError> {
        Err(WmtError::io("ioctl", 38))
    }

    #[cfg(target_os = "android")]
    fn poll_readable(&mut self, fd: Fd, timeout_ms: i32) -> Result<PollOutcome, WmtError> {
        let mut err = 0;
        let ret = unsafe { ffi::wmt_sys_poll_readable(fd.0, timeout_ms, &mut err) };
        match ret {
            0 => Ok(PollOutcome::Timeout),
            1 => Ok(PollOutcome::Readable),
            2 => Ok(PollOutcome::StopRequested),
            3 => Ok(PollOutcome::Hangup),
            -4 => Ok(PollOutcome::Interrupted),
            _ => Err(WmtError::io("poll", err)),
        }
    }

    #[cfg(not(target_os = "android"))]
    fn poll_readable(&mut self, _fd: Fd, _timeout_ms: i32) -> Result<PollOutcome, WmtError> {
        Err(WmtError::io("poll", 38))
    }

    #[cfg(target_os = "android")]
    fn read_cmd(&mut self, fd: Fd, buf: &mut [u8]) -> Result<usize, WmtError> {
        let mut err = 0;
        let ret = unsafe { ffi::wmt_sys_read(fd.0, buf.as_mut_ptr(), buf.len(), &mut err) };
        if ret < 0 {
            Err(WmtError::io("read", err))
        } else {
            Ok(ret as usize)
        }
    }

    #[cfg(not(target_os = "android"))]
    fn read_cmd(&mut self, _fd: Fd, _buf: &mut [u8]) -> Result<usize, WmtError> {
        Err(WmtError::io("read", 38))
    }

    #[cfg(target_os = "android")]
    fn write_resp(&mut self, fd: Fd, data: &[u8]) -> Result<usize, WmtError> {
        let mut err = 0;
        let ret = unsafe { ffi::wmt_sys_write(fd.0, data.as_ptr(), data.len(), &mut err) };
        if ret < 0 {
            Err(WmtError::io("write", err))
        } else {
            Ok(ret as usize)
        }
    }

    #[cfg(not(target_os = "android"))]
    fn write_resp(&mut self, _fd: Fd, _data: &[u8]) -> Result<usize, WmtError> {
        Err(WmtError::io("write", 38))
    }

    #[cfg(target_os = "android")]
    fn chown_path(&mut self, path: &str, uid: u32, gid: u32) -> Result<(), WmtError> {
        let c_path = to_cstring(path)?;
        let mut err = 0;
        let ret = unsafe { ffi::wmt_sys_chown(c_path.as_ptr(), uid, gid, &mut err) };
        if ret != 0 {
            Err(WmtError::io("chown", err))
        } else {
            Ok(())
        }
    }

    #[cfg(not(target_os = "android"))]
    fn chown_path(&mut self, _path: &str, _uid: u32, _gid: u32) -> Result<(), WmtError> {
        Err(WmtError::io("chown", 38))
    }

    #[cfg(target_os = "android")]
    fn get_property(&mut self, key: &str) -> Option<String> {
        let c_key = to_cstring(key).ok()?;
        let mut buf = [0u8; 128];
        let len = unsafe {
            ffi::wmt_sys_get_prop(
                c_key.as_ptr(),
                buf.as_mut_ptr().cast::<core::ffi::c_char>(),
                buf.len(),
            )
        };
        if len <= 0 {
            return None;
        }
        let used = (len as usize).min(buf.len());
        let end = buf[..used].iter().position(|&b| b == 0).unwrap_or(used);
        std::str::from_utf8(&buf[..end]).ok().map(str::to_string)
    }

    #[cfg(not(target_os = "android"))]
    fn get_property(&mut self, _key: &str) -> Option<String> {
        None
    }

    #[cfg(target_os = "android")]
    fn set_property(&mut self, key: &str, value: &str) -> Result<(), WmtError> {
        let c_key = to_cstring(key)?;
        let c_val = to_cstring(value)?;
        let ret = unsafe { ffi::wmt_sys_set_prop(c_key.as_ptr(), c_val.as_ptr()) };
        if ret != 0 {
            Err(WmtError::PropertyFailed("android_property"))
        } else {
            Ok(())
        }
    }

    #[cfg(not(target_os = "android"))]
    fn set_property(&mut self, _key: &str, _value: &str) -> Result<(), WmtError> {
        Err(WmtError::PropertyFailed("unsupported_host"))
    }

    fn list_dir(&mut self, path: &str) -> Result<Vec<String>, WmtError> {
        let read_dir = std::fs::read_dir(path)
            .map_err(|err| WmtError::io("readdir", err.raw_os_error().unwrap_or(5)))?;
        let mut names = Vec::new();
        for entry in read_dir.flatten() {
            if let Some(name) = entry.file_name().to_str() {
                names.push(name.to_string());
            }
        }
        Ok(names)
    }

    fn read_file_capped(&mut self, path: &str, max_bytes: usize) -> Result<Vec<u8>, WmtError> {
        let file = File::open(path)
            .map_err(|err| WmtError::io("open_file", err.raw_os_error().unwrap_or(5)))?;
        let mut out = Vec::new();
        file.take(max_bytes as u64)
            .read_to_end(&mut out)
            .map_err(|err| WmtError::io("read_file", err.raw_os_error().unwrap_or(5)))?;
        Ok(out)
    }

    fn sleep_ms(&mut self, ms: u64) {
        thread::sleep(Duration::from_millis(ms));
    }

    #[cfg(target_os = "android")]
    fn install_signal_handlers(&mut self) -> Result<(), WmtError> {
        let mut err = 0;
        let ret = unsafe { ffi::wmt_sys_install_signals(&mut err) };
        if ret != 0 {
            Err(WmtError::io("sigaction", err))
        } else {
            Ok(())
        }
    }

    #[cfg(not(target_os = "android"))]
    fn install_signal_handlers(&mut self) -> Result<(), WmtError> {
        Ok(())
    }

    #[cfg(target_os = "android")]
    fn should_stop(&self) -> bool {
        unsafe { ffi::wmt_sys_should_stop() != 0 }
    }

    #[cfg(not(target_os = "android"))]
    fn should_stop(&self) -> bool {
        false
    }

    #[cfg(target_os = "android")]
    fn spawn_power_on(&mut self, fd: Fd, arg: usize) -> Result<(), WmtError> {
        let mut err = 0;
        let ret =
            unsafe { ffi::wmt_sys_spawn_power_on(fd.0, arg as core::ffi::c_ulong, &mut err) };
        if ret != 0 {
            Err(WmtError::io("pthread_create", err))
        } else {
            Ok(())
        }
    }

    #[cfg(not(target_os = "android"))]
    fn spawn_power_on(&mut self, _fd: Fd, _arg: usize) -> Result<(), WmtError> {
        Ok(())
    }

    #[cfg(target_os = "android")]
    fn log(&mut self, level: LogLevel, tag: &str, msg: &str) {
        let prio = match level {
            LogLevel::Debug => 3,
            LogLevel::Info => 4,
            LogLevel::Warn => 5,
            LogLevel::Error => 6,
        };
        if let (Ok(c_tag), Ok(c_msg)) = (to_cstring(tag), to_cstring(msg)) {
            unsafe { ffi::wmt_sys_log(prio, c_tag.as_ptr(), c_msg.as_ptr()) };
        }
    }

    #[cfg(not(target_os = "android"))]
    fn log(&mut self, level: LogLevel, tag: &str, msg: &str) {
        let prefix = match level {
            LogLevel::Debug => "D",
            LogLevel::Info => "I",
            LogLevel::Warn => "W",
            LogLevel::Error => "E",
        };
        eprintln!("{prefix}/{tag}: {msg}");
    }
}
