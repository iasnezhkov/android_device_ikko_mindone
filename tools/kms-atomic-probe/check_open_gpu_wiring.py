#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import ast
import json
import re
import sys
from pathlib import Path

DEVICE_DIR = Path(__file__).resolve().parents[2]
REPO_ROOT = DEVICE_DIR.parents[2]

BOARD_CONFIG = DEVICE_DIR / 'BoardConfig.mk'
DEVICE_MK = DEVICE_DIR / 'device.mk'
LINEAGE_MK = DEVICE_DIR / 'lineage_mindone.mk'
EXTRACT_FILES = DEVICE_DIR / 'extract-files.py'
APPLY_PATCHES = DEVICE_DIR / 'apply-patches.sh'
UEVENTD_RC = DEVICE_DIR / 'rootdir/etc/ueventd.mt6789.rc'
DONOR_GRAPHICS = DEVICE_DIR / 'proprietary-files-donor-a075f-graphics.txt'
STOCK_LIST = DEVICE_DIR / 'proprietary-files.txt'
VENDOR_PROP = DEVICE_DIR / 'vendor.prop'
MALI_DDK_PROP = DEVICE_DIR / 'vendor-mali-ddk.prop'
MTK_HWC_PROP = DEVICE_DIR / 'vendor-mtk-hwc.prop'
OPEN_GPU_PROP = DEVICE_DIR / 'vendor-open-gpu.prop'
OPEN_GPU_GLES_PROP = DEVICE_DIR / 'vendor-open-gpu-gles.prop'
OPEN_GPU_VULKAN_PROP = DEVICE_DIR / 'vendor-open-gpu-vulkan.prop'
OPEN_HWC_PROP = DEVICE_DIR / 'vendor-open-hwc.prop'
PUB_LIBS_DEFAULT = DEVICE_DIR / 'configs/public.libraries.txt'
PUB_LIBS_OPEN_GPU = DEVICE_DIR / 'configs/public.libraries-open-gpu.txt'
PUB_LIBS_OPEN_GPU_VULKAN = DEVICE_DIR / 'configs/public.libraries-open-gpu-vulkan.txt'
SETTINGS_OVERLAY_CONFIG = DEVICE_DIR / 'rro_overlays/SettingsOverlay/res/values/config.xml'
POWERHINT_DEFAULT = DEVICE_DIR / 'configs/perf/powerhint.json'
POWERHINT_OPEN_GPU = DEVICE_DIR / 'configs/perf/powerhint-open-gpu.json'
INIT_OPEN_GPU_RC = DEVICE_DIR / 'rootdir/etc/init.mindone-open-gpu.rc'
INIT_OPEN_GPU_SYS_EXT_RC = DEVICE_DIR / 'rootdir/etc/init.mindone-open-gpu-system-ext.rc'
ROOTDIR_BP = DEVICE_DIR / 'rootdir/Android.bp'
OPEN_GPU_SEPOLICY = DEVICE_DIR / 'sepolicy/open-gpu'
OPEN_GPU_SYSTEM_EXT_SEPOLICY = DEVICE_DIR / 'sepolicy/open-gpu-system-ext/private'
OPEN_GPU_PATCHES = DEVICE_DIR / 'patches/open-gpu'
CI_RUNNER_TOOLS = REPO_ROOT / 'tools/gcp-los-ci/build-vm-runner.sh'
CI_RUNNER_DEVICE = DEVICE_DIR / 'ci/gcp/build-vm-runner.sh'
CI_PRUNE_TOOLS = REPO_ROOT / 'tools/gcp-los-ci/prune-open-hal-vendor.py'
CI_PRUNE_DEVICE = DEVICE_DIR / 'ci/gcp/prune-open-hal-vendor.py'
CI_WORKFLOW = DEVICE_DIR / '.github/workflows/gcp-los24-build.yml'

SHIPPING_GPU_PROPS = {
    'debug.renderengine.backend': 'skiaglthreaded',
    'ro.hardware.egl': 'mali',
    'ro.hardware.vulkan': 'mali',
    'ro.opengles.version': '196610',
    'ro.vendor.mindone.ged_kpi': 'true',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a8_32bit_fixed.hal_format': '0x1',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a8_32bit_fixed.recordable': 'true',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a8_32bit_fixed.framebuffer_target': 'true',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_32bit_fixed.hal_format': '0x2',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_32bit_fixed.recordable': 'false',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_32bit_fixed.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_24bit_fixed.hal_format': '0x3',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_24bit_fixed.recordable': 'false',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_24bit_fixed.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.r5_g6_b5_a0_16bit_fixed.hal_format': '0x4',
    'ro.vendor.arm.egl.configs.r5_g6_b5_a0_16bit_fixed.recordable': 'false',
    'ro.vendor.arm.egl.configs.r5_g6_b5_a0_16bit_fixed.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.r10_g10_b10_a2_32bit_fixed.hal_format': '0x2b',
    'ro.vendor.arm.egl.configs.r10_g10_b10_a2_32bit_fixed.recordable': 'false',
    'ro.vendor.arm.egl.configs.r10_g10_b10_a2_32bit_fixed.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.r16_g16_b16_a16_64bit_float.hal_format': '0x16',
    'ro.vendor.arm.egl.configs.r16_g16_b16_a16_64bit_float.recordable': 'false',
    'ro.vendor.arm.egl.configs.r16_g16_b16_a16_64bit_float.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_24bit_yuv_special.hal_format': '0x23',
    'ro.vendor.arm.egl.configs.r8_g8_b8_a0_24bit_yuv_special.framebuffer_target': 'false',
    'ro.vendor.arm.egl.configs.yuyv.hal_format': '0x202',
    'ro.vendor.arm.egl.configs.yuyv.recordable': 'true',
    'ro.vendor.arm.egl.configs.nv12.hal_format': '0x200',
    'ro.vendor.arm.egl.configs.nv12.recordable': 'true',
    'ro.vendor.arm.egl.configs.nv21.hal_format': '0x201',
    'ro.vendor.arm.egl.configs.nv21.recordable': 'true',
    'ro.vendor.arm.egl.configs.nv16.hal_format': '0x10',
    'ro.vendor.arm.egl.configs.nv16.recordable': 'true',
    'ro.vendor.arm.egl.configs.yuv420.hal_format': '0x208',
    'ro.vendor.arm.egl.configs.yuv420.recordable': 'true',
    'ro.vendor.arm.egl.configs.yvu420.hal_format': '0x20e',
    'ro.vendor.arm.egl.configs.yvu420.recordable': 'true',
    'ro.vendor.arm.egl.configs.y410.hal_format': '0x207',
    'ro.vendor.arm.egl.configs.y410.recordable': 'true',
    'ro.vendor.arm.egl.configs.y210.hal_format': '0x206',
    'ro.vendor.arm.egl.configs.y210.recordable': 'true',
    'ro.vendor.arm.egl.configs.y0l2.hal_format': '0x203',
    'ro.vendor.arm.egl.configs.y0l2.recordable': 'true',
    'ro.vendor.arm.egl.configs.p210.hal_format': '0x205',
    'ro.vendor.arm.egl.configs.p210.recordable': 'true',
    'ro.vendor.arm.egl.configs.p010.hal_format': '0x204',
    'ro.vendor.arm.egl.configs.p010.recordable': 'true',
    'ro.vendor.arm.egl.configs.q410.hal_format': '0x20a',
    'ro.vendor.arm.egl.configs.q410.recordable': 'true',
    'ro.vendor.arm.gralloc.no_afbc_usage_flags': '0x200000000000000',
    'ro.vendor.arm.gralloc.no_afbc_usage_mask': '0x1200000000000000',
    'ro.vendor.arm.gralloc.force_back_buffer_usage_flags': '0x40000000000000',
    'ro.vendor.arm.gralloc.force_back_buffer_usage_mask': '0x40000000000000',
    'ro.vendor.arm.gralloc.shared_access_usage_flags': '0x400000000000000',
    'ro.vendor.arm.gralloc.shared_access_usage_mask': '0x1400000000000000',
}

