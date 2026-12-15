// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
use crate::packer::{
    SECTION_DMNR_OFFSET, SECTION_GENERAL_OFFSET, SECTION_MAGI_CLARITY_OFFSET,
    SECTION_SPEECH_OFFSET, SENTINEL_DMNR_OFFSET, SENTINEL_GENERAL_OFFSET,
    SENTINEL_MAGI_CLARITY_OFFSET, SENTINEL_SPEECH_OFFSET, SPEECH_PARAMS,
};
use crate::sha256::sha256_hex;
use crate::xml::{parse_options, parse_param_unit_desc, parse_ushort_array};
use crate::{
    build_from_dir, md_param_data_header, reset_cache, speech_profile_index, validate_gen95_buffer,
    Error, InputAttr, SpeechParser, SpeechSources, BUFFER_SIZE, MD_VERSION_GEN95,
};
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};

const GOLDEN_DIR_VARIABLE: &str = "MINDONE_USIP_GOLDEN_DIR";

const GOLDEN_CASES: [(&str, u32, u32, u8, &str); 7] = [
    (
        "earpiece_v3.bin",
        0x01,
        3,
        0,
        "abf179598eaa1b3fcfe50550251c74da92958801d5467d8cfe773c2d94d5281b",
    ),
    (
        "earpiece_v0.bin",
        0x01,
        0,
        1,
        "e9fb1e9ecfeefe1a53477fc086a6388b644969ff0088c70e458ae47c3be32463",
    ),
    (
        "earpiece_v6.bin",
        0x01,
        6,
        2,
        "c0049cc320f6587db0dba611566243ad1eeb54ddac2e03671db0f927a61775eb",
    ),
    (
        "speaker_v3.bin",
        0x02,
        3,
        3,
        "eaaa3826b192c439083897dac5830a00e9140971d2aa4502523a3b5b5025b487",
    ),
    (
        "wired_headset_v3.bin",
        0x04,
        3,
        4,
        "7a1204a8ffaee6f72eaa1f4ee12b7fe7c4554fa9d80557f77471c08874b0c811",
    ),
    (
        "wired_headphone_v3.bin",
        0x08,
        3,
        5,
        "41f2b7f29e624bd00744ec90dca421d30b3e7ff86c793417ece881a26d515241",
    ),
    (
        "bt_sco_v3.bin",
        0x10,
        3,
        6,
        "07ca456f069ac7e5477536fabbfdedad48fd5bf927245be5cd870542959f1fb1",
    ),
];

static TEMPORARY_SEQUENCE: AtomicU32 = AtomicU32::new(0);

struct TemporaryDir {
    path: PathBuf,
}

impl TemporaryDir {
    fn new(label: &str) -> Self {
        let sequence = TEMPORARY_SEQUENCE.fetch_add(1, Ordering::SeqCst);
        let path = std::env::temp_dir().join(format!(
            "mindone_speech_param-{}-{label}-{sequence}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&path);
        fs::create_dir_all(&path).expect("temporary directory");
        TemporaryDir { path }
    }

    fn path(&self) -> &Path {
        &self.path
    }
}

impl Drop for TemporaryDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.path);
    }
}

fn array(len: usize, seed: u16) -> String {
    (0..len)
        .map(|index| format!("0x{:X}", seed.wrapping_add(index as u16).wrapping_mul(7)))
        .collect::<Vec<String>>()
        .join(",")
}

fn speech_unit(param_id: i32, seed: u16) -> String {
    let body = SPEECH_PARAMS
        .iter()
        .map(|(name, len)| {
            format!(
                "    <Param name=\"{name}\" value=\"{}\"/>",
                array(*len, seed)
            )
        })
        .collect::<Vec<String>>()
        .join("\n");
    format!("  <ParamUnit param_id=\"{param_id}\">\n{body}\n  </ParamUnit>")
}

fn general_audio_param(debug_ten: u16) -> String {
    let mut debug_info = vec!["0x0".to_string(); 16];
    debug_info[10] = format!("0x{debug_ten:X}");
    format!(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParam version=\"1.0\">\n\
         <ParamTree><Param path=\"Common\" param_id=\"0\"/>\n\
         <Param path=\"EPL_On\" param_id=\"1\"/></ParamTree>\n\
         <ParamUnitPool>\n\
         <ParamUnit param_id=\"0\">\n\
         <Param name=\"speech_common_para\" value=\"{}\"/>\n\
         <Param name=\"debug_info\" value=\"{}\"/>\n\
         </ParamUnit>\n\
         <ParamUnit param_id=\"1\">\n\
         <Param name=\"speech_common_para\" value=\"{}\"/>\n\
         <Param name=\"debug_info\" value=\"{}\"/>\n\
         </ParamUnit>\n\
         </ParamUnitPool>\n</AudioParam>\n",
        array(12, 0x20),
        debug_info.join(","),
        array(12, 0x30),
        vec!["0x0"; 16].join(","),
    )
}

