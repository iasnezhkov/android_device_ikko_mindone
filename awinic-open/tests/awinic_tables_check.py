#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
import copy
import importlib.util
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

AWINIC_DIR = Path(__file__).resolve().parents[1]
DEVICE_DIR = AWINIC_DIR.parent
GEN_SCRIPT = AWINIC_DIR / "gen_awinic_tables.py"
ACF_SPEC_PATH = AWINIC_DIR / "aw87391_mindone.json"
HAPTIC_SPEC_PATH = AWINIC_DIR / "aw8622x_mindone.json"

SPEC = importlib.util.spec_from_file_location("gen_awinic_tables", GEN_SCRIPT)
assert SPEC is not None and SPEC.loader is not None
GEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GEN)

AW_ACF_FILE_ID = 0x0A15F908
AW_ACF_HDR_VER_0_0_0_1 = 0x00000001
AW_DDE_DEV_DEFAULT_TYPE_ID = 2
AW_BIN_TYPE_HDR_REG = 4
AW_MONITOR = 10
AW_PROFILE_MAX = 12
AW_PROFILE_NAMES = (
    "Music",
    "Voice",
    "Voip",
    "Ringtone",
    "Ringtone_hs",
    "Lowpower",
    "Bypass",
    "Mmi",
    "Fm",
    "Notification",
    "Receiver",
    "Off",
)
AW_PID_C1_PRODUCTS = ("aw87391", "aw87392")

HEADER_VERSION_1_0_0 = 0x01000000
DATA_TYPE_REGISTER = 0x00000000
DATA_TYPE_MONITOR_ANALOG = 0x00020000
DATA_VERSION_V1 = 0x00000001
AW_MONITOR_HDR_DATA_SIZE = 4
AW_MONITOR_HDR_DATA_BYTE_LEN = 4

EXPECTED_MUSIC_REGS = (
    (0x64, 0x3A), (0x02, 0x58), (0x04, 0x47), (0x05, 0x4E),
    (0x5D, 0x00), (0x5E, 0xB4), (0x5F, 0x30), (0x60, 0x39),
    (0x61, 0x10), (0x62, 0x03), (0x63, 0x7D), (0x65, 0xA0),
    (0x66, 0x21), (0x67, 0x41), (0x68, 0x3B), (0x6E, 0x00),
    (0x6F, 0x00), (0x70, 0x00), (0x71, 0x00), (0x72, 0x34),
    (0x73, 0x06), (0x74, 0x10), (0x75, 0x00), (0x7A, 0x00),
    (0x7B, 0x00), (0x7C, 0x00), (0x7D, 0x00), (0x03, 0x00),
    (0x01, 0x07), (0x01, 0x3F), (0x03, 0x02),
)

EXPECTED_OFF_REGS = (
    (0x01, 0x00),
)

EXPECTED_RECEIVER_REGS = (
    (0x64, 0x3A), (0x02, 0x58), (0x04, 0x5F), (0x05, 0x4E),
    (0x5D, 0x00), (0x5E, 0xB4), (0x5F, 0x30), (0x60, 0x26),
    (0x61, 0x10), (0x62, 0x03), (0x63, 0x7D), (0x65, 0xA0),
    (0x66, 0x21), (0x67, 0x41), (0x68, 0x3B), (0x6E, 0x00),
    (0x6F, 0x00), (0x70, 0x00), (0x71, 0x00), (0x72, 0x34),
    (0x73, 0x06), (0x74, 0x10), (0x75, 0x00), (0x7A, 0x00),
    (0x7B, 0x00), (0x7C, 0x00), (0x7D, 0x00), (0x03, 0x00),
    (0x01, 0x07), (0x01, 0x87), (0x03, 0x00),
)

EXPECTED_MONITOR_STEPS = (
    (85, 100, 0),
    (70, 85, 0),
    (60, 70, 0),
    (50, 60, 0),
    (40, 50, 0),
    (0, 40, 0),
)


