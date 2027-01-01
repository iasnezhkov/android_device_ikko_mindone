#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
import ast
import hashlib
import os
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ALLOWED_FLAG_VALUES = {
    'MINDONE_OPEN_HWC': ('true', 'false'),
    'MINDONE_OPEN_GRALLOC': ('vendor', 'minigbm'),
    'MINDONE_OPEN_GPU': ('mali_ddk', 'panfrost'),
    'MINDONE_OPEN_GPU_VULKAN': ('none', 'panvk'),
    'MINDONE_OPEN_CAMERA': ('vendor', 'open'),
    'MINDONE_OPEN_MDP_DIRECT': ('true', 'false'),
    'MINDONE_OPEN_FINGERPRINT': ('true', 'false'),
    'MINDONE_OPEN_TEE_REE': ('true', 'false'),
    'MINDONE_OPEN_GNSS_DIRECT': ('true', 'false'),
    'MINDONE_OPEN_CONNSYS_WMT': ('true', 'false'),
    'MINDONE_OPEN_BT_VENDOR': ('true', 'false'),
    'MINDONE_OPEN_MODEM_PLUMBING': ('true', 'false'),
    'MINDONE_OPEN_MODEM_BOOT': ('true', 'false'),
    'MINDONE_OPEN_RADIO': ('true', 'false'),
    'MINDONE_OPEN_VOWIFI': ('true', 'false'),
    'MINDONE_OPEN_SENSORS_RUST': ('true', 'false'),
    'MINDONE_OPEN_FUELGAUGE': ('true', 'false'),
    'MINDONE_OPEN_VIDEO_SHIMS': ('true', 'false'),
    'MINDONE_OPEN_VCU': ('true', 'false'),
    'MINDONE_OPEN_SPEECH_PARSER': ('true', 'false'),
}

ACTIVE_FLAG_VALUES = {
    'MINDONE_OPEN_HWC': 'true',
    'MINDONE_OPEN_GRALLOC': 'minigbm',
    'MINDONE_OPEN_GPU': 'panfrost',
    'MINDONE_OPEN_CAMERA': 'open',
    'MINDONE_OPEN_MDP_DIRECT': 'true',
    'MINDONE_OPEN_FINGERPRINT': 'true',
    'MINDONE_OPEN_TEE_REE': 'true',
    'MINDONE_OPEN_GNSS_DIRECT': 'true',
    'MINDONE_OPEN_CONNSYS_WMT': 'true',
    'MINDONE_OPEN_BT_VENDOR': 'true',
    'MINDONE_OPEN_MODEM_PLUMBING': 'true',
    'MINDONE_OPEN_MODEM_BOOT': 'true',
    'MINDONE_OPEN_RADIO': 'true',
    'MINDONE_OPEN_VOWIFI': 'true',
    'MINDONE_OPEN_FUELGAUGE': 'true',
    'MINDONE_OPEN_VIDEO_SHIMS': 'true',
    'MINDONE_OPEN_VCU': 'true',
    'MINDONE_OPEN_SPEECH_PARSER': 'true',
}

ALWAYS_DROPPED_STOCK_PATHS = frozenset({
    'vendor/etc/media_codecs_performance.xml',
    'vendor/firmware/WMT_SOC.cfg',
    'vendor/firmware/aw862xx_haptic.bin',
    'vendor/firmware/aw87xxx_acf.bin',
})

ELF_FIXUP_PIN_NAMES = {
    'donor-lenovo-tb351fu/video/vendor/lib64/mt6789/libvcodec_utility_v3a.so': (
        'VCODEC_UTILITY_DONOR_SHA256',
        'VCODEC_UTILITY_FIXED_SHA256',
    ),
    'donor-lenovo-tb351fu/video/vendor/lib64/mt6789/libvpudv3a_vcodec.so': (
        'VPUD_VCODEC_DONOR_SHA256',
        'VPUD_VCODEC_FIXED_SHA256',
    ),
}

COPY_OUT_PREFIXES = (
    ('$(TARGET_COPY_OUT_VENDOR)/', 'vendor/'),
    ('$(TARGET_COPY_OUT_SYSTEM_EXT)/', 'system_ext/'),
    ('$(TARGET_COPY_OUT_SYSTEM)/', 'system/'),
    ('$(TARGET_COPY_OUT_PRODUCT)/', 'product/'),
    ('$(TARGET_COPY_OUT_ODM)/', 'odm/'),
)


def parse_flags(raw: str) -> dict[str, str]:
    if '\n' in raw or '\r' in raw:
        raise ValueError('open_hal_flags must not contain newlines')
    flags: dict[str, str] = {}
    for token in raw.split():
        if '=' not in token:
            raise ValueError(f'invalid open_hal_flags token (expected KEY=VALUE): {token!r}')
        key, value = token.split('=', 1)
        if key not in ALLOWED_FLAG_VALUES:
            raise ValueError(f'disallowed open_hal_flags key: {key!r}')
        if value not in ALLOWED_FLAG_VALUES[key]:
            allowed = ', '.join(ALLOWED_FLAG_VALUES[key])
            raise ValueError(f'disallowed value for {key}: {value!r} (allowed: {allowed})')
        if key in flags:
            raise ValueError(f'duplicate open_hal_flags key: {key!r}')
        flags[key] = value
    if flags.get('MINDONE_OPEN_GPU_VULKAN') == 'panvk' and flags.get('MINDONE_OPEN_GPU') != 'panfrost':
        raise ValueError('MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost')
    return flags


