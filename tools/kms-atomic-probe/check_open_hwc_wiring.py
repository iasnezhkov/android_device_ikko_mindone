#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import ast
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

DEVICE_DIR = Path(__file__).resolve().parents[2]

BOARD_CONFIG = DEVICE_DIR / 'BoardConfig.mk'
DEVICE_MK = DEVICE_DIR / 'device.mk'
EXTRACT_FILES = DEVICE_DIR / 'extract-files.py'
DONOR_GRAPHICS = DEVICE_DIR / 'proprietary-files-donor-a075f-graphics.txt'
VENDOR_PROP = DEVICE_DIR / 'vendor.prop'
MTK_HWC_PROP = DEVICE_DIR / 'vendor-mtk-hwc.prop'
OPEN_HWC_PROP = DEVICE_DIR / 'vendor-open-hwc.prop'
DONOR_AUX_MANIFEST = DEVICE_DIR / 'configs/vintf/manifest_donor_graphics_aux.xml'
DPU_OPEN_HWC = DEVICE_DIR / 'configs/gralloc/dpu_open_hwc.xml'
DPU_LINEAR_RETIRED = DEVICE_DIR / 'configs/gralloc/dpu_linear.xml'
OPEN_HWC_SEPOLICY = DEVICE_DIR / 'sepolicy/open-hwc'
OPEN_HWC_SEPOLICY_FILES = ['open_hwc.te', 'property.te', 'property_contexts', 'file_contexts']
OPEN_HWC_COMPOSER = 'android.hardware.composer.hwc3-service.drm'
OPEN_HWC_COMPOSER_EXEC = re.compile(
    '^' + re.escape('/vendor/bin/hw/' + OPEN_HWC_COMPOSER.replace('.', r'\.')) +
    r'\s+u:object_r:hal_graphics_composer_default_exec:s0\s*$', re.M)
OPEN_HWC_INTERNAL_PROP = 'vendor_mindone_open_hwc_prop'
OPEN_HWC_RETIRED_GRALLOC_PROP = 'vendor_mindone_open_hwc_gralloc_prop'
OPEN_HWC_ALLOWED_AFBC = {'AFBC_32X8', 'AFBC_BLOCK_SPLIT'}
DONOR_DPU = (
    Path(os.environ['MINDONE_DONOR_A075F_ROOT']) / 'vendor/etc/gralloc/dpu.xml'
    if os.environ.get('MINDONE_DONOR_A075F_ROOT')
    else None
)

FLAG_DEFAULTS = [
    ('MINDONE_OPEN_HWC', 'false'),
    ('MINDONE_OPEN_GRALLOC', 'vendor'),
    ('MINDONE_OPEN_GPU', 'mali_ddk'),
    ('MINDONE_OPEN_CAMERA', 'vendor'),
]

SHIPPING_PROPS = {
    'ro.hardware.hwcomposer': 'mtk_common',
    'debug.mediatek.disp_decompress': '1',
    'ro.surface_flinger.enable_layer_caching': 'false',
}

OPEN_HWC_GUARDED_BOARD = [
    'vendor-open-hwc.prop',
    'sepolicy/open-hwc',
]

OPEN_HWC_GUARDED_DEVICE = [
    OPEN_HWC_COMPOSER,
    'configs/gralloc/dpu_open_hwc.xml',
]

SHIPPING_ONLY_BOARD = [
    'vendor-mtk-hwc.prop',
    'configs/vintf/manifest_donor_graphics_aux.xml',
]

REQUIRED_OPEN_PROPS = {
    'vendor.hwc.drm.device': '/dev/dri/card0',
    'ro.vendor.hwc.use_overlay_planes': '1',
    'vendor.hwc.drm.scale_with_gpu': '0',
    'vendor.hwc.drm.flattening': '0',
    'ro.vendor.hwc.drm.present_fence_not_reliable': '0',
    'debug.mediatek.disp_decompress': '1',
    'debug.sf.treat_170m_as_sRGB': '1',
    'ro.surface_flinger.enable_layer_caching': 'false',
}

