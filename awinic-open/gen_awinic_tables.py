#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
import json
import math
import struct
import sys
from pathlib import Path

AW_ACF_FILE_ID = 0x0A15F908
AW_ACF_HDR_VER_0_0_0_1 = 0x00000001
AW_DDE_DEV_TYPE_ID = 0x00000000
AW_DDE_DEV_DEFAULT_TYPE_ID = 0x00000002
AW_BIN_TYPE_HDR_REG = 4
AW_MONITOR = 10
AW_PROFILE_MAX = 12
HEADER_VERSION_1_0_0 = 0x01000000
DATA_TYPE_REGISTER = 0x00000000
DATA_TYPE_MONITOR_ANALOG = 0x00020000
DATA_VERSION_V1 = 0x00000001
AW_MONITOR_HDR_DATA_SIZE = 0x00000004
AW_MONITOR_HDR_DATA_BYTE_LEN = 0x00000004

ACF_HDR_FMT = "<i24s16s4siiiii3i"
ACF_DDE_FMT = "<i16shhhhiiii5i"
BIN_HDR_FMT = "<IIIIII8sIII4I"
MON_HDR_FMT = "<IIII4I"
MON_STEP_FMT = "<IIi"


def _parse_int(value) -> int:
    if isinstance(value, bool):
        raise ValueError(f"expected integer, got bool {value!r}")
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        return int(value, 0)
    raise ValueError(f"unsupported integer value: {value!r}")


def _encode_fixed_ascii(text: str, length: int, allow_exact: bool = False) -> bytes:
    raw = text.encode("ascii")
    max_len = length if allow_exact else length - 1
    if len(raw) > max_len:
        raise ValueError(f"string {text!r} exceeds {max_len} bytes")
    return raw + b"\x00" * (length - len(raw))


def _encode_version(value) -> bytes:
    if isinstance(value, str):
        return _encode_fixed_ascii(value, 4, allow_exact=False)
    if isinstance(value, list) and len(value) == 4:
        items = [_parse_int(v) for v in value]
        if any(v < 0 or v > 255 for v in items):
            raise ValueError(f"version byte out of range: {items!r}")
        return bytes(items)
    raise ValueError(f"unsupported version field: {value!r}")


def aw_crc8_check(data: bytes) -> int:
    crc_value = 0x00
    for byte in data:
        pdatabuf = byte
        for _ in range(8):
            if (crc_value ^ pdatabuf) & 0x01:
                crc_value ^= 0x18
                crc_value >>= 1
                crc_value |= 0x80
            else:
                crc_value >>= 1
            pdatabuf >>= 1
    return crc_value


def aw_check_sum_u32(payload_with_placeholder_csum: bytes) -> int:
    return sum(payload_with_placeholder_csum[4:]) & 0xFFFFFFFF


def _pack_bin_header(
    bin_data_type: int,
    bin_data_ver: int,
    bin_data_size: int,
    ui_ver: int,
    product: str,
    addr_byte_len: int,
    data_byte_len: int,
    device_addr: int,
    body: bytes,
) -> bytes:
    header_without_csum = struct.pack(
        BIN_HDR_FMT,
        0,
        HEADER_VERSION_1_0_0,
        bin_data_type,
        bin_data_ver,
        bin_data_size,
        ui_ver,
        _encode_fixed_ascii(product, 8, allow_exact=True),
        addr_byte_len,
        data_byte_len,
        device_addr,
        0,
        0,
        0,
        0,
    )
    assembled = header_without_csum + body
    csum = aw_check_sum_u32(assembled)
    return struct.pack("<I", csum) + assembled[4:]


