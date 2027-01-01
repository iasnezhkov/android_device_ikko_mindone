// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use mindone_ccci_mdinit_core::boot::{
    boot_or_attach_modem, md_status_prop_key, start_and_wait_md_ready, BootConfig, BootPlatform,
};
use mindone_ccci_mdinit_core::fsd::{
    run_fsd_loop, FsCharDevice, FsDeviceError, FsService, PosixReadOnlyOtp, SandboxConfig,
};
use mindone_ccci_mdinit_core::ioctl::{
    CcbCtrlInfo, CcciCcbConfig, CCCI_DEV_CCB_CTRL, CCCI_DEV_FS, CCCI_DEV_IOCTL0, CCCI_DEV_IPC_5,
    CCCI_DEV_MONITOR, CCCI_IOC_AP_ENG_BUILD, CCCI_IOC_CCB_CTRL_INFO, CCCI_IOC_DO_START_MD,
    CCCI_IOC_DO_STOP_MD, CCCI_IOC_GET_CCB_CONFIG, CCCI_IOC_GET_CCB_CONFIG_LENGTH,
    CCCI_IOC_GET_MD_STATE, CCCI_IOC_SEND_BATTERY_INFO, CCCI_IOC_SET_BOOT_DATA,
    CCCI_IOC_SET_MD_IMG_EXIST, CCCI_IOC_SIM_LOCK_RANDOM_PATTERN, CCCI_IPC_UPDATE_TIME,
    CCCI_IPC_UPDATE_TIMEZONE, CCCI_IPC_WAIT_MD_READY, CCCI_IPC_WAIT_TIME_UPDATE, MD_BOOT_DATA_LEN,
    MD_IMG_EXIST_LEN,
};
use mindone_ccci_mdinit_core::monitor::{
    MonitorDispatcher, MonitorIoError, MonitorSink, MonitorSource, ResetBackoff,
    MONITOR_RECORD_BYTES,
};
use mindone_ccci_mdinit_core::sysenv_ro::{ReadOnlySysenv, DEFAULT_PARA_PATH};
use mindone_ccci_mdinit_core::time_sync::{
    run_time_sync_loop, TimeSyncError, TimeSyncPort, TimezoneProvider,
};
use std::ffi::CString;
use std::fs::File;
use std::io::Read;
use std::os::unix::io::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::path::Path;
use std::process::ExitCode;
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::thread;
use std::time::Duration;

static STOP_REQUESTED: AtomicBool = AtomicBool::new(false);
static STOP_WAKE_READ_FD: AtomicI32 = AtomicI32::new(-1);
static STOP_WAKE_WRITE_FD: AtomicI32 = AtomicI32::new(-1);

fn signal_stop_wake() {
    let wfd = STOP_WAKE_WRITE_FD.load(Ordering::Acquire);
    if wfd >= 0 {
        let byte: u8 = 1;
        let _ = unsafe { libc::write(wfd, (&raw const byte).cast::<libc::c_void>(), 1) };
    }
}

extern "C" fn handle_signal(_sig: libc::c_int) {
    STOP_REQUESTED.store(true, Ordering::SeqCst);
    signal_stop_wake();
}

#[cfg(target_os = "android")]
extern "C" {
    fn __system_property_get(name: *const libc::c_char, value: *mut libc::c_char) -> libc::c_int;
    fn __system_property_set(name: *const libc::c_char, value: *const libc::c_char) -> libc::c_int;
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
    fn mindone_ccci_abi_sentinel() -> u32;
}

#[cfg(target_os = "android")]
fn log_msg(prio: libc::c_int, msg: &str) {
    let tag = CString::new("ccci_mdinit").unwrap_or_default();
    let text = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    unsafe {
        let _ = __android_log_write(prio, tag.as_ptr(), text.as_ptr());
    }
}

#[cfg(not(target_os = "android"))]
fn log_msg(_prio: libc::c_int, msg: &str) {
    eprintln!("ccci_mdinit: {msg}");
}

fn last_errno() -> i32 {
    std::io::Error::last_os_error()
        .raw_os_error()
        .unwrap_or(libc::EIO)
}