def kernel_aw_crc8_check(data: bytes) -> int:
    crc = 0
    for byte in data:
        p = byte
        for _ in range(8):
            if (crc ^ p) & 0x01:
                crc ^= 0x18
                crc >>= 1
                crc |= 0x80
            else:
                crc >>= 1
            p >>= 1
    return crc


def kernel_aw87xxx_parsing_bin_file(data: bytes) -> tuple[tuple[int, int], ...]:
    if len(data) < 60:
        raise ValueError("bin payload shorter than 60-byte header")
    (
        check_sum,
        header_ver,
        bin_data_type,
        bin_data_ver,
        bin_data_len,
        _ui_ver,
        _chip_type,
        reg_byte_len,
        data_byte_len,
        _device_addr,
        *_reserve,
    ) = struct.unpack_from("<IIIIII8sIII4I", data, 0)
    if header_ver != HEADER_VERSION_1_0_0:
        raise ValueError(f"unsupported bin header_ver: {header_ver:#x}")
    if bin_data_type != DATA_TYPE_REGISTER:
        raise ValueError(f"unexpected bin_data_type: {bin_data_type:#x}")
    if 60 + bin_data_len > len(data):
        raise ValueError("bin_data_len exceeds payload size")
    sum_data = sum(data[4 : 60 + bin_data_len]) & 0xFFFFFFFF
    if sum_data != check_sum:
        raise ValueError(f"aw_check_sum mismatch: stored={check_sum:#x} calc={sum_data:#x}")
    if bin_data_ver != DATA_VERSION_V1:
        raise ValueError(f"unsupported bin_data_ver: {bin_data_ver:#x}")
    if bin_data_len < 4 or reg_byte_len != 1 or data_byte_len != 1:
        raise ValueError("invalid register byte widths")
    parse_reg_num, = struct.unpack_from("<I", data, 60)
    check_reg_num = (bin_data_len - 4) // (reg_byte_len + data_byte_len)
    if parse_reg_num != check_reg_num or (bin_data_len - 4) % 2 != 0:
        raise ValueError(f"register count mismatch: hdr={parse_reg_num} calc={check_reg_num}")
    regs = []
    for i in range(parse_reg_num):
        regs.append((data[64 + 2 * i], data[64 + 2 * i + 1]))
    return tuple(regs)


def kernel_aw87xxx_monitor_bin_parse(data: bytes) -> dict:
    if len(data) < 92:
        raise ValueError("monitor payload shorter than bin_header + monitor_header")
    (
        check_sum,
        header_ver,
        bin_data_type,
        bin_data_ver,
        bin_data_size,
        _ui_ver,
        _product,
        _addr_byte_len,
        data_byte_len,
        _device_addr,
        *_reserve,
    ) = struct.unpack_from("<IIIIII8sIII4I", data, 0)
    if bin_data_ver != DATA_VERSION_V1:
        raise ValueError(f"unexpected monitor bin_data_ver: {bin_data_ver:#x}")
    calc_sum = sum(data[4:]) & 0xFFFFFFFF
    if calc_sum != check_sum:
        raise ValueError(f"monitor check_sum mismatch: stored={check_sum:#x} calc={calc_sum:#x}")
    if header_ver != HEADER_VERSION_1_0_0:
        raise ValueError(f"unexpected monitor header_ver: {header_ver:#x}")
    if bin_data_type != DATA_TYPE_MONITOR_ANALOG:
        raise ValueError(f"unexpected monitor bin_data_type: {bin_data_type:#x}")
    if bin_data_size != AW_MONITOR_HDR_DATA_SIZE:
        raise ValueError(f"unexpected monitor bin_data_size: {bin_data_size}")
    if data_byte_len != AW_MONITOR_HDR_DATA_BYTE_LEN:
        raise ValueError(f"unexpected monitor data_byte_len: {data_byte_len}")
    monitor_switch, monitor_time, monitor_count, step_count, *_mres = struct.unpack_from(
        "<IIII4I", data, 60
    )
    if len(data) - 92 < step_count * 12:
        raise ValueError("monitor step table truncated")
    steps = []
    for i in range(step_count):
        vbat_min, vbat_max, vmax_vol = struct.unpack_from("<IIi", data, 92 + 12 * i)
        steps.append((vbat_min, vbat_max, vmax_vol))
    return {
        "monitor_switch": monitor_switch,
        "monitor_time": monitor_time,
        "monitor_count": monitor_count,
        "steps": tuple(steps),
    }