REQUIRED_OPEN_GPU_PROPS = {
    'ro.hardware.egl': 'mesa',
    'ro.opengles.version': '196609',
    'ro.vendor.mindone.ged_kpi': 'false',
}

REQUIRED_OPEN_GPU_GLES_PROPS = {
    'debug.hwui.renderer': 'skiagl',
    'debug.renderengine.backend': 'skiaglthreaded',
}

REQUIRED_OPEN_GPU_VULKAN_PROPS = {
    'debug.hwui.renderer': 'skiavk',
    'debug.renderengine.backend': 'skiavkthreaded',
    'ro.hardware.vulkan': 'panfrost',
}

OPEN_GPU_SEPOLICY_FILES = [
    'file.te',
    'file_contexts',
    'genfs_contexts',
    'open_gpu.te',
    'property.te',
    'property_contexts',
    'service_contexts',
]

PANFROST_POWERHINT_HZ = [
    '1003000000',
    '868000000',
    '790000000',
    '700000000',
    '596000000',
    '390000000',
]

PANFROST_POWERHINT_MAX_HZ = [
    '390000000',
    '596000000',
    '700000000',
    '790000000',
    '1003000000',
]


def conditional_blocks(text, variable, directive, value):
    blocks = []
    depth = 0
    opened_at = None
    else_at = None
    for index, line in enumerate(text.splitlines()):
        stripped = line.strip()
        if stripped.startswith(('ifeq', 'ifneq', 'ifdef', 'ifndef')):
            depth += 1
            if opened_at is None and stripped.startswith(directive) and \
                    f'$({variable})' in stripped and value in stripped:
                opened_at = (index, depth)
                else_at = None
        elif stripped == 'else' and opened_at is not None and opened_at[1] == depth:
            else_at = index
        elif stripped == 'endif':
            if opened_at is not None and opened_at[1] == depth:
                blocks.append((opened_at[0], else_at, index))
                opened_at = None
                else_at = None
            depth -= 1
    return blocks


def branch_text(text, blocks, taken):
    source = text.splitlines()
    out = []
    for start, middle, end in blocks:
        if taken:
            out.extend(source[start + 1:middle if middle is not None else end])
        elif middle is not None:
            out.extend(source[middle + 1:end])
    return '\n'.join(out)


def flag_branches(text, var, val):
    on = conditional_blocks(text, var, 'ifeq', val)
    off = conditional_blocks(text, var, 'ifneq', val)
    opt_in = branch_text(text, on, True) + '\n' + branch_text(text, off, False)
    shipping = branch_text(text, on, False) + '\n' + branch_text(text, off, True)
    return opt_in, shipping


def read_props(path):
    props = {}
    duplicates = []
    for line in path.read_text(encoding='utf-8').splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith('#') or '=' not in stripped:
            continue
        key, value = stripped.split('=', 1)
        key = key.rstrip('?+').strip()
        if key in props:
            duplicates.append(key)
        props[key] = value.strip()
    return props, duplicates


def parse_list_paths(path):
    lines_paths = []
    for line in path.read_text(encoding='utf-8').splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        spec = line.split('|')[0].split(';')
        dst = spec[0].split(':')[-1]
        entry = {dst}
        for arg in spec[1:]:
            if arg.startswith('SYMLINK='):
                for alias in arg[len('SYMLINK='):].split(','):
                    entry.add(alias if '/' in alias else str(Path(dst).parent / alias))
        lines_paths.append(entry)
    return lines_paths


def _split_top_comma(text):
    depth = 0
    for idx, ch in enumerate(text):
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        elif ch == ',' and depth == 0:
            return text[:idx], text[idx + 1:]
    return None


def _eval_make_cond(expr, env):
    m = re.match(r'^(ifeq|ifneq)\s*\((.*)\)\s*$', expr)
    if not m:
        return None
    op, inner = m.group(1), m.group(2)
    parts = _split_top_comma(inner)
    if parts is None:
        return None
    lhs, rhs = parts[0].strip(), parts[1].strip()
    def subst(s):
        mf = re.fullmatch(r'\$\(filter\s+\$\(([^)]+)\),(.*)\)', s)
        if mf:
            val = env.get(mf.group(1), '')
            allowed = mf.group(2).split()
            return val if val in allowed else ''
        return re.sub(r'\$\(([^)]+)\)', lambda mo: env.get(mo.group(1), mo.group(0)), s)
    lv, rv = subst(lhs), subst(rhs)
    if '$(' in lv or '$(' in rv:
        return None
    eq = (lv == rv)
    return eq if op == 'ifeq' else (not eq)


def eval_make(text, env):
    out = []
    stack = []
    for line in text.splitlines():
        s = line.strip()
        if s.startswith(('ifeq', 'ifneq', 'ifdef', 'ifndef')):
            parent_active = all(a for a, _ in stack)
            cond = _eval_make_cond(s, env) if parent_active else False
            if cond is None:
                stack.append((parent_active, True))
            else:
                stack.append((parent_active and cond, cond))
            continue
        if s == 'else':
            if stack:
                parent_active = all(a for a, _ in stack[:-1])
                _, matched = stack.pop()
                stack.append((parent_active and not matched, True))
            continue
        if s.startswith('else '):
            if stack:
                parent_active = all(a for a, _ in stack[:-1])
                _, matched = stack.pop()
                if matched or not parent_active:
                    stack.append((False, matched))
                else:
                    cond = _eval_make_cond(s[5:].strip(), env)
                    if cond is None:
                        stack.append((parent_active, True))
                    else:
                        stack.append((parent_active and cond, cond))
            continue
        if s == 'endif':
            if stack:
                stack.pop()
            continue
        if all(a for a, _ in stack):
            out.append(line)
    return '\n'.join(out)


def check_files(errors):
    for path in (
        BOARD_CONFIG, DEVICE_MK, LINEAGE_MK, EXTRACT_FILES, APPLY_PATCHES,
        UEVENTD_RC, DONOR_GRAPHICS, STOCK_LIST, VENDOR_PROP, MALI_DDK_PROP,
        MTK_HWC_PROP, OPEN_GPU_PROP, OPEN_GPU_GLES_PROP, OPEN_GPU_VULKAN_PROP, OPEN_HWC_PROP,
        PUB_LIBS_DEFAULT,
        PUB_LIBS_OPEN_GPU, PUB_LIBS_OPEN_GPU_VULKAN, SETTINGS_OVERLAY_CONFIG,
        POWERHINT_DEFAULT, POWERHINT_OPEN_GPU,
        INIT_OPEN_GPU_RC, INIT_OPEN_GPU_SYS_EXT_RC, ROOTDIR_BP, CI_RUNNER_TOOLS, CI_RUNNER_DEVICE,
        CI_PRUNE_TOOLS, CI_PRUNE_DEVICE, CI_WORKFLOW,
    ):
        if not path.is_file():
            errors.append(f'missing {path}')
    for name in OPEN_GPU_SEPOLICY_FILES:
        if not (OPEN_GPU_SEPOLICY / name).is_file():
            errors.append(f'missing sepolicy/open-gpu/{name}')
    if not (OPEN_GPU_SYSTEM_EXT_SEPOLICY / 'gpuservice.te').is_file():
        errors.append('missing sepolicy/open-gpu-system-ext/private/gpuservice.te')