fn fixture_sources() -> SpeechSources {
    let mut sources = SpeechSources::new();
    sources.insert(
        "AudioParamOptions_mgvi.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParamOptions>\n\
         <Param name=\"SPH_PARAM_VERSION\" value=\"1.0\" />\n\
         <Param name=\"VIR_MTK_USB_PHONECALL\" value=\"no\" />\n\
         </AudioParamOptions>\n",
    );
    sources.insert(
        "AudioParamOptions_vext.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParamOptions>\n\
         <Param name=\"SPH_PARAM_VERSION\" value=\"3.0\" />\n\
         <Param name=\"SPH_PARAM_TTY\" value=\"yes\" />\n\
         <Param name=\"SPH_PARAM_SV\" value=\"no\" />\n\
         <Param name=\"VIR_MTK_USB_PHONECALL\" value=\"yes\" />\n\
         <Param name=\"VIR_SCENE_CUSTOMIZATION_SUPPORT\" value=\"yes\" />\n\
         <Param name=\"5_POLE_HS_SUPPORT\" value=\"\" />\n\
         <Param name=\"MTK_HEADSET_ACTIVE_NOISE_CANCELLATION\" value=\"\" />\n\
         <Param name=\"MTK_BT_HEARING_AID_SUPPORT\" value=\"\" />\n\
         </AudioParamOptions>\n",
    );
    sources.insert(
        "SpeechGeneral_ParamUnitDesc.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ParamUnitDesc version=\"1.0\">\n\
         <CategoryTypeList><CategoryType name=\"CategoryLayer\">\n\
         <Category name=\"Common\"/><Category name=\"EPL_On\"/>\n\
         </CategoryType></CategoryTypeList>\n\
         <ParamUnit>\n\
         <Param name=\"speech_common_para\" type=\"ushort_array\"/>\n\
         <Param name=\"debug_info\" type=\"ushort_array\"/>\n\
         </ParamUnit>\n</ParamUnitDesc>\n",
    );
    sources.insert(
        "SpeechMagiClarity_ParamUnitDesc.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ParamUnitDesc version=\"1.0\">\n\
         <CategoryTypeList><CategoryType name=\"CategoryLayer\">\n\
         <Category name=\"Common\"/></CategoryType></CategoryTypeList>\n\
         <ParamUnit><Param name=\"shape_rx_fir_para\" type=\"ushort_array\"/></ParamUnit>\n\
         </ParamUnitDesc>\n",
    );
    sources.insert(
        "SpeechMagiClarity_AudioParam.xml",
        &format!(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParam version=\"1.0\">\n\
             <ParamTree><Param path=\"Common\" param_id=\"0\"/></ParamTree>\n\
             <ParamUnitPool><ParamUnit param_id=\"0\">\n\
             <Param name=\"shape_rx_fir_para\" value=\"{}\"/>\n\
             </ParamUnit></ParamUnitPool>\n</AudioParam>\n",
            array(32, 0x40)
        ),
    );
    sources.insert(
        "SpeechNetwork_ParamUnitDesc.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ParamUnitDesc version=\"1.0\">\n\
         <CategoryTypeList><CategoryType name=\"Network\">\n\
         <Category name=\"GSM\"/></CategoryType></CategoryTypeList>\n\
         <ParamUnit><Param name=\"speech_network_support\" type=\"ushort_array\"/></ParamUnit>\n\
         </ParamUnitDesc>\n",
    );
    sources.insert(
        "SpeechNetwork_AudioParam.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParam version=\"1.0\">\n\
         <ParamTree><Param path=\"\" param_id=\"0\"/>\n\
         <Param path=\"GSM\" param_id=\"0\"/></ParamTree>\n\
         <ParamUnitPool><ParamUnit param_id=\"0\">\n\
         <Param name=\"speech_network_support\" value=\"0xFFF\"/>\n\
         </ParamUnit></ParamUnitPool>\n</AudioParam>\n",
    );
    sources.insert(
        "SpeechDMNR_ParamUnitDesc.xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ParamUnitDesc version=\"1.0\">\n\
         <CategoryTypeList>\n\
         <CategoryType name=\"Band\"><Category name=\"NB\"/><Category name=\"WB\"/>\n\
         <Category name=\"SWB\"/></CategoryType>\n\
         <CategoryType name=\"Profile\">\n\
         <Category name=\"Handset\" alias=\"Normal,HAC\"/>\n\
         <Category name=\"MagiConference\"/></CategoryType>\n\
         </CategoryTypeList>\n\
         <ParamUnit><Param name=\"dmnr_para\" type=\"ushort_array\"/></ParamUnit>\n\
         </ParamUnitDesc>\n",
    );
    let dmnr_units = [(0, 44), (1, 44), (2, 76), (3, 76), (4, 120), (5, 120)]
        .iter()
        .map(|(param_id, len)| {
            format!(
                "  <ParamUnit param_id=\"{param_id}\">\n    \
                 <Param name=\"dmnr_para\" value=\"{}\"/>\n  </ParamUnit>",
                array(*len, 0x10 + *param_id as u16)
            )
        })
        .collect::<Vec<String>>()
        .join("\n");
    sources.insert(
        "SpeechDMNR_AudioParam.xml",
        &format!(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParam version=\"1.0\">\n\
             <ParamTree>\n\
             <Param path=\"NB,Handset\" param_id=\"0\"/>\n\
             <Param path=\"NB,MagiConference\" param_id=\"1\"/>\n\
             <Param path=\"WB,Handset\" param_id=\"2\"/>\n\
             <Param path=\"WB,MagiConference\" param_id=\"3\"/>\n\
             <Param path=\"SWB,Handset\" param_id=\"4\"/>\n\
             <Param path=\"SWB,MagiConference\" param_id=\"5\"/>\n\
             </ParamTree>\n<ParamUnitPool>\n{dmnr_units}\n</ParamUnitPool>\n</AudioParam>\n"
        ),
    );
    sources.insert(
        "Speech_ParamUnitDesc.xml",
        &format!(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ParamUnitDesc version=\"1.0\">\n\
             <CategoryTypeList>\n\
             <CategoryType name=\"Scene\" feature_option=\"VIR_SCENE_CUSTOMIZATION_SUPPORT\">\n\
             <Category name=\"Default\"/><Category name=\"App1\"/></CategoryType>\n\
             <CategoryType name=\"Band\"><Category name=\"NB\"/><Category name=\"WB\"/>\n\
             <Category name=\"SWB\"/></CategoryType>\n\
             <CategoryType name=\"Profile\">\n\
             <CategoryGroup name=\"Handset\"><Category name=\"Normal\"/>\n\
             <Category name=\"HAC\"/></CategoryGroup>\n\
             <CategoryGroup name=\"Headset\"><Category name=\"3_pole_Headset\"/>\n\
             <Category name=\"4_pole_Headset\"/>\n\
             <Category name=\"5_pole_Headset\" feature_option=\"5_POLE_HS_SUPPORT\"/>\n\
             </CategoryGroup>\n\
             <CategoryGroup name=\"Hands-free\"><Category name=\"Handsfree\"/></CategoryGroup>\n\
             <CategoryGroup name=\"BT Device\"><Category name=\"BT_NREC_Off\"/></CategoryGroup>\n\
             <CategoryGroup name=\"Super Volume\" feature_option=\"SPH_PARAM_SV\">\n\
             <Category name=\"Handset_SV\"/></CategoryGroup>\n\
             </CategoryType>\n\
             <CategoryType name=\"VolIndex\"><CategoryGroup name=\"Index\">\n{}\n\
             </CategoryGroup></CategoryType>\n\
             <CategoryType name=\"Network\"><Category name=\"GSM\"/></CategoryType>\n\
             </CategoryTypeList>\n<ParamUnit>\n{}\n</ParamUnit>\n</ParamUnitDesc>\n",
            (0..7)
                .map(|level| format!("<Category name=\"{level}\"/>"))
                .collect::<Vec<String>>()
                .join(""),
            SPEECH_PARAMS
                .iter()
                .map(|(name, _)| format!("<Param name=\"{name}\" type=\"ushort_array\"/>"))
                .collect::<Vec<String>>()
                .join("\n")
        ),
    );
    sources.insert(
        "Speech_AudioParam.xml",
        &format!(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AudioParam version=\"1.0\">\n\
             <ParamTree>\n\
             <Param path=\"\" param_id=\"0\"/>\n\
             <Param path=\"Normal\" param_id=\"0\"/>\n\
             <Param path=\"4_pole_Headset\" param_id=\"1\"/>\n\
             <Param path=\"3_pole_Headset\" param_id=\"1\"/>\n\
             <Param path=\"Handsfree\" param_id=\"2\"/>\n\
             <Param path=\"BT_NREC_Off\" param_id=\"8\"/>\n\
             <Param path=\"WB,Normal\" param_id=\"11\"/>\n\
             <Param path=\"NB,Normal\" param_id=\"12\"/>\n\
             <Param path=\"NB,4_pole_Headset,5\" param_id=\"21\"/>\n\
             <Param path=\"NB,VTM003\" param_id=\"103\"/>\n\
             </ParamTree>\n<ParamUnitPool>\n{}\n</ParamUnitPool>\n</AudioParam>\n",
            [0, 1, 2, 8, 11, 12, 21, 103]
                .iter()
                .map(|param_id| speech_unit(*param_id, 0x100 + *param_id as u16))
                .collect::<Vec<String>>()
                .join("\n")
        ),
    );
    sources.insert("SpeechGeneral_AudioParam.xml", &general_audio_param(0));
    sources
}