fn open_fd(path: &str, flags: libc::c_int) -> Result<OwnedFd, i32> {
    let c_path = CString::new(path).map_err(|_| libc::EINVAL)?;
    let fd = unsafe { libc::open(c_path.as_ptr(), flags | libc::O_CLOEXEC) };
    if fd < 0 {
        Err(last_errno())
    } else {
        Ok(unsafe { OwnedFd::from_raw_fd(fd) })
    }
}

#[cfg(target_os = "android")]
unsafe fn raw_ioctl<T>(fd: RawFd, req: u32, arg: *mut T) -> libc::c_int {
    unsafe { libc::ioctl(fd, req as libc::c_int, arg) }
}

#[cfg(not(target_os = "android"))]
unsafe fn raw_ioctl<T>(fd: RawFd, req: u32, arg: *mut T) -> libc::c_int {
    unsafe { libc::ioctl(fd, libc::c_ulong::from(req), arg) }
}

#[cfg(target_os = "android")]
unsafe fn raw_ioctl_val(fd: RawFd, req: u32, val: libc::c_ulong) -> libc::c_int {
    unsafe { libc::ioctl(fd, req as libc::c_int, val) }
}

#[cfg(not(target_os = "android"))]
unsafe fn raw_ioctl_val(fd: RawFd, req: u32, val: libc::c_ulong) -> libc::c_int {
    unsafe { libc::ioctl(fd, libc::c_ulong::from(req), val) }
}

struct PosixFsDevice {
    fd: OwnedFd,
}

impl PosixFsDevice {
    fn open_with_retry(path: &str, max_attempts: usize) -> Option<Self> {
        for _ in 0..max_attempts {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return None;
            }
            if let Ok(fd) = open_fd(path, libc::O_RDWR) {
                return Some(Self { fd });
            }
            thread::sleep(Duration::from_millis(20));
        }
        None
    }
}

impl FsCharDevice for PosixFsDevice {
    fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, FsDeviceError> {
        let n = unsafe {
            libc::read(
                self.fd.as_raw_fd(),
                buf.as_mut_ptr().cast::<libc::c_void>(),
                buf.len(),
            )
        };
        if n < 0 {
            return Err(match last_errno() {
                libc::EINTR => FsDeviceError::Interrupted,
                libc::EAGAIN => FsDeviceError::WouldBlock,
                other => FsDeviceError::Os(other),
            });
        }
        Ok(n as usize)
    }

    fn write_packet(&mut self, data: &[u8]) -> Result<usize, FsDeviceError> {
        let n = unsafe {
            libc::write(
                self.fd.as_raw_fd(),
                data.as_ptr().cast::<libc::c_void>(),
                data.len(),
            )
        };
        if n < 0 {
            return Err(match last_errno() {
                libc::EINTR => FsDeviceError::Interrupted,
                libc::EAGAIN => FsDeviceError::WouldBlock,
                other => FsDeviceError::Os(other),
            });
        }
        Ok(n as usize)
    }
}

struct PosixTimeSyncPort {
    fd: OwnedFd,
    last_tz: i32,
    last_tz_pushed: Option<i32>,
}