RETIRED_FAKE_PROPS = [
    'ro.vendor.arm.gralloc.disable_afbc',
    'vendor.gralloc.disable_afbc',
    'ro.vendor.debug.gpud.gralloc.fbc.disable',
    'vendor.hwc.drm.use_overlay_planes',
    'vendor.hwc.drm.present_fence_not_reliable',
]

OPEN_HWC_KEPT_DONOR_PATHS = [
    'vendor/lib64/mt6789/libmml.so',
    'vendor/lib64/libmml.so',
]

DONOR_COMPOSER_SPLIT = [
    'vendor/bin/hw/android.hardware.graphics.composer@3.4-service',
    'vendor/etc/init/android.hardware.graphics.composer@3.4-service.rc',
    'vendor/etc/vintf/manifest/manifest_hwcomposer.xml',
    'vendor/lib64/hw/hwcomposer.mtk_common.so',
    'vendor/lib64/hw/libsimplehwc.so',
    'vendor/lib64/libcomposer_ext.so',
    'vendor/bin/hw/vendor.mediatek.hardware.mmagent-service',
    'vendor/bin/hw/vendor.mediatek.hardware.mms-service',
    'vendor/etc/gralloc/dpu.xml',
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


def open_hwc_branches(text):
    on = conditional_blocks(text, 'MINDONE_OPEN_HWC', 'ifeq', 'true')
    off = conditional_blocks(text, 'MINDONE_OPEN_HWC', 'ifneq', 'true')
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


def run_make_guard(gralloc, gpu, camera, hwc='true'):
    with tempfile.TemporaryDirectory() as tmp:
        makefile = Path(tmp) / 'Makefile'
        guard = re.search(
            r'ifeq \(\$\(MINDONE_OPEN_GRALLOC\),minigbm\).*?\nendif\nendif\n',
            BOARD_CONFIG.read_text(encoding='utf-8'), re.S)
        if guard is None:
            return None, 'coupling guard block not found in BoardConfig.mk'
        makefile.write_text(
            f'MINDONE_OPEN_GRALLOC := {gralloc}\n'
            f'MINDONE_OPEN_GPU := {gpu}\n'
            f'MINDONE_OPEN_CAMERA := {camera}\n'
            f'MINDONE_OPEN_HWC := {hwc}\n' + guard.group(0) + 'all:\n\t@echo ACCEPTED\n',
            encoding='utf-8')
        proc = subprocess.run(['make', '-f', str(makefile), '--no-print-directory', 'all'],
                              capture_output=True, text=True, cwd=tmp)
        return proc.returncode, (proc.stdout + proc.stderr)


def dropped_donor_paths():
    tree = ast.parse(EXTRACT_FILES.read_text(encoding='utf-8'))
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and
                target.id == 'OPEN_HWC_DROPPED_DONOR_PATHS' for target in node.targets):
            return set(ast.literal_eval(node.value))
    return None


def donor_install_paths(path):
    out = set()
    for line in path.read_text(encoding='utf-8').splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        spec = line.split('|')[0].split(';')
        dst = spec[0].split(':')[-1]
        out.add(dst)
        for arg in spec[1:]:
            if arg.startswith('SYMLINK='):
                for alias in arg[len('SYMLINK='):].split(','):
                    out.add(alias if '/' in alias else str(Path(dst).parent / alias))
    return out


