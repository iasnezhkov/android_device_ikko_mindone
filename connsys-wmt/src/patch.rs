// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::fmt;

use crate::protocol::{
    encode_c_buf, WmtPatchInfo, WmtRomPatchInfo, ADIE_MT6631, ADIE_MT6635, MAX_PATCH_NUM,
    PATCH_NAME_LEN, WMTDRV_TYPE_ANT,
};

pub const ROM_PATCH_HEADER_LEN: usize = 32;
pub const LEGACY_PATCH_HEADER_LEN: usize = 28;
pub const PLATFORM_MAGIC: [u8; 4] = *b"ALPS";
pub const MAX_PROP_VALUE_LEN: usize = 91;

const BT_MARKER_START: &[u8] = b"BABEFACEBABEFACE";
const BT_MARKER_END: &[u8] = b"DEADBEEFDEADBEEF";
const BT_TAG_PREFIX: &[u8] = b"t-neptune";
const BT_DEBUG_MARKER: &[u8] = b"= debug";

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PatchParseError {
    TooShort { expected: usize, actual: usize },
    InvalidPlatform([u8; 4]),
    InvalidAddress([u8; 4]),
    InvalidPatchType(u32),
    InvalidLegacyPatchSeq { patch_num: u32, download_seq: u32 },
    InvalidFileName,
}

impl fmt::Display for PatchParseError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::TooShort { expected, actual } => {
                write!(f, "patch header too short: {actual} < {expected}")
            }
            Self::InvalidPlatform(plat) => write!(f, "invalid platform magic: {plat:02x?}"),
            Self::InvalidAddress(addr) => write!(f, "invalid patch address: {addr:02x?}"),
            Self::InvalidPatchType(ty) => write!(f, "invalid rom patch type: {ty}"),
            Self::InvalidLegacyPatchSeq {
                patch_num,
                download_seq,
            } => write!(
                f,
                "invalid legacy patch seq {download_seq} for total {patch_num}"
            ),
            Self::InvalidFileName => write!(f, "invalid patch file name"),
        }
    }
}

impl std::error::Error for PatchParseError {}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WmtRomPatchHeader {
    pub date_time: [u8; 16],
    pub platform: [u8; 4],
    pub hw_ver: u16,
    pub sw_ver: u16,
    pub patch_addr_raw: [u8; 4],
    pub patch_type: u32,
}

impl WmtRomPatchHeader {
    pub fn parse(bytes: &[u8]) -> Result<Self, PatchParseError> {
        if bytes.len() < ROM_PATCH_HEADER_LEN {
            return Err(PatchParseError::TooShort {
                expected: ROM_PATCH_HEADER_LEN,
                actual: bytes.len(),
            });
        }
        let mut date_time = [0u8; 16];
        date_time.copy_from_slice(&bytes[0..16]);

        let platform = [bytes[16], bytes[17], bytes[18], bytes[19]];
        if platform != PLATFORM_MAGIC {
            return Err(PatchParseError::InvalidPlatform(platform));
        }

        let hw_ver = u16::from_be_bytes([bytes[20], bytes[21]]);
        let sw_ver = u16::from_be_bytes([bytes[22], bytes[23]]);
        let patch_addr_raw = [bytes[24], bytes[25], bytes[26], bytes[27]];
        if (patch_addr_raw[3] & 0xf0) == 0 {
            return Err(PatchParseError::InvalidAddress(patch_addr_raw));
        }

        let patch_type = u32::from_be_bytes([bytes[28], bytes[29], bytes[30], bytes[31]]);
        if patch_type >= WMTDRV_TYPE_ANT {
            return Err(PatchParseError::InvalidPatchType(patch_type));
        }

        Ok(Self {
            date_time,
            platform,
            hw_ver,
            sw_ver,
            patch_addr_raw,
            patch_type,
        })
    }

    pub fn emi_address(&self) -> [u8; 4] {
        [
            0x00,
            self.patch_addr_raw[1],
            self.patch_addr_raw[2],
            self.patch_addr_raw[3],
        ]
    }

    pub fn emi_offset(&self) -> u32 {
        let a = self.emi_address();
        ((a[2] as u32) << 16) | ((a[1] as u32) << 8) | (a[0] as u32)
    }