impl PosixTimeSyncPort {
    fn open_with_retry(path: &str, max_attempts: usize) -> Option<Self> {
        for _ in 0..max_attempts {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return None;
            }
            match open_fd(path, libc::O_RDWR) {
                Ok(fd) => {
                    return Some(Self {
                        fd,
                        last_tz: PosixTimezone.current_tz_minutes_west(),
                        last_tz_pushed: None,
                    });
                }
                Err(err) if err == libc::ENOENT || err == libc::EAGAIN => {
                    thread::sleep(Duration::from_millis(50));
                }
                Err(_) => return None,
            }
        }
        None
    }

    #[cfg(any(target_os = "android", target_os = "linux"))]
    fn wait_time_update_timerfd(&mut self) -> Result<(), TimeSyncError> {
        const TFD_TIMER_ABSTIME: libc::c_int = 1;
        const TFD_TIMER_CANCEL_ON_SET: libc::c_int = 2;
        const TZ_RECHECK_SECS: libc::time_t = 60;

        let tfd_raw = unsafe {
            libc::timerfd_create(
                libc::CLOCK_REALTIME,
                libc::TFD_CLOEXEC | libc::TFD_NONBLOCK,
            )
        };
        if tfd_raw < 0 {
            return self.wait_time_update_ioctl();
        }
        let tfd = unsafe { OwnedFd::from_raw_fd(tfd_raw) };
        loop {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return Err(TimeSyncError::Interrupted);
            }
            let mut now: libc::timespec = unsafe { std::mem::zeroed() };
            if unsafe { libc::clock_gettime(libc::CLOCK_REALTIME, &raw mut now) } != 0 {
                return Err(TimeSyncError::Os(last_errno()));
            }
            let its = libc::itimerspec {
                it_interval: libc::timespec {
                    tv_sec: 0,
                    tv_nsec: 0,
                },
                it_value: libc::timespec {
                    tv_sec: now.tv_sec.saturating_add(TZ_RECHECK_SECS),
                    tv_nsec: now.tv_nsec,
                },
            };
            let rc = unsafe {
                libc::timerfd_settime(
                    tfd.as_raw_fd(),
                    TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET,
                    &raw const its,
                    std::ptr::null_mut(),
                )
            };
            if rc < 0 {
                let err = last_errno();
                if err == libc::ECANCELED {
                    return Ok(());
                }
                return Err(TimeSyncError::Os(err));
            }
            loop {
                if STOP_REQUESTED.load(Ordering::SeqCst) {
                    return Err(TimeSyncError::Interrupted);
                }
                let wake_fd = STOP_WAKE_READ_FD.load(Ordering::Acquire);
                let mut pfds = [
                    libc::pollfd {
                        fd: tfd.as_raw_fd(),
                        events: libc::POLLIN,
                        revents: 0,
                    },
                    libc::pollfd {
                        fd: wake_fd,
                        events: libc::POLLIN,
                        revents: 0,
                    },
                ];
                let nfds: libc::nfds_t = if wake_fd >= 0 { 2 } else { 1 };
                let timeout_ms: libc::c_int = if wake_fd >= 0 { -1 } else { 1000 };
                let prc = unsafe { libc::poll(pfds.as_mut_ptr(), nfds, timeout_ms) };
                if prc < 0 {
                    let err = last_errno();
                    if err == libc::EINTR {
                        continue;
                    }
                    return Err(TimeSyncError::Os(err));
                }
                if prc == 0 {
                    continue;
                }
                if STOP_REQUESTED.load(Ordering::SeqCst)
                    || (wake_fd >= 0 && pfds[1].revents != 0)
                {
                    return Err(TimeSyncError::Interrupted);
                }
                if (pfds[0].revents & libc::POLLIN) == 0 {
                    return Err(TimeSyncError::Os(libc::EIO));
                }
                let mut expirations: u64 = 0;
                let n = unsafe {
                    libc::read(
                        tfd.as_raw_fd(),
                        (&raw mut expirations).cast::<libc::c_void>(),
                        std::mem::size_of::<u64>(),
                    )
                };
                if n < 0 {
                    let err = last_errno();
                    if err == libc::ECANCELED {
                        return Ok(());
                    }
                    if err == libc::EAGAIN || err == libc::EINTR {
                        continue;
                    }
                    return Err(TimeSyncError::Os(err));
                }
                let current_tz = PosixTimezone.current_tz_minutes_west();
                if current_tz != self.last_tz {
                    return Ok(());
                }
                break;
            }
        }
    }

    fn wait_time_update_ioctl(&mut self) -> Result<(), TimeSyncError> {
        let rc = unsafe { raw_ioctl_val(self.fd.as_raw_fd(), CCCI_IPC_WAIT_TIME_UPDATE, 0) };
        if rc < 0 {
            let err = last_errno();
            if err == libc::EINTR {
                Err(TimeSyncError::Interrupted)
            } else {
                Err(TimeSyncError::Os(err))
            }
        } else {
            Ok(())
        }
    }
}