def check_files(errors):
    for path in [BOARD_CONFIG, DEVICE_MK, EXTRACT_FILES, DONOR_GRAPHICS, VENDOR_PROP,
                 MTK_HWC_PROP, OPEN_HWC_PROP, DONOR_AUX_MANIFEST, DPU_OPEN_HWC]:
        if not path.is_file():
            errors.append(f'missing {path.relative_to(DEVICE_DIR)}')
    if DPU_LINEAR_RETIRED.exists():
        errors.append('retired configs/gralloc/dpu_linear.xml still exists')
    if not OPEN_HWC_SEPOLICY.is_dir():
        errors.append('missing sepolicy/open-hwc')
    else:
        for name in OPEN_HWC_SEPOLICY_FILES:
            if not (OPEN_HWC_SEPOLICY / name).is_file():
                errors.append(f'missing sepolicy/open-hwc/{name}')
    if (DEVICE_DIR / 'configs/vintf/manifest_open_hwc.xml').is_file():
        errors.append('configs/vintf/manifest_open_hwc.xml duplicates the composer3 '
                      f'vintf_fragments shipped by {OPEN_HWC_COMPOSER}')
    patches = sorted((DEVICE_DIR / 'patches').glob('external_drm_hwcomposer-0001-*.patch'))
    if not patches:
        errors.append('missing patches/external_drm_hwcomposer-0001-*.patch for MT6789 backend')
    else:
        patch_text = patches[0].read_text(encoding='utf-8')
        for marker in (
            'MediatekBackend',
            'max_usable_planes',
            'IN_FORMATS',
            '!constraints.seamlessRequired',
            '!command.activeConfig->seamlessRequired',
            'int64_t GetLastVsyncTimestamp()',
            'int64_t VSyncWorker::GetLastVsyncTimestamp()',
            'int64_t last_vsync_ts = vsync_worker_->GetLastVsyncTimestamp();',
            'if (!enabled && vsync_worker_)',
            'vsync_worker_->SetVsyncTimestampTracking(false);',
            'ProcessCapacityHigh HighPerformance',
            'static constexpr size_t kPrimaryOvlPlanes = 6;',
        ):
            if marker not in patch_text:
                errors.append(f'{patches[0].name} missing required fix: {marker}')
    patch3 = sorted((DEVICE_DIR / 'patches').glob('external_drm_hwcomposer-0003-*.patch'))
    if not patch3:
        errors.append('missing patches/external_drm_hwcomposer-0003-*.patch for solid-color, MDP scroll and prior-frame reaping')
    else:
        patch3_text = patch3[0].read_text(encoding='utf-8')
        for marker in (
            'TryCleanupSignaledPriorFrame',
            'UpdateMdpIdleReap',
            'already_signaled',
        ):
            if marker not in patch3_text:
                errors.append(f'{patch3[0].name} missing required fix: {marker}')
        for banned in (
            'SCHED_OTHER',
            'kIdleReapDelay',
            'cleanup_armed_',
            'setpriority(PRIO_PROCESS, 0, -4)',
            'sp.sched_priority = 0;',
            'sp.sched_priority = 1;',
        ):
            if banned in patch3_text:
                errors.append(f'{patch3[0].name} re-adds the hwc-atomic/hwc-vsync priority and idle '
                              f'reap-delay regression: {banned}; both threads must stay SCHED_FIFO '
                              'priority 2 and the atomic worker must block on the present fence')
    patch4 = sorted((DEVICE_DIR / 'patches').glob('external_drm_hwcomposer-0004-*.patch'))
    if not patch4:
        errors.append('missing patches/external_drm_hwcomposer-0004-*.patch for wake vsync and dim layer offload')
    else:
        patch4_text = patch4[0].read_text(encoding='utf-8')
        for marker in (
            'ResetTimestampTracking',
            'SetPendingWakeFence',
            'CreateDimInstance',
            'DRM_FORMAT_C8',
            'DIM_COLOR',
            'IsMediatekDimLayer',
            'IsTransparentSolidColor',
            'IsMediatekTransparentSolidLayer',
            'kMtkMdpSingleLayerPixelBudget',
        ):
            if marker not in patch4_text:
                errors.append(f'{patch4[0].name} missing required fix: {marker}')
    patch5 = sorted((DEVICE_DIR / 'patches').glob('external_drm_hwcomposer-0005-*.patch'))
    if not patch5:
        errors.append('missing patches/external_drm_hwcomposer-0005-*.patch for RGB solid-color, occlusion, RSZ0 and wake fence fixes')
    else:
        patch5_text = patch5[0].read_text(encoding='utf-8')
        for marker in (
            'GetSolidDimParams',
            'IsOpaqueSolidColor',
            'IsZeroAlphaDeviceLayer',
            'IsOpaqueOccluder',
            'AcceptTypeChange',
            'AidlIsSolidDataspaceSupported',
            'AidlHasNonIdentityColorTransform',
            'occluded_solid_layers',
            'lock.unlock();',
            'pending_wake_fence_',
            'PollPendingWakeFence',
            'sync_wait(*pending_wake_fence_, 0) == 0',
            'flattened_for_idle_',
            'kFlatteningTimeout * 3',
            'for (int slice = 0; slice < 2; ++slice) {',
        ):
            if marker not in patch5_text:
                errors.append(f'{patch5[0].name} missing required fix: {marker}')


