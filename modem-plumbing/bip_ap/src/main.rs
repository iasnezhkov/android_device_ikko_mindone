// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::ffi::CString;
use std::io;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use mindone_bip_ap_core::channels::ChannelConfig;
use mindone_bip_ap_core::engine::{BipEngine, BipTransport, EngineError};

const CCCI_BIP_DEVICE: &str = "/dev/ccci_bip";
const OPEN_RETRY_MS: u64 = 250;
const POLL_IDLE_MS: libc::c_int = -1;
const IO_BACKOFF_MIN_MS: u64 = 250;
const IO_BACKOFF_MAX_MS: u64 = 30_000;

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
        if let (Ok(tag), Ok(text)) = (CString::new("bip_ap_open"), CString::new(msg)) {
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

struct CcciBipDevice {
    fd: libc::c_int,
}

impl CcciBipDevice {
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
                    libc::O_RDWR | libc::O_NONBLOCK | libc::O_CLOEXEC,
                )
            };
            if fd >= 0 {
                return Ok(Self { fd });
            }
            let err = io::Error::last_os_error();
            match err.raw_os_error() {
                Some(libc::ENOENT) | Some(libc::EBUSY) | Some(libc::EAGAIN)
                | Some(libc::EINTR) => {
                    std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
                }
                _ => return Err(err),
            }
        }
    }
}

impl Drop for CcciBipDevice {
    fn drop(&mut self) {
        if self.fd >= 0 {
            unsafe {
                libc::close(self.fd);
            }
        }
    }
}

impl BipTransport for CcciBipDevice {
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
        let deadline = Instant::now() + Duration::from_millis(2000);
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
                if err.kind() == io::ErrorKind::WouldBlock {
                    let Some(rem) = deadline.checked_duration_since(Instant::now()) else {
                        return Err(io::Error::new(
                            io::ErrorKind::TimedOut,
                            "ccci_bip write poll timeout",
                        ));
                    };
                    if rem.is_zero() {
                        return Err(io::Error::new(
                            io::ErrorKind::TimedOut,
                            "ccci_bip write poll timeout",
                        ));
                    }
                    let mut pfd = libc::pollfd {
                        fd: self.fd,
                        events: libc::POLLOUT,
                        revents: 0,
                    };
                    let poll_ms = rem.as_millis().min(i32::MAX as u128) as libc::c_int;
                    let prc = unsafe { libc::poll(&raw mut pfd, 1, poll_ms) };
                    if prc > 0 {
                        if (pfd.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL)) != 0
                            && (pfd.revents & libc::POLLOUT) == 0
                        {
                            return Err(io::Error::new(
                                io::ErrorKind::BrokenPipe,
                                "ccci_bip closed",
                            ));
                        }
                        continue;
                    }
                    if prc == 0 {
                        return Err(io::Error::new(
                            io::ErrorKind::TimedOut,
                            "ccci_bip write poll timeout",
                        ));
                    }
                    let perr = io::Error::last_os_error();
                    if perr.kind() == io::ErrorKind::Interrupted {
                        continue;
                    }
                    return Err(perr);
                }
                return Err(err);
            }
            if n == 0 {
                return Err(io::Error::new(io::ErrorKind::WriteZero, "ccci_bip zero write"));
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
    log_info("starting bip_ap_open");

    let mut device = match CcciBipDevice::open_with_retry(CCCI_BIP_DEVICE) {
        Ok(d) => d,
        Err(e) => {
            log_info(&format!("failed to open {CCCI_BIP_DEVICE}: {e}"));
            std::process::exit(1);
        }
    };

    #[cfg(any(target_os = "android", target_os = "linux"))]
    let mut nl_monitor = mindone_bip_ap_core::netlink::RtNetlinkMonitor::open("wlan0").ok();

    let mut engine = BipEngine::new(ChannelConfig::default());
    #[cfg(any(target_os = "android", target_os = "linux"))]
    if let Some(mon) = nl_monitor.as_ref() {
        engine.update_wlan_status(mon.status().clone());
    }
    if let Err(e) = engine.send_handshake_req(&mut device) {
        log_info(&format!("handshake write failed: {e}"));
        std::process::exit(1);
    }

    let mut io_backoff_ms = IO_BACKOFF_MIN_MS;

    while !STOP_REQUESTED.load(Ordering::SeqCst) {
        #[cfg(any(target_os = "android", target_os = "linux"))]
        if let Some(mon) = nl_monitor.as_mut() {
            if mon.poll() {
                engine.update_wlan_status(mon.status().clone());
            }
        }
        match engine.step(&mut device) {
            Ok(0) => {
                let mut pfds = Vec::with_capacity(4);
                pfds.push(libc::pollfd {
                    fd: device.fd,
                    events: libc::POLLIN,
                    revents: 0,
                });
                #[cfg(any(target_os = "android", target_os = "linux"))]
                if let Some(mon) = nl_monitor.as_ref() {
                    pfds.push(libc::pollfd {
                        fd: mon.raw_fd(),
                        events: libc::POLLIN,
                        revents: 0,
                    });
                }
                for fd in engine.channels().pollable_fds() {
                    pfds.push(libc::pollfd {
                        fd,
                        events: libc::POLLIN,
                        revents: 0,
                    });
                }
                let _ = unsafe {
                    libc::poll(pfds.as_mut_ptr(), pfds.len() as libc::nfds_t, POLL_IDLE_MS)
                };
                io_backoff_ms = IO_BACKOFF_MIN_MS;
            }
            Ok(_) => {
                io_backoff_ms = IO_BACKOFF_MIN_MS;
            }
            Err(EngineError::Closed) => {
                log_info("ccci_bip closed by modem, exiting");
                break;
            }
            Err(EngineError::Wire(e)) => {
                log_info(&format!("wire error: {e}"));
            }
            Err(EngineError::Io(e)) => {
                log_info(&format!("io error on ccci_bip: {e} (retry in {io_backoff_ms} ms)"));
                std::thread::sleep(Duration::from_millis(io_backoff_ms));
                io_backoff_ms = (io_backoff_ms.saturating_mul(2)).min(IO_BACKOFF_MAX_MS);
            }
            Err(EngineError::UnexpectedFrameDuringHandshake) => {}
        }
    }
}