impl TimeSyncPort for PosixTimeSyncPort {
    fn wait_md_ready(&mut self) -> Result<(), TimeSyncError> {
        let rc = unsafe { raw_ioctl_val(self.fd.as_raw_fd(), CCCI_IPC_WAIT_MD_READY, 0) };
        if rc < 0 {
            let err = last_errno();
            if err == libc::EINTR {
                Err(TimeSyncError::Interrupted)
            } else {
                Err(TimeSyncError::Os(err))
            }
        } else {
            Ok(())
        }
    }

    fn update_timezone(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
        let rc = unsafe {
            raw_ioctl_val(
                self.fd.as_raw_fd(),
                CCCI_IPC_UPDATE_TIMEZONE,
                tz_minutes_west as libc::c_uint as libc::c_ulong,
            )
        };
        if rc < 0 {
            Err(TimeSyncError::Os(last_errno()))
        } else {
            self.last_tz = tz_minutes_west;
            self.last_tz_pushed = Some(tz_minutes_west);
            Ok(())
        }
    }

    fn update_time(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
        let rc = unsafe {
            raw_ioctl_val(
                self.fd.as_raw_fd(),
                CCCI_IPC_UPDATE_TIME,
                tz_minutes_west as libc::c_uint as libc::c_ulong,
            )
        };
        if rc < 0 {
            Err(TimeSyncError::Os(last_errno()))
        } else {
            self.last_tz = tz_minutes_west;
            Ok(())
        }
    }

    fn wait_time_update(&mut self) -> Result<(), TimeSyncError> {
        #[cfg(any(target_os = "android", target_os = "linux"))]
        {
            self.wait_time_update_timerfd()
        }
        #[cfg(not(any(target_os = "android", target_os = "linux")))]
        {
            self.wait_time_update_ioctl()
        }
    }

    fn last_tz(&self) -> Option<i32> {
        self.last_tz_pushed
    }
}

struct PosixTimezone;

impl TimezoneProvider for PosixTimezone {
    fn current_tz_minutes_west(&self) -> i32 {
        let mut tv: libc::timeval = unsafe { std::mem::zeroed() };
        let rc = unsafe {
            libc::gettimeofday(&mut tv as *mut libc::timeval, std::ptr::null_mut())
        };
        if rc != 0 {
            return 0;
        }
        let mut tm: libc::tm = unsafe { std::mem::zeroed() };
        let ptr = unsafe { libc::localtime_r(&tv.tv_sec, &mut tm as *mut libc::tm) };
        if ptr.is_null() {
            0
        } else {
            -(tm.tm_gmtoff / 60) as i32
        }
    }
}

struct PosixMonitorSource {
    fd: RawFd,
}

impl MonitorSource for PosixMonitorSource {
    fn read_record(
        &mut self,
        buf: &mut [u8; MONITOR_RECORD_BYTES],
    ) -> Result<usize, MonitorIoError> {
        let n = unsafe {
            libc::read(
                self.fd,
                buf.as_mut_ptr().cast::<libc::c_void>(),
                buf.len(),
            )
        };
        if n < 0 {
            let err = last_errno();
            if err == libc::EINTR {
                return Err(MonitorIoError::Interrupted);
            }
            return Err(MonitorIoError::Os(err));
        }
        if n == 0 {
            return Err(MonitorIoError::Eof);
        }
        Ok(n as usize)
    }
}

struct AndroidBootPlatform {
    ioctl_fd: RawFd,
    ccb_fd: Option<OwnedFd>,
    md_id: u32,
}

impl AndroidBootPlatform {
    fn new(ioctl_fd: RawFd, md_id: u32) -> Self {
        let ccb_fd = open_fd(CCCI_DEV_CCB_CTRL, libc::O_RDWR | libc::O_NONBLOCK).ok();
        Self {
            ioctl_fd,
            ccb_fd,
            md_id,
        }
    }
}

impl BootPlatform for AndroidBootPlatform {
    fn set_process_name(&mut self, name: &str) -> Result<(), i32> {
        #[cfg(target_os = "android")]
        {
            let c_name = CString::new(name).map_err(|_| libc::EINVAL)?;
            let rc = unsafe { libc::prctl(libc::PR_SET_NAME, c_name.as_ptr(), 0, 0, 0) };
            if rc < 0 {
                return Err(last_errno());
            }
            Ok(())
        }
        #[cfg(not(target_os = "android"))]
        {
            let _ = name;
            Ok(())
        }
    }