def _extract_env_get_key(node: ast.AST) -> str | None:
    cur = node
    while isinstance(cur, ast.Call) and isinstance(cur.func, ast.Attribute) and cur.func.attr in ('strip', 'lower', 'upper'):
        cur = cur.func.value
    if not isinstance(cur, ast.Call):
        return None
    if isinstance(cur.func, ast.Name) and cur.func.id == '_env_flag' and len(cur.args) == 1:
        arg = cur.args[0]
        if isinstance(arg, ast.Constant) and isinstance(arg.value, str):
            return arg.value
        return None
    if (
        isinstance(cur.func, ast.Attribute)
        and cur.func.attr == 'get'
        and isinstance(cur.func.value, ast.Attribute)
        and cur.func.value.attr == 'environ'
        and isinstance(cur.func.value.value, ast.Name)
        and cur.func.value.value.id == 'os'
        and len(cur.args) >= 1
        and isinstance(cur.args[0], ast.Constant)
        and isinstance(cur.args[0].value, str)
    ):
        return cur.args[0].value
    return None


def _eval_bool_expr(node: ast.AST, env_bools: dict[str, bool], flags: dict[str, str]) -> bool | None:
    if isinstance(node, ast.Name):
        return env_bools.get(node.id)
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.Not):
        inner = _eval_bool_expr(node.operand, env_bools, flags)
        return None if inner is None else (not inner)
    if isinstance(node, ast.BoolOp):
        vals = [_eval_bool_expr(v, env_bools, flags) for v in node.values]
        if isinstance(node.op, ast.And):
            if any(v is False for v in vals):
                return False
            if any(v is None for v in vals):
                return None
            return True
        if isinstance(node.op, ast.Or):
            if any(v is True for v in vals):
                return True
            if any(v is None for v in vals):
                return None
            return False
    if isinstance(node, ast.Compare) and len(node.ops) == 1 and len(node.comparators) == 1:
        env_key = _extract_env_get_key(node.left)
        comp = node.comparators[0]
        if env_key in ALLOWED_FLAG_VALUES and isinstance(comp, ast.Constant) and isinstance(comp.value, str):
            cur_val = flags.get(env_key, '').strip().lower()
            target_val = comp.value.strip().lower()
            if isinstance(node.ops[0], ast.Eq):
                return cur_val == target_val
            if isinstance(node.ops[0], ast.NotEq):
                return cur_val != target_val
    return None


def _resolve_path_arg(arg: ast.AST, path_sets: dict[str, set[str]]) -> set[str]:
    if isinstance(arg, ast.Name) and arg.id in path_sets:
        return set(path_sets[arg.id])
    val = ast.literal_eval(arg)
    if isinstance(val, str):
        return {val.lstrip('/')}
    if isinstance(val, (set, list, tuple)) and all(isinstance(item, str) for item in val):
        return {item.lstrip('/') for item in val}
    raise ValueError(f'unsupported path expression in extract-files.py: {ast.dump(arg)}')


def compute_drops(extract_files_path: Path, flags: dict[str, str]) -> tuple[set[str], set[str], dict[str, str], tuple[str, ...]]:
    source = extract_files_path.read_text(encoding='utf-8')
    tree = ast.parse(source, filename=str(extract_files_path))

    path_sets: dict[str, set[str]] = {}
    env_bools: dict[str, bool] = {}

    for key, active_val in ACTIVE_FLAG_VALUES.items():
        stem = key[len('MINDONE_'):].lower()
        env_bools[stem] = flags.get(key) == active_val

    for node in tree.body:
        if not isinstance(node, ast.Assign) or len(node.targets) != 1 or not isinstance(node.targets[0], ast.Name):
            continue
        name = node.targets[0].id
        if re.fullmatch(r'OPEN_[A-Z0-9_]+_DROPPED_(STOCK|DONOR)_PATHS', name):
            val = ast.literal_eval(node.value)
            if not isinstance(val, (set, list, tuple)) or not all(isinstance(item, str) for item in val):
                raise ValueError(f'{name} must be a literal set/list/tuple of strings')
            path_sets[name] = {item.lstrip('/') for item in val}
        elif isinstance(node.value, ast.Call):
            env_key = _extract_env_get_key(node.value)
            if env_key in ALLOWED_FLAG_VALUES:
                env_bools[name] = flags.get(env_key) == 'true'
        elif isinstance(node.value, ast.Compare):
            res = _eval_bool_expr(node.value, env_bools, flags)
            if res is not None:
                env_bools[name] = res

    stock_drops: set[str] = set()
    donor_drops: set[str] = set()

    for node in tree.body:
        if not isinstance(node, ast.If):
            continue
        cond = _eval_bool_expr(node.test, env_bools, flags)
        if cond is not True:
            continue
        for stmt in node.body:
            if not isinstance(stmt, ast.Expr) or not isinstance(stmt.value, ast.Call):
                continue
            call = stmt.value
            if not isinstance(call.func, ast.Attribute) or not isinstance(call.func.value, ast.Name):
                continue
            target = call.func.value.id
            method = call.func.attr
            if target not in ('open_stock_drops', 'open_donor_drops') or method not in ('add', 'update'):
                continue
            if len(call.args) != 1:
                continue
            paths = _resolve_path_arg(call.args[0], path_sets)
            if target == 'open_stock_drops':
                stock_drops.update(paths)
            else:
                donor_drops.update(paths)

    for key, active_val in ACTIVE_FLAG_VALUES.items():
        if flags.get(key) != active_val:
            continue
        stem = key[len('MINDONE_OPEN_'):]
        stock_drops.update(path_sets.get(f'OPEN_{stem}_DROPPED_STOCK_PATHS', set()))
        donor_drops.update(path_sets.get(f'OPEN_{stem}_DROPPED_DONOR_PATHS', set()))

    lib_rewrites: dict[str, str] = {}
    extra_namespace_imports: list[str] = []
    if flags.get('MINDONE_OPEN_CONNSYS_WMT') == 'true':
        lib_rewrites['libconnfem'] = 'libconnfem_open'
        extra_namespace_imports.append('device/ikko/mindone/connsys-wmt')
    if flags.get('MINDONE_OPEN_TEE_REE') == 'true':
        lib_rewrites['libteec'] = 'libteec_open'
        extra_namespace_imports.append('device/ikko/mindone/trustkernel-ree')
    if flags.get('MINDONE_OPEN_VIDEO_SHIMS') == 'true':
        lib_rewrites['libion_mtk'] = 'libion_mtk_open'
        extra_namespace_imports.append('device/ikko/mindone/ion-open')
    return stock_drops, donor_drops, lib_rewrites, tuple(extra_namespace_imports)


