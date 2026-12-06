# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
from pathlib import Path

STOCK_SHA256 = 'e0b3edbd5e62b2061f736e7bec70b71a48bfb96c7d094b3d4e0a64ae9812264d'
FIXED_SHA256 = '4041ff7b9b45c50fc12edd7324fbbc99e5b0e97654188d6bdd232f90840892c2'

PD_BUF_TYPE_PATCH = (
    (0x17904, 'a8000054', '05000014'),
)


def enable_imx766_sub_pdaf_buf(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest != STOCK_SHA256:
        raise ValueError(f'{path.name}: unexpected sha256 {digest}, expected {STOCK_SHA256}')
    for offset, old, new in PD_BUF_TYPE_PATCH:
        before, after = bytes.fromhex(old), bytes.fromhex(new)
        if data[offset:offset + len(before)] != before:
            raise ValueError(f'{path.name}: bytes at 0x{offset:x} differ from stock')
        data[offset:offset + len(after)] = after
    digest = hashlib.sha256(data).hexdigest()
    if digest != FIXED_SHA256:
        raise ValueError(f'{path.name}: patched sha256 {digest} != {FIXED_SHA256}')
    path.write_bytes(data)