    #[cfg(target_os = "android")]
    fn get_property(&self, key: &str) -> Option<String> {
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
    fn get_property(&self, key: &str) -> Option<String> {
        std::env::var(key).ok()
    }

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

    fn file_exists(&self, path: &str) -> bool {
        Path::new(path).exists()
    }

    fn read_file_ro(&self, path: &str) -> Option<Vec<u8>> {
        let mut file = File::open(path).ok()?;
        let mut buf = Vec::new();
        file.read_to_end(&mut buf).ok()?;
        Some(buf)
    }

    fn boottime_secs(&self) -> u64 {
        let mut ts: libc::timespec = unsafe { std::mem::zeroed() };
        #[cfg(target_os = "android")]
        let clk = libc::CLOCK_BOOTTIME;
        #[cfg(not(target_os = "android"))]
        let clk = libc::CLOCK_MONOTONIC;
        if unsafe { libc::clock_gettime(clk, &mut ts as *mut libc::timespec) } == 0 && ts.tv_sec >= 0
        {
            ts.tv_sec as u64
        } else {
            0
        }
    }

    fn sleep(&mut self, duration: Duration) {
        thread::sleep(duration);
    }

    fn ccb_get_config_length(&mut self) -> Result<u32, i32> {
        let Some(ref fd) = self.ccb_fd else {
            return Err(libc::ENODEV);
        };
        let mut len = 0u32;
        let rc = unsafe {
            raw_ioctl(
                fd.as_raw_fd(),
                CCCI_IOC_GET_CCB_CONFIG_LENGTH,
                &mut len as *mut u32,
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(len)
        }
    }

    fn ccb_get_config(&mut self, index: u32) -> Result<CcciCcbConfig, i32> {
        let Some(ref fd) = self.ccb_fd else {
            return Err(libc::ENODEV);
        };
        let mut cfg = CcciCcbConfig {
            user_id: index,
            ..CcciCcbConfig::default()
        };
        let rc = unsafe {
            raw_ioctl(
                fd.as_raw_fd(),
                CCCI_IOC_GET_CCB_CONFIG,
                &mut cfg as *mut CcciCcbConfig,
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(cfg)
        }
    }

    fn ccb_get_ctrl_info(&mut self, user_id: u32) -> Result<CcbCtrlInfo, i32> {
        let Some(ref fd) = self.ccb_fd else {
            return Err(libc::ENODEV);
        };
        let mut info = CcbCtrlInfo {
            user_id,
            ..CcbCtrlInfo::default()
        };
        let rc = unsafe {
            raw_ioctl(
                fd.as_raw_fd(),
                CCCI_IOC_CCB_CTRL_INFO,
                &mut info as *mut CcbCtrlInfo,
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(info)
        }
    }

    fn ioctl_set_boot_data(&mut self, data: &[u32; MD_BOOT_DATA_LEN]) -> Result<(), i32> {
        let mut copy = *data;
        let rc = unsafe {
            raw_ioctl(
                self.ioctl_fd,
                CCCI_IOC_SET_BOOT_DATA,
                copy.as_mut_ptr(),
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_set_md_img_exist(&mut self, exist: &[u32; MD_IMG_EXIST_LEN]) -> Result<(), i32> {
        let mut copy = *exist;
        let rc = unsafe {
            raw_ioctl(
                self.ioctl_fd,
                CCCI_IOC_SET_MD_IMG_EXIST,
                copy.as_mut_ptr(),
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_ap_eng_build(&mut self, is_eng: u32) -> Result<(), i32> {
        let mut val = is_eng;
        let rc = unsafe { raw_ioctl(self.ioctl_fd, CCCI_IOC_AP_ENG_BUILD, &mut val as *mut u32) };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_do_start_md(&mut self) -> Result<(), i32> {
        let rc = unsafe { raw_ioctl_val(self.ioctl_fd, CCCI_IOC_DO_START_MD, 0) };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_do_stop_md(&mut self, flight_mode: u32) -> Result<(), i32> {
        let mut val = flight_mode;
        let rc = unsafe { raw_ioctl(self.ioctl_fd, CCCI_IOC_DO_STOP_MD, &mut val as *mut u32) };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_get_md_state(&mut self) -> Result<u32, i32> {
        let mut state = 0u32;
        let rc =
            unsafe { raw_ioctl(self.ioctl_fd, CCCI_IOC_GET_MD_STATE, &mut state as *mut u32) };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(state)
        }
    }

    fn ioctl_send_battery_info(&mut self) -> Result<(), i32> {
        let rc = unsafe { raw_ioctl_val(self.ioctl_fd, CCCI_IOC_SEND_BATTERY_INFO, 0) };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }

    fn ioctl_sim_lock_random_pattern(&mut self, pattern: u32) -> Result<(), i32> {
        let mut val = pattern;
        let rc = unsafe {
            raw_ioctl(
                self.ioctl_fd,
                CCCI_IOC_SIM_LOCK_RANDOM_PATTERN,
                &mut val as *mut u32,
            )
        };
        if rc < 0 {
            Err(last_errno())
        } else {
            Ok(())
        }
    }
}

impl MonitorSink for AndroidBootPlatform {
    fn stop_modem(&mut self, flight_mode: bool) -> Result<(), i32> {
        let status_key = md_status_prop_key(self.md_id);
        self.set_property(
            &status_key,
            if flight_mode { "flightmode" } else { "reset" },
        );
        self.ioctl_do_stop_md(u32::from(flight_mode))
    }

    fn start_modem(&mut self, _flight_mode: bool) -> Result<(), i32> {
        let cfg = BootConfig {
            md_id: self.md_id,
            ..BootConfig::default()
        };
        start_and_wait_md_ready(self, &cfg, || STOP_REQUESTED.load(Ordering::SeqCst))
    }

    fn mark_exception(&mut self) {
        let status_key = md_status_prop_key(self.md_id);
        self.set_property(&status_key, "exception");
    }

    fn send_battery_info(&mut self) -> Result<(), i32> {
        self.ioctl_send_battery_info()
    }

    fn handle_store_md_type(&mut self, reserved: u32) {
        log_msg(4, &format!("store_nvram_md_type hint={reserved} (ro no-op)"));
    }

    fn handle_cfg_update(&mut self, need_reset: bool) -> Result<(), i32> {
        log_msg(4, &format!("cfg_update need_reset={need_reset}"));
        Ok(())
    }

    fn send_random_pattern(&mut self, pattern: u32) -> Result<(), i32> {
        self.ioctl_sim_lock_random_pattern(pattern)
    }

    fn sleep_backoff(&mut self, duration: Duration) {
        thread::sleep(duration);
    }
}

fn install_signals() {
    unsafe {
        libc::signal(libc::SIGTERM, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGPIPE, libc::SIG_IGN);
    }
}

fn main() -> ExitCode {
    install_signals();
    #[cfg(target_os = "android")]
    {
        let _ = unsafe { mindone_ccci_abi_sentinel() };
    }

    let md_id: u32 = std::env::args()
        .nth(1)
        .and_then(|s| s.parse::<u32>().ok())
        .unwrap_or(0);

    let monitor_fd = match open_fd(CCCI_DEV_MONITOR, libc::O_RDONLY) {
        Ok(fd) => fd,
        Err(err) => {
            log_msg(6, &format!("failed to open {CCCI_DEV_MONITOR}: errno={err}"));
            return ExitCode::FAILURE;
        }
    };

    let ioctl_fd_owner = open_fd(CCCI_DEV_IOCTL0, libc::O_RDWR).ok();
    let ioctl_raw_fd = ioctl_fd_owner
        .as_ref()
        .map(AsRawFd::as_raw_fd)
        .unwrap_or_else(|| monitor_fd.as_raw_fd());

    let fsd_handle = thread::Builder::new()
        .name("ccci_fsd".to_string())
        .spawn(move || {
            let Some(mut dev) = PosixFsDevice::open_with_retry(CCCI_DEV_FS, 500) else {
                log_msg(6, "failed to open /dev/ccci_fs");
                return;
            };
            let mut service = FsService::new(
                SandboxConfig::mindone_default(),
                PosixReadOnlyOtp::new(md_id),
            );
            match run_fsd_loop(&mut dev, &mut service, || STOP_REQUESTED.load(Ordering::SeqCst)) {
                Ok(n) => log_msg(4, &format!("ccci_fsd exited cleanly after {n} requests")),
                Err(err) => log_msg(6, &format!("ccci_fsd stopped with error: {err:?}")),
            }
        });

    let sysenv = ReadOnlySysenv::load_read_only(Path::new(DEFAULT_PARA_PATH));
    let mut platform = AndroidBootPlatform::new(ioctl_raw_fd, md_id);
    let boot_cfg = BootConfig {
        md_id,
        ..BootConfig::default()
    };

    if let Some(mut pre_tz) = PosixTimeSyncPort::open_with_retry(CCCI_DEV_IPC_5, 5) {
        let tz = PosixTimezone.current_tz_minutes_west();
        let _ = pre_tz.update_timezone(tz);
    }

    let boot_ok = match boot_or_attach_modem(&mut platform, &sysenv, &boot_cfg) {
        Ok(report) => {
            log_msg(4, &format!("md{md_id} boot ready: {report:?}"));
            true
        }
        Err(err) => {
            log_msg(6, &format!("md{md_id} boot failed: {err:?}"));
            false
        }
    };

    let mut wake_pipe_fds = [-1 as libc::c_int; 2];
    let wake_pipe_owners: Option<(OwnedFd, OwnedFd)> =
        if unsafe { libc::pipe(wake_pipe_fds.as_mut_ptr()) } == 0 {
            for fd in wake_pipe_fds {
                let _ = unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) };
                let flags = unsafe { libc::fcntl(fd, libc::F_GETFL) };
                if flags >= 0 {
                    let _ = unsafe { libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK) };
                }
            }
            STOP_WAKE_READ_FD.store(wake_pipe_fds[0], Ordering::Release);
            STOP_WAKE_WRITE_FD.store(wake_pipe_fds[1], Ordering::Release);
            Some((
                unsafe { OwnedFd::from_raw_fd(wake_pipe_fds[0]) },
                unsafe { OwnedFd::from_raw_fd(wake_pipe_fds[1]) },
            ))
        } else {
            None
        };

    let time_handle = thread::Builder::new()
        .name("ccci_time_sync".to_string())
        .spawn(|| {
            if let Some(mut port) = PosixTimeSyncPort::open_with_retry(CCCI_DEV_IPC_5, 500) {
                let stats = run_time_sync_loop(
                    &mut port,
                    &PosixTimezone,
                    || STOP_REQUESTED.load(Ordering::SeqCst),
                    8,
                );
                log_msg(4, &format!("time_sync finished: {stats:?}"));
            } else {
                log_msg(5, "failed to open /dev/ccci_ipc_5; continuing without time sync");
            }
        });

    let mut mon_src = PosixMonitorSource {
        fd: monitor_fd.as_raw_fd(),
    };
    let mut dispatcher = MonitorDispatcher::new(ResetBackoff::default());
    if boot_ok {
        dispatcher.mark_modem_ready();
    }
    match dispatcher.run_until(&mut mon_src, &mut platform, || {
        STOP_REQUESTED.load(Ordering::SeqCst)
    }) {
        Ok(n) => log_msg(4, &format!("monitor loop exited after {n} events")),
        Err(err) => log_msg(6, &format!("monitor loop error: {err:?}")),
    }

    STOP_REQUESTED.store(true, Ordering::SeqCst);
    signal_stop_wake();
    drop(ioctl_fd_owner);
    drop(monitor_fd);
    if let Ok(h) = fsd_handle {
        let _ = h.join();
    }
    if let Ok(h) = time_handle {
        let _ = h.join();
    }
    STOP_WAKE_WRITE_FD.store(-1, Ordering::Release);
    STOP_WAKE_READ_FD.store(-1, Ordering::Release);
    drop(wake_pipe_owners);
    ExitCode::SUCCESS
}
