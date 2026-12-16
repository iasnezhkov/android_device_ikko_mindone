// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::BTreeMap;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

pub const DEFAULT_PARA_PATH: &str = "/dev/block/by-name/para";
pub const SYSENV_RW_OFFSET: u64 = 0x20000;
pub const SYSENV_RO_OFFSET: u64 = 0x24000;
pub const SYSENV_AREA_SIZE: usize = 0x4000;
pub const SYSENV_MAGIC: [u8; 8] = *b"ENV_v1\0\0";
pub const SYSENV_DATA_OFFSET: usize = 0x0008;
pub const SYSENV_DATA_SIZE: usize = 0x3FEC;
pub const SYSENV_TAIL_MAGIC_OFFSET: usize = 0x3FF4;
pub const SYSENV_CHECKSUM_OFFSET: usize = 0x3FFC;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SysenvAreaKind {
    Rw,
    Ro,
}

impl SysenvAreaKind {
    pub fn partition_offset(self) -> u64 {
        match self {
            Self::Rw => SYSENV_RW_OFFSET,
            Self::Ro => SYSENV_RO_OFFSET,
        }
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum SysenvError {
    InvalidLength(usize),
    InvalidHeaderMagic,
    InvalidTailMagic,
    ChecksumMismatch { expected: u32, actual: u32 },
    Io(String),
}

pub fn compute_sysenv_checksum(data: &[u8]) -> u32 {
    let mut sum: u32 = 0;
    for &byte in data {
        sum = sum.wrapping_add(u32::from(byte));
    }
    sum
}

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct SysenvTable {
    entries: BTreeMap<String, String>,
    checksum: u32,
}

impl SysenvTable {
    pub fn parse(raw: &[u8]) -> Result<Self, SysenvError> {
        if raw.len() != SYSENV_AREA_SIZE {
            return Err(SysenvError::InvalidLength(raw.len()));
        }
        if raw[0..8] != SYSENV_MAGIC {
            return Err(SysenvError::InvalidHeaderMagic);
        }
        if raw[SYSENV_TAIL_MAGIC_OFFSET..SYSENV_CHECKSUM_OFFSET] != SYSENV_MAGIC {
            return Err(SysenvError::InvalidTailMagic);
        }
        let payload = &raw[SYSENV_DATA_OFFSET..SYSENV_TAIL_MAGIC_OFFSET];
        let expected = u32::from_le_bytes([
            raw[SYSENV_CHECKSUM_OFFSET],
            raw[SYSENV_CHECKSUM_OFFSET + 1],
            raw[SYSENV_CHECKSUM_OFFSET + 2],
            raw[SYSENV_CHECKSUM_OFFSET + 3],
        ]);
        let actual = compute_sysenv_checksum(payload);
        if actual != expected {
            return Err(SysenvError::ChecksumMismatch { expected, actual });
        }

        let mut entries = BTreeMap::new();
        let mut cursor = 0usize;
        while cursor < payload.len() && payload[cursor] != 0 {
            let mut end = cursor;
            while end < payload.len() && payload[end] != 0 {
                end += 1;
            }
            let record = &payload[cursor..end];
            if let Some(eq_pos) = record.iter().position(|&b| b == b'=') {
                if eq_pos > 0 {
                    if let (Ok(k), Ok(v)) = (
                        std::str::from_utf8(&record[..eq_pos]),
                        std::str::from_utf8(&record[eq_pos + 1..]),
                    ) {
                        entries.insert(k.to_string(), v.to_string());
                    }
                }
            }
            cursor = end + 1;
        }
        Ok(Self {
            entries,
            checksum: actual,
        })
    }

    pub fn read_only_from_path(path: &Path, area: SysenvAreaKind) -> Result<Self, SysenvError> {
        let mut file = File::open(path).map_err(|err| SysenvError::Io(err.to_string()))?;
        file.seek(SeekFrom::Start(area.partition_offset()))
            .map_err(|err| SysenvError::Io(err.to_string()))?;
        let mut buf = vec![0u8; SYSENV_AREA_SIZE];
        file.read_exact(&mut buf)
            .map_err(|err| SysenvError::Io(err.to_string()))?;
        Self::parse(&buf)
    }

    pub fn get(&self, key: &str) -> Option<&str> {
        self.entries.get(key).map(String::as_str)
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn checksum(&self) -> u32 {
        self.checksum
    }

    pub fn encode_image(pairs: &[(&str, &str)]) -> Result<Vec<u8>, SysenvError> {
        let mut buf = vec![0u8; SYSENV_AREA_SIZE];
        buf[0..8].copy_from_slice(&SYSENV_MAGIC);
        let mut offset = SYSENV_DATA_OFFSET;
        for &(key, val) in pairs {
            let needed = key.len() + 1 + val.len() + 1;
            if offset + needed + 1 > SYSENV_TAIL_MAGIC_OFFSET {
                return Err(SysenvError::InvalidLength(offset + needed + 1));
            }
            buf[offset..offset + key.len()].copy_from_slice(key.as_bytes());
            offset += key.len();
            buf[offset] = b'=';
            offset += 1;
            buf[offset..offset + val.len()].copy_from_slice(val.as_bytes());
            offset += val.len();
            buf[offset] = 0;
            offset += 1;
        }
        buf[SYSENV_TAIL_MAGIC_OFFSET..SYSENV_CHECKSUM_OFFSET].copy_from_slice(&SYSENV_MAGIC);
        let sum = compute_sysenv_checksum(&buf[SYSENV_DATA_OFFSET..SYSENV_TAIL_MAGIC_OFFSET]);
        buf[SYSENV_CHECKSUM_OFFSET..SYSENV_AREA_SIZE].copy_from_slice(&sum.to_le_bytes());
        Ok(buf)
    }
}

#[derive(Clone, Debug, Default)]
pub struct ReadOnlySysenv {
    rw: Option<SysenvTable>,
    ro: Option<SysenvTable>,
}

impl ReadOnlySysenv {
    pub fn load_read_only(path: &Path) -> Self {
        let rw = SysenvTable::read_only_from_path(path, SysenvAreaKind::Rw).ok();
        let ro = SysenvTable::read_only_from_path(path, SysenvAreaKind::Ro).ok();
        Self { rw, ro }
    }

    pub fn from_tables(rw: Option<SysenvTable>, ro: Option<SysenvTable>) -> Self {
        Self { rw, ro }
    }

    pub fn get(&self, key: &str) -> Option<&str> {
        self.rw
            .as_ref()
            .and_then(|t| t.get(key))
            .or_else(|| self.ro.as_ref().and_then(|t| t.get(key)))
    }
}