def kernel_aw87xxx_acf_parse(fw_data: bytes, dev_index: int = 0) -> dict:
    hdr_size = struct.calcsize("<i24s16s4siiiii3i")
    dde_size = struct.calcsize("<i16shhhhiiii5i")
    if len(fw_data) < hdr_size:
        raise ValueError("ACF shorter than aw_acf_hdr")
    (
        file_id,
        project_raw,
        custom_raw,
        version_raw,
        author_id,
        ddt_size,
        dde_num,
        ddt_offset,
        hdr_version,
        *_res,
    ) = struct.unpack_from("<i24s16s4siiiii3i", fw_data, 0)
    if file_id != AW_ACF_FILE_ID:
        raise ValueError(f"invalid ACF file_id: {file_id:#x}")
    if hdr_version != AW_ACF_HDR_VER_0_0_0_1:
        raise ValueError(f"unsupported ACF hdr_version: {hdr_version:#x}")
    if ddt_size != dde_num * dde_size:
        raise ValueError(f"ddt_size mismatch: {ddt_size} != {dde_num} * {dde_size}")
    if ddt_offset != hdr_size or ddt_offset + ddt_size > len(fw_data):
        raise ValueError("invalid ddt_offset or truncated DDT")

    ddes = []
    total_data_size = 0
    for i in range(dde_num):
        dde = struct.unpack_from("<i16shhhhiiii5i", fw_data, ddt_offset + i * dde_size)
        dsize = dde[7]
        doff = dde[8]
        dcrc = dde[9]
        if dsize % 2 != 0:
            raise ValueError(f"DDE[{i}] odd data_size {dsize}")
        if doff < ddt_offset + ddt_size or doff + dsize > len(fw_data):
            raise ValueError(f"DDE[{i}] data range out of bounds")
        payload = fw_data[doff : doff + dsize]
        calc_crc = kernel_aw_crc8_check(payload)
        if calc_crc != dcrc:
            raise ValueError(f"DDE[{i}] CRC-8 mismatch: stored={dcrc:#x} calc={calc_crc:#x}")
        if dde[6] != AW_MONITOR and dde[5] > AW_PROFILE_MAX:
            raise ValueError(f"DDE[{i}] invalid dev_profile {dde[5]}")
        total_data_size += dsize
        ddes.append((dde, payload))

    if len(fw_data) != total_data_size + hdr_size + ddt_size:
        raise ValueError(
            f"ACF size mismatch: {len(fw_data)} != {total_data_size + hdr_size + ddt_size}"
        )

    profiles: dict[str, tuple[tuple[int, int], ...]] = {}
    monitor: dict | None = None
    for dde, payload in ddes:
        dde_type, dev_name_raw, idx, _bus, _addr, dev_profile, data_type, *_ = dde
        if dde_type != AW_DDE_DEV_DEFAULT_TYPE_ID or idx != dev_index:
            continue
        dev_name = dev_name_raw.split(b"\x00", 1)[0].decode("ascii")
        if dev_name not in AW_PID_C1_PRODUCTS:
            continue
        if data_type == AW_MONITOR:
            monitor = kernel_aw87xxx_monitor_bin_parse(payload)
        elif data_type == AW_BIN_TYPE_HDR_REG:
            prof_name = AW_PROFILE_NAMES[dev_profile]
            profiles[prof_name] = kernel_aw87xxx_parsing_bin_file(payload)
        else:
            raise ValueError(f"unexpected DDE data_type {data_type}")

    if not profiles:
        raise ValueError("no AW87391 profiles parsed")

    return {
        "project": project_raw.split(b"\x00", 1)[0].decode("ascii"),
        "custom": custom_raw.split(b"\x00", 1)[0].decode("ascii"),
        "version": version_raw,
        "author_id": author_id,
        "dde_num": dde_num,
        "monitor": monitor,
        "profiles": profiles,
    }