fn fixture_parser() -> SpeechParser {
    SpeechParser::load(&fixture_sources()).expect("fixture parser")
}

fn earpiece_attr(volume: u32) -> InputAttr {
    InputAttr {
        output_device: 0x01,
        idx_volume: volume,
        ..InputAttr::default()
    }
}

fn word(buffer: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([buffer[offset], buffer[offset + 1]])
}

#[test]
fn fixture_packs_the_documented_gen95_layout() {
    let parser = fixture_parser();
    assert_eq!(parser.max_volume_levels(), 7);
    assert_eq!(parser.param_version(), Some((3, 0)));
    assert_eq!(parser.network_name(0).unwrap(), "GSM");
    assert_eq!(parser.network_name(11).unwrap(), "GSM");
    assert_eq!(parser.scene().as_deref(), Some("Default"));

    let buffer = parser
        .build(MD_VERSION_GEN95, &earpiece_attr(3), 0)
        .unwrap();
    assert_eq!(buffer.len(), BUFFER_SIZE);
    validate_gen95_buffer(&buffer).unwrap();

    assert!(buffer[..SECTION_GENERAL_OFFSET]
        .iter()
        .all(|byte| *byte == 0));
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET), 0x0001);
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 2), 0x000B);
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 4), 0x1010);
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 10), 0);
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 12), 0x0001);
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 14), 3);
    assert_eq!(word(&buffer, 0x0C10), 12);
    assert_eq!(word(&buffer, 0x0C2A), 16);
    assert_eq!(word(&buffer, SENTINEL_GENERAL_OFFSET), 0x0B0B);

    assert_eq!(word(&buffer, SECTION_DMNR_OFFSET + 2), 0x000C);
    assert_eq!(word(&buffer, 0x0CA0), 0x1001);
    assert_eq!(word(&buffer, 0x0CA2), 44);
    assert_eq!(word(&buffer, 0x0D54), 0x1002);
    assert_eq!(word(&buffer, 0x0E08), 0x2001);
    assert_eq!(word(&buffer, 0x0E0A), 76);
    assert_eq!(word(&buffer, 0x0F3C), 0x2002);
    assert_eq!(word(&buffer, 0x1070), 0x4001);
    assert_eq!(word(&buffer, 0x1072), 120);
    assert_eq!(word(&buffer, 0x1254), 0x4002);
    assert_eq!(word(&buffer, SENTINEL_DMNR_OFFSET), 0x0C0C);

    assert_eq!(word(&buffer, SECTION_MAGI_CLARITY_OFFSET + 2), 0x000D);
    assert_eq!(word(&buffer, 0x1818), 32);
    assert_eq!(word(&buffer, SENTINEL_MAGI_CLARITY_OFFSET), 0x0D0D);

    assert_eq!(word(&buffer, SECTION_SPEECH_OFFSET + 2), 0x000A);
    assert_eq!(word(&buffer, 0x18AE), 0x1001);
    assert_eq!(word(&buffer, 0x18B0), 64);
    assert_eq!(word(&buffer, 0x18AE + 0x438), 0x2001);
    assert_eq!(word(&buffer, 0x18AE + 0x870), 0x3001);
    assert_eq!(word(&buffer, 0x4C00), 0x1001);
    assert_eq!(word(&buffer, 0x8C00), 0x1001);
    assert_eq!(word(&buffer, SENTINEL_SPEECH_OFFSET), 0x0A0A);
    assert!(buffer[SENTINEL_SPEECH_OFFSET + 2..].iter().all(|b| *b == 0));
    assert!(buffer[0x3A6E..0x4C00].iter().all(|byte| *byte == 0));
    assert!(buffer[0x7EA0..0x8C00].iter().all(|byte| *byte == 0));
}

