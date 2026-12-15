// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fs::File;
use std::io::{self, ErrorKind, Read};
use std::path::Path;

pub const CACHE_PATH: &str = "/mnt/vendor/nvcfg/fg/car_tune_value";
pub const DEVICE_PATH: &str = "/dev/MT_pmic_adc_cali";
pub const SET_CARTUNE_TO_KERNEL: u32 = 0x4004_6b0f;
pub const RECORD_LEN: usize = 8;
pub const MIN_EXCLUSIVE: i32 = 500;
pub const MAX_EXCLUSIVE: i32 = 1500;
pub const DTS_DEFAULT: i32 = 1010;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Skip {
    Missing(i32),
    Unreadable(i32),
    Length(usize),
    NotValid(i32),
    OutOfRange(i32),
}

impl Skip {
    pub fn is_error(self) -> bool {
        matches!(self, Skip::Unreadable(_))
    }
}

impl std::fmt::Display for Skip {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Outcome {
    Applied(i32),
    Skipped(Skip),
}

pub fn in_kernel_range(value: i32) -> bool {
    value > MIN_EXCLUSIVE && value < MAX_EXCLUSIVE
}

pub fn decode(bytes: &[u8]) -> Result<i32, Skip> {
    if bytes.len() != RECORD_LEN {
        return Err(Skip::Length(bytes.len()));
    }
    let isvalid = i32::from_le_bytes(bytes[0..4].try_into().unwrap());
    let value = i32::from_le_bytes(bytes[4..8].try_into().unwrap());
    if isvalid == 0 {
        return Err(Skip::NotValid(value));
    }
    if !in_kernel_range(value) {
        return Err(Skip::OutOfRange(value));
    }
    Ok(value)
}

pub fn payload(value: i32) -> [i32; 2] {
    [0, value]
}

pub fn payload_bytes(value: i32) -> [u8; RECORD_LEN] {
    let mut out = [0; RECORD_LEN];
    for (index, field) in payload(value).into_iter().enumerate() {
        out[index * 4..index * 4 + 4].copy_from_slice(&field.to_le_bytes());
    }
    out
}

pub fn read_cache(path: &Path) -> Result<i32, Skip> {
    let mut bytes = Vec::with_capacity(RECORD_LEN + 1);
    let read = File::open(path)
        .and_then(|file| file.take((RECORD_LEN + 1) as u64).read_to_end(&mut bytes));
    match read {
        Ok(_) => decode(&bytes),
        Err(error) => {
            let errno = error.raw_os_error().unwrap_or(-1);
            if error.kind() == ErrorKind::NotFound {
                Err(Skip::Missing(errno))
            } else {
                Err(Skip::Unreadable(errno))
            }
        }
    }
}

pub trait CarTune {
    fn set(&mut self, payload: [i32; 2]) -> io::Result<()>;
}

pub fn apply_value<S: CarTune>(value: i32, sink: &mut S) -> io::Result<Outcome> {
    sink.set(payload(value))?;
    Ok(Outcome::Applied(value))
}

pub fn apply<S: CarTune>(cache: &Path, sink: &mut S) -> io::Result<Outcome> {
    match read_cache(cache) {
        Ok(value) => apply_value(value, sink),
        Err(skip) => Ok(Outcome::Skipped(skip)),
    }
}

#[cfg(any(
    target_os = "android",
    all(target_os = "linux", feature = "raw-netlink")
))]
pub struct PmicAdcCali(File);

#[cfg(any(
    target_os = "android",
    all(target_os = "linux", feature = "raw-netlink")
))]
impl PmicAdcCali {
    pub fn open(path: &Path) -> io::Result<Self> {
        Ok(Self(
            std::fs::OpenOptions::new().read(true).write(true).open(path)?,
        ))
    }
}

#[cfg(any(
    target_os = "android",
    all(target_os = "linux", feature = "raw-netlink")
))]
impl CarTune for PmicAdcCali {
    #[allow(unsafe_code)]
    fn set(&mut self, payload: [i32; 2]) -> io::Result<()> {
        use std::os::fd::AsRawFd;

        let mut data = payload;
        let result = unsafe {
            libc::ioctl(
                self.0.as_raw_fd(),
                SET_CARTUNE_TO_KERNEL as _,
                data.as_mut_ptr(),
            )
        };
        if result < 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(())
    }
}

pub fn report(outcome: Outcome) -> String {
    match outcome {
        Outcome::Applied(value) => format!("calib:applied car_tune_value={value}"),
        Outcome::Skipped(skip) if skip.is_error() => {
            format!("calib:error {skip} keeping dts default {DTS_DEFAULT}")
        }
        Outcome::Skipped(skip) => {
            format!("calib:skipped {skip} keeping dts default {DTS_DEFAULT}")
        }
    }
}