def _compute_extra_patches(flags: dict[str, str]) -> tuple[dict[str, set[str]], dict[str, set[str]]]:
    bp_lib_removals: dict[str, set[str]] = {}
    elf_needed_removals: dict[str, set[str]] = {}
    if flags.get('MINDONE_OPEN_VIDEO_SHIMS') == 'true' and flags.get('MINDONE_OPEN_VCU') != 'true':
        bp_lib_removals['libvcodec_utility_v3a'] = {'libbwc'}
        bp_lib_removals['libvpudv3a_vcodec'] = {'libion_mtk'}
        elf_needed_removals['donor-lenovo-tb351fu/video/vendor/lib64/mt6789/libvcodec_utility_v3a.so'] = {
            'libbwc.so',
        }
        elf_needed_removals['donor-lenovo-tb351fu/video/vendor/lib64/mt6789/libvpudv3a_vcodec.so'] = {
            'libion_mtk.so',
        }
    return bp_lib_removals, elf_needed_removals


def _load_elf_fixup_pins(extract_files_path: Path) -> dict[str, tuple[str, str]]:
    fixup_path = extract_files_path.parent / 'vcodec_needed_fixup.py'
    if not fixup_path.is_file():
        raise ValueError(f'missing vcodec_needed_fixup.py next to {extract_files_path}')
    tree = ast.parse(fixup_path.read_text(encoding='utf-8'), filename=str(fixup_path))
    consts: dict[str, str] = {}
    for node in tree.body:
        if (
            isinstance(node, ast.Assign)
            and len(node.targets) == 1
            and isinstance(node.targets[0], ast.Name)
            and isinstance(node.value, ast.Constant)
            and isinstance(node.value.value, str)
        ):
            consts[node.targets[0].id] = node.value.value
    pins: dict[str, tuple[str, str]] = {}
    for rel_path, (donor_const, fixed_const) in ELF_FIXUP_PIN_NAMES.items():
        donor_sha = consts.get(donor_const, '')
        fixed_sha = consts.get(fixed_const, '')
        if not re.fullmatch(r'[0-9a-f]{64}', donor_sha) or not re.fullmatch(r'[0-9a-f]{64}', fixed_sha):
            raise ValueError(
                f'invalid or missing SHA-256 constants ({donor_const}, {fixed_const}) in {fixup_path}'
            )
        pins[rel_path] = (donor_sha, fixed_sha)
    return pins


def _strip_elf64_needed(elf_path: Path, lib_names: set[str]) -> int:
    raw = elf_path.read_bytes()
    if len(raw) < 64 or raw[:4] != b'\x7fELF':
        raise ValueError(f'expected ELF64 file for {elf_path}')
    if raw[4] != 2 or raw[5] != 1:
        raise ValueError(f'unsupported ELF class/endianness for {elf_path}')
    data = bytearray(raw)
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    sections = []
    for index in range(shnum):
        offset = shoff + index * shentsize
        if offset + 64 > len(data):
            raise ValueError(f'truncated section table in {elf_path}')
        _, sh_type, _, _, sh_offset, sh_size, sh_link = struct.unpack_from('<IIQQQQI', data, offset)
        sections.append((sh_type, sh_offset, sh_size, sh_link))
    dyn_sections = [s for s in sections if s[0] == 6]
    if len(dyn_sections) != 1:
        raise ValueError(f'expected one SHT_DYNAMIC section in {elf_path}, found {len(dyn_sections)}')
    _, dyn_off, dyn_size, str_idx = dyn_sections[0]
    if str_idx >= len(sections):
        raise ValueError(f'invalid SHT_DYNAMIC sh_link in {elf_path}')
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
            name_start = str_off + val
            if name_start >= len(data):
                raise ValueError(f'invalid DT_NEEDED string offset in {elf_path}')
            end = data.index(b'\0', name_start)
            name = data[name_start:end].decode('utf-8')
            if name in lib_names:
                removed += 1
                continue
        kept.append((tag, val))
    if removed == 0:
        return 0
    total_slots = dyn_size // 16
    for idx in range(total_slots):
        pos = dyn_off + idx * 16
        if idx < len(kept):
            struct.pack_into('<qQ', data, pos, kept[idx][0], kept[idx][1])
        else:
            struct.pack_into('<qQ', data, pos, 0, 0)
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(dir=elf_path.parent, prefix=f'.{elf_path.name}.', delete=False) as tmp:
            tmp_path = Path(tmp.name)
            tmp.write(data)
            tmp.flush()
            os.fsync(tmp.fileno())
        shutil.copymode(elf_path, tmp_path)
        os.replace(tmp_path, elf_path)
        tmp_path = None
    finally:
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink()
    return removed