def check_guards(errors, board_text, device_text):
    for var, default in FLAG_DEFAULTS:
        for name, text in [('BoardConfig.mk', board_text), ('device.mk', device_text)]:
            if f'{var} ?= {default}' not in text:
                errors.append(f'{name} does not default {var} to {default}')

    board_opt_in, board_shipping = open_hwc_branches(board_text)
    device_opt_in, device_shipping = open_hwc_branches(device_text)

    for marker in OPEN_HWC_GUARDED_BOARD:
        if marker not in board_opt_in:
            errors.append(f'BoardConfig.mk does not add {marker} inside MINDONE_OPEN_HWC=true')
        if board_text.count(marker) != board_opt_in.count(marker):
            errors.append(f'BoardConfig.mk references {marker} outside MINDONE_OPEN_HWC=true')
    for marker in OPEN_HWC_GUARDED_DEVICE:
        if marker not in device_opt_in:
            errors.append(f'device.mk does not add {marker} inside MINDONE_OPEN_HWC=true')
        if device_text.count(marker) != device_opt_in.count(marker):
            errors.append(f'device.mk references {marker} outside MINDONE_OPEN_HWC=true')
    for marker in SHIPPING_ONLY_BOARD:
        if marker not in board_shipping:
            errors.append(f'BoardConfig.mk does not keep {marker} on the shipping branch')
        if board_text.count(marker) != board_shipping.count(marker):
            errors.append(f'BoardConfig.mk references {marker} outside MINDONE_OPEN_HWC != true')


def check_prop_order(errors, board_text):
    lines = board_text.splitlines()
    base = [i for i, line in enumerate(lines)
            if line.strip() == 'TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop']
    opt_in = [i for i, line in enumerate(lines)
              if line.strip() == 'TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-open-hwc.prop']
    shipping = [i for i, line in enumerate(lines)
                if line.strip() == 'TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-mtk-hwc.prop']
    if len(base) != 1 or len(opt_in) != 1 or len(shipping) != 1:
        errors.append('BoardConfig.mk must append vendor.prop, vendor-open-hwc.prop and '
                      'vendor-mtk-hwc.prop exactly once each')
        return
    if opt_in[0] < base[0]:
        errors.append('vendor-open-hwc.prop is appended before vendor.prop')
    if shipping[0] < base[0]:
        errors.append('vendor-mtk-hwc.prop is appended before vendor.prop')


def check_props(errors):
    base, base_dup = read_props(VENDOR_PROP)
    mtk, mtk_dup = read_props(MTK_HWC_PROP)
    opn, open_dup = read_props(OPEN_HWC_PROP)
    for name, dups in (('vendor.prop', base_dup), ('vendor-mtk-hwc.prop', mtk_dup),
                       ('vendor-open-hwc.prop', open_dup)):
        if dups:
            errors.append(f'{name} defines {sorted(set(dups))} more than once')

    if set(mtk) != set(SHIPPING_PROPS):
        errors.append(f'vendor-mtk-hwc.prop must carry exactly {sorted(SHIPPING_PROPS)}, '
                      f'found {sorted(mtk)}')
    for key, value in SHIPPING_PROPS.items():
        if key in base:
            errors.append(f'vendor.prop still defines {key}, it belongs in vendor-mtk-hwc.prop')
        if mtk.get(key) != value:
            errors.append(f'vendor-mtk-hwc.prop changed the shipping value of {key}: '
                          f'{mtk.get(key)} instead of {value}')

    shipping_keys = set(base) | set(mtk)
    if set(base) & set(mtk):
        errors.append(f'vendor-mtk-hwc.prop redefines shipping keys: {sorted(set(base) & set(mtk))}')
    collisions = sorted(set(base) & set(opn))
    if collisions:
        errors.append(f'vendor-open-hwc.prop redefines vendor.prop keys: {collisions}')

    for key, value in REQUIRED_OPEN_PROPS.items():
        if opn.get(key) != value:
            errors.append(f'vendor-open-hwc.prop is missing {key}={value}')
    for key in RETIRED_FAKE_PROPS:
        if key in opn:
            errors.append(f'vendor-open-hwc.prop still sets {key}, which no donor binary reads')
    if 'ro.hardware.hwcomposer' in opn:
        errors.append('vendor-open-hwc.prop must not point ro.hardware.hwcomposer at a '
                      'passthrough HWC that the opt-in build does not install')
    return shipping_keys, mtk, opn


