#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
from __future__ import annotations

import hashlib
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path

VCODEC_UTILITY_DONOR_SHA256 = '68f8e49834213ba5d6c24ba10f5e335165cb63abdf71a92234e0c0090e914c12'
VCODEC_UTILITY_FIXED_SHA256 = '8856ecd0670dd69d1a0c53335d651deea31d275f7aaba7ee5c69c5398b2b6af1'

VPUD_VCODEC_DONOR_SHA256 = '6c69bb0c2401259c75e103a6bb9bc1d171a5fbb9cfb47b13958e5d84c872b1f9'
VPUD_VCODEC_FIXED_SHA256 = 'c046196ccd5ae14a92b572f1fa358d324cdddd006d819c89adedc9126645856f'


def strip_elf64_needed_bytes(data: bytearray, target: str) -> bool:
    if len(data) < 64 or data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
        raise ValueError('expected 64-bit little-endian ELF')
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    sections = []
    for index in range(shnum):
        offset = shoff + index * shentsize
        if offset + 64 > len(data):
            raise ValueError('truncated section header table')
        _, sh_type, _, _, sh_offset, sh_size, sh_link = struct.unpack_from('<IIQQQQI', data, offset)
        sections.append((sh_type, sh_offset, sh_size, sh_link))
    dyn_sections = [s for s in sections if s[0] == 6]
    if len(dyn_sections) != 1:
        raise ValueError(f'expected one SHT_DYNAMIC section, found {len(dyn_sections)}')
    _, dyn_off, dyn_size, str_idx = dyn_sections[0]
    if str_idx >= len(sections):
        raise ValueError('invalid SHT_DYNAMIC sh_link index')
    str_off = sections[str_idx][1]
    entries = []
    for pos in range(dyn_off, dyn_off + dyn_size, 16):
        tag, val = struct.unpack_from('<qQ', data, pos)
        if tag == 0:
            break
        entries.append((tag, val))
    kept = []
    removed = 0
    for tag, val in entries:
        if tag == 1:
            end = data.index(b'\0', str_off + val)
            name = data[str_off + val:end].decode('utf-8')
            if name == target:
                removed += 1
                continue
        kept.append((tag, val))
    if removed == 0:
        return False
    total_slots = dyn_size // 16
    for idx in range(total_slots):
        pos = dyn_off + idx * 16
        if idx < len(kept):
            struct.pack_into('<qQ', data, pos, kept[idx][0], kept[idx][1])
        else:
            struct.pack_into('<qQ', data, pos, 0, 0)
    return True


def _apply_checked_strip(file_path: str, target: str, donor_sha256: str, fixed_sha256: str) -> None:
    path = Path(file_path)
    data = bytearray(path.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if digest == fixed_sha256:
        return
    if digest != donor_sha256:
        raise ValueError(
            f'{path.name}: unexpected sha256 {digest}, expected {donor_sha256} or {fixed_sha256}'
        )
    if not strip_elf64_needed_bytes(data, target):
        raise ValueError(f'{path.name}: expected DT_NEEDED {target} not found')
    out_digest = hashlib.sha256(data).hexdigest()
    if out_digest != fixed_sha256:
        raise ValueError(f'{path.name}: patched sha256 {out_digest} != {fixed_sha256}')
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


def remove_vcodec_utility_bwc_needed(file_path: str) -> None:
    _apply_checked_strip(
        file_path,
        'libbwc.so',
        VCODEC_UTILITY_DONOR_SHA256,
        VCODEC_UTILITY_FIXED_SHA256,
    )


def remove_vpud_ion_mtk_needed(file_path: str) -> None:
    _apply_checked_strip(
        file_path,
        'libion_mtk.so',
        VPUD_VCODEC_DONOR_SHA256,
        VPUD_VCODEC_FIXED_SHA256,
    )


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] not in ('utility', 'vpud'):
        raise SystemExit(f'usage: {sys.argv[0]} <utility|vpud> <so_path>')
    if sys.argv[1] == 'utility':
        remove_vcodec_utility_bwc_needed(sys.argv[2])
    else:
        remove_vpud_ion_mtk_needed(sys.argv[2])