#[test]
fn param_tree_resolution_follows_the_lexicographic_subset_order() {
    let parser = fixture_parser();
    let scene = parser.scene().unwrap();
    let lookup = |band: &str, profile: &str, volume: &str| {
        parser
            .lookup(
                "Speech",
                &[
                    ("Scene", scene.as_str()),
                    ("Band", band),
                    ("Profile", profile),
                    ("VolIndex", volume),
                    ("Network", "GSM"),
                ],
            )
            .unwrap()
    };
    assert_eq!(lookup("NB", "Normal", "3"), 12);
    assert_eq!(lookup("WB", "Normal", "3"), 11);
    assert_eq!(lookup("SWB", "Normal", "3"), 0);
    assert_eq!(lookup("NB", "4_pole_Headset", "5"), 21);
    assert_eq!(lookup("NB", "4_pole_Headset", "3"), 1);
    assert_eq!(lookup("SWB", "4_pole_Headset", "5"), 1);
    assert_eq!(lookup("NB", "Handsfree", "3"), 2);
    assert_eq!(lookup("NB", "BT_NREC_Off", "3"), 8);
    assert_eq!(lookup("NB", "Hearing_Aid", "3"), 0);
    assert_eq!(
        parser
            .lookup("SpeechDMNR", &[("Band", "WB"), ("Profile", "Normal")])
            .unwrap(),
        2
    );
}

#[test]
fn profile_selection_matches_the_vendor_table() {
    let loopback = |ipc_path: u8, output_device: u32| {
        speech_profile_index(&InputAttr {
            output_device,
            speech_feature_on: 0x01,
            ipc_path,
            ..InputAttr::default()
        })
    };
    assert_eq!(loopback(0, 0x02), 10);
    assert_eq!(loopback(0, 0x04), 9);
    assert_eq!(loopback(0, 0x08), 9);
    assert_eq!(loopback(0, 0x01), 8);
    assert_eq!(loopback(1, 0x02), 9);
    assert_eq!(loopback(1, 0x07), 9);
    assert_eq!(loopback(1, 0x06), 10);
    assert_eq!(loopback(1, 0x33), 21);
    assert_eq!(loopback(1, 0x34), 22);
    assert_eq!(loopback(1, 0x35), 23);
    assert_eq!(loopback(1, 0x99), 8);

    let plain = |output_device: u32, tty_mode: u32, speech_feature_on: u16| {
        speech_profile_index(&InputAttr {
            output_device,
            tty_mode,
            speech_feature_on,
            ..InputAttr::default()
        })
    };
    assert_eq!(plain(0x01, 0, 0), 0);
    assert_eq!(plain(0x01, 0, 0x10), 7);
    assert_eq!(plain(0x01, 2, 0), 19);
    assert_eq!(plain(0x01, 1, 0), 17);
    assert_eq!(plain(0x01, 0, 0x20), 15);
    assert_eq!(plain(0x02, 0, 0), 2);
    assert_eq!(plain(0x02, 0, 0x20), 16);
    assert_eq!(plain(0x02, 2, 0), 20);
    assert_eq!(plain(0x02, 1, 0), 18);
    assert_eq!(plain(0x04, 0, 0), 1);
    assert_eq!(plain(0x08, 0, 0), 11);
    assert_eq!(plain(0x10, 0, 0), 5);
    assert_eq!(plain(0x20, 0, 0x02), 3);
    assert_eq!(plain(0x40, 0, 0x42), 4);
    assert_eq!(plain(0x8000_0008, 0, 0), 5);
    assert_eq!(plain(0x4000, 0, 0), 14);
    assert_eq!(plain(0x400_0000, 0, 0), 14);
    assert_eq!(plain(0x800_0000, 0, 0), 24);
}