def _apply_elf_needed_fixups(
    vendor_dir: Path,
    extract_files_path: Path,
    elf_needed_removals: dict[str, set[str]],
) -> int:
    if not elf_needed_removals:
        return 0
    elf_pins = _load_elf_fixup_pins(extract_files_path)
    patched = 0
    for rel_path, lib_names in sorted(elf_needed_removals.items()):
        target = vendor_dir / rel_path
        if not target.is_file():
            raise ValueError(f'expected ELF fixup target missing: {rel_path}')
        if rel_path not in elf_pins:
            raise ValueError(f'missing SHA-256 pin for ELF fixup target: {rel_path}')
        donor_sha256, fixed_sha256 = elf_pins[rel_path]
        digest = hashlib.sha256(target.read_bytes()).hexdigest()
        if digest == fixed_sha256:
            continue
        if digest != donor_sha256:
            raise ValueError(
                f'{rel_path}: unexpected sha256 {digest}, expected {donor_sha256} or {fixed_sha256}'
            )
        removed = _strip_elf64_needed(target, lib_names)
        if removed == 0:
            raise ValueError(f'no DT_NEEDED {sorted(lib_names)} found in {rel_path}')
        out_digest = hashlib.sha256(target.read_bytes()).hexdigest()
        if out_digest != fixed_sha256:
            raise ValueError(f'{rel_path}: patched sha256 {out_digest} != {fixed_sha256}')
        patched += removed
    return patched


def remove_vendor_files(vendor_dir: Path, stock_drops: set[str], donor_drops: set[str]) -> list[str]:
    removed: list[str] = []
    prop_root = vendor_dir / 'proprietary'
    for rel in sorted(stock_drops):
        target = prop_root / rel
        if target.is_file() or target.is_symlink():
            target.unlink()
            removed.append(str(target.relative_to(vendor_dir)))

    donor_roots: list[Path] = []
    for donor_dir in sorted(vendor_dir.glob('donor-*')):
        if not donor_dir.is_dir():
            continue
        donor_roots.append(donor_dir)
        for group_dir in sorted(donor_dir.iterdir()):
            if group_dir.is_dir():
                donor_roots.append(group_dir)

    for rel in sorted(donor_drops):
        for root in donor_roots:
            target = root / rel
            if target.is_file() or target.is_symlink():
                target.unlink()
                removed.append(str(target.relative_to(vendor_dir)))

    return removed


def _parse_bp_top_level(text: str) -> list[tuple[str, str, int, int]]:
    blocks: list[tuple[str, str, int, int]] = []
    n = len(text)
    i = 0
    while i < n:
        ch = text[i]
        if ch.isspace():
            i += 1
            continue
        if text.startswith('//', i):
            nl = text.find('\n', i)
            i = n if nl == -1 else nl + 1
            continue
        if text.startswith('/*', i):
            end = text.find('*/', i + 2)
            if end == -1:
                raise ValueError('Android.bp syntax error: unclosed block comment')
            i = end + 2
            continue
        if ch == '}':
            raise ValueError(f'Android.bp syntax error: unexpected closing brace at offset {i}')
        m = re.match(r'([A-Za-z_][A-Za-z0-9_]*)\s*\{', text[i:])
        if not m:
            snippet = text[i:i + 40].splitlines()[0]
            raise ValueError(f'Android.bp syntax error near offset {i}: {snippet!r}')
        kind = m.group(1)
        start = i
        j = i + m.end() - 1
        depth = 0
        in_str = False
        esc = False
        while j < n:
            c = text[j]
            if in_str:
                if esc:
                    esc = False
                elif c == '\\':
                    esc = True
                elif c == '"':
                    in_str = False
                j += 1
                continue
            if text.startswith('//', j):
                nl = text.find('\n', j)
                j = n if nl == -1 else nl + 1
                continue
            if text.startswith('/*', j):
                end = text.find('*/', j + 2)
                if end == -1:
                    raise ValueError('Android.bp syntax error: unclosed block comment inside module')
                j = end + 2
                continue
            if c == '"':
                in_str = True
            elif c == '{':
                depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    blocks.append((kind, text[start:j + 1], start, j + 1))
                    i = j + 1
                    break
            j += 1
        else:
            raise ValueError(f'Android.bp syntax error: unclosed module block {kind!r} starting at offset {start}')
    return blocks


def _classify_vendor_rel_path(path: str) -> tuple[str, str] | None:
    clean = path.lstrip('/')
    if clean.startswith('proprietary/'):
        return ('stock', clean[len('proprietary/'):])
    if clean.startswith('donor-'):
        parts = clean.split('/', 2)
        if len(parts) == 3:
            return ('donor', parts[2])
        if len(parts) == 2:
            return ('donor', parts[1])
    return None


def _parse_proprietary_list(list_path: Path) -> tuple[set[str], set[str]]:
    dsts: set[str] = set()
    symlinks: set[str] = set()
    for raw in list_path.read_text(encoding='utf-8').splitlines():
        line = raw.split('#', 1)[0].strip()
        if not line:
            continue
        if line.startswith('-'):
            line = line[1:].strip()
        line = line.split('|', 1)[0].strip()
        parts = line.split(';')
        spec = parts[0].strip()
        extra_args = [a.strip() for a in parts[1:] if a.strip()]
        if ':' in spec:
            _, dst = spec.split(':', 1)
            dst = dst.strip().lstrip('/')
        else:
            dst = spec.lstrip('/')
        if not dst:
            continue
        dsts.add(dst)
        for arg in extra_args:
            if arg.startswith('SYMLINK='):
                for alias in arg[len('SYMLINK='):].split(','):
                    alias = alias.strip().lstrip('/')
                    if not alias:
                        continue
                    if '/' in alias:
                        symlinks.add(alias)
                    else:
                        symlinks.add((Path(dst).parent / alias).as_posix())
    return dsts, symlinks


