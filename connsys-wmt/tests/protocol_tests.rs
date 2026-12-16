// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use mindone_connsys_wmt::patch::{
    extract_bt_fw_version, legacy_patch_filename_matches, parse_hex_u32, rom_patch_adie_suffix,
    rom_patch_filename_matches, rom_patch_prefix, PatchParseError, WmtLegacyPatchHeader,
    WmtRomPatchHeader,
};
use mindone_connsys_wmt::protocol::{
    encode_c_buf, encode_stp_mode, is_combo_chip_id, is_valid_chip_id, normalize_loader_chip_id,
    WmtPatchInfo, WmtRomPatchInfo, WmtVendorPatch, ADIE_MT6631, ADIE_MT6635, CHIP_ID_MT6789,
    COMBO_IOCTL_CONNSYS_SOC_HW_INIT, COMBO_IOCTL_DO_MODULE_INIT, COMBO_IOCTL_GET_ADIE_CHIP_ID,
    COMBO_IOCTL_GET_CHIP_ID, COMBO_IOCTL_GET_SOC_CHIP_ID, COMBO_IOCTL_MODULE_CLEANUP,
    COMBO_IOCTL_SET_CHIP_ID, DEFAULT_SOC_STP_MODE_ARG, STP_BTIF_FULL, VENDOR_PATCH_NAME_LEN,
    VENDOR_PATCH_VER_LEN, WMTDRV_TYPE_BT, WMTDRV_TYPE_WIFI, WMTDRV_TYPE_WMT, WMT_FM_COMM,
    WMT_IOCTL_DYNAMIC_DUMP_CTRL, WMT_IOCTL_FW_DBGLOG_CTRL, WMT_IOCTL_GET_ACTIVE_PATCH_VERSION,
    WMT_IOCTL_GET_CHECK_PATCH_STATUS, WMT_IOCTL_GET_CHIP_INFO, WMT_IOCTL_GET_VENDOR_PATCH_NUM,
    WMT_IOCTL_GET_VENDOR_PATCH_VERSION, WMT_IOCTL_LPBK_POWER_CTRL,
    WMT_IOCTL_SET_ACTIVE_PATCH_VERSION, WMT_IOCTL_SET_CHECK_PATCH_STATUS,
    WMT_IOCTL_SET_LAUNCHER_KILL, WMT_IOCTL_SET_PATCH_INFO, WMT_IOCTL_SET_PATCH_NAME,
    WMT_IOCTL_SET_PATCH_NUM, WMT_IOCTL_SET_ROM_PATCH_INFO, WMT_IOCTL_SET_STP_MODE,
    WMT_IOCTL_WMT_CFG_NAME, WMT_IOCTL_WMT_QUERY_CHIPID, WMT_IOCTL_WMT_TELL_CHIPID,
};

const HDR_BT_1D_1: [u8; 48] = [
    0x32, 0x30, 0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x37, 0x35, 0x32, 0x00, 0x00,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x17, 0xf0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xee,
];

const HDR_BT_1E_1: [u8; 48] = [
    0x32, 0x30, 0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x33, 0x32, 0x35, 0x39, 0x00, 0x00,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x17, 0xf0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfa, 0xcb,
];

const HDR_MCU_1D_1: [u8; 48] = [
    0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x32, 0x32, 0x37, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5f, 0x32,
];

const HDR_MCU_1E_1: [u8; 48] = [
    0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x32, 0x39, 0x30, 0x36, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x6c, 0xef,
];

const HDR_WIFI_1D_1: [u8; 48] = [
    0x32, 0x36, 0x30, 0x37, 0x31, 0x36, 0x30, 0x39, 0x33, 0x32, 0x32, 0x37, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x2a, 0xf0, 0x00, 0x00, 0x00, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa1, 0xbc,
];

const HDR_WIFI_1E_1: [u8; 48] = [
    0x32, 0x35, 0x30, 0x35, 0x32, 0x36, 0x31, 0x31, 0x32, 0x39, 0x30, 0x36, 0x30, 0x30, 0x30, 0x30,
    0x41, 0x4c, 0x50, 0x53, 0x8a, 0x00, 0x8a, 0x00, 0x11, 0x00, 0x2a, 0xf0, 0x00, 0x00, 0x00, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa0, 0xa4,
];