#[test]
fn modem_parameter_headers_map_band_and_network() {
    assert_eq!(md_param_data_header("NB", "GSM"), 0x1001);
    assert_eq!(md_param_data_header("", "GSM"), 0x1001);
    assert_eq!(md_param_data_header("WB", "WCDMA"), 0x2002);
    assert_eq!(md_param_data_header("SWB", "VoLTE"), 0x3004);
    assert_eq!(md_param_data_header("FB", "ViLTE"), 0x4008);
    assert_eq!(md_param_data_header("NB", "C2K"), 0x1010);
    assert_eq!(md_param_data_header("NB", "VoWifi"), 0x1020);
    assert_eq!(md_param_data_header("NB", "Viwifi"), 0x1040);
    assert_eq!(md_param_data_header("NB", "5G"), 0x1080);
    assert_eq!(md_param_data_header("XB", "LoRa"), 0x0000);
}

#[test]
fn modem_version_mismatch_is_rejected_without_touching_the_buffer() {
    let parser = fixture_parser();
    let mut buffer = vec![0xA5u8; BUFFER_SIZE];
    let error = parser
        .build_into(0x2000, &earpiece_attr(3), 0, &mut buffer)
        .unwrap_err();
    assert_eq!(
        error,
        Error::Version {
            requested: (2, 0),
            declared: (3, 0)
        }
    );
    assert!(buffer.iter().all(|byte| *byte == 0xA5));
    assert!(parser.build(0x3100, &earpiece_attr(3), 0).is_err());
    assert!(parser.build(MD_VERSION_GEN95, &earpiece_attr(3), 0).is_ok());
}

#[test]
fn volume_index_is_capped_at_the_declared_level_count() {
    let parser = fixture_parser();
    for level in 0..7u32 {
        assert_eq!(
            parser.volume_index(&earpiece_attr(level)),
            level.to_string()
        );
        let buffer = parser
            .build(MD_VERSION_GEN95, &earpiece_attr(level), 0)
            .unwrap();
        assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 14), level as u16);
    }
    assert_eq!(parser.volume_index(&earpiece_attr(7)), "3");
    assert_eq!(parser.volume_index(&earpiece_attr(4096)), "3");
    assert_eq!(
        parser.volume_index(&InputAttr {
            output_device: 0x04,
            idx_volume: 0,
            speech_feature_on: 0x01,
            ipc_path: 1,
            ..InputAttr::default()
        }),
        "6"
    );

    let headset = InputAttr {
        output_device: 0x04,
        idx_volume: 5,
        ..InputAttr::default()
    };
    let buffer = parser.build(MD_VERSION_GEN95, &headset, 0).unwrap();
    let narrow = parser.values("Speech", 21, "speech_mode_para").unwrap();
    assert_eq!(word(&buffer, 0x18B2), narrow[0]);
    let wide = parser.values("Speech", 1, "speech_mode_para").unwrap();
    assert_eq!(word(&buffer, 0x18B2 + 0x438), wide[0]);
}

#[test]
fn test_mode_from_debug_info_overrides_the_profile() {
    let mut sources = fixture_sources();
    sources.insert("SpeechGeneral_AudioParam.xml", &general_audio_param(3));
    let parser = SpeechParser::load(&sources).unwrap();
    let headset = InputAttr {
        output_device: 0x04,
        idx_volume: 3,
        ..InputAttr::default()
    };
    let buffer = parser.build(MD_VERSION_GEN95, &headset, 0).unwrap();
    assert_eq!(word(&buffer, 0x0C40), 3);
    let test_mode_unit = parser.values("Speech", 103, "speech_mode_para").unwrap();
    assert_eq!(word(&buffer, 0x18B2), test_mode_unit[0]);

    let speaker = InputAttr {
        output_device: 0x02,
        idx_volume: 3,
        ..InputAttr::default()
    };
    let buffer = parser.build(MD_VERSION_GEN95, &speaker, 0).unwrap();
    let handsfree = parser.values("Speech", 2, "speech_mode_para").unwrap();
    assert_eq!(word(&buffer, 0x18B2), handsfree[0]);
}