def _expand_system_aliases(paths: set[str]) -> set[str]:
    expanded = set(paths)
    for path in paths:
        if path.startswith('system/'):
            expanded.add(path[len('system/'):])
    return expanded


def _extract_bp_ref_paths(body: str) -> list[str]:
    ref_paths: list[str] = []
    for field in ('src', 'apk'):
        for m in re.finditer(rf'\b{field}\s*:\s*"([^"]+)"', body):
            ref_paths.append(m.group(1))
    for field in ('srcs', 'jars'):
        for m in re.finditer(rf'\b{field}\s*:\s*\[([^\]]*)\]', body, re.S):
            ref_paths.extend(re.findall(r'"([^"]+)"', m.group(1)))
    return ref_paths


def _extract_symlink_installed_location(body: str) -> str | None:
    loc_m = re.search(r'\binstalled_location\s*:\s*"([^"]+)"', body)
    if not loc_m:
        return None
    loc = loc_m.group(1).lstrip('/')
    if re.search(r'\bsoc_specific\s*:\s*true\b', body):
        prefix = 'vendor/'
    elif re.search(r'\bproduct_specific\s*:\s*true\b', body):
        prefix = 'product/'
    elif re.search(r'\bsystem_ext_specific\s*:\s*true\b', body):
        prefix = 'system_ext/'
    elif re.search(r'\bodm_specific\s*:\s*true\b', body):
        prefix = 'odm/'
    else:
        prefix = 'system/'
    return prefix + loc


def compute_stale_list_drops(vendor_dir: Path, device_dir: Path) -> tuple[set[str], set[str]]:
    stock_list = device_dir / 'proprietary-files.txt'
    if not stock_list.is_file():
        raise ValueError(f'proprietary-files.txt not found in {device_dir}')
    stock_dsts, stock_syms = _parse_proprietary_list(stock_list)
    if not stock_dsts:
        raise ValueError(f'proprietary-files.txt is empty: {stock_list}')

    retired_dsts: set[str] = set()
    for retire_path in sorted(device_dir.glob('proprietary-files-donor-*.retire.txt')):
        ret_dsts, _ = _parse_proprietary_list(retire_path)
        retired_dsts.update(ret_dsts)

    donor_dsts: set[str] = set()
    donor_syms: set[str] = set()
    for donor_path in sorted(device_dir.glob('proprietary-files-donor-*.txt')):
        if donor_path.name.endswith('.retire.txt'):
            continue
        d_dsts, d_syms = _parse_proprietary_list(donor_path)
        donor_dsts.update(d_dsts)
        donor_syms.update(d_syms)

    active_stock = stock_dsts - retired_dsts
    allowed_stock = _expand_system_aliases(active_stock)
    allowed_donor = _expand_system_aliases(donor_dsts)
    allowed_installed = _expand_system_aliases(active_stock | stock_syms | donor_dsts | donor_syms)

    stale_stock: set[str] = set()
    stale_donor: set[str] = set()

    prop_root = vendor_dir / 'proprietary'
    if prop_root.is_dir():
        for path in prop_root.rglob('*'):
            if path.is_file() or path.is_symlink():
                rel = path.relative_to(prop_root).as_posix()
                if rel not in allowed_stock:
                    stale_stock.add(rel)

    for donor_dir in sorted(vendor_dir.glob('donor-*')):
        if not donor_dir.is_dir():
            continue
        for group_dir in sorted(donor_dir.iterdir()):
            if not group_dir.is_dir():
                continue
            for path in group_dir.rglob('*'):
                if path.is_file() or path.is_symlink():
                    rel = path.relative_to(group_dir).as_posix()
                    if rel not in allowed_donor:
                        stale_donor.add(rel)

    bp_path = vendor_dir / 'Android.bp'
    if bp_path.is_file():
        for kind, body, _, _ in _parse_bp_top_level(bp_path.read_text(encoding='utf-8')):
            if kind == 'soong_namespace':
                continue
            for ref in _extract_bp_ref_paths(body):
                classified = _classify_vendor_rel_path(ref)
                if classified is None:
                    continue
                scope, rel = classified
                if scope == 'stock' and rel not in allowed_stock:
                    stale_stock.add(rel)
                elif scope == 'donor' and rel not in allowed_donor:
                    stale_donor.add(rel)
            if kind == 'install_symlink':
                full_loc = _extract_symlink_installed_location(body)
                if full_loc is not None and full_loc not in allowed_installed:
                    stale_donor.add(full_loc)

    for mk_path in [*sorted(vendor_dir.glob('*-vendor.mk')), vendor_dir / 'BoardConfigVendor.mk']:
        if not mk_path.is_file():
            continue
        for raw_line in mk_path.read_text(encoding='utf-8').splitlines():
            if raw_line.lstrip().startswith('#'):
                continue
            for m in re.finditer(r'(?:^|[\s/])proprietary/([^\s:\\]+)', raw_line):
                rel = m.group(1)
                if rel not in allowed_stock:
                    stale_stock.add(rel)
            for m in re.finditer(r'(?:^|[\s/])donor-[^/\s]+/[^/\s]+/([^\s:\\]+)', raw_line):
                rel = m.group(1)
                if rel not in allowed_donor:
                    stale_donor.add(rel)

    return stale_stock, stale_donor


def _bp_block_matches_drop(kind: str, body: str, stock_drops: set[str], donor_drops: set[str]) -> bool:
    if kind == 'soong_namespace':
        return False

    for ref in _extract_bp_ref_paths(body):
        classified = _classify_vendor_rel_path(ref)
        if classified is None:
            continue
        scope, rel = classified
        if scope == 'stock' and rel in stock_drops:
            return True
        if scope == 'donor' and rel in donor_drops:
            return True

    if kind == 'install_symlink':
        all_drops = stock_drops | donor_drops
        full_loc = _extract_symlink_installed_location(body)
        if full_loc is not None and full_loc in all_drops:
            return True
        tgt_m = re.search(r'\bsymlink_target\s*:\s*"([^"]+)"', body)
        if tgt_m and tgt_m.group(1).lstrip('/') in all_drops:
            return True

    return False