def check_props(errors):
    base, base_dup = read_props(VENDOR_PROP)
    mali, mali_dup = read_props(MALI_DDK_PROP)
    mtk_hwc, _ = read_props(MTK_HWC_PROP)
    opn, open_dup = read_props(OPEN_GPU_PROP)
    gles, gles_dup = read_props(OPEN_GPU_GLES_PROP)
    vk, vk_dup = read_props(OPEN_GPU_VULKAN_PROP)
    hwc, _ = read_props(OPEN_HWC_PROP)
    for name, dups in (('vendor.prop', base_dup), ('vendor-mali-ddk.prop', mali_dup),
                       ('vendor-open-gpu.prop', open_dup),
                       ('vendor-open-gpu-gles.prop', gles_dup),
                       ('vendor-open-gpu-vulkan.prop', vk_dup)):
        if dups:
            errors.append(f'{name} defines duplicate keys: {sorted(set(dups))}')
    if mali != SHIPPING_GPU_PROPS:
        errors.append(f'vendor-mali-ddk.prop mismatch: expected {SHIPPING_GPU_PROPS}, got {mali}')
    if opn != REQUIRED_OPEN_GPU_PROPS:
        errors.append(f'vendor-open-gpu.prop mismatch: expected {REQUIRED_OPEN_GPU_PROPS}, got {opn}')
    if gles != REQUIRED_OPEN_GPU_GLES_PROPS:
        errors.append(f'vendor-open-gpu-gles.prop mismatch: expected {REQUIRED_OPEN_GPU_GLES_PROPS}, got {gles}')
    if vk != REQUIRED_OPEN_GPU_VULKAN_PROPS:
        errors.append(f'vendor-open-gpu-vulkan.prop mismatch: expected {REQUIRED_OPEN_GPU_VULKAN_PROPS}, got {vk}')
    for key in SHIPPING_GPU_PROPS:
        if key in base:
            errors.append(f'vendor.prop still defines {key}; belongs in vendor-mali-ddk.prop')
    if set(mali) & set(mtk_hwc):
        errors.append(f'vendor-mali-ddk.prop collides with vendor-mtk-hwc.prop: {sorted(set(mali) & set(mtk_hwc))}')
    if set(mali) & set(hwc):
        errors.append(f'vendor-mali-ddk.prop collides with vendor-open-hwc.prop: {sorted(set(mali) & set(hwc))}')
    afrc_keys = sorted(k for k in mali if k.startswith('ro.vendor.arm.gralloc.afrc_'))
    if afrc_keys:
        errors.append(f'vendor-mali-ddk.prop sets unsupported AFRC keys on Mali-G57: {afrc_keys}')
    open_arm_keys = sorted(k for k in set(opn) | set(gles) | set(vk) if k.startswith('ro.vendor.arm.'))
    if open_arm_keys:
        errors.append(f'open GPU prop files leak Mali DDK keys: {open_arm_keys}')
    if set(base) & set(opn):
        errors.append(f'vendor-open-gpu.prop collides with vendor.prop: {sorted(set(base) & set(opn))}')
    if set(hwc) & set(opn):
        errors.append(f'vendor-open-gpu.prop collides with vendor-open-hwc.prop: {sorted(set(hwc) & set(opn))}')
    if set(base) & set(gles):
        errors.append(f'vendor-open-gpu-gles.prop collides with vendor.prop: {sorted(set(base) & set(gles))}')
    if set(opn) & set(gles):
        errors.append(f'vendor-open-gpu-gles.prop collides with vendor-open-gpu.prop: {sorted(set(opn) & set(gles))}')
    if set(hwc) & set(gles):
        errors.append(f'vendor-open-gpu-gles.prop collides with vendor-open-hwc.prop: {sorted(set(hwc) & set(gles))}')
    if set(base) & set(vk):
        errors.append(f'vendor-open-gpu-vulkan.prop collides with vendor.prop: {sorted(set(base) & set(vk))}')
    if set(opn) & set(vk):
        errors.append(f'vendor-open-gpu-vulkan.prop collides with vendor-open-gpu.prop: {sorted(set(opn) & set(vk))}')
    if set(hwc) & set(vk):
        errors.append(f'vendor-open-gpu-vulkan.prop collides with vendor-open-hwc.prop: {sorted(set(hwc) & set(vk))}')
    if 'ro.hardware.vulkan' in opn or 'ro.hardware.vulkan' in gles:
        errors.append('vendor-open-gpu*.prop must not set ro.hardware.vulkan in Phase 1 GLES 3.1')