def kernel_haptic_nv_parse(fw_data: bytes) -> dict:
    if len(fw_data) < 9:
        raise ValueError("haptic firmware shorter than minimum header")
    stored_csum, base_addr, hdr_ver = struct.unpack_from(">HHB", fw_data, 0)
    calc_csum = sum(fw_data[2:]) & 0xFFFF
    if stored_csum != calc_csum:
        raise ValueError(f"haptic checksum mismatch: stored={stored_csum:#06x} calc={calc_csum:#06x}")
    if base_addr != 0x0800:
        raise ValueError(f"unexpected base_addr: {base_addr:#06x}")
    if hdr_ver != 0x55:
        raise ValueError(f"unexpected hdr_ver: {hdr_ver:#04x}")

    ram_data = fw_data[4:]
    first_wave_addr = (ram_data[1] << 8) | ram_data[2]
    if first_wave_addr <= base_addr + 1 or (first_wave_addr - base_addr - 1) % 4 != 0:
        raise ValueError(f"invalid first_wave_addr: {first_wave_addr:#06x}")
    ram_num = (first_wave_addr - base_addr - 1) // 4

    waves: list[tuple[int, int, tuple[int, ...]]] = []
    expected_start = first_wave_addr
    for idx in range(ram_num):
        start_addr, end_addr = struct.unpack_from(">HH", ram_data, 1 + 4 * idx)
        if start_addr != expected_start or end_addr < start_addr:
            raise ValueError(
                f"wave[{idx + 1}] non-contiguous range: {start_addr:#06x}..{end_addr:#06x} "
                f"(expected start {expected_start:#06x})"
            )
        start_off = start_addr - base_addr
        end_off = end_addr - base_addr
        if end_off >= len(ram_data):
            raise ValueError(f"wave[{idx + 1}] end_addr exceeds RAM payload")
        raw_wave = ram_data[start_off : end_off + 1]
        samples = struct.unpack(f"{len(raw_wave)}b", raw_wave)
        waves.append((start_addr, end_addr, samples))
        expected_start = end_addr + 1

    if expected_start - base_addr != len(ram_data):
        raise ValueError("trailing unreferenced bytes after final waveform")

    return {
        "checksum": stored_csum,
        "base_addr": base_addr,
        "hdr_ver": hdr_ver,
        "ram_num": ram_num,
        "waves": waves,
    }


def check_negative_parsers(acf_bin: bytes, haptic_bin: bytes) -> None:
    bad_crc = bytearray(acf_bin)
    bad_crc[-1] ^= 0x01
    try:
        kernel_aw87xxx_acf_parse(bytes(bad_crc))
    except ValueError:
        pass
    else:
        raise AssertionError("ACF parser failed to reject bit flip")

    bad_id = bytearray(acf_bin)
    bad_id[0] ^= 0xFF
    try:
        kernel_aw87xxx_acf_parse(bytes(bad_id))
    except ValueError:
        pass
    else:
        raise AssertionError("ACF parser failed to reject bad file_id")

    bad_reg_csum = bytearray(acf_bin)
    doff = struct.unpack_from("<i", acf_bin, 80 + 64 + 36)[0]
    dsize = struct.unpack_from("<i", acf_bin, 80 + 64 + 32)[0]
    bad_reg_csum[doff] ^= 0x01
    new_crc = kernel_aw_crc8_check(bytes(bad_reg_csum[doff : doff + dsize]))
    struct.pack_into("<i", bad_reg_csum, 80 + 64 + 40, new_crc)
    try:
        kernel_aw87xxx_acf_parse(bytes(bad_reg_csum))
    except ValueError:
        pass
    else:
        raise AssertionError("ACF parser failed to reject corrupted aw_check_sum")

    bad_hap = bytearray(haptic_bin)
    bad_hap[-1] ^= 0x01
    try:
        kernel_haptic_nv_parse(bytes(bad_hap))
    except ValueError:
        pass
    else:
        raise AssertionError("haptic parser failed to reject checksum mismatch")