def _build_monitor_payload(monitor_spec: dict) -> bytes:
    steps = monitor_spec.get("steps", [])
    if not isinstance(steps, list) or not steps:
        raise ValueError("monitor.steps must be a non-empty list")
    monitor_switch = _parse_int(monitor_spec["monitor_switch"])
    monitor_time = _parse_int(monitor_spec["monitor_time_ms"])
    monitor_count = _parse_int(monitor_spec["monitor_count"])
    ui_ver = _parse_int(monitor_spec.get("ui_ver", 0x01000000))

    mon_hdr = struct.pack(
        MON_HDR_FMT,
        monitor_switch,
        monitor_time,
        monitor_count,
        len(steps),
        0,
        0,
        0,
        0,
    )
    step_bytes = bytearray()
    for step in steps:
        vbat_min = _parse_int(step["vbat_min"])
        vbat_max = _parse_int(step["vbat_max"])
        vmax_vol = _parse_int(step["vmax_vol"])
        if not (0 <= vbat_min <= vbat_max <= 100):
            raise ValueError(f"invalid monitor vbat range: {vbat_min}..{vbat_max}")
        step_bytes.extend(struct.pack(MON_STEP_FMT, vbat_min, vbat_max, vmax_vol))

    return _pack_bin_header(
        bin_data_type=DATA_TYPE_MONITOR_ANALOG,
        bin_data_ver=DATA_VERSION_V1,
        bin_data_size=AW_MONITOR_HDR_DATA_SIZE,
        ui_ver=ui_ver,
        product="",
        addr_byte_len=0,
        data_byte_len=AW_MONITOR_HDR_DATA_BYTE_LEN,
        device_addr=0,
        body=mon_hdr + bytes(step_bytes),
    )


def _build_reg_profile_payload(device_spec: dict, profile_spec: dict) -> bytes:
    registers = profile_spec.get("registers", [])
    if not isinstance(registers, list) or not registers:
        raise ValueError(f"profile {profile_spec.get('name')!r} has empty registers")
    reg_bytes = bytearray(struct.pack("<I", len(registers)))
    for entry in registers:
        reg = _parse_int(entry["reg"])
        val = _parse_int(entry["val"])
        if not (0 <= reg <= 0xFF and 0 <= val <= 0xFF):
            raise ValueError(f"register pair out of 8-bit range: ({reg:#x}, {val:#x})")
        reg_bytes.append(reg)
        reg_bytes.append(val)

    return _pack_bin_header(
        bin_data_type=DATA_TYPE_REGISTER,
        bin_data_ver=DATA_VERSION_V1,
        bin_data_size=len(reg_bytes),
        ui_ver=_parse_int(device_spec.get("ui_ver", 0x00010200)),
        product=str(device_spec["product"]),
        addr_byte_len=1,
        data_byte_len=1,
        device_addr=_parse_int(device_spec["i2c_addr"]),
        body=bytes(reg_bytes),
    )


def build_acf_bin(spec: dict) -> bytes:
    if _parse_int(spec.get("schema_version", 0)) != 1:
        raise ValueError("unsupported ACF schema_version")
    hdr = spec["header"]
    dev = spec["device"]
    profiles = spec["profiles"]
    if not isinstance(profiles, list) or not profiles:
        raise ValueError("ACF spec requires at least one profile")

    file_id = _parse_int(hdr.get("file_id", AW_ACF_FILE_ID))
    hdr_version = _parse_int(hdr.get("hdr_version", AW_ACF_HDR_VER_0_0_0_1))
    if file_id != AW_ACF_FILE_ID:
        raise ValueError(f"unexpected file_id: {file_id:#x}")
    if hdr_version != AW_ACF_HDR_VER_0_0_0_1:
        raise ValueError(f"unsupported hdr_version: {hdr_version:#x}")

    dde_mode = str(dev.get("dde_type", "default"))
    if dde_mode == "default":
        dde_type = AW_DDE_DEV_DEFAULT_TYPE_ID
        dev_bus = -1
        dev_addr = -1
    elif dde_mode == "device":
        dde_type = AW_DDE_DEV_TYPE_ID
        dev_bus = _parse_int(dev["i2c_bus"])
        dev_addr = _parse_int(dev["i2c_addr"])
    else:
        raise ValueError(f"unsupported dde_type: {dde_mode!r}")

    dev_name = _encode_fixed_ascii(str(dev["dev_name"]), 16, allow_exact=False)
    dev_index = _parse_int(dev.get("dev_index", 0))

    entries: list[tuple[int, int, bytes]] = []
    if "monitor" in spec and spec["monitor"] is not None:
        entries.append((0, AW_MONITOR, _build_monitor_payload(spec["monitor"])))

    seen_profiles: set[int] = set()
    for prof in profiles:
        prof_id = _parse_int(prof["profile_id"])
        if not (0 <= prof_id < AW_PROFILE_MAX):
            raise ValueError(f"profile_id out of range: {prof_id}")
        if prof_id in seen_profiles:
            raise ValueError(f"duplicate profile_id: {prof_id}")
        seen_profiles.add(prof_id)
        entries.append((prof_id, AW_BIN_TYPE_HDR_REG, _build_reg_profile_payload(dev, prof)))

    hdr_size = struct.calcsize(ACF_HDR_FMT)
    dde_size = struct.calcsize(ACF_DDE_FMT)
    ddt_offset = hdr_size
    ddt_size = len(entries) * dde_size

    header_bytes = struct.pack(
        ACF_HDR_FMT,
        file_id,
        _encode_fixed_ascii(str(hdr["project"]), 24, allow_exact=False),
        _encode_fixed_ascii(str(hdr["custom"]), 16, allow_exact=False),
        _encode_version(hdr["version"]),
        _parse_int(hdr.get("author_id", 0)),
        ddt_size,
        len(entries),
        ddt_offset,
        hdr_version,
        0,
        0,
        0,
    )

    dde_bytes = bytearray()
    payload_bytes = bytearray()
    cursor = ddt_offset + ddt_size
    for prof_id, data_type, payload in entries:
        if len(payload) % 2 != 0:
            raise ValueError(f"DDE payload length must be even, got {len(payload)}")
        crc = aw_crc8_check(payload)
        dde_bytes.extend(
            struct.pack(
                ACF_DDE_FMT,
                dde_type,
                dev_name,
                dev_index,
                dev_bus,
                dev_addr,
                prof_id,
                data_type,
                len(payload),
                cursor,
                crc,
                0,
                0,
                0,
                0,
                0,
            )
        )
        payload_bytes.extend(payload)
        cursor += len(payload)

    return header_bytes + bytes(dde_bytes) + bytes(payload_bytes)