#[test]
fn narrowband_quality_sets_the_speech_mode_bit() {
    let mut parser = fixture_parser();
    let plain = parser
        .build(MD_VERSION_GEN95, &earpiece_attr(3), 0)
        .unwrap();
    parser.set_nb_quality(1);
    let marked = parser
        .build(MD_VERSION_GEN95, &earpiece_attr(3), 0)
        .unwrap();
    let base = parser.values("Speech", 12, "speech_mode_para").unwrap();
    assert_eq!(word(&plain, 0x18B2 + 10), base[5]);
    assert_eq!(word(&marked, 0x18B2 + 10), base[5] | 0x8000);
    assert_eq!(word(&marked, 0x18B2), base[0]);
}

#[test]
fn custom_scene_is_accepted_only_when_declared() {
    let mut parser = fixture_parser();
    parser.set_custom_scene(Some("App1"));
    assert_eq!(parser.scene().as_deref(), Some("App1"));
    parser.set_custom_scene(Some("App9"));
    assert_eq!(parser.scene().as_deref(), Some("Default"));
    parser.set_custom_scene(None);
    assert_eq!(parser.scene().as_deref(), Some("Default"));
}

#[test]
fn feature_options_filter_categories_and_merge_in_order() {
    let parser = fixture_parser();
    let profiles = parser.categories("Speech", "Profile").unwrap();
    assert!(profiles.contains(&"4_pole_Headset".to_string()));
    assert!(!profiles.contains(&"5_pole_Headset".to_string()));
    assert!(!profiles.contains(&"Handset_SV".to_string()));
    assert_eq!(parser.option("SPH_PARAM_VERSION"), Some("3.0"));
    assert_eq!(parser.option("VIR_MTK_USB_PHONECALL"), Some("yes"));
    assert_eq!(parser.categories("Speech", "Scene").unwrap().len(), 2);
}

#[test]
fn short_buffers_and_broken_layouts_are_rejected() {
    let parser = fixture_parser();
    let mut small = vec![0u8; BUFFER_SIZE - 1];
    assert_eq!(
        parser.build_into(MD_VERSION_GEN95, &earpiece_attr(3), 0, &mut small),
        Err(Error::Capacity {
            need: BUFFER_SIZE,
            have: BUFFER_SIZE - 1
        })
    );
    assert!(parser
        .build_into(MD_VERSION_GEN95, &earpiece_attr(3), 0, &mut [])
        .is_err());

    let mut large = vec![0xFFu8; BUFFER_SIZE + 64];
    assert_eq!(
        parser
            .build_into(MD_VERSION_GEN95, &earpiece_attr(3), 0, &mut large)
            .unwrap(),
        BUFFER_SIZE
    );
    assert!(large[BUFFER_SIZE..].iter().all(|byte| *byte == 0xFF));

    assert!(validate_gen95_buffer(&[]).is_err());
    assert!(validate_gen95_buffer(&vec![0u8; BUFFER_SIZE]).is_err());
    let good = parser
        .build(MD_VERSION_GEN95, &earpiece_attr(3), 0)
        .unwrap();
    for offset in [
        SECTION_GENERAL_OFFSET,
        SECTION_DMNR_OFFSET + 2,
        SECTION_MAGI_CLARITY_OFFSET + 4,
        SECTION_SPEECH_OFFSET + 2,
        SENTINEL_GENERAL_OFFSET,
        SENTINEL_DMNR_OFFSET,
        SENTINEL_MAGI_CLARITY_OFFSET,
        SENTINEL_SPEECH_OFFSET,
    ] {
        let mut broken = good.clone();
        broken[offset] ^= 0xFF;
        assert!(
            validate_gen95_buffer(&broken).is_err(),
            "offset {offset:#06x} survived corruption"
        );
    }
}

#[test]
fn malformed_and_incomplete_parameter_sets_are_rejected() {
    let mut sources = fixture_sources();
    let good = sources.get("Speech_AudioParam.xml").unwrap().to_string();
    sources.insert("Speech_AudioParam.xml", &good[..good.len() / 2]);
    assert!(matches!(
        SpeechParser::load(&sources),
        Err(Error::Xml(_)) | Err(Error::Param(_))
    ));

    let mut sources = fixture_sources();
    sources.insert("Speech_AudioParam.xml", "<AudioParam></AudioParam>");
    assert!(matches!(SpeechParser::load(&sources), Err(Error::Xml(_))));

    let mut sources = fixture_sources();
    sources.insert(
        "SpeechNetwork_AudioParam.xml",
        "<AudioParam><ParamTree><Param path=\"GSM\" param_id=\"9\"/></ParamTree>\
         <ParamUnitPool/></AudioParam>",
    );
    assert!(matches!(SpeechParser::load(&sources), Err(Error::Param(_))));

    let mut sources = fixture_sources();
    let truncated = good.replace(
        &format!("value=\"{}\"", array(162, 0x100u16 + 12)),
        "value=\"0x1\"",
    );
    assert_ne!(truncated, good);
    sources.insert("Speech_AudioParam.xml", &truncated);
    let parser = SpeechParser::load(&sources).unwrap();
    assert!(matches!(
        parser.build(MD_VERSION_GEN95, &earpiece_attr(3), 0),
        Err(Error::Param(_))
    ));

    let mut sources = fixture_sources();
    sources.insert(
        "SpeechGeneral_ParamUnitDesc.xml",
        "<ParamUnitDesc><ParamUnit/></ParamUnitDesc>",
    );
    assert!(matches!(SpeechParser::load(&sources), Err(Error::Xml(_))));
}

