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

DONOR_SHA256 = '8ef946fc80eb1220baee94fb97d4b7e498c5461f07376d96906eb575674e5aa1'
FIXED_SHA256 = '2d5980a2c0caec71252d360db738d5c79f8172e583d4976e00edd3e6580cbc59'

T311_RELEASE_PATCHES = (
    (0x43ca0, '28010039', '1f2003d5'),
    (0x66d60, '6a000035', '1f2003d5'),
)


def disable_t311_expired_release_call(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest != DONOR_SHA256:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, expected {DONOR_SHA256} or {FIXED_SHA256}'
        )
    for offset, old, new in T311_RELEASE_PATCHES:
        before, after = bytes.fromhex(old), bytes.fromhex(new)
        if data[offset:offset + len(before)] != before:
            raise ValueError(f'{path.name}: bytes at 0x{offset:x} differ from expected image')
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
        raise SystemExit(f'usage: {sys.argv[0]} <volte_ua>')
    disable_t311_expired_release_call(sys.argv[1])
