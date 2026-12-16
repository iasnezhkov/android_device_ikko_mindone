// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use mindone_ccci_rpcd_core::drdi::{
    read_md1drdi_from_path, AmmsResponse, DrdiBackend, DrdiSmem, MappedDrdi, NoFeatureDrdi,
    BANK4_DRDI_SMEM_SIZE, DEFAULT_MD1IMG_PREFIX,
};
use mindone_ccci_rpcd_core::handler::{
    DeviceIoError, EventSink, PropertyLookup, RpcDevice, RpcDispatcher, SysenvLookup,
};
use mindone_ccci_rpcd_core::rpc_wire::WireError;
use mindone_ccci_rpcd_core::sysenv::{SysenvAreaKind, SysenvTable, DEFAULT_PARA_PATH};
use std::ffi::CString;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;
use std::time::Duration;

const CCCI_RPC_DEV: &str = "/dev/ccci_rpc";
const OPEN_MAX_ATTEMPTS: usize = 800;

static STOP_REQUESTED: AtomicBool = AtomicBool::new(false);

extern "C" fn handle_signal(_sig: libc::c_int) {
    STOP_REQUESTED.store(true, Ordering::SeqCst);
}

#[cfg(target_os = "android")]
extern "C" {
    fn __system_property_get(name: *const libc::c_char, value: *mut libc::c_char) -> libc::c_int;
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
}

#[cfg(target_os = "android")]
fn log_msg(prio: libc::c_int, msg: &str) {
    let tag = CString::new("ccci_rpcd_open").unwrap_or_default();
    let text = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    unsafe {
        let _ = __android_log_write(prio, tag.as_ptr(), text.as_ptr());
    }
}

#[cfg(not(target_os = "android"))]
fn log_msg(_prio: libc::c_int, msg: &str) {
    eprintln!("ccci_rpcd_open: {msg}");
}

struct AndroidProperties;

impl PropertyLookup for AndroidProperties {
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
}

struct ReadOnlyParaSysenv {
    rw: Option<SysenvTable>,
    ro: Option<SysenvTable>,
}

impl ReadOnlyParaSysenv {
    fn load(path: &Path) -> Self {
        let rw = SysenvTable::read_only_from_path(path, SysenvAreaKind::Rw).ok();
        let ro = SysenvTable::read_only_from_path(path, SysenvAreaKind::Ro).ok();
        Self { rw, ro }
    }
}

impl SysenvLookup for ReadOnlyParaSysenv {
    fn get_sysenv(&self, key: &str) -> Option<String> {
        if let Some(val) = self.rw.as_ref().and_then(|t| t.get(key)) {
            return Some(val.to_string());
        }
        self.ro
            .as_ref()
            .and_then(|t| t.get(key))
            .map(str::to_string)
    }
}

struct LogEventSink;

impl EventSink for LogEventSink {
    fn on_capid(&mut self, md_capid: u32, md_aac: u32) {
        log_msg(
            4,
            &format!("IPC_RPC_SAVE_MD_CAPID md_capid=0x{md_capid:x} md_aac=0x{md_aac:x}"),
        );
    }

    fn on_unknown_op(&mut self, opcode: u32) {
        log_msg(5, &format!("unknown RPC opcode 0x{opcode:x}"));
    }

    fn on_wire_error(&mut self, err: WireError) {
        log_msg(5, &format!("malformed RPC packet: {err:?}"));
    }
}

struct MmapDrdiSmem {
    ptr: *mut u8,
    len: usize,
}

impl MmapDrdiSmem {
    fn map(fd: libc::c_int, size: usize) -> Option<Self> {
        let mapped = unsafe {
            libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            )
        };
        if mapped == libc::MAP_FAILED || mapped.is_null() {
            return None;
        }
        Some(Self {
            ptr: mapped.cast::<u8>(),
            len: size,
        })
    }
}

impl DrdiSmem for MmapDrdiSmem {
    fn len(&self) -> usize {
        self.len
    }

    fn write_at(&mut self, offset: usize, data: &[u8]) -> bool {
        let Some(end) = offset.checked_add(data.len()) else {
            return false;
        };
        if end > self.len {
            return false;
        }
        for (i, &byte) in data.iter().enumerate() {
            unsafe {
                ptr::write_volatile(self.ptr.add(offset + i), byte);
            }
        }
        true
    }
}

impl Drop for MmapDrdiSmem {
    fn drop(&mut self) {
        if !self.ptr.is_null() && self.len > 0 {
            unsafe {
                libc::munmap(self.ptr.cast::<libc::c_void>(), self.len);
            }
        }
    }
}

enum RuntimeDrdi {
    Active(MappedDrdi<MmapDrdiSmem>),
    Disabled(NoFeatureDrdi),
}

