// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum TimeSyncError {
    Interrupted,
    Os(i32),
}

pub trait TimeSyncPort {
    fn wait_md_ready(&mut self) -> Result<(), TimeSyncError> {
        Ok(())
    }
    fn update_timezone(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError>;
    fn update_time(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError>;
    fn wait_time_update(&mut self) -> Result<(), TimeSyncError>;
    fn last_tz(&self) -> Option<i32> {
        None
    }
}

pub trait TimezoneProvider {
    fn current_tz_minutes_west(&self) -> i32;
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct TimeSyncStats {
    pub md_ready_waited: bool,
    pub initial_tz_sent: bool,
    pub initial_time_sent: bool,
    pub updates_sent: usize,
    pub transient_errors: usize,
    pub tz_updates_suppressed: usize,
}

pub fn run_time_sync_loop<P, T, F>(
    port: &mut P,
    tz_provider: &T,
    mut should_stop: F,
    max_consecutive_errors: usize,
) -> TimeSyncStats
where
    P: TimeSyncPort,
    T: TimezoneProvider,
    F: FnMut() -> bool,
{
    let mut stats = TimeSyncStats::default();
    let mut consecutive_errors = 0usize;
    while !should_stop() {
        match port.wait_md_ready() {
            Ok(()) => {
                stats.md_ready_waited = true;
                break;
            }
            Err(TimeSyncError::Interrupted) => continue,
            Err(TimeSyncError::Os(_)) => {
                stats.transient_errors += 1;
                consecutive_errors += 1;
                if consecutive_errors >= max_consecutive_errors {
                    return stats;
                }
            }
        }
    }
    if should_stop() {
        return stats;
    }

    let initial_tz = tz_provider.current_tz_minutes_west();
    if port.update_timezone(initial_tz).is_ok() {
        stats.initial_tz_sent = true;
    }
    if port.update_time(initial_tz).is_ok() {
        stats.initial_time_sent = true;
    }

    consecutive_errors = 0;
    while !should_stop() {
        match port.wait_time_update() {
            Ok(()) => {
                consecutive_errors = 0;
                let tz = tz_provider.current_tz_minutes_west();
                if port.last_tz() == Some(tz) {
                    stats.tz_updates_suppressed += 1;
                } else {
                    let _ = port.update_timezone(tz);
                }
                if port.update_time(tz).is_ok() {
                    stats.updates_sent += 1;
                } else {
                    stats.transient_errors += 1;
                }
            }
            Err(TimeSyncError::Interrupted) => continue,
            Err(TimeSyncError::Os(_)) => {
                stats.transient_errors += 1;
                consecutive_errors += 1;
                if consecutive_errors >= max_consecutive_errors {
                    break;
                }
            }
        }
    }
    stats
}
