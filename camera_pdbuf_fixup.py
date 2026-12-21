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

STOCK_SHA256 = 'e0b3edbd5e62b2061f736e7bec70b71a48bfb96c7d094b3d4e0a64ae9812264d'
LEGACY_FIXED_SHA256 = '4041ff7b9b45c50fc12edd7324fbbc99e5b0e97654188d6bdd232f90840892c2'
FIXED_SHA256 = 'ae6611c0401e943c132ad0030f0460c08c1ad2e20cd57653e24c5ed8add0b93c'

PD_BUF_TYPE_PATCH = (
    (0x17904, 'a8000054', '05000014'),
    (0xd168, '1f150071', '1f190071'),
)

LEGACY_PD_BUF_TYPE_PATCH = (
    (0x17904, '05000014', '05000014'),
    (0xd168, '1f150071', '1f190071'),
)


def enable_imx766_sub_pdaf_buf(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest == STOCK_SHA256:
        patches = PD_BUF_TYPE_PATCH
    elif digest == LEGACY_FIXED_SHA256:
        patches = LEGACY_PD_BUF_TYPE_PATCH
    else:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, '
            f'expected {STOCK_SHA256} or {LEGACY_FIXED_SHA256}'
        )
    for offset, old, new in patches:
        before, after = bytes.fromhex(old), bytes.fromhex(new)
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
        raise SystemExit(f'usage: {sys.argv[0]} <libcamera.custom.pd_buf_mgr.so>')
    enable_imx766_sub_pdaf_buf(sys.argv[1])