    pub fn matches_rom_version(&self, kernel_fw_ver: u32) -> bool {
        (u32::from(self.sw_ver) & 0xff) == (kernel_fw_ver & 0xff)
    }

    pub fn date_time_str(&self) -> String {
        format_header_datetime(&self.date_time)
    }

    pub fn to_rom_patch_info(&self, file_name: &str) -> Result<WmtRomPatchInfo, PatchParseError> {
        validate_basename(file_name)?;
        Ok(WmtRomPatchInfo {
            patch_type: self.patch_type,
            address: self.emi_address(),
            patch_name: encode_c_buf::<PATCH_NAME_LEN>(file_name),
        })
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WmtLegacyPatchHeader {
    pub date_time: [u8; 16],
    pub platform: [u8; 4],
    pub hw_ver: u16,
    pub sw_ver: u16,
    pub patch_info_raw: [u8; 4],
    pub patch_num: u32,
    pub download_seq: u32,
}

impl WmtLegacyPatchHeader {
    pub fn parse(bytes: &[u8]) -> Result<Self, PatchParseError> {
        if bytes.len() < LEGACY_PATCH_HEADER_LEN {
            return Err(PatchParseError::TooShort {
                expected: LEGACY_PATCH_HEADER_LEN,
                actual: bytes.len(),
            });
        }
        let mut date_time = [0u8; 16];
        date_time.copy_from_slice(&bytes[0..16]);

        let platform = [bytes[16], bytes[17], bytes[18], bytes[19]];
        if platform != PLATFORM_MAGIC {
            return Err(PatchParseError::InvalidPlatform(platform));
        }

        let hw_ver = u16::from_be_bytes([bytes[20], bytes[21]]);
        let sw_ver = u16::from_be_bytes([bytes[22], bytes[23]]);
        let patch_info_raw = [bytes[24], bytes[25], bytes[26], bytes[27]];
        let patch_num = u32::from(patch_info_raw[0] >> 4);
        let download_seq = u32::from(patch_info_raw[0] & 0x0f);
        if patch_num == 0
            || patch_num > MAX_PATCH_NUM
            || download_seq == 0
            || download_seq > patch_num
        {
            return Err(PatchParseError::InvalidLegacyPatchSeq {
                patch_num,
                download_seq,
            });
        }

        Ok(Self {
            date_time,
            platform,
            hw_ver,
            sw_ver,
            patch_info_raw,
            patch_num,
            download_seq,
        })
    }

    pub fn emi_address(&self) -> [u8; 4] {
        [
            0x00,
            self.patch_info_raw[1],
            self.patch_info_raw[2],
            self.patch_info_raw[3],
        ]
    }

    pub fn matches_rom_version(&self, kernel_fw_ver: u32) -> bool {
        (u32::from(self.sw_ver) & 0xff) == (kernel_fw_ver & 0xff)
    }

    pub fn date_time_str(&self) -> String {
        format_header_datetime(&self.date_time)
    }

    pub fn to_patch_info(&self, file_name: &str) -> Result<WmtPatchInfo, PatchParseError> {
        validate_basename(file_name)?;
        Ok(WmtPatchInfo {
            download_seq: self.download_seq,
            address: self.emi_address(),
            patch_name: encode_c_buf::<PATCH_NAME_LEN>(file_name),
        })
    }
}

pub fn rom_patch_prefix(chip_id: u32) -> &'static str {
    match chip_id {
        0x6789 | 0x6781 | 0x6833 | 0x6855 => "soc2_2_ram",
        0x6779 | 0x6853 | 0x6873 => "soc2_0_ram",
        _ => "soc1_0_ram",
    }
}

pub fn chip_requires_adie_suffix(chip_id: u32) -> bool {
    matches!(
        chip_id,
        0x6789 | 0x6781 | 0x6833 | 0x6855 | 0x6779 | 0x6853 | 0x6873
    )
}

pub fn rom_patch_adie_suffix(chip_id: u32, adie_chip_id: Option<u32>) -> Option<&'static str> {
    let adie = adie_chip_id?;
    match chip_id {
        0x6789 => match adie {
            ADIE_MT6631 => Some("1d_1"),
            ADIE_MT6635 => Some("1e_1"),
            _ => None,
        },
        0x6781 => match adie {
            ADIE_MT6631 => Some("1a_1"),
            ADIE_MT6635 => Some("1b_1"),
            _ => None,
        },
        0x6833 => match adie {
            ADIE_MT6631 => Some("1c_1"),
            ADIE_MT6635 => Some("2c_1"),
            _ => None,
        },
        0x6855 => match adie {
            ADIE_MT6631 => Some("2a_1"),
            ADIE_MT6635 => Some("2b_1"),
            _ => None,
        },
        0x6779 | 0x6853 | 0x6873 => match adie {
            ADIE_MT6631 => Some("1_1"),
            ADIE_MT6635 => Some("2_1"),
            _ => None,
        },
        _ => None,
    }
}

