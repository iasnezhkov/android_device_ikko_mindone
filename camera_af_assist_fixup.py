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
FIXED_SHA256 = '3a22574727c54bb14319492398bd93b46f1b24e9fa938f7aec4dd35af1b8c081'

AF_ASSIST_PATCHES = (
    (
        0x4ef2c,
        '087002f0469c0029490c00b908e949b9c8010034281040b96a008052c1fdfff0'
        '219c3491e2fdffb042d02c912b008052ea1b00b960008052eb1300b9e80b00b9'
        'e90300b93c3a0094',
        '637ca30a847ca40a086e8a520d6868b8ff00036b8d0000546e0ccd1ac77d0d1b'
        'e5031f2a3f01046b8d0000548f0ccd1ae97d0d1be6031f2aa57ca50ac67ca60a'
        '4518002947240129',
    ),
    (
        0x4fa58,
        'f4cf02a9e90b00b9c1fdffd0219c3491e80300b9ea1300b9c2fdffd042743891'
        'c3fdfff063f8099160008052e403172ae503182af61300f9fa1b00b973370094',
        '0607f837e706f8371f010071ad0600543f0100716d060054ff0200712d060054'
        '1f030071ed050054ca00082ba60500545f01176b6c0500541f2003d51f2003d5',
    ),
)


def clamp_dual_pd_block_bounds(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest != STOCK_SHA256:
        raise ValueError(f'{path.name}: unexpected sha256 {digest}, expected {STOCK_SHA256}')
    for offset, old_hex, new_hex in AF_ASSIST_PATCHES:
        before = bytes.fromhex(old_hex)
        after = bytes.fromhex(new_hex)
        if len(before) != len(after):
            raise ValueError(f'{path.name}: length mismatch at 0x{offset:x}')
        if bytes(data[offset:offset + len(before)]) != before:
            raise ValueError(f'{path.name}: bytes at 0x{offset:x} differ from stock')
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