#[test]
fn verifies_verified_kernel_ioctl_numbers() {
    assert_eq!(COMBO_IOCTL_GET_CHIP_ID, 0x8004_7700);
    assert_eq!(COMBO_IOCTL_SET_CHIP_ID, 0x4004_7701);
    assert_eq!(COMBO_IOCTL_GET_SOC_CHIP_ID, 0x8004_7703);
    assert_eq!(COMBO_IOCTL_DO_MODULE_INIT, 0x8004_7704);
    assert_eq!(COMBO_IOCTL_MODULE_CLEANUP, 0x8004_7705);
    assert_eq!(COMBO_IOCTL_GET_ADIE_CHIP_ID, 0x8004_7709);
    assert_eq!(COMBO_IOCTL_CONNSYS_SOC_HW_INIT, 0x8004_770a);

    assert_eq!(WMT_IOCTL_SET_PATCH_NAME, 0x4008_a004);
    assert_eq!(WMT_IOCTL_SET_STP_MODE, 0x4004_a005);
    assert_eq!(WMT_IOCTL_LPBK_POWER_CTRL, 0x4004_a007);
    assert_eq!(WMT_IOCTL_GET_CHIP_INFO, 0x8004_a00c);
    assert_eq!(WMT_IOCTL_SET_LAUNCHER_KILL, 0x4004_a00d);
    assert_eq!(WMT_IOCTL_SET_PATCH_NUM, 0x4004_a00e);
    assert_eq!(WMT_IOCTL_SET_PATCH_INFO, 0x4008_a00f);
    assert_eq!(WMT_IOCTL_WMT_CFG_NAME, 0xc008_a015);
    assert_eq!(WMT_IOCTL_WMT_QUERY_CHIPID, 0x8004_a016);
    assert_eq!(WMT_IOCTL_WMT_TELL_CHIPID, 0x4004_a017);
    assert_eq!(WMT_IOCTL_FW_DBGLOG_CTRL, 0x8004_a01d);
    assert_eq!(WMT_IOCTL_DYNAMIC_DUMP_CTRL, 0x8008_a01e);
    assert_eq!(WMT_IOCTL_SET_ROM_PATCH_INFO, 0x4008_a01f);
    assert_eq!(WMT_IOCTL_GET_VENDOR_PATCH_NUM, 0x4004_a023);
    assert_eq!(WMT_IOCTL_GET_VENDOR_PATCH_VERSION, 0x8008_a024);
    assert_eq!(WMT_IOCTL_GET_CHECK_PATCH_STATUS, 0x8004_a026);
    assert_eq!(WMT_IOCTL_SET_CHECK_PATCH_STATUS, 0x4004_a027);
    assert_eq!(WMT_IOCTL_SET_ACTIVE_PATCH_VERSION, 0x8008_a028);
    assert_eq!(WMT_IOCTL_GET_ACTIVE_PATCH_VERSION, 0x8008_a029);
    assert_eq!(encode_stp_mode(STP_BTIF_FULL, WMT_FM_COMM, 0), 0x23);
    assert_eq!(DEFAULT_SOC_STP_MODE_ARG, 0x23);
}

#[test]
fn parses_all_six_real_mindone_rom_patch_headers() {
    let cases = [
        (
            "soc2_2_ram_bt_1d_1_hdr.bin",
            &HDR_BT_1D_1,
            WMTDRV_TYPE_BT,
            [0x00, 0x00, 0x17, 0xf0],
            0x0017_0000u32,
            "20260716093752",
        ),
        (
            "soc2_2_ram_bt_1e_1_hdr.bin",
            &HDR_BT_1E_1,
            WMTDRV_TYPE_BT,
            [0x00, 0x00, 0x17, 0xf0],
            0x0017_0000u32,
            "20250526113259",
        ),
        (
            "soc2_2_ram_mcu_1d_1_hdr.bin",
            &HDR_MCU_1D_1,
            WMTDRV_TYPE_WMT,
            [0x00, 0x00, 0x00, 0xf0],
            0x0000_0000u32,
            "260716093227000",
        ),
        (
            "soc2_2_ram_mcu_1e_1_hdr.bin",
            &HDR_MCU_1E_1,
            WMTDRV_TYPE_WMT,
            [0x00, 0x00, 0x00, 0xf0],
            0x0000_0000u32,
            "250526112906000",
        ),
        (
            "soc2_2_ram_wifi_1d_1_hdr.bin",
            &HDR_WIFI_1D_1,
            WMTDRV_TYPE_WIFI,
            [0x00, 0x00, 0x2a, 0xf0],
            0x002a_0000u32,
            "260716093227000",
        ),
        (
            "soc2_2_ram_wifi_1e_1_hdr.bin",
            &HDR_WIFI_1E_1,
            WMTDRV_TYPE_WIFI,
            [0x00, 0x00, 0x2a, 0xf0],
            0x002a_0000u32,
            "250526112906000",
        ),
    ];

    for (name, bytes, expected_type, expected_addr, expected_offset, expected_dt) in cases {
        let hdr = WmtRomPatchHeader::parse(bytes).expect("real header must parse");
        assert_eq!(hdr.platform, *b"ALPS");
        assert_eq!(hdr.hw_ver, 0x8a00);
        assert_eq!(hdr.sw_ver, 0x8a00);
        assert_eq!(hdr.patch_type, expected_type);
        assert_eq!(hdr.emi_address(), expected_addr);
        assert_eq!(hdr.emi_offset(), expected_offset);
        assert_eq!(hdr.date_time_str(), expected_dt);
        assert!(hdr.matches_rom_version(0x8a00));
        assert!(!hdr.matches_rom_version(0x8a01));

        let info = hdr.to_rom_patch_info(name).expect("basename valid");
        assert_eq!(info.patch_type, expected_type);
        assert_eq!(info.address, expected_addr);
        assert_eq!(info.patch_name_str(), name);

        let raw = info.to_bytes();
        assert_eq!(raw.len(), 264);
        assert_eq!(WmtRomPatchInfo::from_bytes(&raw), Some(info));
    }
}