def _remove_shared_lib_in_block(body: str, old_lib: str) -> tuple[str, int]:
    count = 0

    def repl(match: re.Match[str]) -> str:
        nonlocal count
        prefix, inner, suffix = match.group(1), match.group(2), match.group(3)
        if '\n' in inner:
            lines = inner.splitlines(keepends=True)
            kept_lines: list[str] = []
            for line in lines:
                if re.fullmatch(rf'\s*"{re.escape(old_lib)}",?\s*', line):
                    count += 1
                    continue
                kept_lines.append(line)
            return prefix + ''.join(kept_lines) + suffix
        items = re.findall(r'"([^"]+)"', inner)
        kept_items = [item for item in items if item != old_lib]
        removed = len(items) - len(kept_items)
        if removed == 0:
            return match.group(0)
        count += removed
        return prefix + ', '.join(f'"{item}"' for item in kept_items) + suffix

    updated_body = re.sub(r'(\bshared_libs\s*:\s*\[)([^\]]*)(\])', repl, body, flags=re.S)
    return updated_body, count


def _rewrite_shared_lib_in_block(body: str, old_lib: str, new_lib: str) -> tuple[str, int]:
    count = 0

    def repl(match: re.Match[str]) -> str:
        nonlocal count
        prefix, inner, suffix = match.group(1), match.group(2), match.group(3)
        pattern = re.compile(rf'"{re.escape(old_lib)}"')
        updated, n = pattern.subn(f'"{new_lib}"', inner)
        count += n
        return prefix + updated + suffix

    updated_body = re.sub(r'(\bshared_libs\s*:\s*\[)([^\]]*)(\])', repl, body, flags=re.S)
    return updated_body, count


def _add_namespace_imports_in_block(body: str, extra_imports: tuple[str, ...]) -> tuple[str, int]:
    if not extra_imports:
        return body, 0
    existing = set(re.findall(r'"([^"]+)"', body))
    missing = [ns for ns in extra_imports if ns not in existing]
    if not missing:
        return body, 0

    m = re.search(r'(\bimports\s*:\s*\[)([^\]]*)(\])', body, flags=re.S)
    if m:
        prefix, inner, suffix = m.group(1), m.group(2), m.group(3)
        indent_m = re.search(r'\n([ \t]+)"[^"]+"', inner)
        item_indent = indent_m.group(1) if indent_m else '        '
        trimmed = inner.rstrip()
        if trimmed and not trimmed.endswith(','):
            trimmed += ','
        add_lines = ''.join(f'\n{item_indent}"{ns}",' for ns in missing)
        tail_m = re.search(r'\n([ \t]*)$', inner)
        close_indent = tail_m.group(1) if tail_m else '    '
        new_inner = f'{trimmed}{add_lines}\n{close_indent}'
        updated = body[:m.start()] + prefix + new_inner + suffix + body[m.end():]
        return updated, len(missing)

    add_lines = '\n'.join(f'        "{ns}",' for ns in missing)
    imports_block = f'\n    imports: [\n{add_lines}\n    ],\n'
    brace_idx = body.find('{')
    end_idx = body.rfind('}')
    if brace_idx == -1 or end_idx <= brace_idx:
        raise ValueError('malformed soong_namespace block in Android.bp')
    inner_body = body[brace_idx + 1:end_idx].strip()
    if inner_body:
        updated = body[:end_idx].rstrip() + imports_block + '}'
    else:
        updated = body[:brace_idx + 1] + imports_block + '}'
    return updated, len(missing)


def _parse_bp_for_prune(text: str, always_drop_trigger: tuple[str, ...] = ()) -> list[tuple[str, str, int, int]]:
    try:
        return _parse_bp_top_level(text)
    except ValueError as exc:
        if always_drop_trigger:
            matched = [p for p in always_drop_trigger if p in text]
            reported = matched if matched else list(always_drop_trigger)
            paths = ', '.join(reported)
            raise ValueError(f'{exc} (triggered by ALWAYS_DROPPED_STOCK_PATHS: {paths})') from exc
        raise


def prune_android_bp(
    bp_path: Path,
    stock_drops: set[str],
    donor_drops: set[str],
    lib_rewrites: dict[str, str],
    extra_namespace_imports: tuple[str, ...] = (),
    bp_lib_removals: dict[str, set[str]] | None = None,
    always_drop_trigger: tuple[str, ...] = (),
) -> tuple[set[str], int, int]:
    if not bp_path.is_file():
        return set(), 0, 0
    removals = bp_lib_removals or {}
    if '*' in removals:
        raise ValueError('wildcard bp_lib_removals are forbidden')
    text = bp_path.read_text(encoding='utf-8')
    blocks = _parse_bp_for_prune(text, always_drop_trigger)

    removed_names: set[str] = set()
    removed_blocks = 0
    rewrite_count = 0
    ns_added = 0
    out_parts: list[str] = []
    cursor = 0

    for kind, body, start, end in blocks:
        between = text[cursor:start]
        if _bp_block_matches_drop(kind, body, stock_drops, donor_drops):
            removed_blocks += 1
            name_m = re.search(r'\bname\s*:\s*"([^"]+)"', body)
            if name_m:
                removed_names.add(name_m.group(1))
            if out_parts and between.strip() == '':
                cursor = end
                continue
            out_parts.append(between)
            cursor = end
            continue
        new_body = body
        if kind == 'soong_namespace' and extra_namespace_imports:
            new_body, added = _add_namespace_imports_in_block(new_body, extra_namespace_imports)
            ns_added += added
        name_m = re.search(r'\bname\s*:\s*"([^"]+)"', new_body)
        mod_name = name_m.group(1) if name_m else ''
        for dead_lib in sorted(removals.get(mod_name, set())):
            new_body, n = _remove_shared_lib_in_block(new_body, dead_lib)
            rewrite_count += n
        for old_lib, new_lib in lib_rewrites.items():
            new_body, n = _rewrite_shared_lib_in_block(new_body, old_lib, new_lib)
            rewrite_count += n
        out_parts.append(between)
        out_parts.append(new_body)
        cursor = end

    out_parts.append(text[cursor:])
    if removed_blocks == 0 and rewrite_count == 0 and ns_added == 0:
        return removed_names, removed_blocks, rewrite_count
    new_text = ''.join(out_parts)
    new_text = re.sub(r'\n{3,}', '\n\n', new_text)
    if new_text and not new_text.endswith('\n'):
        new_text += '\n'
    _parse_bp_for_prune(new_text, always_drop_trigger)
    if new_text != text:
        bp_path.write_text(new_text, encoding='utf-8')
    return removed_names, removed_blocks, rewrite_count


