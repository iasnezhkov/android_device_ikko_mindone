// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::calib::{self, PmicAdcCali};
use crate::learned::{self, Companion};
use crate::shadow::{self, Clock, Gm30, Log, Shadow};
use crate::store::{self, ShadowState};
use crate::transport::{self, raw::RawNetlink, Transport};
use nix::poll::{poll, PollFd, PollFlags, PollTimeout};
use nix::sys::signal::{pthread_sigmask, SigSet, SigmaskHow, Signal};
use nix::sys::signalfd::{siginfo, SfdFlags, SignalFd};
use nix::sys::time::TimeSpec;
use nix::sys::timerfd::{ClockId, Expiration, TimerFd, TimerFlags, TimerSetTimeFlags};
use nix::time::clock_gettime;
use nix::unistd::read;
use std::io;
use std::mem::size_of;
use std::os::fd::{AsFd, AsRawFd};
use std::path::Path;
use std::time::Duration;

pub struct Boottime;

impl Clock for Boottime {
    fn now_ns(&self) -> io::Result<u64> {
        let time = clock_gettime(nix::time::ClockId::CLOCK_BOOTTIME)?;
        Ok(time.tv_sec() as u64 * 1_000_000_000 + time.tv_nsec() as u64)
    }
}

struct Connection(Option<transport::NetlinkTransport<RawNetlink>>);

impl Transport for Connection {
    fn send_request(
        &mut self,
        request: &[u8],
        sequence: u32,
        timeout: Duration,
    ) -> Result<(), transport::Error> {
        if self.0.is_none() {
            self.0 = Some(
                RawNetlink::open()
                    .map_err(transport::Error::Io)?
                    .transport(),
            );
        }
        let result = self
            .0
            .as_mut()
            .unwrap()
            .send_request(request, sequence, timeout);
        if result.is_err() {
            self.0 = None;
        }
        result
    }

    fn receive_reply(
        &mut self,
        sequence: u32,
        timeout: Duration,
    ) -> Result<Vec<u8>, transport::Error> {
        let result = self
            .0
            .as_mut()
            .ok_or(transport::Error::NoPendingRequest)?
            .receive_reply(sequence, timeout);
        if result.is_err() {
            self.0 = None;
        }
        result
    }
}

struct Waiter {
    timer: TimerFd,
    signal: SignalFd,
    old_mask: SigSet,
}

impl Waiter {
    fn new() -> io::Result<Self> {
        let timer = TimerFd::new(
            ClockId::CLOCK_BOOTTIME,
            TimerFlags::TFD_CLOEXEC | TimerFlags::TFD_NONBLOCK,
        )?;
        let mut mask = SigSet::empty();
        mask.add(Signal::SIGTERM);
        let mut old_mask = SigSet::empty();
        pthread_sigmask(SigmaskHow::SIG_BLOCK, Some(&mask), Some(&mut old_mask))?;
        match SignalFd::with_flags(&mask, SfdFlags::SFD_CLOEXEC | SfdFlags::SFD_NONBLOCK) {
            Ok(signal) => Ok(Self {
                timer,
                signal,
                old_mask,
            }),
            Err(error) => {
                let _ = pthread_sigmask(SigmaskHow::SIG_SETMASK, Some(&old_mask), None);
                Err(error.into())
            }
        }
    }

    fn wait(&self, delay: Duration) -> io::Result<bool> {
        self.timer.set(
            Expiration::OneShot(TimeSpec::from_duration(delay)),
            TimerSetTimeFlags::empty(),
        )?;
        let mut fds = [
            PollFd::new(self.signal.as_fd(), PollFlags::POLLIN),
            PollFd::new(self.timer.as_fd(), PollFlags::POLLIN),
        ];
        loop {
            if let Err(error) = poll(&mut fds, PollTimeout::NONE) {
                let error = io::Error::from(error);
                if error.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(error);
            }
            if fds.iter().any(|fd| {
                fd.revents()
                    .unwrap_or(PollFlags::empty())
                    .intersects(PollFlags::POLLERR | PollFlags::POLLHUP | PollFlags::POLLNVAL)
            }) {
                return Err(io::Error::other("timer or signal poll failure"));
            }
            if fds[0]
                .revents()
                .unwrap_or(PollFlags::empty())
                .contains(PollFlags::POLLIN)
            {
                let mut signal = [0u8; size_of::<siginfo>()];
                if read(self.signal.as_fd().as_raw_fd(), &mut signal)? != signal.len() {
                    return Err(io::Error::last_os_error());
                }
                return Ok(false);
            }
            if fds[1]
                .revents()
                .unwrap_or(PollFlags::empty())
                .contains(PollFlags::POLLIN)
            {
                let mut expirations = [0u8; size_of::<u64>()];
                if read(self.timer.as_fd().as_raw_fd(), &mut expirations)? != expirations.len() {
                    return Err(io::Error::last_os_error());
                }
                return Ok(true);
            }
        }
    }
}