def check_manifests(errors):
    board_text = BOARD_CONFIG.read_text(encoding='utf-8')
    declared = []
    for match in re.finditer(r'DEVICE_MANIFEST_FILE \+= \$\(DEVICE_PATH\)/(\S+)', board_text):
        path = DEVICE_DIR / match.group(1)
        if not path.is_file():
            errors.append(f'DEVICE_MANIFEST_FILE points at a missing {match.group(1)}')
            continue
        text = path.read_text(encoding='utf-8')
        if 'IComposer/default' in text:
            declared.append(match.group(1))
    if declared:
        errors.append('a device VINTF manifest still declares IComposer/default, which would '
                      f'fight the composer3 service fragment: {declared}')
    aux = DONOR_AUX_MANIFEST.read_text(encoding='utf-8')
    for name in ('vendor.mediatek.hardware.composer_ext', 'vendor.mediatek.hardware.mmagent',
                 'vendor.mediatek.hardware.mms'):
        if name not in aux:
            errors.append(f'manifest_donor_graphics_aux.xml no longer declares {name}')


def check_dpu_open_hwc(errors):
    dpu = ET.parse(DPU_OPEN_HWC).getroot()
    features = [(f.get('name'), f.get('permission')) for f in dpu.iter('feature')]
    perm_map = dict(features)
    for req in sorted(OPEN_HWC_ALLOWED_AFBC):
        if perm_map.get(req) != 'RW':
            errors.append(f'configs/gralloc/dpu_open_hwc.xml must set {req}="RW" for MT6789 OVL AFBC 32x8')
    unsafe = [name for name, perm in features
              if (name.startswith('AFBC') or name.startswith('AFRC') or name.startswith('YUV_BL')
                  or name == 'FORMAT_R16G16B16A16_FLOAT')
              and name not in OPEN_HWC_ALLOWED_AFBC and perm != 'NO']
    if unsafe:
        errors.append(f'configs/gralloc/dpu_open_hwc.xml advertises unsupported DPU modes {unsafe}')
    if DONOR_DPU is None or not DONOR_DPU.is_file():
        return f'{len(features)} features ({len(OPEN_HWC_ALLOWED_AFBC)} AFBC 32x8 RW), donor dpu.xml unavailable for schema diff'
    donor = ET.parse(DONOR_DPU).getroot()
    donor_features = [(f.get('name'), f.get('permission')) for f in donor.iter('feature')]
    if dpu.tag != donor.tag or dpu.attrib != donor.attrib:
        errors.append('configs/gralloc/dpu_open_hwc.xml root element does not match donor dpu.xml')
    if [name for name, _ in features] != [name for name, _ in donor_features]:
        errors.append('configs/gralloc/dpu_open_hwc.xml feature list does not match donor dpu.xml')
    changed = [name for (name, mine), (_, theirs) in zip(features, donor_features)
               if mine != theirs]
    return (f'{len(features)} features match donor dpu.xml, '
            f'{len(OPEN_HWC_ALLOWED_AFBC)} AFBC 32x8 RW, '
            f'{len(changed)} unsupported modes forced to NO')


def prop_grants(text, prop):
    grants = {}
    for match in re.finditer(r'(get|set)_prop\(\s*(\{[^}]*\}|\w+)\s*,\s*' + prop + r'\)', text):
        grants.setdefault(match.group(1), set()).update(match.group(2).strip('{} \n').split())
    return grants