#[test]
fn rejects_malformed_rom_patch_headers_and_non_basenames() {
    assert_eq!(
        WmtRomPatchHeader::parse(&HDR_MCU_1D_1[..31]),
        Err(PatchParseError::TooShort {
            expected: 32,
            actual: 31
        })
    );

    let mut bad_magic = HDR_MCU_1D_1;
    bad_magic[16..20].copy_from_slice(b"NOPE");
    assert_eq!(
        WmtRomPatchHeader::parse(&bad_magic),
        Err(PatchParseError::InvalidPlatform(*b"NOPE"))
    );

    let mut bad_addr = HDR_MCU_1D_1;
    bad_addr[27] = 0x0f;
    assert_eq!(
        WmtRomPatchHeader::parse(&bad_addr),
        Err(PatchParseError::InvalidAddress([0x11, 0x00, 0x00, 0x0f]))
    );

    let mut bad_type = HDR_MCU_1D_1;
    bad_type[28..32].copy_from_slice(&5u32.to_be_bytes());
    assert_eq!(
        WmtRomPatchHeader::parse(&bad_type),
        Err(PatchParseError::InvalidPatchType(5))
    );

    let hdr = WmtRomPatchHeader::parse(&HDR_MCU_1D_1).unwrap();
    assert_eq!(
        hdr.to_rom_patch_info("/vendor/firmware/soc2_2_ram_mcu_1d_1_hdr.bin"),
        Err(PatchParseError::InvalidFileName)
    );
    assert_eq!(
        hdr.to_rom_patch_info(""),
        Err(PatchParseError::InvalidFileName)
    );
}

#[test]
fn parses_legacy_patch_header_and_roundtrips_structs() {
    let mut raw = [0u8; 28];
    raw[0..14].copy_from_slice(b"20260716093227");
    raw[16..20].copy_from_slice(b"ALPS");
    raw[20..22].copy_from_slice(&0x8a00u16.to_be_bytes());
    raw[22..24].copy_from_slice(&0x8a00u16.to_be_bytes());
    raw[24..28].copy_from_slice(&[0x21, 0x00, 0x10, 0xf0]);

    let hdr = WmtLegacyPatchHeader::parse(&raw).expect("valid legacy header");
    assert_eq!(hdr.patch_num, 2);
    assert_eq!(hdr.download_seq, 1);
    assert_eq!(hdr.emi_address(), [0x00, 0x00, 0x10, 0xf0]);
    assert_eq!(hdr.date_time_str(), "20260716093227");

    let info = hdr
        .to_patch_info("mt6789_patch_e1_hdr.bin")
        .expect("valid legacy patch info");
    assert_eq!(info.download_seq, 1);
    assert_eq!(info.address, [0x00, 0x00, 0x10, 0xf0]);
    assert_eq!(info.patch_name_str(), "mt6789_patch_e1_hdr.bin");
    let encoded = info.to_bytes();
    assert_eq!(WmtPatchInfo::from_bytes(&encoded), Some(info));

    let mut invalid_seq = raw;
    invalid_seq[24] = 0x23;
    assert_eq!(
        WmtLegacyPatchHeader::parse(&invalid_seq),
        Err(PatchParseError::InvalidLegacyPatchSeq {
            patch_num: 2,
            download_seq: 3
        })
    );

    let vendor = WmtVendorPatch {
        id_or_type: 2,
        file_name: encode_c_buf::<VENDOR_PATCH_NAME_LEN>("soc2_2_ram_wifi_1d_1_hdr.bin"),
        version: encode_c_buf::<VENDOR_PATCH_VER_LEN>("26071609322700"),
    };
    let vendor_bytes = vendor.to_bytes();
    assert_eq!(vendor_bytes.len(), 72);
    let decoded = WmtVendorPatch::from_bytes(&vendor_bytes).expect("vendor decode");
    assert_eq!(decoded, vendor);
    assert_eq!(decoded.file_name_str(), "soc2_2_ram_wifi_1d_1_hdr.bin");
    assert_eq!(decoded.version_str(), "26071609322700");
}