impl Drop for Waiter {
    fn drop(&mut self) {
        let _ = pthread_sigmask(SigmaskHow::SIG_SETMASK, Some(&self.old_mask), None);
    }
}

pub const DATA_ROOT: &str = "/data/vendor/mindone_gauge";
pub const LEARNED_SAVE_INTERVAL_NS: u64 = 1_800_000_000_000;
pub const COMPANION_IDLE_PERIOD_S: u64 = 300;

fn shadow_enabled() -> bool {
    #[cfg(target_os = "android")]
    {
        if let Ok(Some(value)) =
            rustutils::android::system_properties::read("persist.vendor.mindone.gauge.shadow")
        {
            return value.trim() == "true";
        }
    }
    false
}

pub fn calibrate() -> Result<(), Box<dyn std::error::Error>> {
    let cache = Path::new(calib::CACHE_PATH);
    let outcome = match calib::read_cache(cache) {
        Ok(value) => {
            let mut sink = PmicAdcCali::open(Path::new(calib::DEVICE_PATH))?;
            calib::apply_value(value, &mut sink)?
        }
        Err(skip) => calib::Outcome::Skipped(skip),
    };
    eprintln!("mindone_gauged {}", calib::report(outcome));
    Ok(())
}

fn companion() -> Companion {
    Companion::new(
        Path::new(DATA_ROOT),
        Path::new(learned::LEGACY_PATH),
        Path::new(learned::SYSFS_ROOT),
    )
}

fn restore_learned(companion: &mut Companion) {
    eprintln!(
        "mindone_gauged {}",
        learned::report_restore(companion.restore())
    );
}

fn save_learned(companion: &mut Companion) {
    if let Some(line) = learned::report_save(companion.save()) {
        eprintln!("mindone_gauged {line}");
    }
}

fn configured_period() -> u64 {
    #[cfg(target_os = "android")]
    {
        if let Ok(Some(value)) =
            rustutils::android::system_properties::read("ro.vendor.mindone.gauge.period_s")
        {
            return shadow::period_seconds(&value);
        }
    }
    shadow::period_seconds("")
}

fn persist(root: &Path, shadow: &Shadow) {
    let state = shadow
        .rows
        .back()
        .map(|row| ShadowState {
            charge_in_uah: row.charge_in_uah,
            acquired_ns: row.acquired_ns,
            sequence: row.sequence,
            ..ShadowState::default()
        })
        .unwrap_or_default();
    if let Err(error) = store::write_shadow_atomic(&root.join("shadow.bin"), state) {
        eprintln!("mindone_gauged store:{error}");
    }
}

pub fn run() -> Result<(), Box<dyn std::error::Error>> {
    let waiter = Waiter::new()?;
    let clock = Boottime;
    let root = Path::new(DATA_ROOT);
    let telemetry = shadow_enabled();
    let mut learned_state = companion();
    restore_learned(&mut learned_state);

    let log = if telemetry {
        Some(Log::new(root, shadow::LOG_LIMIT)?)
    } else {
        None
    };
    let period = configured_period();
    eprintln!("mindone_gauged started shadow={telemetry} period_s={period}");
    let mut shadow = Shadow::new(period);
    let mut connection = Connection(None);
    let mut saved_ns = clock.now_ns()?;
    let mut learned_ns = 0u64;
    loop {
        let delay = if telemetry {
            let gm = Gm30::read(Path::new(learned::SYSFS_ROOT));
            let delay = shadow.poll(&mut connection, &clock, gm)?;
            if let (Some(log), Some(row)) = (log.as_ref(), shadow.rows.back()) {
                if let Err(error) = log.append(row) {
                    eprintln!("mindone_gauged log:{error}");
                }
            }
            delay
        } else {
            Duration::from_secs(COMPANION_IDLE_PERIOD_S)
        };
        let now = clock.now_ns()?;
        if telemetry && now.saturating_sub(saved_ns) >= 600_000_000_000 {
            persist(root, &shadow);
            saved_ns = now;
        }
        if learned_ns == 0 || now.saturating_sub(learned_ns) >= LEARNED_SAVE_INTERVAL_NS {
            save_learned(&mut learned_state);
            learned_ns = now.max(1);
        }
        if !waiter.wait(delay)? {
            break;
        }
    }
    save_learned(&mut learned_state);
    if telemetry {
        persist(root, &shadow);
    }
    Ok(())
}