def check_makefiles(errors):
    board = BOARD_CONFIG.read_text(encoding='utf-8')
    dev = DEVICE_MK.read_text(encoding='utf-8')
    lin = LINEAGE_MK.read_text(encoding='utf-8')

    env_ship = {
        'MINDONE_OPEN_GPU': 'mali_ddk',
        'MINDONE_OPEN_GPU_VULKAN': 'none',
        'MINDONE_OPEN_GRALLOC': 'vendor',
        'MINDONE_OPEN_HWC': 'false',
        'MINDONE_OPEN_CAMERA': 'vendor',
    }
    env_p1 = {
        'MINDONE_OPEN_GPU': 'panfrost',
        'MINDONE_OPEN_GPU_VULKAN': 'none',
        'MINDONE_OPEN_GRALLOC': 'minigbm',
        'MINDONE_OPEN_HWC': 'true',
        'MINDONE_OPEN_CAMERA': 'open',
    }
    env_p2 = dict(env_p1, MINDONE_OPEN_GPU_VULKAN='panvk')
    env_bad = dict(env_ship, MINDONE_OPEN_GPU_VULKAN='panvk')

    b_mali = eval_make(board, env_ship)
    b_p1 = eval_make(board, env_p1)
    b_p2 = eval_make(board, env_p2)
    b_bad = eval_make(board, env_bad)

    if '$(error MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost)' not in b_bad:
        errors.append('BoardConfig.mk does not reject MINDONE_OPEN_GPU_VULKAN=panvk without MINDONE_OPEN_GPU=panfrost')
    if '$(error ' in b_mali or '$(error ' in b_p1 or '$(error ' in b_p2:
        for label, txt in (('shipping', b_mali), ('panfrost+none', b_p1), ('panfrost+panvk', b_p2)):
            if '$(error MINDONE_OPEN_GPU' in txt or '$(error MINDONE_OPEN_GRALLOC' in txt:
                errors.append(f'BoardConfig.mk unexpectedly errors in {label} mode')

    for marker in (
        'TARGET_USES_VULKAN := false',
        'BOARD_MESA3D_USES_MESON_BUILD := true',
        'BOARD_MESA3D_GALLIUM_DRIVERS := panfrost',
        'BOARD_MESA3D_VULKAN_DRIVERS :=',
        '-Dmesa-clc=system',
        '-Dprecomp-compiler=system',
        '-Dglx=disabled',
        '-Dshader-cache=enabled',
        '-Dzstd=enabled',
        'sepolicy/open-gpu',
        'vendor-open-gpu.prop',
        'vendor-open-gpu-gles.prop',
    ):
        if marker not in b_p1:
            errors.append(f'BoardConfig.mk missing {marker} in panfrost+none mode')
        if marker in b_mali:
            errors.append(f'BoardConfig.mk leaks {marker} into shipping mode')
    if 'vendor-open-gpu-gles.prop' in b_p2:
        errors.append('BoardConfig.mk leaks vendor-open-gpu-gles.prop into panfrost+panvk mode')
    if 'vendor-open-gpu-vulkan.prop' in b_mali or 'vendor-open-gpu-vulkan.prop' in b_p1:
        errors.append('BoardConfig.mk leaks vendor-open-gpu-vulkan.prop outside panfrost+panvk mode')
    if 'BOARD_MESA3D_VULKAN_DRIVERS := panfrost' in b_mali or 'BOARD_MESA3D_VULKAN_DRIVERS := panfrost' in b_p1:
        errors.append('BoardConfig.mk enables BOARD_MESA3D_VULKAN_DRIVERS outside panfrost+panvk mode')
    for marker in (
        'TARGET_USES_VULKAN := true',
        'BOARD_MESA3D_USES_MESON_BUILD := true',
        'BOARD_MESA3D_GALLIUM_DRIVERS := panfrost',
        'BOARD_MESA3D_VULKAN_DRIVERS := panfrost',
        'vendor-open-gpu.prop',
        'vendor-open-gpu-vulkan.prop',
    ):
        if marker not in b_p2:
            errors.append(f'BoardConfig.mk missing {marker} in panfrost+panvk mode')
    if 'TARGET_USES_VULKAN := false' in b_p2:
        errors.append('BoardConfig.mk keeps TARGET_USES_VULKAN := false in panfrost+panvk mode')
    if '-Dshared-glapi' in board:
        errors.append('BoardConfig.mk passes deprecated Mesa 26.2 option -Dshared-glapi')
    for marker in ('TARGET_USES_VULKAN := true', 'vendor-mali-ddk.prop'):
        if marker not in b_mali:
            errors.append(f'BoardConfig.mk missing {marker} on shipping branch')
    if 'vendor-mali-ddk.prop' in b_p1 or 'vendor-mali-ddk.prop' in b_p2:
        errors.append('BoardConfig.mk leaks vendor-mali-ddk.prop into panfrost mode')

    d_mali = eval_make(dev, env_ship)
    d_p1 = eval_make(dev, env_p1)
    d_p2 = eval_make(dev, env_p2)
    d_bad = eval_make(dev, env_bad)

    if '$(error MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost)' not in d_bad:
        errors.append('device.mk does not reject MINDONE_OPEN_GPU_VULKAN=panvk without MINDONE_OPEN_GPU=panfrost')
    for marker in ('mesa3d', 'powerhint-open-gpu.json', 'init.mindone-open-gpu.rc', 'init.mindone-open-gpu-system-ext.rc'):
        if marker not in d_p1 or marker not in d_p2:
            errors.append(f'device.mk missing {marker} inside MINDONE_OPEN_GPU=panfrost')
        if marker in d_mali:
            errors.append(f'device.mk leaks {marker} into shipping mode')
    if 'public.libraries-open-gpu.txt' not in d_p1:
        errors.append('device.mk missing public.libraries-open-gpu.txt in panfrost+none mode')
    if 'public.libraries-open-gpu-vulkan.txt' not in d_p2 or 'vendor/ikko/mindone/open-cl/open-cl.mk' not in d_p2:
        errors.append('device.mk missing public.libraries-open-gpu-vulkan.txt or open-cl.mk in panfrost+panvk mode')
    if 'public.libraries-open-gpu.txt' in d_mali or 'public.libraries-open-gpu-vulkan.txt' in d_mali or 'open-cl.mk' in d_mali:
        errors.append('device.mk leaks open-gpu public.libraries or open-cl.mk into shipping mode')
    if 'public.libraries-open-gpu-vulkan.txt' in d_p1 or 'open-cl.mk' in d_p1:
        errors.append('device.mk leaks OpenCL vulkan public.libraries into panfrost+none mode')
    if 'configs/perf/powerhint.json:' not in d_mali:
        errors.append('device.mk missing shipping powerhint.json on shipping branch')
    if 'configs/perf/powerhint.json:' in d_p1 or 'configs/perf/powerhint.json:' in d_p2:
        errors.append('device.mk installs shipping powerhint.json under MINDONE_OPEN_GPU=panfrost')
    for xml in (
        'android.hardware.opengles.aep.xml',
        'android.hardware.vulkan.compute-0.xml',
        'android.hardware.vulkan.level-1.xml',
        'android.hardware.vulkan.version-1_3.xml',
        'android.software.opengles.deqp.level-2025-03-01.xml',
        'android.software.vulkan.deqp.level-2025-03-01.xml',
    ):
        if xml not in d_mali:
            errors.append(f'device.mk missing {xml} on shipping branch')
        if xml in d_p1:
            errors.append(f'device.mk installs {xml} under panfrost+none mode')
    for xml in (
        'android.hardware.vulkan.compute-0.xml',
        'android.hardware.vulkan.level-0.xml',
        'android.hardware.vulkan.version-1_4.xml',
    ):
        if xml not in d_p2:
            errors.append(f'device.mk missing {xml} in panfrost+panvk mode')
    for xml in (
        'android.hardware.opengles.aep.xml',
        'android.hardware.vulkan.level-1.xml',
        'android.hardware.vulkan.version-1_3.xml',
        'android.software.opengles.deqp.level-2025-03-01.xml',
        'android.software.vulkan.deqp.level-2025-03-01.xml',
    ):
        if xml in d_p2:
            errors.append(f'device.mk installs {xml} in panfrost+panvk mode')
    if 'android.hardware.vulkan.version-1_4.xml' in d_mali or 'android.hardware.vulkan.version-1_4.xml' in d_p1:
        errors.append('device.mk leaks android.hardware.vulkan.version-1_4.xml outside panfrost+panvk mode')
    if 'android.hardware.vulkan.level-0.xml' in d_mali or 'android.hardware.vulkan.level-0.xml' in d_p1:
        errors.append('device.mk leaks android.hardware.vulkan.level-0.xml outside panfrost+panvk mode')

    d_mini, _ = flag_branches(dev, 'MINDONE_OPEN_GRALLOC', 'minigbm')
    for marker in (
        'soong_config_set,minigbm_upstream,platform,mt6789',
        'soong_config_set_bool,minigbm_upstream,enable_gbm_mesa_driver,false',
        'android.hardware.graphics.allocator-service.minigbm_upstream',
        'mapper.minigbm_upstream',
    ):
        if marker not in d_mini:
            errors.append(f'device.mk missing {marker} inside MINDONE_OPEN_GRALLOC=minigbm')
        if dev.count(marker) != d_mini.count(marker):
            errors.append(f'device.mk uses {marker} outside MINDONE_OPEN_GRALLOC=minigbm')
    if 'dpu_open_hwc.xml' in d_mini:
        errors.append('device.mk installs dpu_open_hwc.xml under MINDONE_OPEN_GRALLOC=minigbm')
    if 'else ifneq ($(MINDONE_OPEN_GRALLOC),minigbm)\nPRODUCT_PACKAGES += libged' not in dev:
        errors.append('device.mk does not keep libged when MINDONE_OPEN_GRALLOC != minigbm')

    l_pan, l_mali = flag_branches(lin, 'MINDONE_OPEN_GPU', 'panfrost')
    if 'support_mtk_ged_kpi,false' not in l_pan:
        errors.append('lineage_mindone.mk does not disable support_mtk_ged_kpi under panfrost')
    if 'support_mtk_ged_kpi,true' not in l_mali:
        errors.append('lineage_mindone.mk does not keep support_mtk_ged_kpi=true on shipping branch')

    if 'libOpenCL.so' not in PUB_LIBS_DEFAULT.read_text(encoding='utf-8'):
        errors.append('configs/public.libraries.txt no longer keeps libOpenCL.so for shipping')
    if 'libOpenCL.so' in PUB_LIBS_OPEN_GPU.read_text(encoding='utf-8'):
        errors.append('configs/public.libraries-open-gpu.txt must omit libOpenCL.so')
    if 'libOpenCL.so' not in PUB_LIBS_OPEN_GPU_VULKAN.read_text(encoding='utf-8'):
        errors.append('configs/public.libraries-open-gpu-vulkan.txt must expose libOpenCL.so for clvk')
    if '<bool name="config_show_smooth_display">true</bool>' not in SETTINGS_OVERLAY_CONFIG.read_text(encoding='utf-8'):
        errors.append('SettingsOverlay/res/values/config.xml missing config_show_smooth_display=true')

    uev = UEVENTD_RC.read_text(encoding='utf-8')
    if not re.search(r'^/dev/dri/renderD128\s+0666\s+system\s+graphics\s*$', uev, re.M):
        errors.append('ueventd.mt6789.rc missing /dev/dri/renderD128 0666 system graphics')

    bp = ROOTDIR_BP.read_text(encoding='utf-8')
    if 'name: "init.mindone-open-gpu.rc"' not in bp:
        errors.append('rootdir/Android.bp missing prebuilt_etc init.mindone-open-gpu.rc')
    if 'name: "init.mindone-open-gpu-system-ext.rc"' not in bp:
        errors.append('rootdir/Android.bp missing prebuilt_etc init.mindone-open-gpu-system-ext.rc')

    rc = INIT_OPEN_GPU_RC.read_text(encoding='utf-8')
    for line in (
        'on property:vendor.all.modules.ready=1',
        'on post-fs-data',
        'chown system system /sys/class/devfreq/13000000.mali/min_freq',
        'chmod 0664 /sys/class/devfreq/13000000.mali/min_freq',
        'chown system system /sys/class/devfreq/13000000.mali/max_freq',
        'chmod 0664 /sys/class/devfreq/13000000.mali/max_freq',
    ):
        if line not in rc:
            errors.append(f'init.mindone-open-gpu.rc missing {line}')
    sys_rc = INIT_OPEN_GPU_SYS_EXT_RC.read_text(encoding='utf-8')
    for line in ('on post-fs-data', 'mkdir /data/misc/surfaceflinger 0700 system system'):
        if line not in sys_rc:
            errors.append(f'init.mindone-open-gpu-system-ext.rc missing {line}')

    ph_base = json.loads(POWERHINT_DEFAULT.read_text(encoding='utf-8'))
    ph_open = json.loads(POWERHINT_OPEN_GPU.read_text(encoding='utf-8'))
    nodes_open = {n['Name']: n for n in ph_open['Nodes']}
    gpu_node = nodes_open.get('GPUMinFreqIndex')
    if not gpu_node:
        errors.append('powerhint-open-gpu.json missing GPUMinFreqIndex node')
    else:
        if gpu_node.get('Paths') != ['/sys/class/devfreq/13000000.mali/min_freq']:
            errors.append(f'powerhint-open-gpu.json GPUMinFreqIndex path mismatch: {gpu_node.get("Paths")}')
        if gpu_node.get('Values') != PANFROST_POWERHINT_HZ:
            errors.append(f'powerhint-open-gpu.json GPUMinFreqIndex values mismatch: {gpu_node.get("Values")}')
        if gpu_node.get('DefaultIndex') != 5 or gpu_node.get('ResetOnInit') is not True:
            errors.append('powerhint-open-gpu.json GPUMinFreqIndex must reset to 390000000 on init')
    gpu_max_node = nodes_open.get('GPUMaxFreqIndex')
    if not gpu_max_node:
        errors.append('powerhint-open-gpu.json missing GPUMaxFreqIndex node')
    else:
        if gpu_max_node.get('Paths') != ['/sys/class/devfreq/13000000.mali/max_freq']:
            errors.append(f'powerhint-open-gpu.json GPUMaxFreqIndex path mismatch: {gpu_max_node.get("Paths")}')
        if gpu_max_node.get('Values') != PANFROST_POWERHINT_MAX_HZ:
            errors.append(f'powerhint-open-gpu.json GPUMaxFreqIndex values mismatch: {gpu_max_node.get("Values")}')
        if gpu_max_node.get('DefaultIndex') != 4 or gpu_max_node.get('ResetOnInit') is not True:
            errors.append('powerhint-open-gpu.json GPUMaxFreqIndex must reset to 1003000000 on init')
    for act in ph_open['Actions']:
        if act['Node'] not in nodes_open:
            errors.append(f'powerhint-open-gpu.json action targets unknown node {act["Node"]}')
        elif act['Value'] not in nodes_open[act['Node']]['Values']:
            errors.append(f'powerhint-open-gpu.json action {act["PowerHint"]} uses unknown value {act["Value"]}')
    extra_open_gpu_actions = [
        act for act in ph_open['Actions']
        if act['Node'] == 'GPUMinFreqIndex'
        and act['PowerHint'] in ('CAMERA_STREAMING_MID', 'CAMERA_STREAMING_HIGH')
    ]
    if len(ph_open['Actions']) - len(extra_open_gpu_actions) != len(ph_base['Actions']):
        errors.append('powerhint-open-gpu.json action count differs from powerhint.json outside open-camera GPU ISP hints')
    if ph_open['AdpfConfig'] != ph_base['AdpfConfig']:
        errors.append('powerhint-open-gpu.json AdpfConfig diverged from powerhint.json')