def check_tree_wiring() -> None:
    bp_text = (AWINIC_DIR / "Android.bp").read_text(encoding="utf-8")
    for token in (
        'name: "mindone_gen_awinic_tables"',
        'name: "mindone_aw87xxx_acf_gen"',
        'name: "mindone_aw862xx_haptic_gen"',
        'name: "mindone_aw87xxx_acf_bin"',
        'name: "mindone_aw862xx_haptic_bin"',
        'filename: "aw87xxx_acf.bin"',
        'filename: "aw862xx_haptic.bin"',
        'overrides: ["aw87xxx_acf.bin"]',
        'overrides: ["aw862xx_haptic.bin"]',
    ):
        assert token in bp_text, f"awinic-open/Android.bp missing {token}"

    device_mk = (DEVICE_DIR / "device.mk").read_text(encoding="utf-8")
    for pkg in ("mindone_aw87xxx_acf_bin", "mindone_aw862xx_haptic_bin"):
        assert pkg in device_mk, f"device.mk missing PRODUCT_PACKAGES entry {pkg}"

    prop_lines = {
        line.split("#", 1)[0].strip()
        for line in (DEVICE_DIR / "proprietary-files.txt").read_text(encoding="utf-8").splitlines()
    }
    for dropped in ("vendor/firmware/aw87xxx_acf.bin", "vendor/firmware/aw862xx_haptic.bin"):
        assert dropped not in prop_lines, f"proprietary-files.txt still lists {dropped}"