#[test]
fn a_missing_directory_entry_is_reported_by_name() {
    let dir = TemporaryDir::new("missing");
    let error = SpeechSources::from_dir(dir.path()).unwrap_err();
    match error {
        Error::MissingFile(name) => assert!(name.ends_with("Speech_ParamUnitDesc.xml"), "{name}"),
        other => panic!("{other}"),
    }
    assert!(SpeechParser::load_from_dir(dir.path()).is_err());
}

fn write_sources(dir: &Path, sources: &SpeechSources) {
    for name in crate::OPTION_FILES {
        if let Some(text) = sources.get(name) {
            fs::write(dir.join(name), text).unwrap();
        }
    }
    for audio_type in crate::AUDIO_TYPES {
        for suffix in ["_ParamUnitDesc.xml", "_AudioParam.xml"] {
            let name = format!("{audio_type}{suffix}");
            fs::write(dir.join(&name), sources.get(&name).unwrap()).unwrap();
        }
    }
}

#[test]
fn the_cached_parser_cycles_the_counter_across_calls() {
    let dir = TemporaryDir::new("cache");
    write_sources(dir.path(), &fixture_sources());
    reset_cache();
    let mut buffer = vec![0u8; BUFFER_SIZE];
    for step in 0..=256u32 {
        let written =
            build_from_dir(dir.path(), MD_VERSION_GEN95, &earpiece_attr(3), &mut buffer).unwrap();
        assert_eq!(written, BUFFER_SIZE);
        assert_eq!(
            word(&buffer, SECTION_GENERAL_OFFSET + 10),
            u16::from((step % 256) as u8),
            "step {step}"
        );
    }
    reset_cache();
    build_from_dir(dir.path(), MD_VERSION_GEN95, &earpiece_attr(3), &mut buffer).unwrap();
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 10), 0);

    let second = TemporaryDir::new("cache-two");
    write_sources(second.path(), &fixture_sources());
    build_from_dir(
        second.path(),
        MD_VERSION_GEN95,
        &earpiece_attr(3),
        &mut buffer,
    )
    .unwrap();
    assert_eq!(word(&buffer, SECTION_GENERAL_OFFSET + 10), 1);
    assert!(build_from_dir(
        Path::new("/nonexistent/mindone/audio_param"),
        MD_VERSION_GEN95,
        &earpiece_attr(3),
        &mut buffer
    )
    .is_err());
    reset_cache();
}

#[test]
fn ushort_arrays_reject_double_signed_fields() {
    for broken in [
        "--9223372036854775808",
        "- -9223372036854775808",
        "-0x-1",
        "-0X-10",
        "--1",
        "-+1",
        "+-1",
        "- +1",
        "-",
        "+",
        "0x",
        "0x1,--2",
    ] {
        assert!(
            matches!(parse_ushort_array(broken), Err(Error::Xml(_))),
            "{broken} was accepted"
        );
    }
    assert_eq!(parse_ushort_array("-1").unwrap(), vec![0xFFFFu16]);
    assert_eq!(
        parse_ushort_array("-0x1,-32768,+2,- 1").unwrap(),
        vec![0xFFFF, 0x8000, 0x0002, 0xFFFF]
    );
    assert_eq!(parse_ushort_array("-9223372036854775808").unwrap(), vec![0]);
    assert_eq!(parse_ushort_array("-0x10000").unwrap(), vec![0]);
}

#[test]
fn an_excluded_category_group_releases_the_categories_after_it() {
    let desc = parse_param_unit_desc(
        "<ParamUnitDesc><CategoryTypeList>\
         <CategoryType name=\"Profile\">\
         <CategoryGroup name=\"Gone\" feature_option=\"NO_SUCH\">\
         <Category name=\"Hidden\"/></CategoryGroup>\
         <Category name=\"Direct\"/>\
         </CategoryType></CategoryTypeList>\
         <ParamUnit><Param name=\"p\" type=\"ushort_array\"/></ParamUnit></ParamUnitDesc>",
        &BTreeMap::new(),
    )
    .unwrap();
    let entry = desc.category_type("Profile").unwrap();
    assert_eq!(entry.categories, vec!["Direct".to_string()]);
    assert_eq!(entry.first_group_len, 1);
}

#[test]
fn the_first_counted_group_skips_the_excluded_ones() {
    let mut options = BTreeMap::new();
    options.insert("ON".to_string(), "yes".to_string());
    let desc = parse_param_unit_desc(
        "<ParamUnitDesc><CategoryTypeList>\
         <CategoryType name=\"VolIndex\">\
         <CategoryGroup name=\"Gone\" feature_option=\"NO_SUCH\">\
         <Category name=\"x\"/><Category name=\"y\"/></CategoryGroup>\
         <CategoryGroup name=\"Index\" feature_option=\"ON\">\
         <Category name=\"0\"/><Category name=\"1\"/><Category name=\"2\"/></CategoryGroup>\
         </CategoryType>\
         <CategoryType name=\"Band\">\
         <Category name=\"NB\"/><Category name=\"WB\"/></CategoryType>\
         </CategoryTypeList>\
         <ParamUnit><Param name=\"p\" type=\"ushort_array\"/></ParamUnit></ParamUnitDesc>",
        &options,
    )
    .unwrap();
    let volume = desc.category_type("VolIndex").unwrap();
    assert_eq!(volume.categories.len(), 3);
    assert_eq!(volume.first_group_len, 3);
    assert_eq!(desc.category_type("Band").unwrap().first_group_len, 2);
}

