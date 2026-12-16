// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use mindone_nvram_daemon_core::{run_readonly_verify, DaemonPlatform, VerifierConfig};
use std::process::ExitCode;
use std::thread;
use std::time::Duration;

#[cfg(target_os = "android")]
use std::ffi::CString;

#[cfg(target_os = "android")]
extern "C" {
    fn __system_property_set(name: *const libc::c_char, value: *const libc::c_char) -> libc::c_int;
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
}

#[cfg(target_os = "android")]
fn log_msg(prio: libc::c_int, msg: &str) {
    let tag = CString::new("NVRAM").unwrap_or_default();
    let text = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    unsafe {
        let _ = __android_log_write(prio, tag.as_ptr(), text.as_ptr());
    }
}

#[cfg(not(target_os = "android"))]
fn log_msg(_prio: libc::c_int, msg: &str) {
    eprintln!("NVRAM: {msg}");
}

struct AndroidDaemonPlatform;

impl DaemonPlatform for AndroidDaemonPlatform {
    #[cfg(target_os = "android")]
    fn set_property(&mut self, key: &str, value: &str) -> bool {
        let Ok(c_key) = CString::new(key) else {
            return false;
        };
        let Ok(c_val) = CString::new(value) else {
            return false;
        };
        unsafe { __system_property_set(c_key.as_ptr(), c_val.as_ptr()) == 0 }
    }

    #[cfg(not(target_os = "android"))]
    fn set_property(&mut self, _key: &str, _value: &str) -> bool {
        true
    }

    fn sleep(&mut self, duration: Duration) {
        thread::sleep(duration);
    }
}

fn main() -> ExitCode {
    log_msg(4, "nvram_daemon_open read-only verifier start");
    let cfg = VerifierConfig::default();
    let mut platform = AndroidDaemonPlatform;
    match run_readonly_verify(&cfg, &mut platform) {
        Ok(report) => {
            log_msg(4, &format!("nvram_daemon_open verified OK: {report:?}"));
            ExitCode::SUCCESS
        }
        Err(err) => {
            log_msg(6, &format!("nvram_daemon_open FAILED: {err:?}"));
            ExitCode::FAILURE
        }
    }
}
