// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
use crate::{Error, SpeechParser};

pub const BUFFER_SIZE: usize = 0xC000;
pub const MD_VERSION_GEN95: u32 = 0x3000;

pub const SECTION_GENERAL_OFFSET: usize = 0x0C00;
pub const SECTION_DMNR_OFFSET: usize = 0x0C90;
pub const SECTION_MAGI_CLARITY_OFFSET: usize = 0x1808;
pub const SECTION_SPEECH_OFFSET: usize = 0x189E;

pub const SENTINEL_GENERAL_OFFSET: usize = 0x0C88;
pub const SENTINEL_DMNR_OFFSET: usize = 0x1800;
pub const SENTINEL_MAGI_CLARITY_OFFSET: usize = 0x1896;
pub const SENTINEL_SPEECH_OFFSET: usize = 0xBEA0;

pub const SECTION_MARKER: u16 = 0x0001;
pub const SECTION_STRIDE_MARKER: u16 = 0x1010;
pub const SECTION_ID_GENERAL: u16 = 0x000B;
pub const SECTION_ID_DMNR: u16 = 0x000C;
pub const SECTION_ID_MAGI_CLARITY: u16 = 0x000D;
pub const SECTION_ID_SPEECH: u16 = 0x000A;

pub const SENTINEL_GENERAL: u16 = 0x0B0B;
pub const SENTINEL_DMNR: u16 = 0x0C0C;
pub const SENTINEL_MAGI_CLARITY: u16 = 0x0D0D;
pub const SENTINEL_SPEECH: u16 = 0x0A0A;

pub const NETWORK_SLOTS: usize = 8;
pub const NETWORK_BITS: usize = 12;
pub const SPEECH_BLOCK_STRIDE: usize = 0x438;

const SECTION_TAIL_PADDING: usize = 0x3C;
const SENTINEL_GAP: usize = 8;
const DMNR_PADDING_THREE_BANDS: usize = 0x3C8;
const DMNR_PADDING_TWO_BANDS: usize = 0x790;
const NETWORK_JUMP_AT_TWO: usize = 0x4C00;
const NETWORK_JUMP_AT_FIVE: usize = 0x8C00;

const FEATURE_LOOPBACK: u16 = 0x01;
const FEATURE_BT_NREC: u16 = 0x02;
const FEATURE_HAC: u16 = 0x10;
const FEATURE_SUPER_VOLUME: u16 = 0x20;
const FEATURE_BT_WIDEBAND: u16 = 0x40;

const TEST_MODE_PROFILE_MASK: u32 = 0x3A02;
const NB_QUALITY_BIT: u16 = 0x8000;
const NB_QUALITY_INDEX: usize = 5;

pub const SPEECH_PROFILE_NAMES: [&str; 25] = [
    "Normal",
    "4_pole_Headset",
    "Handsfree",
    "BT_NREC_On_NB",
    "BT_NREC_On_WB",
    "BT_NREC_Off",
    "MagiConference",
    "HAC",
    "Lpbk_Handset",
    "Lpbk_Headset",
    "Lpbk_Handsfree",
    "3_pole_Headset",
    "5_pole_Headset",
    "5_pole_Headset+ANC",
    "Usb_Headset",
    "Handset_SV",
    "Handsfree_SV",
    "Tty_HCO_Handset",
    "Tty_HCO_Handsfree",
    "Tty_VCO_Handset",
    "Tty_VCO_Handsfree",
    "Lpbk_Nodelay_Headset_Mic1",
    "Lpbk_Nodelay_Headset_Mic2",
    "Lpbk_Nodelay_Headset_Mic3",
    "Hearing_Aid",
];

pub const SPEECH_PARAMS: [(&str, usize); 8] = [
    ("speech_mode_para", 64),
    ("sph_in_fir", 90),
    ("sph_out_fir", 90),
    ("sph_in_iir_mic1_dsp", 20),
    ("sph_in_iir_mic2_dsp", 20),
    ("sph_in_iir_enh_dsp", 42),
    ("sph_out_iir_enh_dsp", 42),
    ("speech_mode_para_ext", 162),
];

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct InputAttr {
    pub input_device: u32,
    pub output_device: u32,
    pub idx_volume: u32,
    pub scenario: u32,
    pub tty_mode: u32,
    pub speech_feature_on: u16,
    pub cust_type: u8,
    pub ipc_path: u8,
    pub extra_mode: u8,
    pub memory_idx: u8,
}

