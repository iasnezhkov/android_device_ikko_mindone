#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
import os
import shutil
import sys
import tempfile
from pathlib import Path

STOCK_SHA256 = '69dc79fd9784bc25beb78b709212df671c99f6dd78c52d413ff758dbea9be86d'
LEGACY_FIXED_SHA256 = '3a22574727c54bb14319492398bd93b46f1b24e9fa938f7aec4dd35af1b8c081'
FIXED_SHA256 = 'dc82087a9ab79e9a56c35527385fadd5345619b87ee857509b4629aaa94c3dda'

AF_ASSIST_PATCHES = (
    (
        0x4ee04,
        '086c8a520d00088b281040b9481000b9a92d42b9282841290b0dc91aa83142b9'
        '4a0dc81a10844bb9b13d40290e0ed11a03884bb96c0ccf1aa48d41b99f040071'
        '81020054a49141b99f00106b90c0901a100ed11ab19541b93f02036b31c2831a'
        '2f0ecf1a7f010e6b6ec18e1adf01106bad1140b9ceb1901ace0dcd1a5f010c6b'
        '4cc18c1a9f010f6b8cb18f1a03000014ad1140b9ce0dcd1a8f0dcd1ac77d0d1b'
        'edb10d1b0ea050b9ce0dc91a2f0040b9ef0dc91a09a450b910806bf9310dc81a'
        '89010d4b6b01074b7f0100710cb641a94a01094b6ba58b1a5f0100714aa58a1a'
        '9fc12eebadfd41d3eb058b0bc3818c1abfc131eb6b7dab0a6c00074b24828d1a'
        '7f010c6b65b18c1a450000b92b0440b9680dc81a08058a0b087da80a8a00094b'
        '1f010a6b06b18a1a087002f0469c0029490c00b908e949b9c8010034281040b9'
        '6a008052c1fdfff0219c3491e2fdffb042d02c912b008052ea1b00b960008052'
        'eb1300b9e80b00b9e90300b93c3a0094',
        '086c8a520d00088b281040b9481000b9a92d42b9a83142b910806bf9ec031faa'
        'ef031faa700000b40cbe41a9effd41d30ea050b9df010071ad0000548c0000b4'
        'd109cc9a3f02096b29c2891ace0dc91ace7dae0a9f010eebc3818c1a11a450b9'
        '310ec81a317eb10aff0111eb24828f1a302841290b0ec91a4a0dc81a10844bb9'
        'b13d40290e0ed11a05884bb9ac0ccf1aa68d41b9df04007121020054a69141b9'
        'df00106bd0c0901a100ed11ab19541b93f02056b31c2851a2f0ecf1a7f010e6b'
        '6ec18e1adf01106bceb1901a5f010c6b4cc18c1a9f010f6b8cb18f1aad1140b9'
        'ce0dcd1a8f0dcd1ac77d0d1bec7d0d1b2f0040b9ef0dc91a6b01074b7f010071'
        '6ba58b1aeb058b0b6f00074b7f010f6b65b18f1a2f0440b9ef0dc81a4a010c4b'
        '5f0100714aa58a1aea058a0b8f000c4b5f010f6b46b18f1aff00036b8d000054'
        '6e0ccd1ac77d0d1be5031f2a9f01046b8d0000548f0ccd1aec7d0d1be6031f2a'
        'a57ca50ac67ca60a4518002947300129',
    ),
    (
        0x4fa58,
        'f4cf02a9e90b00b9c1fdffd0219c3491e80300b9ea1300b9c2fdffd042743891'
        'c3fdfff063f8099160008052e403172ae503182af61300f9fa1b00b973370094',
        '0607f837e706f8371f010071ad0600543f0100716d060054ff0200712d060054'
        '1f030071ed050054ca00082ba60500545f01176b6c0500541f2003d51f2003d5',
    ),
)

LEGACY_AF_ASSIST_PATCHES = (
    (
        0x4ee04,
        '086c8a520d00088b281040b9481000b9a92d42b9282841290b0dc91aa83142b9'
        '4a0dc81a10844bb9b13d40290e0ed11a03884bb96c0ccf1aa48d41b99f040071'
        '81020054a49141b99f00106b90c0901a100ed11ab19541b93f02036b31c2831a'
        '2f0ecf1a7f010e6b6ec18e1adf01106bad1140b9ceb1901ace0dcd1a5f010c6b'
        '4cc18c1a9f010f6b8cb18f1a03000014ad1140b9ce0dcd1a8f0dcd1ac77d0d1b'
        'edb10d1b0ea050b9ce0dc91a2f0040b9ef0dc91a09a450b910806bf9310dc81a'
        '89010d4b6b01074b7f0100710cb641a94a01094b6ba58b1a5f0100714aa58a1a'
        '9fc12eebadfd41d3eb058b0bc3818c1abfc131eb6b7dab0a6c00074b24828d1a'
        '7f010c6b65b18c1a450000b92b0440b9680dc81a08058a0b087da80a8a00094b'
        '1f010a6b06b18a1a637ca30a847ca40a086e8a520d6868b8ff00036b8d000054'
        '6e0ccd1ac77d0d1be5031f2a3f01046b8d0000548f0ccd1ae97d0d1be6031f2a'
        'a57ca50ac67ca60a4518002947240129',
        AF_ASSIST_PATCHES[0][2],
    ),
    (
        0x4fa58,
        AF_ASSIST_PATCHES[1][2],
        AF_ASSIST_PATCHES[1][2],
    ),
)


def clamp_dual_pd_block_bounds(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest == STOCK_SHA256:
        patches = AF_ASSIST_PATCHES
    elif digest == LEGACY_FIXED_SHA256:
        patches = LEGACY_AF_ASSIST_PATCHES
    else:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, '
            f'expected {STOCK_SHA256} or {LEGACY_FIXED_SHA256}'
        )
    for offset, old_hex, new_hex in patches:
        before = bytes.fromhex(old_hex)
        after = bytes.fromhex(new_hex)
        if len(before) != len(after):
            raise ValueError(f'{path.name}: length mismatch at 0x{offset:x}')
        if bytes(data[offset:offset + len(before)]) != before:
            raise ValueError(f'{path.name}: bytes at 0x{offset:x} differ from expected')
        data[offset:offset + len(after)] = after
    digest = hashlib.sha256(data).hexdigest()
    if digest != FIXED_SHA256:
        raise ValueError(f'{path.name}: patched sha256 {digest} != {FIXED_SHA256}')
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=f'.{path.name}.', delete=False) as tmp:
            tmp_path = Path(tmp.name)
            tmp.write(data)
            tmp.flush()
            os.fsync(tmp.fileno())
        shutil.copymode(path, tmp_path)
        os.replace(tmp_path, path)
        tmp_path = None
    finally:
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink()


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(f'usage: {sys.argv[0]} <lib3a.af.assist.so>')
    clamp_dual_pd_block_bounds(sys.argv[1])
