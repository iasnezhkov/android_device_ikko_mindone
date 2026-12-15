// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::proto::u32_at;
use crate::store::{crc32, write_atomic_inner, Error, MAGIC};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::Path;

pub const VERSION: u32 = 2;
pub const PAYLOAD_LEN: usize = 8;
pub const RECORD_LEN: usize = 28;

pub const AGING_BP_MIN: u32 = 7000;
pub const AGING_BP_MAX: u32 = 10000;
pub const CYCLES_X100_MAX: u32 = i32::MAX as u32;

pub const SYSFS_ROOT: &str = "/sys/class/power_supply/battery";
pub const AGING_BP_NAME: &str = "learned_aging_bp";
pub const CYCLES_X100_NAME: &str = "learned_cycles_x100";
pub const LEGACY_PATH: &str = "/data/vendor/gauge/learned_state";
pub const RECORD_NAME: &str = "learned_state.bin";

pub const ENODATA: i32 = 61;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Pair {
    pub aging_bp: u32,
    pub cycles_x100: u32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Unavailable {
    NoData,
    Errno(i32),
    Invalid,
}

impl std::fmt::Display for Unavailable {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}

impl Pair {
    pub fn new(aging_bp: u32, cycles_x100: u32) -> Option<Self> {
        if !(AGING_BP_MIN..=AGING_BP_MAX).contains(&aging_bp) {
            return None;
        }
        if cycles_x100 > CYCLES_X100_MAX {
            return None;
        }
        Some(Self {
            aging_bp,
            cycles_x100,
        })
    }

    pub fn encode(self) -> [u8; RECORD_LEN] {
        let mut out = [0; RECORD_LEN];
        out[..8].copy_from_slice(&MAGIC);
        for (offset, value) in [
            (8, VERSION),
            (12, PAYLOAD_LEN as u32),
            (16, self.aging_bp),
            (20, self.cycles_x100),
        ] {
            out[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        let crc = crc32(&out[..24]);
        out[24..].copy_from_slice(&crc.to_le_bytes());
        out
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, Error> {
        if bytes.len() != RECORD_LEN {
            return Err(Error::Length);
        }
        if bytes[..8] != MAGIC {
            return Err(Error::Magic);
        }
        if u32_at(bytes, 8) != VERSION {
            return Err(Error::Version(u32_at(bytes, 8)));
        }
        if u32_at(bytes, 12) != PAYLOAD_LEN as u32 {
            return Err(Error::Length);
        }
        if crc32(&bytes[..24]) != u32_at(bytes, 24) {
            return Err(Error::Crc);
        }
        Pair::new(u32_at(bytes, 16), u32_at(bytes, 20)).ok_or(Error::Length)
    }
}

pub fn read_record(path: &Path) -> Result<Pair, Error> {
    let mut bytes = Vec::with_capacity(RECORD_LEN + 1);
    File::open(path)?
        .take((RECORD_LEN + 1) as u64)
        .read_to_end(&mut bytes)?;
    Pair::decode(&bytes)
}

pub fn write_record(path: &Path, pair: Pair) -> Result<(), Error> {
    write_atomic_inner(path, &pair.encode(), || Ok(()))
}

pub fn parse_legacy(text: &str) -> Option<Pair> {
    let line = text.strip_suffix('\n').unwrap_or(text);
    if line.contains('\n') {
        return None;
    }
    let mut fields = line.split(' ');
    let aging_bp = fields.next()?.parse::<u32>().ok()?;
    let cycles_x100 = fields.next()?.parse::<u32>().ok()?;
    if fields.next().is_some() {
        return None;
    }
    Pair::new(aging_bp, cycles_x100)
}

pub fn read_legacy(path: &Path) -> Option<Pair> {
    let mut bytes = Vec::with_capacity(64);
    File::open(path)
        .and_then(|file| file.take(64).read_to_end(&mut bytes))
        .ok()?;
    parse_legacy(std::str::from_utf8(&bytes).ok()?)
}

pub fn classify_errno(code: Option<i32>) -> Unavailable {
    match code {
        Some(code) if code == ENODATA => Unavailable::NoData,
        Some(code) => Unavailable::Errno(code),
        None => Unavailable::Errno(-1),
    }
}

fn classify(error: &io::Error) -> Unavailable {
    classify_errno(error.raw_os_error())
}

fn read_field(root: &Path, name: &str) -> Result<u32, Unavailable> {
    let mut bytes = Vec::with_capacity(32);
    File::open(root.join(name))
        .and_then(|file| file.take(32).read_to_end(&mut bytes))
        .map_err(|error| classify(&error))?;
    std::str::from_utf8(&bytes)
        .ok()
        .and_then(|text| text.trim().parse::<u32>().ok())
        .ok_or(Unavailable::Invalid)
}

fn write_field(root: &Path, name: &str, value: u32) -> Result<(), Unavailable> {
    OpenOptions::new()
        .write(true)
        .truncate(true)
        .open(root.join(name))
        .and_then(|mut file| file.write_all(format!("{value}\n").as_bytes()))
        .map_err(|error| classify(&error))
}

pub fn read_sysfs(root: &Path) -> Result<Pair, Unavailable> {
    let aging_bp = read_field(root, AGING_BP_NAME)?;
    let cycles_x100 = read_field(root, CYCLES_X100_NAME)?;
    Pair::new(aging_bp, cycles_x100).ok_or(Unavailable::Invalid)
}

pub fn write_sysfs(root: &Path, pair: Pair) -> Result<(), Unavailable> {
    write_field(root, AGING_BP_NAME, pair.aging_bp)?;
    write_field(root, CYCLES_X100_NAME, pair.cycles_x100)
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Restore {
    Restored(Pair),
    Migrated(Pair),
    NoSavedState,
    GaugeUnavailable(Unavailable),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Save {
    Saved(Pair),
    Unchanged(Pair),
    GaugeUnavailable(Unavailable),
    GaugeUnavailableRepeat(Unavailable),
}

pub struct Companion {
    record: std::path::PathBuf,
    legacy: std::path::PathBuf,
    sysfs: std::path::PathBuf,
    saved: Option<Pair>,
    reported: Option<Unavailable>,
}

impl Companion {
    pub fn new(data_root: &Path, legacy: &Path, sysfs: &Path) -> Self {
        Self {
            record: data_root.join(RECORD_NAME),
            legacy: legacy.to_path_buf(),
            sysfs: sysfs.to_path_buf(),
            saved: None,
            reported: None,
        }
    }

    pub fn saved(&self) -> Option<Pair> {
        self.saved
    }

    pub fn restore(&mut self) -> Restore {
        let (pair, migrated) = match read_record(&self.record) {
            Ok(pair) => (pair, false),
            Err(_) => match read_legacy(&self.legacy) {
                Some(pair) => (pair, true),
                None => return Restore::NoSavedState,
            },
        };

        if let Err(unavailable) = write_sysfs(&self.sysfs, pair) {
            return Restore::GaugeUnavailable(unavailable);
        }

        self.saved = Some(pair);
        if migrated && write_record(&self.record, pair).is_err() {
            self.saved = None;
        }
        if migrated {
            Restore::Migrated(pair)
        } else {
            Restore::Restored(pair)
        }
    }

    pub fn save(&mut self) -> Save {
        let pair = match read_sysfs(&self.sysfs) {
            Ok(pair) => pair,
            Err(unavailable) => return self.unavailable(unavailable),
        };
        if self.saved == Some(pair) {
            self.reported = None;
            return Save::Unchanged(pair);
        }
        match write_record(&self.record, pair) {
            Ok(()) => {
                self.saved = Some(pair);
                self.reported = None;
                Save::Saved(pair)
            }
            Err(_) => self.unavailable(Unavailable::Errno(-1)),
        }
    }

    fn unavailable(&mut self, unavailable: Unavailable) -> Save {
        if self.reported == Some(unavailable) {
            return Save::GaugeUnavailableRepeat(unavailable);
        }
        self.reported = Some(unavailable);
        Save::GaugeUnavailable(unavailable)
    }

    pub fn reported(&self) -> Option<Unavailable> {
        self.reported
    }
}

pub fn report_restore(restore: Restore) -> String {
    match restore {
        Restore::Restored(pair) => format!(
            "learned:restored aging_bp={} cycles_x100={}",
            pair.aging_bp, pair.cycles_x100
        ),
        Restore::Migrated(pair) => format!(
            "learned:migrated aging_bp={} cycles_x100={}",
            pair.aging_bp, pair.cycles_x100
        ),
        Restore::NoSavedState => "learned:no-saved-state".to_string(),
        Restore::GaugeUnavailable(reason) => format!("learned:gauge-unavailable {reason}"),
    }
}

pub fn report_save(save: Save) -> Option<String> {
    match save {
        Save::Saved(pair) => Some(format!(
            "learned:saved aging_bp={} cycles_x100={}",
            pair.aging_bp, pair.cycles_x100
        )),
        Save::Unchanged(_) => None,
        Save::GaugeUnavailable(reason) => Some(format!("learned:gauge-unavailable {reason}")),
        Save::GaugeUnavailableRepeat(_) => None,
    }
}