pub fn speech_profile_index(attr: &InputAttr) -> usize {
    if attr.speech_feature_on & FEATURE_LOOPBACK != 0 {
        if attr.ipc_path != 0 {
            return match attr.output_device {
                0x02 | 0x07 => 9,
                0x06 => 10,
                0x33 => 21,
                0x34 => 22,
                0x35 => 23,
                _ => 8,
            };
        }
        return match attr.output_device {
            0x02 => 10,
            0x04 | 0x08 => 9,
            _ => 8,
        };
    }
    match attr.output_device {
        0x10 | 0x20 | 0x40 | 0x8000_0008 => {
            if attr.speech_feature_on & FEATURE_BT_NREC != 0 {
                if attr.speech_feature_on & FEATURE_BT_WIDEBAND != 0 {
                    4
                } else {
                    3
                }
            } else {
                5
            }
        }
        0x02 => {
            if attr.tty_mode == 2 {
                20
            } else if attr.tty_mode != 0 {
                18
            } else if attr.speech_feature_on & FEATURE_SUPER_VOLUME != 0 {
                16
            } else {
                2
            }
        }
        0x04 => 1,
        0x08 => 11,
        0x4000 | 0x400_0000 => 14,
        0x800_0000 => 24,
        _ => {
            if attr.speech_feature_on & FEATURE_HAC != 0 {
                7
            } else if attr.tty_mode == 2 {
                19
            } else if attr.tty_mode != 0 {
                17
            } else if attr.speech_feature_on & FEATURE_SUPER_VOLUME != 0 {
                15
            } else {
                0
            }
        }
    }
}

pub fn md_param_data_header(band: &str, network: &str) -> u16 {
    let high: u16 = match band {
        "" | "NB" => 0x1000,
        "WB" => 0x2000,
        "SWB" => 0x3000,
        "FB" => 0x4000,
        _ => 0x0000,
    };
    let low: u16 = match network {
        "GSM" => 0x01,
        "WCDMA" | "WCDMA_FDD" => 0x02,
        "VoLTE" => 0x04,
        "ViLTE" => 0x08,
        "C2K" => 0x10,
        "VoWifi" => 0x20,
        "Viwifi" => 0x40,
        "5G" => 0x80,
        _ => 0x00,
    };
    high | low
}

pub fn test_mode_name(debug_info: u16) -> Option<String> {
    if (1..=20).contains(&debug_info) {
        Some(format!("VTM{debug_info:03}"))
    } else {
        None
    }
}

fn read_u16(buffer: &[u8], offset: usize) -> Option<u16> {
    let bytes = buffer.get(offset..offset + 2)?;
    Some(u16::from_le_bytes([bytes[0], bytes[1]]))
}

pub fn validate_gen95_buffer(buffer: &[u8]) -> Result<(), Error> {
    if buffer.len() != BUFFER_SIZE {
        return Err(Error::Layout(format!(
            "buffer is {} bytes, expected {BUFFER_SIZE}",
            buffer.len()
        )));
    }
    let sections = [
        (SECTION_GENERAL_OFFSET, SECTION_ID_GENERAL),
        (SECTION_DMNR_OFFSET, SECTION_ID_DMNR),
        (SECTION_MAGI_CLARITY_OFFSET, SECTION_ID_MAGI_CLARITY),
        (SECTION_SPEECH_OFFSET, SECTION_ID_SPEECH),
    ];
    for (offset, id) in sections {
        let marker = read_u16(buffer, offset).unwrap_or_default();
        let section = read_u16(buffer, offset + 2).unwrap_or_default();
        let stride = read_u16(buffer, offset + 4).unwrap_or_default();
        if marker != SECTION_MARKER || section != id || stride != SECTION_STRIDE_MARKER {
            return Err(Error::Layout(format!(
                "section header at {offset:#06x} reads {marker:#06x},{section:#06x},{stride:#06x}"
            )));
        }
    }
    let sentinels = [
        (SENTINEL_GENERAL_OFFSET, SENTINEL_GENERAL),
        (SENTINEL_DMNR_OFFSET, SENTINEL_DMNR),
        (SENTINEL_MAGI_CLARITY_OFFSET, SENTINEL_MAGI_CLARITY),
        (SENTINEL_SPEECH_OFFSET, SENTINEL_SPEECH),
    ];
    for (offset, value) in sentinels {
        let found = read_u16(buffer, offset).unwrap_or_default();
        if found != value {
            return Err(Error::Layout(format!(
                "sentinel at {offset:#06x} reads {found:#06x}, expected {value:#06x}"
            )));
        }
    }
    Ok(())
}