def check_sepolicy(errors):
    ft = (OPEN_GPU_SEPOLICY / 'file.te').read_text(encoding='utf-8')
    fc = (OPEN_GPU_SEPOLICY / 'file_contexts').read_text(encoding='utf-8')
    gc = (OPEN_GPU_SEPOLICY / 'genfs_contexts').read_text(encoding='utf-8')
    te = (OPEN_GPU_SEPOLICY / 'open_gpu.te').read_text(encoding='utf-8')
    pt = (OPEN_GPU_SEPOLICY / 'property.te').read_text(encoding='utf-8')
    pc = (OPEN_GPU_SEPOLICY / 'property_contexts').read_text(encoding='utf-8')
    sc = (OPEN_GPU_SEPOLICY / 'service_contexts').read_text(encoding='utf-8')

    for needle in (
        'type sysfs_mindone_gpu, fs_type, sysfs_type;',
        'type sysfs_mindone_gpu_devfreq, fs_type, sysfs_type;',
    ):
        if needle not in ft:
            errors.append(f'sepolicy/open-gpu/file.te missing {needle}')
    for needle in (
        'genfscon sysfs /devices/platform/soc/13000000.mali u:object_r:sysfs_mindone_gpu:s0',
        'genfscon sysfs /devices/platform/soc/13000000.mali/devfreq/13000000.mali/min_freq u:object_r:sysfs_mindone_gpu_devfreq:s0',
        'genfscon sysfs /devices/platform/soc/13000000.mali/devfreq/13000000.mali/max_freq u:object_r:sysfs_mindone_gpu_devfreq:s0',
        'genfscon sysfs /devices/platform/soc/14000000.dispsys_config/uevent u:object_r:sysfs_mindone_gpu:s0',
    ):
        if needle not in gc:
            errors.append(f'sepolicy/open-gpu/genfs_contexts missing {needle}')
    for needle in (
        'allocator-service\\.minigbm_upstream u:object_r:hal_graphics_allocator_default_exec:s0',
        'libEGL_mesa\\.so u:object_r:same_process_hal_file:s0',
        'libGLESv1_CM_mesa\\.so u:object_r:same_process_hal_file:s0',
        'libGLESv2_mesa\\.so u:object_r:same_process_hal_file:s0',
        'libgallium_dri\\.so u:object_r:same_process_hal_file:s0',
        'vulkan\\.panfrost\\.so u:object_r:same_process_hal_file:s0',
        'mapper\\.minigbm_upstream\\.so u:object_r:same_process_hal_file:s0',
        'libminigbm_gralloc_upstream\\.so u:object_r:same_process_hal_file:s0',
        'libminigbm_gralloc4_utils_upstream\\.so u:object_r:same_process_hal_file:s0',
        'libui\\.so u:object_r:same_process_hal_file:s0',
        'allocator-V[3-9]-ndk\\.so u:object_r:same_process_hal_file:s0',
        'allocator@[2-4]\\.0\\.so u:object_r:same_process_hal_file:s0',
        'libaconfig_storage_read_api_cc\\.so u:object_r:same_process_hal_file:s0',
    ):
        if needle not in fc:
            errors.append(f'sepolicy/open-gpu/file_contexts missing {needle}')
    if 'libdrm\\.so' in fc:
        errors.append('sepolicy/open-gpu/file_contexts duplicates libdrm.so from sepolicy_vndr')
    if 'libOpenCL\\.so' in fc:
        errors.append('sepolicy/open-gpu/file_contexts duplicates libOpenCL.so from sepolicy_vndr')
    if 'allocator-V2-ndk' in fc:
        errors.append('sepolicy/open-gpu/file_contexts duplicates allocator-V2-ndk from system/sepolicy')
    for needle in (
        'allow hal_graphics_allocator_default gpu_device:chr_file rw_file_perms;',
        '} gpu_device:dir r_dir_perms;',
        '} sysfs_mindone_gpu:dir r_dir_perms;',
        '} sysfs_mindone_gpu:file r_file_perms;',
        '} sysfs_mindone_gpu:lnk_file read;',
        '-isolated_app_all',
        'allow hal_power_default sysfs_mindone_gpu_devfreq:file rw_file_perms;',
        'allow vendor_init sysfs_mindone_gpu_devfreq:file setattr;',
        'vendor_mindone_mesa_prop',
        'dri_device:chr_file getattr;',
    ):
        if needle not in te:
            errors.append(f'sepolicy/open-gpu/open_gpu.te missing {needle}')
    if 'dontaudit gpuservice hal_graphics_allocator_service' in te:
        errors.append('sepolicy/open-gpu/open_gpu.te must not mask gpuservice allocator denial; use hal_client_domain in system_ext/private')
    gpu_se = (OPEN_GPU_SYSTEM_EXT_SEPOLICY / 'gpuservice.te').read_text(encoding='utf-8')
    if 'hal_client_domain(gpuservice, hal_graphics_allocator)' not in gpu_se:
        errors.append('sepolicy/open-gpu-system-ext/private/gpuservice.te missing hal_client_domain(gpuservice, hal_graphics_allocator)')
    if 'vendor_restricted_prop(vendor_mindone_minigbm_prop)' not in pt:
        errors.append('sepolicy/open-gpu/property.te missing vendor_restricted_prop(vendor_mindone_minigbm_prop)')
    if 'vendor_restricted_prop(vendor_mindone_mesa_prop)' not in pt:
        errors.append('sepolicy/open-gpu/property.te missing vendor_restricted_prop(vendor_mindone_mesa_prop)')
    if 'vendor.minigbm. u:object_r:vendor_mindone_minigbm_prop:s0 prefix' not in pc:
        errors.append('sepolicy/open-gpu/property_contexts missing vendor.minigbm. prefix')
    if 'vendor.mesa. u:object_r:vendor_mindone_mesa_prop:s0 prefix' not in pc:
        errors.append('sepolicy/open-gpu/property_contexts missing vendor.mesa. prefix')
    if 'mapper/minigbm_upstream u:object_r:hal_graphics_mapper_service:s0' not in sc:
        errors.append('sepolicy/open-gpu/service_contexts missing mapper/minigbm_upstream')