def _sym_round(value: float) -> int:
    if value == 0.0:
        return 0
    return int(math.copysign(math.floor(abs(value) + 0.5), value))


def _synth_lra_burst(
    samples: int,
    sample_rate_hz: float,
    frequency_hz: float,
    amplitude: float,
    peak_position: float,
    envelope_power: float,
    max_abs: int,
) -> list[int]:
    if samples < 4:
        raise ValueError(f"lra_burst requires at least 4 samples, got {samples}")
    if not (0.05 <= peak_position <= 0.95):
        raise ValueError(f"peak_position out of range [0.05, 0.95]: {peak_position}")
    if envelope_power <= 0.0:
        raise ValueError(f"envelope_power must be positive: {envelope_power}")
    if frequency_hz <= 0.0 or sample_rate_hz <= 0.0:
        raise ValueError("frequency_hz and sample_rate_hz must be positive")

    alpha = envelope_power * peak_position
    beta = envelope_power * (1.0 - peak_position)
    raw: list[float] = []
    for idx in range(samples):
        u = idx / (samples - 1)
        if u <= 0.0 or u >= 1.0:
            env = 0.0
        else:
            env = (u ** alpha) * ((1.0 - u) ** beta)
        t = idx / sample_rate_hz
        raw.append(env * math.sin(2.0 * math.pi * frequency_hz * t))

    peak = max(abs(v) for v in raw)
    if peak <= 0.0:
        raise ValueError("synthesized burst waveform is all zeros")
    target_amp = min(float(amplitude), float(max_abs))
    scale = target_amp / peak
    return [max(-max_abs, min(max_abs, _sym_round(v * scale))) for v in raw]


def _synth_loop_sine(
    samples: int,
    cycles: int,
    amplitude: float,
    max_abs: int,
) -> list[int]:
    if samples < 8:
        raise ValueError(f"loop_sine requires at least 8 samples, got {samples}")
    if cycles < 1:
        raise ValueError(f"loop_sine cycles must be >= 1, got {cycles}")
    target_amp = min(float(amplitude), float(max_abs))
    out = [
        max(
            -max_abs,
            min(max_abs, _sym_round(target_amp * math.sin(2.0 * math.pi * cycles * k / samples))),
        )
        for k in range(samples)
    ]
    if sum(out) != 0:
        raise ValueError(f"loop_sine produced non-zero DC sum: {sum(out)}")
    return out


