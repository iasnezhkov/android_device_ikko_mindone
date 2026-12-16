// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::ffi::CString;
use std::io;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use mindone_xcap_core::engine::{CcciTransport, EngineError, XcapEngine};

#[cfg(target_os = "android")]
use mindone_xcap_core::tls_ffi::BoringSslHttpClient;
#[cfg(not(target_os = "android"))]
use mindone_xcap_core::http::PlainTcpHttpClient;

const CCCI_XCAP_DEVICE: &str = "/dev/ccci_ss_xcap";
const OPEN_RETRY_MS: u64 = 1000;
const LOOP_SLEEP_MS: u64 = 20;

static STOP_REQUESTED: AtomicBool = AtomicBool::new(false);

extern "C" fn handle_signal(_sig: libc::c_int) {
    STOP_REQUESTED.store(true, Ordering::SeqCst);
}

#[cfg(target_os = "android")]
extern "C" {
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
}

fn log_info(msg: &str) {
    #[cfg(target_os = "android")]
    {
        if let (Ok(tag), Ok(text)) = (CString::new("xcap_open"), CString::new(msg)) {
            unsafe {
                __android_log_write(4, tag.as_ptr(), text.as_ptr());
            }
        }
    }
    #[cfg(not(target_os = "android"))]
    {
        let _ = msg;
    }
}

struct CcciXcapDevice {
    fd: libc::c_int,
}

impl CcciXcapDevice {
    fn open_with_retry(path: &str) -> io::Result<Self> {
        let c_path = CString::new(path)
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "invalid device path"))?;
        loop {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return Err(io::Error::new(io::ErrorKind::Interrupted, "stop requested"));
            }
            let fd = unsafe {
                libc::open(
                    c_path.as_ptr(),
                    libc::O_RDWR | libc::O_CLOEXEC,
                )
            };
            if fd >= 0 {
                return Ok(Self { fd });
            }
            let err = io::Error::last_os_error();
            match err.raw_os_error() {
                Some(libc::ENOENT)
                | Some(libc::EBUSY)
                | Some(libc::EAGAIN)
                | Some(libc::EINTR)
                | Some(libc::EACCES) => {
                    std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
                }
                _ => return Err(err),
            }
        }
    }
}

impl Drop for CcciXcapDevice {
    fn drop(&mut self) {
        if self.fd >= 0 {
            unsafe {
                libc::close(self.fd);
            }
        }
    }
}

impl CcciTransport for CcciXcapDevice {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = unsafe {
            libc::read(
                self.fd,
                buf.as_mut_ptr().cast::<libc::c_void>(),
                buf.len(),
            )
        };
        if n < 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(n as usize)
        }
    }

    fn write_all(&mut self, buf: &[u8]) -> io::Result<()> {
        let mut off = 0usize;
        while off < buf.len() {
            let n = unsafe {
                libc::write(
                    self.fd,
                    buf[off..].as_ptr().cast::<libc::c_void>(),
                    buf.len() - off,
                )
            };
            if n < 0 {
                let err = io::Error::last_os_error();
                if err.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(err);
            }
            if n == 0 {
                return Err(io::Error::new(
                    io::ErrorKind::WriteZero,
                    "ccci_ss_xcap zero write",
                ));
            }
            off += n as usize;
        }
        Ok(())
    }
}

fn install_signals() {
    unsafe {
        libc::signal(libc::SIGTERM, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGPIPE, libc::SIG_IGN);
    }
}

fn main() {
    install_signals();
    log_info("starting xcap_open");

    let mut device = match CcciXcapDevice::open_with_retry(CCCI_XCAP_DEVICE) {
        Ok(d) => d,
        Err(e) => {
            log_info(&format!("failed to open {CCCI_XCAP_DEVICE}: {e}"));
            std::process::exit(1);
        }
    };

    #[cfg(target_os = "android")]
    let client = BoringSslHttpClient::default();
    #[cfg(not(target_os = "android"))]
    let client = PlainTcpHttpClient::default();

    let mut engine = XcapEngine::new(client);
    if let Err(e) = engine.send_handshake_req(&mut device) {
        log_info(&format!("handshake write failed: {e}"));
        std::process::exit(1);
    }

    while !STOP_REQUESTED.load(Ordering::SeqCst) {
        match engine.step(&mut device) {
            Ok(false) => std::thread::sleep(Duration::from_millis(LOOP_SLEEP_MS)),
            Ok(true) => {}
            Err(EngineError::Closed) => {
                log_info("ccci_ss_xcap closed by modem, exiting");
                break;
            }
            Err(EngineError::Wire(e)) => {
                log_info(&format!("wire error: {e}"));
            }
            Err(EngineError::SequenceMismatch { expected, got }) => {
                log_info(&format!("rx_seq mismatch expected={expected} got={got}"));
            }
            Err(EngineError::UnexpectedFrameDuringHandshake) => {}
            Err(EngineError::Io(e)) => {
                log_info(&format!("io error on ccci_ss_xcap: {e}"));
                std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
            }
        }
    }
}