def check_patches_and_ci(errors):
    minigbm_patches = sorted(OPEN_GPU_PATCHES.glob('external_minigbm-upstream-*.patch'))
    mesa_patches = sorted(OPEN_GPU_PATCHES.glob('external_mesa-*.patch'))
    if len(minigbm_patches) != 4:
        errors.append(f'expected 4 minigbm-upstream patches in patches/open-gpu/, got {len(minigbm_patches)}')
    else:
        txt = minigbm_patches[0].read_text(encoding='utf-8')
        for marker in ('-DMTK_MT6789', 'MTK_MT6789_AFBC_MOD', 'SYSTEM_DMA_HEAP_PATH',
                       'DRM_FORMAT_R16', 'panfrost', 'DMA_HEAP_IOCTL_ALLOC',
                       '.bo_release = mediatek_mt6789_bo_destroy',
                       '!defined(MTK_MT6789)', 'data->offsets[0] != 0',
                       'BO_USE_CAMERA_WRITE | BO_USE_HW_VIDEO_DECODER',
                       'BO_USE_CURSOR'):
            if marker not in txt:
                errors.append(f'{minigbm_patches[0].name} missing {marker}')
        txt2 = minigbm_patches[1].read_text(encoding='utf-8')
        for marker in ('MTK_MT6789_AFBC_16X16_MOD', 'AFBC_FORMAT_MOD_BLOCK_SIZE_16x16',
                       'mtk_mt6789_compute_afbc_16x16_metadata'):
            if marker not in txt2:
                errors.append(f'{minigbm_patches[1].name} missing {marker}')
        txt3 = minigbm_patches[2].read_text(encoding='utf-8')
        for marker in ('MTK_MT6789_AFBC_16X16_TILED_MOD', 'AFBC_FORMAT_MOD_TILED',
                       'AFBC_FORMAT_MOD_SC', 'mtk_mt6789_compute_afbc_16x16_tiled_metadata'):
            if marker not in txt3:
                errors.append(f'{minigbm_patches[2].name} missing {marker}')
        txt4 = minigbm_patches[3].read_text(encoding='utf-8')
        for marker in ('drv_modify_combination(drv, DRM_FORMAT_NV12, &metadata,',
                       'BO_USE_SCANOUT', 'BO_USE_HW_VIDEO_DECODER'):
            if marker not in txt4:
                errors.append(f'{minigbm_patches[3].name} missing {marker}')
        if 'enable BO_USE_SCANOUT for MT6789 DRM_FORMAT_NV12' in txt4:
            errors.append(f'{minigbm_patches[3].name} must not claim it enables BO_USE_SCANOUT for NV12; the generic #ifndef MTK_MT8173 calls in mediatek_init already contribute BO_USE_SCANOUT and BO_USE_HW_VIDEO_DECODER to the linear NV12 combination')
    expected_mesa = {
        'external_mesa-0001-': ('AFBC_FORMAT_MOD_BLOCK_SIZE_32x8', 'align < 1024u ? 1024u : align'),
        'external_mesa-0002-': ('VA_MEMORY_ACCESS_FORCE', 'panlib_v9_draw_indirect_patch', 'index_max_count', 'bi_emit_shift64'),
        'external_mesa-0003-': ('jm_archs = [6, 7, 9]', 'MALI_JOB_TYPE_MALLOC_VERTEX', 'PANFROST_JD_REQ_CYCLE_COUNT', 'v9_emit_malloc_vertex_job', 'need_cycle_count', 'render_target_mask = rt_written | rt_read', 'index_max_count', 'if (PAN_ARCH >= 9)'),
        'external_mesa-0004-': ('PANVK_POOL_CACHE_MAX_MB', 'DEBUG_GET_ONCE_NUM_OPTION(pool_cache_max_mb', 'pool_cached_bytes', 'panvk_pool_return_bos', 'bool evictable', '!pooled_bo->evictable'),
        'external_mesa-0005-': ('MESON_GEN_PKGCONFIGS += ui libzstd:1.5.7',),
        'external_mesa-0006-': ('batch->resources[stage]', 'PAN_BO_CACHE_MAX_MAPPED_BYTES', 'push_staging[PAN_MAX_PUSH]', 'pan_fau_emit_const(fau, 0)', 'bi_imm_f32(-0.5f)', '-O2 -Os'),
        'external_mesa-0007-': ('st_link_pipe_shaders', 'panfrost_preprocess_shader_nir', 'nir_preprocessed', 'res.info.varyings.formats', '262144'),
        'external_mesa-0008-': ('panfrost_release_uncompiled_nir', 'panfrost_store_serialized_nir', 'nir_deserialize', 'serialized_nir', 'serialized_preprocessed'),
        'external_mesa-0009-': ('AFBC_PARTIAL_CONVERT_THRESHOLD 2', 'afbc_partial_updates', 'PIPE_CONTEXT_REALTIME_PRIORITY', 'job_staging', '-mtune=cortex-a76'),
        'external_mesa-0010-': ('panfrost_pool_alloc_aligned_fast', 'batch_pool_slab_size', 'fau_contiguous_cb0', 'mvj_cache'),
        'external_mesa-0011-': ('panfrost_pool_flush_maps', 'fcvt %h0, %s1', 'active_prim_queries', 'util_range_remap_slow'),
        'external_mesa-0012-': ('panfrost_v9_draw_const_only_fast', 'fast_const_only', 'fau_cb0_runs', 'need_sysval_ubo'),
        'external_mesa-0013-': ('transient_offset', 'can_reuse', 'PAN_BO_CACHE_MAX_MAPPED_BYTES (8 * 1024 * 1024)'),
        'external_mesa-0014-': ('supports_rw_split', 'M_PURGE', '_mesa_is_gles', 'bool alpha_one'),
        'external_mesa-0015-': ('panfrost_invalidate_surface_level', 'filter_vtc_only', 'PAN_BO_CACHE_MAX_BYTES', 'nr_vtc_write_bos', 'alpha_one_store', 'fb->draw_extent.maxx > orig_maxx'),
        'external_mesa-0016-': ('disk_cache_enabled_for_gpu', 'disk_cache_is_active', '/data/misc/surfaceflinger', 'panvk_v9_can_keep_compute_barrier', 'dispatch_copy_buffer_chunks', 'ssbo_writable_mask', 'compute_barrier_dep', 'zero_tls_gpu'),
        'external_mesa-0017-': ('.KHR_robustness2 = PAN_ARCH >= 9,', '.EXT_robustness2 = PAN_ARCH >= 9,', '.EXT_rasterization_order_attachment_access = PAN_ARCH >= 9,', '.ARM_rasterization_order_attachment_access = PAN_ARCH >= 9,', '.nullDescriptor = PAN_ARCH >= 9,', '.rasterizationOrderColorAttachmentAccess = PAN_ARCH >= 9,'),
        'external_mesa-0018-': ('last_tls_wls_job', 'VK_PIPELINE_STAGE_2_TRANSFER_BIT', 'VK_IMAGE_LAYOUT_UNDEFINED', 'batch->vtc_jc.job_index >= 256', 'if (cs->info.wls_size)', '.prealloc = false,', 'nir_remove_dead_variables, nir_var_mem_shared', 'panvk_v9_dep_is_noop', 'panvk_v9_barrier_is_noop', 'explicit_ro_l1_access'),
        'external_mesa-0019-': ('memory_read : BI_NUM_SLOTS', 'memory_write : BI_NUM_SLOTS', 'bi_is_memory_read', 'bi_is_memory_write', 'bi_is_scheduling_barrier(I)', 'struct bi_vectorize_ctx', '.cb_data = &vec_ctx', 'pending_loads', 'add_pending_load_deps', 'cmd_desc_state_bind_sets', 'dyn_buf_offsets[set_idx][b] != offset', 'return combined_align >= util_next_power_of_two(bytes);', 'vs_valid'),
        'external_mesa-0020-': ('DRM_PANFROST_PARAM_SUBMIT_CAPS_EXT', 'PANFROST_SUBMIT_CAP_L2_HINT  (1ULL << 1)', 'PANFROST_JD_REQ_END_NO_FLUSH (1 << 3)', 'PANFROST_JD_REQ_START_NO_INV (1 << 4)', 'panvk_query_submit_caps', 'supports_l2_hint', 'nr_job_batches', 'l2_chain_end', '!PANVK_DEBUG(SYNC) && !PANVK_DEBUG(DUMP);'),
        'external_mesa-0021-': ('uint32_t afbc_align_w = 0, afbc_align_h = 0;', 'pan_image_view_get_color_plane(&iview->pview)', 'pan_afbc_renderblock_size(mod)', 'afbc_align_w = MAX2(afbc_align_w, rb.width);', 'afbc_align_h = MAX2(afbc_align_h, rb.height);', 'render->fb.layout.tiling_area_px = pan_fb_bbox_align(', 'render->fb.layout.tiling_area_px = pan_fb_bbox_clamp('),
        'external_mesa-0022-': ('panvk_non_coherent_atom_size(void)', 'granularity < 64 ? 64 : granularity', '.nonCoherentAtomSize = panvk_non_coherent_atom_size(),', '!PANVK_DEBUG(NO_WB_MMAP) && !PANVK_DEBUG(DUMP) &&', 'PAN_KMOD_BO_FLAG_WB_MMAP'),
        'external_mesa-0023-': ('bi_takes_fabs(unsigned arch, bi_instr *I, bi_index repl, unsigned s)', 'bi_takes_fneg(unsigned arch, bi_instr *I, unsigned s)', 'case BI_OPCODE_FREXPM_F32:', 'case BI_OPCODE_FREXPM_V2F16:', 'case BI_OPCODE_FREXPE_F32:', 'case BI_OPCODE_FREXPE_V2F16:', 'return arch <= 8;', '+   case BI_OPCODE_FREXPE_V2F16:\n+      return false;\n+   case BI_OPCODE_FREXPM_F32:'),
    }
    if len(mesa_patches) != len(expected_mesa):
        errors.append(f'expected {len(expected_mesa)} mesa patches in patches/open-gpu/, got {len(mesa_patches)}')
    for prefix, markers in expected_mesa.items():
        matched = [p for p in mesa_patches if p.name.startswith(prefix)]
        if len(matched) != 1:
            errors.append(f'expected exactly 1 patch starting with {prefix} in patches/open-gpu/')
            continue
        txt = matched[0].read_text(encoding='utf-8')
        for marker in markers:
            if marker not in txt:
                errors.append(f'{matched[0].name} missing {marker}')
        if 'SINCOS_BIAS_V9' in txt:
            errors.append(f'{matched[0].name} must not override Valhall SINCOS_BIAS with SINCOS_BIAS_V9 (0x48C00000 breaks FSIN_TABLE.u6)')
        if prefix in ('external_mesa-0002-', 'external_mesa-0003-') and 'no_tiler_chain' in txt:
            errors.append(f'{matched[0].name} must not disable JM tiler chaining via no_tiler_chain')
        if prefix in ('external_mesa-0015-', 'external_mesa-0021-') and (
                'MAX2(rb.width, pan_afbc_superblock_width(mod))' in txt or
                'MAX2(rb.height, pan_afbc_superblock_height(mod))' in txt):
            errors.append(f'{matched[0].name} must use pan_afbc_renderblock_size() directly; it already keeps the superblock width and rounds the superblock height up to the 16-pixel render tile, so the MAX2 against the superblock extent is dead')
        if prefix == 'external_mesa-0019-' and (
                'return combined_align >= 4;' in txt or
                'return combined_align >= 2;' in txt):
            errors.append(f'{matched[0].name} must not vectorize Valhall memory accesses below next-power-of-two natural alignment; bi_optimize_late() runs after nir_lower_mem_access_bit_sizes(), so an under-aligned access straddles a 16-byte line on Mali-G57 with nothing left to split it')
        if prefix == 'external_mesa-0019-' and 'if (set->layout->dyn_buf_count > 0)' in txt:
            errors.append(f'{matched[0].name} must not mark the descriptor state dirty for every set that owns dynamic buffers; the per-offset comparison loop is what deduplicates unchanged dynamic offsets')
        if prefix == 'external_mesa-0020-' and 'PANFROST_JD_REQ_END_NO_FLUSH;' in txt and 'if (l2_hint) {' not in txt:
            errors.append(f'{matched[0].name} must emit the L2 hints only when the kernel advertises PANFROST_SUBMIT_CAP_L2_HINT')
        if prefix == 'external_mesa-0020-':
            event_ops_at = txt.find('struct panvk_cmd_event_op) != 0')
            skip_jobless_at = txt.find('!batch->vtc_jc.first_job && !batch->frag_jc.first_job')
            if event_ops_at < 0 or skip_jobless_at < 0 or event_ops_at > skip_jobless_at:
                errors.append(f'{matched[0].name} must test batch->event_ops before skipping job-less batches, so a batch whose whole content is vkCmdSetEvent still ends the L2 hint chain and vkGetEventStatus cannot observe stale GPU L2 data')
        if prefix == 'external_mesa-0021-' and ('afbc_mods' in txt or 'needs_load = false' in txt):
            errors.append(f'{matched[0].name} must not drop loadOp=CLEAR by switching the batch to spill loads; grow tiling_area_px and let border_load preload the superblock remainder')

    ap = APPLY_PATCHES.read_text(encoding='utf-8')
    if '"$PATCHDIR/open-gpu"/*.patch' not in ap or '"optional"' not in ap or 'missing_optional' not in ap:
        errors.append('apply-patches.sh does not handle optional/required patches/open-gpu/*.patch safely')

    runner_tools = CI_RUNNER_TOOLS.read_text(encoding='utf-8')
    runner_dev = CI_RUNNER_DEVICE.read_text(encoding='utf-8')
    if runner_tools != runner_dev:
        errors.append('tools/gcp-los-ci/build-vm-runner.sh and device/ikko/mindone/ci/gcp/build-vm-runner.sh differ')
    if CI_PRUNE_TOOLS.read_text(encoding='utf-8') != CI_PRUNE_DEVICE.read_text(encoding='utf-8'):
        errors.append('tools/gcp-los-ci/prune-open-hal-vendor.py and device/ikko/mindone/ci/gcp/prune-open-hal-vendor.py differ')
    wf = CI_WORKFLOW.read_text(encoding='utf-8')
    for marker in ('MINDONE_OPEN_GPU_VULKAN', 'none|panvk', 'MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost'):
        if marker not in wf:
            errors.append(f'gcp-los24-build.yml missing {marker}')
    for marker in (
        'OPEN_GPU_MODE="mali_ddk"',
        'OPEN_GPU_VULKAN_MODE="none"',
        'OPEN_GRALLOC_MODE="vendor"',
        'MINDONE_OPEN_GPU_VULKAN',
        'MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost',
        'LineageOS/android_external_mesa',
        'LineageOS/android_prebuilts_mesa-build-dep',
        'LineageOS/android_external_minigbm-upstream',
        'mtk_regulator_coupler_mt6789.ko',
        'mt6358_regulator.ko',
        'modules.load.recovery',
        'gpu-sched.ko',
        'panfrost_mt6789.ko',
        'mindone-panfrost.dtbo',
        'mindone-camera-open.dtbo',
        'bl2_ext-compatible open-camera dtbo.img',
        'non-bl2_ext fixups',
        'gpio_init_default',
        'experimental rom_only requires kernel_release_tag',
        'fdtoverlay',
        '/__symbols__',
        'OPEN_CL_TARBALL',
        'vendor/ikko/mindone/open-cl',
        'ninja-build pkg-config python3-mako python3-packaging python3-yaml',
    ):
        if marker not in runner_tools:
            errors.append(f'build-vm-runner.sh missing {marker}')