def build_haptic_bin(spec: dict) -> bytes:
    if _parse_int(spec.get("schema_version", 0)) != 1:
        raise ValueError("unsupported haptic schema_version")
    base_addr = _parse_int(spec.get("base_addr", 0x0800))
    hdr_ver = _parse_int(spec.get("hdr_ver", 0x55))
    sample_rate_hz = float(spec["sample_rate_hz"])
    raw_f0 = spec.get("lra_f0_hz")
    if isinstance(raw_f0, bool) or not isinstance(raw_f0, (int, float)):
        raise ValueError(f"haptic spec requires numeric lra_f0_hz, got {raw_f0!r}")
    lra_f0_hz = float(raw_f0)
    if lra_f0_hz <= 0.0:
        raise ValueError(f"lra_f0_hz must be positive, got {lra_f0_hz}")
    max_abs = _parse_int(spec.get("max_abs_sample", 115))
    if not (1 <= max_abs <= 115):
        raise ValueError(f"max_abs_sample must be in [1, 115], got {max_abs}")
    if not (0 <= base_addr <= 0xFFFF):
        raise ValueError(f"base_addr out of 16-bit range: {base_addr:#x}")
    if not (0 <= hdr_ver <= 0xFF):
        raise ValueError(f"hdr_ver out of 8-bit range: {hdr_ver:#x}")

    waveforms = spec.get("waveforms", [])
    if not isinstance(waveforms, list) or not waveforms:
        raise ValueError("haptic spec requires non-empty waveforms list")

    f0_min_hz = lra_f0_hz * 0.90
    f0_max_hz = lra_f0_hz * 1.10

    encoded_waves: list[bytes] = []
    for wave in waveforms:
        kind = str(wave["kind"])
        samples_n = _parse_int(wave["samples"])
        amplitude = float(wave["amplitude"])
        if amplitude <= 0.0 or amplitude > max_abs:
            raise ValueError(f"waveform {wave.get('name')!r} amplitude {amplitude} exceeds {max_abs}")
        if kind == "lra_burst":
            frequency_hz = float(wave["frequency_hz"])
            if not (f0_min_hz <= frequency_hz <= f0_max_hz):
                raise ValueError(
                    f"waveform {wave.get('name')!r} frequency_hz {frequency_hz} outside +/-10% of lra_f0_hz {lra_f0_hz}"
                )
            samples = _synth_lra_burst(
                samples=samples_n,
                sample_rate_hz=sample_rate_hz,
                frequency_hz=frequency_hz,
                amplitude=amplitude,
                peak_position=float(wave["peak_position"]),
                envelope_power=float(wave["envelope_power"]),
                max_abs=max_abs,
            )
        elif kind == "loop_sine":
            cycles = _parse_int(wave.get("cycles", 1))
            if samples_n <= 0 or cycles <= 0:
                raise ValueError(f"waveform {wave.get('name')!r} requires positive samples and cycles")
            eff_freq_hz = sample_rate_hz * cycles / samples_n
            if not (f0_min_hz <= eff_freq_hz <= f0_max_hz):
                raise ValueError(
                    f"waveform {wave.get('name')!r} effective frequency {eff_freq_hz:.2f} Hz "
                    f"outside +/-10% of lra_f0_hz {lra_f0_hz}"
                )
            samples = _synth_loop_sine(
                samples=samples_n,
                cycles=cycles,
                amplitude=amplitude,
                max_abs=max_abs,
            )
        else:
            raise ValueError(f"unsupported waveform kind: {kind!r}")
        encoded_waves.append(struct.pack(f"{len(samples)}b", *samples))

    table_size = 1 + 4 * len(encoded_waves)
    cursor = base_addr + table_size
    ram_image = bytearray([hdr_ver])
    wave_blobs = bytearray()
    for blob in encoded_waves:
        start_addr = cursor
        end_addr = cursor + len(blob) - 1
        if end_addr > 0xFFFF:
            raise ValueError(f"waveform SRAM address overflow: {end_addr:#x}")
        ram_image.extend(struct.pack(">HH", start_addr, end_addr))
        wave_blobs.extend(blob)
        cursor = end_addr + 1
    ram_image.extend(wave_blobs)

    body_after_csum = struct.pack(">H", base_addr) + bytes(ram_image)
    csum = sum(body_after_csum) & 0xFFFF
    return struct.pack(">H", csum) + body_after_csum


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build open-source Awinic AW87xxx ACF and AW862xx haptic binary tables.",
    )
    sub = parser.add_subparsers(dest="kind", required=True)
    for name in ("acf", "haptic"):
        sp = sub.add_parser(name)
        sp.add_argument("--spec", required=True, type=Path)
        sp.add_argument("--out", required=True, type=Path)

    args = parser.parse_args(argv)
    spec = json.loads(args.spec.read_text(encoding="utf-8"))
    if args.kind == "acf":
        output = build_acf_bin(spec)
    else:
        output = build_haptic_bin(spec)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