def check_sepolicy(errors):
    te = (OPEN_HWC_SEPOLICY / 'open_hwc.te').read_text(encoding='utf-8')
    if 'allow hal_graphics_composer_default dri_device:chr_file rw_file_perms;' not in te:
        errors.append('sepolicy/open-hwc misses dri_device:chr_file rw_file_perms')
    if 'gpu_device:chr_file rw_file_perms' not in te:
        errors.append('sepolicy/open-hwc misses gpu_device:chr_file rw_file_perms')
    if 'allow hal_graphics_composer_default mtk_mdp_device:chr_file rw_file_perms;' not in te:
        errors.append('sepolicy/open-hwc misses mtk_mdp_device:chr_file rw_file_perms')
    if 'allow hal_graphics_composer_default dmabuf_system_heap_device:chr_file r_file_perms;' not in te:
        errors.append('sepolicy/open-hwc misses dmabuf_system_heap_device:chr_file r_file_perms')

    internal = prop_grants(te, OPEN_HWC_INTERNAL_PROP)
    if 'hal_graphics_composer_default' not in internal.get('get', set()):
        errors.append('sepolicy/open-hwc misses the composer get_prop rule')
    for domain in internal.get('get', set()) | internal.get('set', set()):
        if domain not in ('hal_graphics_composer_default', 'vendor_init'):
            errors.append(f'sepolicy/open-hwc grants {domain} access to a vendor_internal_prop; '
                          'a coredomain such as surfaceflinger trips the AOSP neverallow')

    if OPEN_HWC_RETIRED_GRALLOC_PROP in te:
        errors.append(f'sepolicy/open-hwc/open_hwc.te still references retired {OPEN_HWC_RETIRED_GRALLOC_PROP}')

    prop_te = (OPEN_HWC_SEPOLICY / 'property.te').read_text(encoding='utf-8')
    if f'vendor_internal_prop({OPEN_HWC_INTERNAL_PROP})' not in prop_te:
        errors.append(f'sepolicy/open-hwc/property.te does not declare {OPEN_HWC_INTERNAL_PROP} '
                      'as a vendor_internal_prop')
    if OPEN_HWC_RETIRED_GRALLOC_PROP in prop_te:
        errors.append(f'sepolicy/open-hwc/property.te still declares retired {OPEN_HWC_RETIRED_GRALLOC_PROP}')

    prop_ctx = (OPEN_HWC_SEPOLICY / 'property_contexts').read_text(encoding='utf-8')
    for required_prefix in ('vendor.hwc.drm.', 'vendor.hwc.backend_override', 'ro.vendor.hwc.'):
        if required_prefix not in prop_ctx:
            errors.append(f'sepolicy/open-hwc property_contexts misses {required_prefix}')
    for key in RETIRED_FAKE_PROPS:
        if key in prop_ctx:
            errors.append(f'sepolicy/open-hwc property_contexts still labels {key}')
    if 'debug.mediatek.disp_decompress' in prop_ctx:
        errors.append('sepolicy/open-hwc property_contexts relabels '
                      'debug.mediatek.disp_decompress, which is read by coredomain GPU clients '
                      'through the platform label')
    if OPEN_HWC_RETIRED_GRALLOC_PROP in prop_ctx:
        errors.append(f'sepolicy/open-hwc property_contexts still labels {OPEN_HWC_RETIRED_GRALLOC_PROP}')

    file_ctx = (OPEN_HWC_SEPOLICY / 'file_contexts').read_text(encoding='utf-8')
    if OPEN_HWC_COMPOSER_EXEC.search(file_ctx) is None:
        errors.append(f'sepolicy/open-hwc file_contexts does not label /vendor/bin/hw/'
                      f'{OPEN_HWC_COMPOSER} hal_graphics_composer_default_exec, so the service '
                      'would run as vendor_file and every rule above would miss it')


