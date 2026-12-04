#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
from pathlib import Path

STOCK_SHA256 = '181fdaac01a2fc61f419978defd8ed9a065120d51507cee8b0633c01edce8db5'
FIXED_SHA256 = 'af38e797766fa1f8a360e78e051ab4ab3358881827727c125c9d40103bb371ea'

PATCHES = (
    (0x60f34, bytes.fromhex('88130034'), bytes.fromhex('9c000014')),
)


def fix_4cell_video_aspect_selection(file_path: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == FIXED_SHA256:
        return
    if digest != STOCK_SHA256:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, expected {STOCK_SHA256}'
        )
    for offset, expected, replacement in PATCHES:
        actual = bytes(data[offset:offset + len(expected)])
        if actual != expected:
            raise ValueError(
                f'{path.name}: mismatch at 0x{offset:x}: {actual.hex()} != {expected.hex()}'
            )
        data[offset:offset + len(replacement)] = replacement
    digest = hashlib.sha256(data).hexdigest()
    if digest != FIXED_SHA256:
        raise ValueError(f'{path.name}: patched sha256 {digest} != {FIXED_SHA256}')
    path.write_bytes(data)