def _copy_entry_matches_drop(entry: str, stock_drops: set[str], donor_drops: set[str]) -> bool:
    if ':' not in entry:
        return False
    src, dst = entry.split(':', 1)
    src = src.strip()
    dst = dst.strip()

    scope: str | None = None
    m_prop = re.search(r'(?:^|/)proprietary/(.+)$', src)
    m_donor = re.search(r'(?:^|/)donor-[^/]+/[^/]+/(.+)$', src)
    if m_prop:
        scope = 'stock'
        if m_prop.group(1) in stock_drops:
            return True
    elif m_donor:
        scope = 'donor'
        if m_donor.group(1) in donor_drops:
            return True

    norm_dst = dst.lstrip('/')
    for macro, repl in COPY_OUT_PREFIXES:
        if norm_dst.startswith(macro):
            norm_dst = repl + norm_dst[len(macro):]
            break

    if scope == 'stock':
        return norm_dst in stock_drops
    if scope == 'donor':
        return norm_dst in donor_drops
    return norm_dst in (stock_drops | donor_drops)


def _generic_mk_item_matches_drop(item: str, stock_drops: set[str], donor_drops: set[str]) -> bool:
    m_prop = re.search(r'(?:^|/)proprietary/([^\s:]+)', item)
    if m_prop and m_prop.group(1) in stock_drops:
        return True
    m_donor = re.search(r'(?:^|/)donor-[^/]+/[^/]+/([^\s:]+)', item)
    if m_donor and m_donor.group(1) in donor_drops:
        return True
    return False


def _format_mk_statement(header: str, indent: str, items: list[str], inline_single: bool) -> list[str]:
    if not items:
        return []
    if inline_single and len(items) == 1:
        return [f'{header} {items[0]}']
    lines = [f'{header} \\']
    for idx, item in enumerate(items):
        suffix = ' \\' if idx < len(items) - 1 else ''
        lines.append(f'{indent}{item}{suffix}')
    return lines


def prune_makefile(
    mk_path: Path,
    stock_drops: set[str],
    donor_drops: set[str],
    removed_bp_modules: set[str],
) -> int:
    if not mk_path.is_file():
        return 0
    original = mk_path.read_text(encoding='utf-8')
    raw_lines = original.splitlines()
    out_lines: list[str] = []
    removed_entries = 0
    i = 0
    n = len(raw_lines)

    while i < n:
        line = raw_lines[i]
        m = re.match(r'^(\s*(PRODUCT_COPY_FILES|PRODUCT_PACKAGES|[A-Za-z_][A-Za-z0-9_]*)\s*(?:\+=|:=|=))(.*)$', line)
        if not m:
            if not line.lstrip().startswith('#') and line.rstrip().endswith('\\'):
                raise ValueError(f'{mk_path.name}: unexpected line continuation at line {i + 1}')
            out_lines.append(line)
            i += 1
            continue

        stmt_lines = [line]
        while stmt_lines[-1].rstrip().endswith('\\'):
            i += 1
            if i >= n:
                raise ValueError(f'{mk_path.name}: unterminated line continuation at EOF')
            stmt_lines.append(raw_lines[i])
        i += 1

        header = m.group(1).rstrip()
        var_name = m.group(2)
        first_rest = m.group(3).rstrip()
        if first_rest.endswith('\\'):
            first_rest = first_rest[:-1].rstrip()

        if var_name not in ('PRODUCT_COPY_FILES', 'PRODUCT_PACKAGES'):
            if not any(_generic_mk_item_matches_drop(sl, stock_drops, donor_drops) for sl in stmt_lines):
                out_lines.extend(stmt_lines)
                continue
            indent = '    '
            items: list[str] = []
            if first_rest:
                items.extend(first_rest.split())
            for sl in stmt_lines[1:]:
                lead = re.match(r'^(\s*)', sl).group(1)
                if lead:
                    indent = lead
                body = sl.strip()
                if body.endswith('\\'):
                    body = body[:-1].strip()
                if body:
                    items.extend(body.split())
            kept = []
            for item in items:
                if _generic_mk_item_matches_drop(item, stock_drops, donor_drops):
                    removed_entries += 1
                else:
                    kept.append(item)
            out_lines.extend(_format_mk_statement(header, indent, kept, len(stmt_lines) == 1))
            continue

        indent = '    '
        items = []
        if first_rest:
            items.extend(first_rest.split())
        for sl in stmt_lines[1:]:
            lead = re.match(r'^(\s*)', sl).group(1)
            if lead:
                indent = lead
            body = sl.strip()
            if body.endswith('\\'):
                body = body[:-1].strip()
            if body:
                items.extend(body.split())

        kept = []
        for item in items:
            drop = False
            if var_name == 'PRODUCT_COPY_FILES':
                drop = _copy_entry_matches_drop(item, stock_drops, donor_drops)
            elif var_name == 'PRODUCT_PACKAGES':
                drop = item in removed_bp_modules
            if drop:
                removed_entries += 1
            else:
                kept.append(item)

        if len(kept) == len(items):
            out_lines.extend(stmt_lines)
        else:
            out_lines.extend(_format_mk_statement(header, indent, kept, len(stmt_lines) == 1))

    if removed_entries == 0:
        return 0
    new_text = '\n'.join(out_lines)
    new_text = re.sub(r'\n{3,}', '\n\n', new_text).strip('\n')
    if new_text:
        new_text += '\n'
    if new_text != original:
        mk_path.write_text(new_text, encoding='utf-8')
    return removed_entries