struct Writer<'a> {
    buffer: &'a mut [u8],
    cursor: usize,
}

impl<'a> Writer<'a> {
    fn new(buffer: &'a mut [u8]) -> Self {
        Writer { buffer, cursor: 0 }
    }

    fn room(&self, offset: usize, len: usize) -> Result<(), Error> {
        let need = offset.checked_add(len).ok_or(Error::Capacity {
            need: usize::MAX,
            have: self.buffer.len(),
        })?;
        if need > self.buffer.len() {
            return Err(Error::Capacity {
                need,
                have: self.buffer.len(),
            });
        }
        Ok(())
    }

    fn seek(&mut self, offset: usize) -> Result<(), Error> {
        self.room(offset, 0)?;
        self.cursor = offset;
        Ok(())
    }

    fn advance(&mut self, len: usize) -> Result<(), Error> {
        self.room(self.cursor, len)?;
        self.cursor += len;
        Ok(())
    }

    fn put_u16(&mut self, value: u16) -> Result<(), Error> {
        self.room(self.cursor, 2)?;
        self.buffer[self.cursor..self.cursor + 2].copy_from_slice(&value.to_le_bytes());
        self.cursor += 2;
        Ok(())
    }

    fn put_u16_at(&mut self, offset: usize, value: u16) -> Result<(), Error> {
        self.room(offset, 2)?;
        self.buffer[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
        Ok(())
    }

    fn put_header(&mut self, words: [u16; 8]) -> Result<(), Error> {
        for word in words {
            self.put_u16(word)?;
        }
        Ok(())
    }

    fn put_array(&mut self, values: &[u16]) -> Result<(), Error> {
        let count = u16::try_from(values.len()).map_err(|_| {
            Error::Param(format!("{} elements do not fit a u16 count", values.len()))
        })?;
        self.put_u16(count)?;
        for value in values {
            self.put_u16(*value)?;
        }
        Ok(())
    }
}

pub(crate) fn build_into(
    parser: &SpeechParser,
    md_version: u32,
    attr: &InputAttr,
    parser_count: u8,
    out: &mut [u8],
) -> Result<usize, Error> {
    if out.len() < BUFFER_SIZE {
        return Err(Error::Capacity {
            need: BUFFER_SIZE,
            have: out.len(),
        });
    }
    parser.check_md_version(md_version)?;
    let buffer = &mut out[..BUFFER_SIZE];
    buffer.fill(0);
    let mut writer = Writer::new(buffer);

    writer.seek(SECTION_GENERAL_OFFSET)?;
    writer.put_header([
        SECTION_MARKER,
        SECTION_ID_GENERAL,
        SECTION_STRIDE_MARKER,
        0,
        0,
        u16::from(parser_count),
        attr.output_device as u16,
        attr.idx_volume as u16,
    ])?;
    let general_payload = writer.cursor;
    let general_id = parser.lookup("SpeechGeneral", &[("CategoryLayer", "Common")])?;
    let common = parser.values("SpeechGeneral", general_id, "speech_common_para")?;
    let debug_info = parser.values("SpeechGeneral", general_id, "debug_info")?;
    writer.put_array(&common)?;
    writer.put_array(&debug_info)?;
    let general_end = general_payload + (writer.cursor - general_payload) + SECTION_TAIL_PADDING;
    writer.put_u16_at(general_end, SENTINEL_GENERAL)?;
    let mut cursor = general_end + SENTINEL_GAP;

    let test_mode = test_mode_name(debug_info.get(10).copied().unwrap_or(0));

    writer.seek(cursor)?;
    writer.put_header([
        SECTION_MARKER,
        SECTION_ID_DMNR,
        SECTION_STRIDE_MARKER,
        0,
        0,
        0,
        0,
        0,
    ])?;
    let dmnr_bands = parser.categories("SpeechDMNR", "Band")?;
    let dmnr_profiles = parser.categories("SpeechDMNR", "Profile")?;
    if dmnr_bands.is_empty() || dmnr_bands.len() > 4 || dmnr_profiles.is_empty() {
        return Err(Error::Param(format!(
            "SpeechDMNR declares {} bands and {} profiles",
            dmnr_bands.len(),
            dmnr_profiles.len()
        )));
    }
    for (band_index, band) in dmnr_bands.iter().enumerate() {
        for (profile_index, profile) in dmnr_profiles.iter().enumerate() {
            let sub_header = ((0x1000u16 << band_index) | 1).wrapping_add(
                u16::try_from(profile_index)
                    .map_err(|_| Error::Param("too many SpeechDMNR profiles".into()))?,
            );
            let unit = parser.lookup(
                "SpeechDMNR",
                &[("Band", band.as_str()), ("Profile", profile.as_str())],
            )?;
            let values = parser.values("SpeechDMNR", unit, "dmnr_para")?;
            writer.put_u16(sub_header)?;
            writer.put_array(&values)?;
            writer.advance(values.len() * 2)?;
        }
    }
    match dmnr_bands.len() {
        3 => writer.advance(DMNR_PADDING_THREE_BANDS)?,
        2 => writer.advance(DMNR_PADDING_TWO_BANDS)?,
        _ => (),
    }
    cursor = writer.cursor;
    writer.put_u16_at(cursor, SENTINEL_DMNR)?;
    cursor += SENTINEL_GAP;

    writer.seek(cursor)?;
    writer.put_header([
        SECTION_MARKER,
        SECTION_ID_MAGI_CLARITY,
        SECTION_STRIDE_MARKER,
        0,
        0,
        0,
        0,
        0,
    ])?;
    let magi_payload = writer.cursor;
    let magi_id = parser.lookup("SpeechMagiClarity", &[("CategoryLayer", "Common")])?;
    let shape = parser.values("SpeechMagiClarity", magi_id, "shape_rx_fir_para")?;
    writer.put_array(&shape)?;
    let magi_end = magi_payload + (writer.cursor - magi_payload) + SECTION_TAIL_PADDING;
    writer.put_u16_at(magi_end, SENTINEL_MAGI_CLARITY)?;
    cursor = magi_end + SENTINEL_GAP;

    writer.seek(cursor)?;
    writer.put_header([
        SECTION_MARKER,
        SECTION_ID_SPEECH,
        SECTION_STRIDE_MARKER,
        0,
        0,
        0,
        0,
        0,
    ])?;
    let speech_bands = parser.categories("Speech", "Band")?;
    if speech_bands.is_empty() {
        return Err(Error::Param("Speech declares no Band categories".into()));
    }
    let profile_index = speech_profile_index(attr);
    let profile = match (&test_mode, profile_index) {
        (Some(mode), index) if index <= 13 && (TEST_MODE_PROFILE_MASK >> index) & 1 != 0 => {
            mode.clone()
        }
        _ => SPEECH_PROFILE_NAMES
            .get(profile_index)
            .ok_or_else(|| Error::Param(format!("speech profile {profile_index} is unknown")))?
            .to_string(),
    };
    let volume = parser.volume_index(attr);
    let scene = parser.scene();
    cursor = writer.cursor;
    for slot in 0..NETWORK_SLOTS {
        if slot == 2 {
            cursor = NETWORK_JUMP_AT_TWO;
        }
        if slot == 5 {
            cursor = NETWORK_JUMP_AT_FIVE;
        }
        let network = parser.network_name(slot)?;
        for band in &speech_bands {
            let mut assignments: Vec<(&str, &str)> = Vec::with_capacity(5);
            if let Some(scene) = scene.as_deref() {
                assignments.push(("Scene", scene));
            }
            assignments.push(("Band", band.as_str()));
            assignments.push(("Profile", profile.as_str()));
            assignments.push(("VolIndex", volume.as_str()));
            assignments.push(("Network", network.as_str()));
            let unit = parser.lookup("Speech", &assignments)?;
            writer.seek(cursor)?;
            writer.put_u16(md_param_data_header(band, &network))?;
            let payload_start = writer.cursor;
            for (name, expected) in SPEECH_PARAMS {
                let mut values = parser.values("Speech", unit, name)?;
                if values.len() != expected {
                    return Err(Error::Param(format!(
                        "{name} in param_id {unit} has {} elements, expected {expected}",
                        values.len()
                    )));
                }
                if name == "speech_mode_para" && parser.nb_quality() != 0 {
                    values[NB_QUALITY_INDEX] |= NB_QUALITY_BIT;
                }
                writer.put_array(&values)?;
            }
            cursor += writer.cursor - payload_start + 4;
        }
        cursor += SPEECH_BLOCK_STRIDE;
    }
    writer.put_u16_at(cursor, SENTINEL_SPEECH)?;
    if cursor != SENTINEL_SPEECH_OFFSET {
        return Err(Error::Layout(format!(
            "the Speech sentinel landed at {cursor:#06x}, expected {SENTINEL_SPEECH_OFFSET:#06x}"
        )));
    }
    validate_gen95_buffer(&out[..BUFFER_SIZE])?;
    Ok(BUFFER_SIZE)
}