#[test]
fn extracts_real_bt_firmware_build_tags_and_matches_filenames() {
    let payload_1d = b"XXXXBABEFACEBABEFACE_NEPTUNE_BORA_CI_BUILD_TAG_INFO_ = t-neptune-sp-soc2_2-2218-tc10sp-MOET_SOC2_2_E1_MT6631_ASIC_MINIROM-20260716093227\n\x00\x00\x00DEADBEEFDEADBEEFYYYY";
    assert_eq!(
        extract_bt_fw_version(payload_1d).as_deref(),
        Some("t-neptune-sp-soc2_2-2218-tc10sp-MOET_SOC2_2_E1_MT6631_ASIC_MINIROM-20260716093227")
    );

    let payload_1e = b"BABEFACEBABEFACE_NEPTUNE_BORA_CI_BUILD_TAG_INFO_ = t-neptune-main-soc2_2-2118-MOET_SOC2_2_E1_MT6635_ASIC_MINIROM-20250526112906\nDEADBEEFDEADBEEF";
    assert_eq!(
        extract_bt_fw_version(payload_1e).as_deref(),
        Some("t-neptune-main-soc2_2-2118-MOET_SOC2_2_E1_MT6635_ASIC_MINIROM-20250526112906")
    );

    let mut payload_debug = b"20260716093752\x00\x00".to_vec();
    payload_debug.extend_from_slice(b"BABEFACEBABEFACE foo = debug bar DEADBEEFDEADBEEF");
    assert_eq!(
        extract_bt_fw_version(&payload_debug).as_deref(),
        Some("20260716093752")
    );

    assert_eq!(rom_patch_prefix(CHIP_ID_MT6789), "soc2_2_ram");
    assert_eq!(
        rom_patch_adie_suffix(CHIP_ID_MT6789, Some(ADIE_MT6631)),
        Some("1d_1")
    );
    assert_eq!(
        rom_patch_adie_suffix(CHIP_ID_MT6789, Some(ADIE_MT6635)),
        Some("1e_1")
    );
    assert_eq!(rom_patch_adie_suffix(CHIP_ID_MT6789, None), None);
    assert_eq!(rom_patch_adie_suffix(0x6781, Some(ADIE_MT6631)), Some("1a_1"));
    assert_eq!(rom_patch_adie_suffix(0x6833, Some(ADIE_MT6631)), Some("1c_1"));
    assert_eq!(rom_patch_adie_suffix(0x6855, Some(ADIE_MT6631)), Some("2a_1"));
    assert_eq!(rom_patch_adie_suffix(0x6781, None), None);
    assert_eq!(rom_patch_adie_suffix(0x6833, None), None);
    assert_eq!(rom_patch_adie_suffix(0x6855, None), None);
    assert!(rom_patch_filename_matches(
        "soc2_2_ram_mcu_1d_1_hdr.bin",
        "soc2_2_ram",
        Some("1d_1")
    ));
    assert!(!rom_patch_filename_matches(
        "soc2_2_ram_mcu_1e_1_hdr.bin",
        "soc2_2_ram",
        Some("1d_1")
    ));
    assert!(legacy_patch_filename_matches(
        "mt6789_patch_e1_hdr.bin",
        CHIP_ID_MT6789
    ));
    assert!(!legacy_patch_filename_matches(
        "soc2_2_ram_mcu_1d_1_hdr.bin",
        CHIP_ID_MT6789
    ));

    assert_eq!(parse_hex_u32("0x6789"), Some(0x6789));
    assert_eq!(parse_hex_u32("0X6631\0"), Some(0x6631));
    assert_eq!(parse_hex_u32("6635"), Some(0x6635));
    assert_eq!(parse_hex_u32(""), None);

    assert!(is_valid_chip_id(CHIP_ID_MT6789));
    assert!(!is_valid_chip_id(0x1234));
    assert!(!is_combo_chip_id(CHIP_ID_MT6789));
    assert!(is_combo_chip_id(0x6632));
    assert_eq!(normalize_loader_chip_id(CHIP_ID_MT6789), CHIP_ID_MT6789);
    assert_eq!(normalize_loader_chip_id(0x0788), 0x6771);
}
