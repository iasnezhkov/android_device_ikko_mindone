# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
from pathlib import Path

PRE_SHA256 = 'f3e16dd7a19598bffc8e7d8d134fa9782a054cac714c01b66dceb9b1fd7019d4'
PREV_1600_SHA256 = 'c316b8f9ad22f722de1f2c29d3ce676c9ef4076d61402c072ed14c13f6a840a8'
FIXED_SHA256 = '6bed5d5589e8085c7e83027e5ea0790e0928b52110d6a8b297f5c19d3502b363'

THRESHOLD_4CELL_PATCH = (
    (0x4155c, ('09198052', '09c88052'), '09648052'),
    (0x41694, ('07198052', '07c88052'), '07648052'),
    (0x416d8, ('0a198052', '0ac88052'), '0a648052'),
)


def raise_4cell_iso_threshold(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest not in (PRE_SHA256, PREV_1600_SHA256):
        raise ValueError(f'{path.name}: unexpected sha256 {digest}, expected {PRE_SHA256}')
    for offset, olds, new in THRESHOLD_4CELL_PATCH:
        allowed = tuple(bytes.fromhex(item) for item in olds)
        after = bytes.fromhex(new)
        if bytes(data[offset:offset + len(after)]) not in allowed:
            raise ValueError(f'{path.name}: bytes at 0x{offset:x} differ from expected')
        data[offset:offset + len(after)] = after
    digest = hashlib.sha256(data).hexdigest()
    if digest != FIXED_SHA256:
        raise ValueError(f'{path.name}: patched sha256 {digest} != {FIXED_SHA256}')
    path.write_bytes(data)
