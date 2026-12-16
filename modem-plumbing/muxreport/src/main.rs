// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use mindone_muxreport_core::{
    run, IoctlError, ModemIoctl, PropertyStore, RunOutcome, CCCI_VERSION_PATH,
};
use std::ffi::CString;
use std::fs::File;
use std::io::Read;
use std::process::ExitCode;

#[cfg(target_os = "android")]
extern "C" {
    fn __system_property_get(name: *const libc::c_char, value: *mut libc::c_char) -> libc::c_int;
    fn __system_property_set(name: *const libc::c_char, value: *const libc::c_char) -> libc::c_int;
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
}

#[cfg(target_os = "android")]
fn log_msg(prio: libc::c_int, msg: &str) {
    let tag = CString::new("RIL_Mux").unwrap_or_default();
    let text = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    unsafe {
        let _ = __android_log_write(prio, tag.as_ptr(), text.as_ptr());
    }
}

#[cfg(not(target_os = "android"))]
fn log_msg(_prio: libc::c_int, msg: &str) {
    eprintln!("RIL_Mux: {msg}");
}

struct SystemProperties;

impl PropertyStore for SystemProperties {
    #[cfg(target_os = "android")]
    fn get(&self, key: &str) -> Option<String> {
        let c_key = CString::new(key).ok()?;
        let mut buf = [0u8; 92];
        let len = unsafe {
            __system_property_get(c_key.as_ptr(), buf.as_mut_ptr().cast::<libc::c_char>())
        };
        if len <= 0 {
            return None;
        }
        let n = (len as usize).min(buf.len() - 1);
        std::str::from_utf8(&buf[..n]).ok().map(str::to_string)
    }

    #[cfg(not(target_os = "android"))]
    fn get(&self, key: &str) -> Option<String> {
        std::env::var(key).ok()
    }

    #[cfg(target_os = "android")]
    fn set(&mut self, key: &str, value: &str) -> bool {
        let Ok(c_key) = CString::new(key) else {
            return false;
        };
        let Ok(c_val) = CString::new(value) else {
            return false;
        };
        unsafe { __system_property_set(c_key.as_ptr(), c_val.as_ptr()) == 0 }
    }

    #[cfg(not(target_os = "android"))]
    fn set(&mut self, _key: &str, _value: &str) -> bool {
        true
    }
}

struct PosixModemIoctl;

impl ModemIoctl for PosixModemIoctl {
    fn read_ccci_version(&self) -> Option<u8> {
        let mut file = File::open(CCCI_VERSION_PATH).ok()?;
        let mut buf = [0u8; 2];
        let n = file.read(&mut buf).ok()?;
        if n > 0 {
            Some(buf[0])
        } else {
            None
        }
    }

    fn issue_ioctl(&mut self, device: &str, request: u32, mut arg: u32) -> Result<(), IoctlError> {
        let c_path = CString::new(device).map_err(|_| IoctlError::OpenFailed(libc::EINVAL))?;
        let fd = unsafe { libc::open(c_path.as_ptr(), libc::O_RDWR | libc::O_NONBLOCK) };
        if fd < 0 {
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or(libc::EIO);
            return Err(match err {
                libc::EBUSY => IoctlError::OpenBusy,
                libc::ENOENT => IoctlError::OpenNotFound,
                other => IoctlError::OpenFailed(other),
            });
        }
        #[cfg(target_os = "android")]
        let rc = unsafe { libc::ioctl(fd, request as libc::c_int, &mut arg as *mut u32) };
        #[cfg(not(target_os = "android"))]
        let rc = unsafe { libc::ioctl(fd, libc::c_ulong::from(request), &mut arg as *mut u32) };
        let ioctl_errno = if rc < 0 {
            std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or(libc::EIO)
        } else {
            0
        };
        unsafe {
            libc::close(fd);
        }
        if rc < 0 {
            Err(IoctlError::IoctlFailed(ioctl_errno))
        } else {
            Ok(())
        }
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let mut props = SystemProperties;
    let mut modem = PosixModemIoctl;
    match run(&args, &mut props, &mut modem) {
        Ok(RunOutcome::Dispatched {
            case,
            target,
            device,
            request,
            arg,
        }) => {
            log_msg(
                4,
                &format!(
                    "[muxreport] dispatched case={} target={:?} dev={} req=0x{:x} arg=0x{:x}",
                    case.code(),
                    target,
                    device,
                    request,
                    arg
                ),
            );
            ExitCode::SUCCESS
        }
        Ok(RunOutcome::SkippedAlreadyRunning { case_code }) => {
            log_msg(
                6,
                &format!("[muxreport] TRM is still running (case={case_code})"),
            );
            ExitCode::SUCCESS
        }
        Ok(RunOutcome::WifiOnly { case_code }) => {
            log_msg(
                4,
                &format!("[muxreport] skipped wifi-only device (case={case_code})"),
            );
            ExitCode::SUCCESS
        }
        Ok(RunOutcome::UnsupportedCase { case_code }) => {
            log_msg(
                4,
                &format!("[muxreport] unsupported case={case_code}"),
            );
            ExitCode::SUCCESS
        }
        Ok(RunOutcome::InvalidCase { case_code }) => {
            log_msg(5, &format!("[muxreport] invalid case={case_code}"));
            ExitCode::SUCCESS
        }
        Err(err) => {
            log_msg(6, &format!("[muxreport] failed: {err:?}"));
            ExitCode::FAILURE
        }
    }
}
