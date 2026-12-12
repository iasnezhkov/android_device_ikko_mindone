# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
import struct
import zlib
from pathlib import Path

EXPECTED_SIZE = 722508
STOCK_SHA256 = 'b01ef53c5baeb56f5c60a910bb074a604b8cb10a16c0f4660b015b813e08e953'
FIXED_SHA256 = '46fe4da19d3c9d4bb7e237f6048f07fc0625ddafe037347f95b79db1db71ade0'
STOCK_CRC32 = 0xBF2AD3EC
FIXED_CRC32 = 0x69BD7904

PATCH_OFFSET = 0x3CC7C
ORIG_BYTES = bytes.fromhex(
    'c81444100686460f0391580008ec49ff7bbd3c4d750080268006462f03915821'
    '08ec44300686dd240473000b8cf28406842849ff7ccfa67ea6bf460f03915800'
    '0b9049ff7af9a63e84a7d017e608e80684a3d00a84a5d81cd50c8caed0124450'
    '007fd013d515800649ffcbe48401d514800649024341d5108006490089efd50c'
    '800649008b65d508800649ffff11460c000058000001ec043a6f9c84dd9e9200'
)
PATCH_BYTES = bytes.fromhex(
    'c04846ff03af000781c6c01c04030019c81946ff03c600078618c814460f03b8'
    '58000860844400100018c103a047c90a500000e89e91caf88006842149ff4db0'
    'd5170403000b0000001884a7d017e608e80684a3d00a84a5d81cd50c8caed012'
    '4450007fd013d515800649ffcbe38401d514800649024340d5108006490089ee'
    'd50c800649008b64d508800649ffff10460c000058000001ec043a6f9c84dd9e'
)


def filter_suspend_foreign_action_frames(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    if len(data) != EXPECTED_SIZE:
        raise ValueError(f'{path.name}: unexpected size {len(data)}, expected {EXPECTED_SIZE}')
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        crc = zlib.crc32(data[:-4]) & 0xFFFFFFFF
        stored = struct.unpack_from('<I', data, len(data) - 4)[0]
        if crc != FIXED_CRC32 or stored != FIXED_CRC32:
            raise ValueError(f'{path.name}: patched trailer crc32 mismatch 0x{stored:08x}')
        return
    if digest != STOCK_SHA256:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, action filter patch fits only {STOCK_SHA256}'
        )
    crc_in = zlib.crc32(data[:-4]) & 0xFFFFFFFF
    stored_in = struct.unpack_from('<I', data, len(data) - 4)[0]
    if crc_in != STOCK_CRC32 or stored_in != STOCK_CRC32:
        raise ValueError(f'{path.name}: stock trailer crc32 mismatch 0x{stored_in:08x}')
    end = PATCH_OFFSET + len(ORIG_BYTES)
    if bytes(data[PATCH_OFFSET:end]) != ORIG_BYTES:
        raise ValueError(f'{path.name}: bytes at 0x{PATCH_OFFSET:x} differ from expected rxmProcessActionFrame')
    data[PATCH_OFFSET:end] = PATCH_BYTES
    crc_out = zlib.crc32(data[:-4]) & 0xFFFFFFFF
    struct.pack_into('<I', data, len(data) - 4, crc_out)
    out_digest = hashlib.sha256(data).hexdigest()
    if crc_out != FIXED_CRC32 or out_digest != FIXED_SHA256:
        raise ValueError(f'{path.name}: patched output mismatch sha256={out_digest} crc32=0x{crc_out:08x}')
    path.write_bytes(data)