def prune_vendor_tree(
    vendor_dir: Path,
    extract_files_path: Path,
    raw_flags: str,
    sync_lists: bool = False,
) -> dict[str, int]:
    flags = parse_flags(raw_flags)
    stock_drops: set[str] = set()
    donor_drops: set[str] = set()
    lib_rewrites: dict[str, str] = {}
    extra_namespace_imports: tuple[str, ...] = ()

    bp_lib_removals: dict[str, set[str]] = {}
    elf_needed_removals: dict[str, set[str]] = {}

    if flags:
        stock_drops, donor_drops, lib_rewrites, extra_namespace_imports = compute_drops(extract_files_path, flags)
        bp_lib_removals, elf_needed_removals = _compute_extra_patches(flags)

    stock_drops.update(ALWAYS_DROPPED_STOCK_PATHS)

    stale_stock: set[str] = set()
    stale_donor: set[str] = set()
    if sync_lists:
        stale_stock, stale_donor = compute_stale_list_drops(vendor_dir, extract_files_path.parent)
        stock_drops.update(stale_stock)
        donor_drops.update(stale_donor)

    if (
        not stock_drops
        and not donor_drops
        and not lib_rewrites
        and not extra_namespace_imports
        and not bp_lib_removals
        and not elf_needed_removals
    ):
        return {
            'files': 0,
            'bp_blocks': 0,
            'bp_rewrites': 0,
            'mk_entries': 0,
            'stale_stock': 0,
            'stale_donor': 0,
        }

    always_drop_trigger = (
        tuple(sorted(ALWAYS_DROPPED_STOCK_PATHS))
        if (not flags and not stale_stock and not stale_donor)
        else ()
    )

    removed_files = remove_vendor_files(vendor_dir, stock_drops, donor_drops)
    _apply_elf_needed_fixups(vendor_dir, extract_files_path, elf_needed_removals)
    removed_bp_modules, removed_bp_blocks, rewrite_count = prune_android_bp(
        vendor_dir / 'Android.bp',
        stock_drops,
        donor_drops,
        lib_rewrites,
        extra_namespace_imports,
        bp_lib_removals,
        always_drop_trigger=always_drop_trigger,
    )

    mk_targets: list[Path] = []
    seen_mk: set[Path] = set()
    for candidate in [*sorted(vendor_dir.glob('*-vendor.mk')), vendor_dir / 'BoardConfigVendor.mk']:
        if candidate.is_file() and candidate not in seen_mk:
            seen_mk.add(candidate)
            mk_targets.append(candidate)

    removed_mk_entries = 0
    for mk_path in mk_targets:
        removed_mk_entries += prune_makefile(mk_path, stock_drops, donor_drops, removed_bp_modules)

    return {
        'files': len(removed_files),
        'bp_blocks': removed_bp_blocks,
        'bp_rewrites': rewrite_count,
        'mk_entries': removed_mk_entries,
        'stale_stock': len(stale_stock),
        'stale_donor': len(stale_donor),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description='Prune dropped vendor blobs, Android.bp modules, and Makefile entries for open-HAL experimental builds.',
    )
    parser.add_argument('--vendor-dir', required=True, type=Path, help='Path to unpacked vendor/ikko/mindone directory')
    parser.add_argument('--extract-files', required=True, type=Path, help='Path to device/ikko/mindone/extract-files.py')
    parser.add_argument('--flags', default='', help='Whitespace-separated allow-listed MINDONE_OPEN_*=VALUE pairs')
    parser.add_argument(
        '--sync-lists',
        action='store_true',
        help='Also prune stale vendor entries no longer declared in proprietary-files*.txt',
    )
    args = parser.parse_args(argv)

    if not args.vendor_dir.is_dir():
        print(f'FATAL: vendor directory not found: {args.vendor_dir}', file=sys.stderr)
        return 1
    if not args.extract_files.is_file():
        print(f'FATAL: extract-files.py not found: {args.extract_files}', file=sys.stderr)
        return 1

    try:
        stats = prune_vendor_tree(args.vendor_dir, args.extract_files, args.flags, sync_lists=args.sync_lists)
    except (ValueError, SyntaxError) as exc:
        print(f'FATAL: {exc}', file=sys.stderr)
        return 1

    print(
        'prune-open-hal-vendor: '
        f"files={stats['files']} bp_blocks={stats['bp_blocks']} "
        f"bp_rewrites={stats['bp_rewrites']} mk_entries={stats['mk_entries']} "
        f"stale_stock={stats['stale_stock']} stale_donor={stats['stale_donor']}"
    )
    return 0


if __name__ == '__main__':
    sys.exit(main())