def check_donor_split(errors):
    dropped = dropped_donor_paths()
    if dropped is None:
        errors.append('extract-files.py no longer defines OPEN_HWC_DROPPED_DONOR_PATHS')
        return 0
    installed = donor_install_paths(DONOR_GRAPHICS)
    for path in DONOR_COMPOSER_SPLIT:
        if path not in dropped:
            errors.append(f'extract-files.py does not drop {path} when MINDONE_OPEN_HWC=true')
    for path in OPEN_HWC_KEPT_DONOR_PATHS:
        if path in dropped:
            errors.append(f'extract-files.py drops {path} when MINDONE_OPEN_HWC=true, which leaves '
                          'a dangling DT_NEEDED in the donor PQ libraries that stay installed')
        if path not in installed:
            errors.append(f'the donor graphics list no longer installs {path}')
    unknown = sorted(dropped - installed)
    if unknown:
        errors.append(f'extract-files.py drops donor paths the graphics list never installs: '
                      f'{unknown}')
    source = EXTRACT_FILES.read_text(encoding='utf-8')
    if ("os.environ.get('MINDONE_OPEN_HWC'" not in source
            and "_env_flag('MINDONE_OPEN_HWC')" not in source):
        errors.append('extract-files.py never reads MINDONE_OPEN_HWC from the environment')
    if ('Partial open-HAL donor drop' not in source
            and 'Partial MINDONE_OPEN_HWC donor drop' not in source) or (
            'did not drop every expected donor path' not in source
            and 'did not drop every donor composer path' not in source):
        errors.append('extract-files.py does not fail loudly on an incomplete donor drop')
    return len(dropped)


def check_coupling(errors):
    cases = [
        ('vendor', 'mali_ddk', 'vendor', 'false', True, None),
        ('minigbm', 'panfrost', 'open', 'true', True, None),
        ('minigbm', 'panfrost', 'open', 'false', False, 'requires MINDONE_OPEN_HWC=true'),
        ('minigbm', 'mali_ddk', 'open', 'true', False, 'requires MINDONE_OPEN_GPU=panfrost'),
        ('minigbm', 'panfrost', 'vendor', 'true', False, 'requires MINDONE_OPEN_CAMERA=open'),
        ('minigbm', 'mali_ddk', 'vendor', 'false', False, 'requires MINDONE_OPEN_GPU=panfrost'),
    ]
    for gralloc, gpu, camera, hwc, accept, needle in cases:
        rc, out = run_make_guard(gralloc, gpu, camera, hwc)
        label = f'{gralloc}/{gpu}/{camera}/{hwc}'
        if rc is None:
            errors.append(out)
            continue
        if accept and (rc != 0 or 'ACCEPTED' not in out):
            errors.append(f'coupling guard rejected {label}: {out.strip()}')
        if not accept and (rc == 0 or needle not in out):
            errors.append(f'coupling guard did not reject {label} with "{needle}"')
    return len(cases)


def main():
    errors = []
    check_files(errors)
    if errors:
        print('open_hwc_wiring_check FAILED:')
        for e in errors:
            print(f'- {e}')
        return 1

    board_text = BOARD_CONFIG.read_text(encoding='utf-8')
    device_text = DEVICE_MK.read_text(encoding='utf-8')

    check_guards(errors, board_text, device_text)
    check_prop_order(errors, board_text)
    shipping_keys, mtk, opn = check_props(errors)
    check_manifests(errors)
    dpu_summary = check_dpu_open_hwc(errors)
    check_sepolicy(errors)
    dropped = check_donor_split(errors)
    cases = check_coupling(errors)

    if errors:
        print('open_hwc_wiring_check FAILED:')
        for e in errors:
            print(f'- {e}')
        return 1

    print(f'PASS open_hwc_wiring_check: default MINDONE_OPEN_HWC=false keeps all '
          f'{len(shipping_keys)} shipping vendor properties including the {len(mtk)} moved into '
          f'vendor-mtk-hwc.prop and adds no manifest, prop, sepolicy or package '
          f'({len(OPEN_HWC_GUARDED_BOARD) + len(OPEN_HWC_GUARDED_DEVICE)} opt-in references all '
          f'guarded); opt-in appends {len(opn)} non-colliding properties after vendor.prop, ships '
          f'{len(OPEN_HWC_SEPOLICY_FILES)} sepolicy/open-hwc files labelling {OPEN_HWC_COMPOSER}, '
          f'kms-atomic-probe and dpu_open_hwc.xml ({dpu_summary}); no device manifest duplicates '
          f'IComposer/default; extract-files.py drops {dropped} donor composer paths and keeps '
          f'{len(OPEN_HWC_KEPT_DONOR_PATHS)} libmml paths its PQ consumers still need; coupling '
          f'guard settles {cases} gralloc/GPU/camera combinations')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