def check_blob_retirement(errors):
    tree = ast.parse(EXTRACT_FILES.read_text(encoding='utf-8'))
    sets = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name.startswith('OPEN_') and name.endswith('_PATHS'):
                sets[name] = set(ast.literal_eval(node.value))

    for req in (
        'OPEN_GPU_DROPPED_STOCK_PATHS',
        'OPEN_GPU_DROPPED_DONOR_PATHS',
        'OPEN_GRALLOC_DROPPED_DONOR_PATHS',
        'OPEN_GRAPHICS_SHARED_DROPPED_DONOR_PATHS',
    ):
        if req not in sets:
            errors.append(f'extract-files.py missing {req}')
            return 0

    stock_paths = set().union(*parse_list_paths(STOCK_LIST))
    if not sets['OPEN_GPU_DROPPED_STOCK_PATHS'] <= stock_paths:
        errors.append('OPEN_GPU_DROPPED_STOCK_PATHS has paths absent from proprietary-files.txt')

    donor_entries = parse_list_paths(DONOR_GRAPHICS)
    donor_all = set().union(*donor_entries)
    for name in ('OPEN_GPU_DROPPED_DONOR_PATHS', 'OPEN_GRALLOC_DROPPED_DONOR_PATHS',
                 'OPEN_GRAPHICS_SHARED_DROPPED_DONOR_PATHS'):
        drop = sets[name]
        unknown = sorted(drop - donor_all)
        if unknown:
            errors.append(f'{name} contains non-graphics donor paths: {unknown}')
        for entry in donor_entries:
            overlap = entry & drop
            if overlap and overlap != entry:
                errors.append(f'{name} partially drops multi-path donor entry: {sorted(entry)}')

    full_union = (
        sets['OPEN_HWC_DROPPED_DONOR_PATHS']
        | sets['OPEN_CAMERA_DROPPED_DONOR_PATHS']
        | sets['OPEN_GPU_DROPPED_DONOR_PATHS']
        | sets['OPEN_GRALLOC_DROPPED_DONOR_PATHS']
        | sets['OPEN_GRAPHICS_SHARED_DROPPED_DONOR_PATHS']
    )
    if full_union != donor_all:
        errors.append(
            f'full open graphics union does not match donor-a075f-graphics.txt: '
            f'missing={sorted(donor_all - full_union)} extra={sorted(full_union - donor_all)}'
        )
    return len(donor_entries)