impl DrdiBackend for RuntimeDrdi {
    fn handle(&mut self, request: &[u8]) -> (i32, AmmsResponse) {
        match self {
            Self::Active(inner) => inner.handle(request),
            Self::Disabled(inner) => inner.handle(request),
        }
    }
}

fn init_runtime_drdi(rpc_fd: libc::c_int, props: &AndroidProperties) -> RuntimeDrdi {
    let mut candidates = Vec::new();
    if let Some(suffix) = props.get_property("ro.boot.slot_suffix") {
        let trimmed = suffix.trim();
        if !trimmed.is_empty() {
            candidates.push(PathBuf::from(format!("{DEFAULT_MD1IMG_PREFIX}{trimmed}")));
        }
    }
    candidates.push(PathBuf::from(DEFAULT_MD1IMG_PREFIX));

    let mut image = None;
    for path in &candidates {
        if let Some(bytes) = read_md1drdi_from_path(path) {
            log_msg(
                4,
                &format!("loaded md1drdi ({} bytes) from {}", bytes.len(), path.display()),
            );
            image = Some(bytes);
            break;
        }
    }

    let Some(drdi_image) = image else {
        log_msg(4, "md1drdi section absent or unreadable; using NoFeatureDrdi");
        return RuntimeDrdi::Disabled(NoFeatureDrdi);
    };

    let Some(smem) = MmapDrdiSmem::map(rpc_fd, BANK4_DRDI_SMEM_SIZE) else {
        let err = std::io::Error::last_os_error();
        log_msg(
            5,
            &format!("mmap /dev/ccci_rpc DRDI smem failed ({err}); falling back to NoFeatureDrdi"),
        );
        return RuntimeDrdi::Disabled(NoFeatureDrdi);
    };

    RuntimeDrdi::Active(MappedDrdi::new(drdi_image, smem))
}

struct PosixRpcDevice {
    fd: libc::c_int,
}

impl PosixRpcDevice {
    fn raw_fd(&self) -> libc::c_int {
        self.fd
    }

    fn open_with_retry(path: &str) -> Option<Self> {
        let c_path = CString::new(path).ok()?;
        for attempt in 0..OPEN_MAX_ATTEMPTS {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return None;
            }
            let fd = unsafe { libc::open(c_path.as_ptr(), libc::O_RDWR) };
            if fd >= 0 {
                log_msg(4, &format!("opened {path} fd={fd} after {attempt} retries"));
                return Some(Self { fd });
            }
            if attempt == 0 || attempt == 50 || attempt == 400 {
                let err = std::io::Error::last_os_error();
                log_msg(6, &format!("open {path} failed (attempt {attempt}): {err}"));
            }
            thread::sleep(Duration::from_millis(10));
        }
        None
    }
}

impl Drop for PosixRpcDevice {
    fn drop(&mut self) {
        unsafe {
            libc::close(self.fd);
        }
    }
}

impl RpcDevice for PosixRpcDevice {
    fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, DeviceIoError> {
        let n = unsafe { libc::read(self.fd, buf.as_mut_ptr().cast::<libc::c_void>(), buf.len()) };
        if n < 0 {
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or(libc::EIO);
            return Err(match err {
                libc::EINTR => DeviceIoError::Interrupted,
                libc::EAGAIN => DeviceIoError::WouldBlock,
                other => DeviceIoError::Os(other),
            });
        }
        Ok(n as usize)
    }

    fn write_packet(&mut self, data: &[u8]) -> Result<usize, DeviceIoError> {
        let n = unsafe {
            libc::write(
                self.fd,
                data.as_ptr().cast::<libc::c_void>(),
                data.len(),
            )
        };
        if n < 0 {
            let err = std::io::Error::last_os_error()
                .raw_os_error()
                .unwrap_or(libc::EIO);
            return Err(match err {
                libc::EINTR => DeviceIoError::Interrupted,
                libc::EAGAIN => DeviceIoError::WouldBlock,
                other => DeviceIoError::Os(other),
            });
        }
        Ok(n as usize)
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
    let Some(mut dev) = PosixRpcDevice::open_with_retry(CCCI_RPC_DEV) else {
        log_msg(6, "failed to open /dev/ccci_rpc");
        return ExitCode::FAILURE;
    };
    let sysenv = ReadOnlyParaSysenv::load(Path::new(DEFAULT_PARA_PATH));
    let drdi = init_runtime_drdi(dev.raw_fd(), &AndroidProperties);
    let mut dispatcher = RpcDispatcher::new(AndroidProperties, sysenv, drdi, LogEventSink);
    match dispatcher.run_until(&mut dev, || STOP_REQUESTED.load(Ordering::SeqCst)) {
        Ok(count) => {
            log_msg(4, &format!("exiting cleanly after {count} RPC requests"));
            ExitCode::SUCCESS
        }
        Err(err) => {
            log_msg(6, &format!("RPC loop terminated with error: {err:?}"));
            ExitCode::FAILURE
        }
    }
}