#[test]
fn category_type_lists_are_unique_and_bounded() {
    let duplicate = "<ParamUnitDesc><CategoryTypeList>\
                     <CategoryType name=\"Band\"><Category name=\"NB\"/></CategoryType>\
                     <CategoryType name=\"Band\"><Category name=\"WB\"/></CategoryType>\
                     </CategoryTypeList></ParamUnitDesc>";
    assert!(matches!(
        parse_param_unit_desc(duplicate, &BTreeMap::new()),
        Err(Error::Xml(_))
    ));

    for count in [16usize, 17] {
        let body = (0..count)
            .map(|index| {
                format!("<CategoryType name=\"T{index}\"><Category name=\"c\"/></CategoryType>")
            })
            .collect::<Vec<String>>()
            .join("");
        let text =
            format!("<ParamUnitDesc><CategoryTypeList>{body}</CategoryTypeList></ParamUnitDesc>");
        let outcome = parse_param_unit_desc(&text, &BTreeMap::new());
        assert_eq!(outcome.is_ok(), count == 16, "{count} CategoryType entries");
    }
}

#[test]
fn deeply_nested_markup_is_refused() {
    let mut options = BTreeMap::new();
    let shallow = format!("{}{}", "<a>".repeat(64), "</a>".repeat(64));
    assert!(parse_options(&shallow, &mut options).is_ok());
    let deep = format!("{}{}", "<a>".repeat(65), "</a>".repeat(65));
    assert!(matches!(
        parse_options(&deep, &mut options),
        Err(Error::Xml(_))
    ));
}

#[test]
fn oversized_sources_are_refused_before_they_are_parsed() {
    let dir = TemporaryDir::new("oversized");
    let mut text = String::with_capacity(crate::MAX_XML_BYTES as usize + 1);
    text.push_str("<ParamUnitDesc>");
    while (text.len() as u64) <= crate::MAX_XML_BYTES {
        text.push('x');
    }
    fs::write(dir.path().join("Speech_ParamUnitDesc.xml"), &text).unwrap();
    assert!(matches!(
        SpeechSources::from_dir(dir.path()),
        Err(Error::Io(_))
    ));
}

#[test]
fn a_missing_parameter_version_never_matches_a_modem_version() {
    for text in ["", "x.y", "0.0", "0", "256.0", "3.x"] {
        let mut sources = fixture_sources();
        sources.insert("AudioParamOptions_mgvi.xml", "<AudioParamOptions/>");
        sources.insert(
            "AudioParamOptions_vext.xml",
            &format!(
                "<AudioParamOptions><Param name=\"SPH_PARAM_VERSION\" value=\"{text}\"/>\
                 </AudioParamOptions>"
            ),
        );
        let parser = SpeechParser::load(&sources).unwrap();
        assert_eq!(parser.param_version(), None, "{text}");
        for md_version in [0x0000u32, 0x0001, 0x0010, 0x00FF, MD_VERSION_GEN95] {
            assert_eq!(
                parser.check_md_version(md_version),
                Err(Error::Version {
                    requested: (md_version >> 12, (md_version >> 8) & 0xF),
                    declared: (0, 0),
                }),
                "{text} {md_version:#06x}"
            );
        }
        let mut buffer = vec![0xA5u8; BUFFER_SIZE];
        assert!(parser
            .build_into(0x0010, &earpiece_attr(3), 0, &mut buffer)
            .is_err());
        assert!(buffer.iter().all(|byte| *byte == 0xA5));
    }
}

#[test]
fn live_silicon_golden_files_match_byte_for_byte() {
    let Some(dir) = std::env::var_os(GOLDEN_DIR_VARIABLE) else {
        return;
    };
    let dir = PathBuf::from(dir);
    let parser = SpeechParser::load_from_dir(&dir.join("xml").join("audio_param"))
        .expect("golden audio_param directory");
    assert_eq!(parser.param_version(), Some((3, 0)));
    assert_eq!(parser.max_volume_levels(), 7);
    for (name, output_device, volume, counter, expected) in GOLDEN_CASES {
        let golden = fs::read(dir.join(name)).expect(name);
        assert_eq!(golden.len(), BUFFER_SIZE, "{name}");
        assert_eq!(
            sha256_hex(&golden),
            expected,
            "{name} is not the known golden"
        );
        let attr = InputAttr {
            output_device,
            idx_volume: volume,
            ..InputAttr::default()
        };
        let built = parser.build(MD_VERSION_GEN95, &attr, counter).unwrap();
        validate_gen95_buffer(&built).unwrap();
        let mismatch = built
            .iter()
            .zip(golden.iter())
            .position(|(left, right)| left != right);
        assert_eq!(mismatch, None, "{name} differs at {mismatch:?}");
        assert_eq!(sha256_hex(&built), expected, "{name}");
    }
}