def check_haptic_f0_validation(haptic_spec: dict) -> None:
    assert haptic_spec.get("lra_f0_hz") == 175.8, f"unexpected lra_f0_hz: {haptic_spec.get('lra_f0_hz')!r}"

    missing_f0 = copy.deepcopy(haptic_spec)
    del missing_f0["lra_f0_hz"]
    try:
        GEN.build_haptic_bin(missing_f0)
    except ValueError:
        pass
    else:
        raise AssertionError("build_haptic_bin failed to reject missing lra_f0_hz")

    zero_f0 = copy.deepcopy(haptic_spec)
    zero_f0["lra_f0_hz"] = 0.0
    try:
        GEN.build_haptic_bin(zero_f0)
    except ValueError:
        pass
    else:
        raise AssertionError("build_haptic_bin failed to reject non-positive lra_f0_hz")

    for bad_freq in (150.0, 200.0):
        bad_burst = copy.deepcopy(haptic_spec)
        bad_burst["waveforms"][0]["frequency_hz"] = bad_freq
        try:
            GEN.build_haptic_bin(bad_burst)
        except ValueError:
            pass
        else:
            raise AssertionError(f"build_haptic_bin failed to reject out-of-band burst frequency {bad_freq}")

    bad_loop = copy.deepcopy(haptic_spec)
    bad_loop["waveforms"][3]["samples"] = 40
    try:
        GEN.build_haptic_bin(bad_loop)
    except ValueError:
        pass
    else:
        raise AssertionError("build_haptic_bin failed to reject out-of-band loop_sine effective frequency")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify generated Awinic ACF and haptic tables.")
    parser.add_argument("--reference-acf", type=Path, default=None)
    args = parser.parse_args(argv)

    acf_spec = json.loads(ACF_SPEC_PATH.read_text(encoding="utf-8"))
    haptic_spec = json.loads(HAPTIC_SPEC_PATH.read_text(encoding="utf-8"))

    acf_bin = GEN.build_acf_bin(acf_spec)
    haptic_bin = GEN.build_haptic_bin(haptic_spec)

    assert len(acf_bin) == 818, f"expected 818-byte ACF, got {len(acf_bin)}"
    assert len(haptic_bin) == 473, f"expected 473-byte haptic bin, got {len(haptic_bin)}"

    parsed_acf = kernel_aw87xxx_acf_parse(acf_bin)
    assert parsed_acf["dde_num"] == 4
    assert parsed_acf["project"] == "mindone"
    assert parsed_acf["custom"] == "LineageOS"
    assert parsed_acf["version"] == b"1.0\x00"
    assert set(parsed_acf["profiles"]) == {"Music", "Off", "Receiver"}
    assert parsed_acf["profiles"]["Music"] == EXPECTED_MUSIC_REGS
    assert parsed_acf["profiles"]["Off"] == EXPECTED_OFF_REGS
    assert parsed_acf["profiles"]["Receiver"] == EXPECTED_RECEIVER_REGS
    assert parsed_acf["monitor"] is not None
    assert parsed_acf["monitor"]["monitor_switch"] == 1
    assert parsed_acf["monitor"]["monitor_time"] == 3000
    assert parsed_acf["monitor"]["monitor_count"] == 5
    assert parsed_acf["monitor"]["steps"] == EXPECTED_MONITOR_STEPS

    if args.reference_acf is not None:
        ref_parsed = kernel_aw87xxx_acf_parse(args.reference_acf.read_bytes())
        assert parsed_acf["profiles"] == ref_parsed["profiles"], "register sets differ from reference ACF"
        assert parsed_acf["monitor"] == ref_parsed["monitor"], "monitor table differs from reference ACF"

    parsed_hap = kernel_haptic_nv_parse(haptic_bin)
    assert parsed_hap["ram_num"] == 4
    expected_lengths = (125, 176, 80, 71)
    for idx, ((start_addr, end_addr, samples), exp_len) in enumerate(
        zip(parsed_hap["waves"], expected_lengths), start=1
    ):
        assert len(samples) == exp_len, f"wave {idx} len {len(samples)} != {exp_len}"
        assert end_addr - start_addr + 1 == exp_len
        peak = max(abs(s) for s in samples)
        assert 40 <= peak <= 115, f"wave {idx} peak {peak} out of safe bounds [40, 115]"
        if idx in (1, 2, 3):
            assert samples[0] == 0 and samples[-1] == 0, f"wave {idx} endpoints non-zero"
            zc = sum(1 for a, b in zip(samples, samples[1:]) if (a < 0 <= b) or (a > 0 >= b))
            assert zc >= 3, f"wave {idx} too few zero crossings: {zc}"
        else:
            assert sum(samples) == 0, f"wave 4 loop has non-zero DC bias: {sum(samples)}"
            assert samples[0] == 0 and samples[1] > 0 and samples[-1] < 0
            assert abs(samples[1] + samples[-1]) <= 1, "wave 4 loop seam asymmetric"

    check_negative_parsers(acf_bin, haptic_bin)
    check_haptic_f0_validation(haptic_spec)
    check_tree_wiring()

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        acf_a = tmp_path / "acf_a.bin"
        acf_b = tmp_path / "acf_b.bin"
        hap_a = tmp_path / "hap_a.bin"
        hap_b = tmp_path / "hap_b.bin"
        for out_path in (acf_a, acf_b):
            res = subprocess.run(
                [sys.executable, "-B", str(GEN_SCRIPT), "acf", "--spec", str(ACF_SPEC_PATH), "--out", str(out_path)],
                capture_output=True,
                text=True,
                check=False,
            )
            assert res.returncode == 0, res.stderr
        for out_path in (hap_a, hap_b):
            res = subprocess.run(
                [sys.executable, "-B", str(GEN_SCRIPT), "haptic", "--spec", str(HAPTIC_SPEC_PATH), "--out", str(out_path)],
                capture_output=True,
                text=True,
                check=False,
            )
            assert res.returncode == 0, res.stderr
        assert acf_a.read_bytes() == acf_b.read_bytes() == acf_bin
        assert hap_a.read_bytes() == hap_b.read_bytes() == haptic_bin

    print(
        f"PASS awinic_tables_check: aw87xxx_acf.bin ({len(acf_bin)} B, 4 DDEs, 3 profiles + AW_MONITOR, "
        f"CRC-8 + aw_check_sum + register parity), aw862xx_haptic.bin ({len(haptic_bin)} B, "
        f"base=0x0800, hdr=0x55, 4 waves {list(expected_lengths)}, peak<=115, wave4 DC=0), "
        f"negative parser tests, determinism, and tree wiring"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