pub fn rom_patch_filename_matches(name: &str, prefix: &str, adie_suffix: Option<&str>) -> bool {
    if !name.starts_with(prefix) || !name.ends_with("_hdr.bin") {
        return false;
    }
    match adie_suffix {
        Some(suffix) => {
            let expected_tail = format!("_{suffix}_hdr.bin");
            name.ends_with(&expected_tail)
        }
        None => true,
    }
}

pub fn legacy_patch_filename_matches(name: &str, chip_id: u32) -> bool {
    if !name.ends_with(".bin") || name.contains("_ram_") {
        return false;
    }
    if !name.contains("_patch") {
        return false;
    }
    let chip_tag = format!("mt{chip_id:04x}_patch");
    name.starts_with(&chip_tag) || name.starts_with("ROMv") || name.starts_with("WIFI_RAM")
}

pub fn parse_hex_u32(input: &str) -> Option<u32> {
    let trimmed = input.trim_matches(|c: char| c.is_ascii_whitespace() || c == '\0');
    if trimmed.is_empty() {
        return None;
    }
    let digits = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
        .unwrap_or(trimmed);
    u32::from_str_radix(digits, 16).ok()
}

pub fn extract_bt_fw_version(data: &[u8]) -> Option<String> {
    if let Some(start) = find_subslice(data, BT_MARKER_START) {
        let after_start = start + BT_MARKER_START.len();
        if let Some(rel_end) = find_subslice(&data[after_start..], BT_MARKER_END) {
            let section = &data[after_start..after_start + rel_end];
            if let Some(tag_pos) = find_subslice(section, BT_TAG_PREFIX) {
                let raw = &section[tag_pos..];
                let end = raw
                    .iter()
                    .position(|&b| b == b'\n' || b == b'\r' || b == 0)
                    .unwrap_or(raw.len())
                    .min(MAX_PROP_VALUE_LEN);
                if let Ok(text) = core::str::from_utf8(&raw[..end]) {
                    let trimmed = text.trim();
                    if !trimmed.is_empty() {
                        return Some(trimmed.to_string());
                    }
                }
            }
            if find_subslice(section, BT_DEBUG_MARKER).is_some() && data.len() >= 14 {
                let raw = &data[..14];
                let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
                if let Ok(text) = core::str::from_utf8(&raw[..end]) {
                    let trimmed = text.trim();
                    if !trimmed.is_empty() {
                        return Some(trimmed.to_string());
                    }
                }
            }
        }
    }
    None
}

fn find_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || needle.len() > haystack.len() {
        return None;
    }
    haystack
        .windows(needle.len())
        .position(|window| window == needle)
}

fn format_header_datetime(raw: &[u8; 16]) -> String {
    let end = raw
        .iter()
        .position(|&b| b == 0)
        .unwrap_or(raw.len())
        .min(15);
    let mut out = String::with_capacity(end);
    for &b in &raw[..end] {
        if b.is_ascii_graphic() {
            out.push(b as char);
        }
    }
    out
}

fn validate_basename(name: &str) -> Result<(), PatchParseError> {
    if name.is_empty()
        || name.len() >= PATCH_NAME_LEN
        || name.contains('/')
        || name.contains('\0')
    {
        return Err(PatchParseError::InvalidFileName);
    }
    Ok(())
}
