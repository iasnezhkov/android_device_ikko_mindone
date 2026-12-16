// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::fmt;

use crate::patch::PatchParseError;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Fd(pub i32);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PollOutcome {
    Readable,
    Timeout,
    Interrupted,
    StopRequested,
    Hangup,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LogLevel {
    Debug,
    Info,
    Warn,
    Error,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum WmtError {
    Io { op: &'static str, errno: i32 },
    InvalidChipId(i32),
    InvalidAdieId(i32),
    InvalidArgument(String),
    DriverNotReady,
    PatchNotFound,
    PatchParse(PatchParseError),
    PropertyFailed(&'static str),
}

impl WmtError {
    pub fn io(op: &'static str, errno: i32) -> Self {
        Self::Io { op, errno }
    }

    pub fn is_eintr(&self) -> bool {
        matches!(self, Self::Io { errno: 4, .. })
    }
}

impl From<PatchParseError> for WmtError {
    fn from(value: PatchParseError) -> Self {
        Self::PatchParse(value)
    }
}

impl fmt::Display for WmtError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io { op, errno } => write!(f, "{op} failed (errno={errno})"),
            Self::InvalidChipId(id) => write!(f, "invalid chip id: 0x{id:x}"),
            Self::InvalidAdieId(id) => write!(f, "invalid A-die chip id: 0x{id:x}"),
            Self::InvalidArgument(msg) => write!(f, "invalid argument: {msg}"),
            Self::DriverNotReady => write!(f, "connsys driver did not become ready"),
            Self::PatchNotFound => write!(f, "no matching connsys firmware patch found"),
            Self::PatchParse(err) => write!(f, "patch parse error: {err}"),
            Self::PropertyFailed(key) => write!(f, "failed to set property {key}"),
        }
    }
}

impl std::error::Error for WmtError {}

pub trait WmtOps {
    fn open_rw(&mut self, path: &str) -> Result<Fd, WmtError>;
    fn close(&mut self, fd: Fd);
    fn ioctl_int(&mut self, fd: Fd, req: u32, arg: usize) -> Result<i32, WmtError>;
    fn ioctl_write_bytes(&mut self, fd: Fd, req: u32, buf: &[u8]) -> Result<i32, WmtError>;
    fn ioctl_rw_bytes(&mut self, fd: Fd, req: u32, buf: &mut [u8]) -> Result<i32, WmtError>;
    fn poll_readable(&mut self, fd: Fd, timeout_ms: i32) -> Result<PollOutcome, WmtError>;
    fn read_cmd(&mut self, fd: Fd, buf: &mut [u8]) -> Result<usize, WmtError>;
    fn write_resp(&mut self, fd: Fd, data: &[u8]) -> Result<usize, WmtError>;
    fn chown_path(&mut self, path: &str, uid: u32, gid: u32) -> Result<(), WmtError>;
    fn get_property(&mut self, key: &str) -> Option<String>;
    fn set_property(&mut self, key: &str, value: &str) -> Result<(), WmtError>;
    fn list_dir(&mut self, path: &str) -> Result<Vec<String>, WmtError>;
    fn read_file_capped(&mut self, path: &str, max_bytes: usize) -> Result<Vec<u8>, WmtError>;
    fn sleep_ms(&mut self, ms: u64);
    fn install_signal_handlers(&mut self) -> Result<(), WmtError>;
    fn should_stop(&self) -> bool;
    fn spawn_power_on(&mut self, fd: Fd, arg: usize) -> Result<(), WmtError>;
    fn log(&mut self, level: LogLevel, tag: &str, msg: &str);
}