def main():
    errors = []
    check_files(errors)
    if errors:
        print('open_gpu_wiring_check FAILED:')
        for e in errors:
            print(f'- {e}')
        return 1

    check_props(errors)
    check_makefiles(errors)
    check_sepolicy(errors)
    check_patches_and_ci(errors)
    retired_entries = check_blob_retirement(errors)

    if errors:
        print('open_gpu_wiring_check FAILED:')
        for e in errors:
            print(f'- {e}')
        return 1

    mesa_count = len(list(OPEN_GPU_PATCHES.glob('external_mesa-*.patch')))
    print(
        f'PASS open_gpu_wiring_check: default Mali DDK/vendor-gralloc invariance verified '
        f'({len(SHIPPING_GPU_PROPS)} shipping GPU props in vendor-mali-ddk.prop, Vulkan XMLs + '
        f'libOpenCL.so + libged intact); opt-in MINDONE_OPEN_GPU=panfrost (GLES 3.1) + '
        f'MINDONE_OPEN_GPU_VULKAN=panvk (PanVK v9 Vulkan 1.4 + Level 0 + {mesa_count} Mesa patches) + '
        f'MINDONE_OPEN_GRALLOC=minigbm + 7 sepolicy/open-gpu files + synced CI scripts + '
        f'100% donor-a075f-graphics retirement ({retired_entries}/63 entries + libOpenCL.so)'
    )
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
