# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import json
from pathlib import Path
import re

GPU_NODE = 'GPUMinFreqIndex'
GPU_NODE_PATH = '/sys/kernel/ged/hal/custom_boost_gpu_freq'
OPEN_GPU_NODE_PATH = '/sys/class/devfreq/13000000.mali/min_freq'
GPU_MAX_NODE = 'GPUMaxFreqIndex'
GPU_MAX_NODE_PATH = '/sys/kernel/ged/hal/custom_upbound_gpu_freq'
OPEN_GPU_MAX_NODE_PATH = '/sys/class/devfreq/13000000.mali/max_freq'
GPU_NODES = (GPU_NODE, GPU_MAX_NODE)
GPU_HINT_PREFIX = 'MTK_GPU_MIN_'
GPU_SEGMENT_UPBOUND = 7
GPU_SIGNED_OPP_NUM = 45
GPU_WORKING_MIN_INDEX = GPU_SIGNED_OPP_NUM - 1 - GPU_SEGMENT_UPBOUND
GPU_WORKING_MIN_FREQ_KHZ = 390000
GPU_WORKING_MAX_FREQ_KHZ = 1003000

DDR_NODE = 'DVFSRCDdrMinFreq'
DDR_NODE_PATH = '/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq'
DDR_VALID_FREQS_HZ = {
    0,
    800_000_000,
    1_200_000_000,
    1_600_000_000,
    1_866_000_000,
    2_400_000_000,
    3_200_000_000,
    4_266_000_000,
}

CPU_NODES = {
    'CPULittleClusterMinFreq': '/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq',
    'CPULittleClusterMaxFreq': '/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq',
    'CPUBigClusterMinFreq': '/sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq',
    'CPUBigClusterMaxFreq': '/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq',
}

REFRESH_RATE_HZ = 96
FRAME_NS = 1_000_000_000 // REFRESH_RATE_HZ
FRAME_60_NS = 1_000_000_000 // 60


def parse_signed_gpu_table(header_text):
    start = header_text.index('g_default_gpu[] = {')
    body = header_text[start:header_text.index('};', start)]
    return [int(freq) for freq in re.findall(r'GPUOP\(\s*(\d+)\s*,', body)]


def parse_segment_upbound(source_text):
    match = re.search(
        r'if\s*\(\(segment_id\s*==\s*MT6789_SEGMENT\)\s*\|\|\s*g_max_freq_off_load\)\s*'
        r'g_gpu\.segment_upbound\s*=\s*(\d+);',
        source_text,
    )
    if match is None:
        raise ValueError('MT6789_SEGMENT segment_upbound assignment not found')
    return int(match.group(1))


def validate_kernel_opp_table(kernel_dir, errors):
    header = kernel_dir / 'modules/include/drivers/gpu/mediatek/gpufreq/v2_legacy/include/gpufreq_mt6789.h'
    source = kernel_dir / 'modules/mtk_gpufreq_mt6789/gpufreq_mt6789.c'
    if not header.is_file() or not source.is_file():
        errors.append(f'kernel gpufreq sources not found under {kernel_dir}')
        return None

    table = parse_signed_gpu_table(header.read_text(encoding='utf-8', errors='replace'))
    upbound = parse_segment_upbound(source.read_text(encoding='utf-8', errors='replace'))

    if len(table) != GPU_SIGNED_OPP_NUM:
        errors.append(
            f'kernel signed GPU OPP table has {len(table)} entries, expected {GPU_SIGNED_OPP_NUM}'
        )
    if upbound != GPU_SEGMENT_UPBOUND:
        errors.append(
            f'kernel MT6789_SEGMENT segment_upbound is {upbound}, expected {GPU_SEGMENT_UPBOUND}'
        )
    if len(table) != GPU_SIGNED_OPP_NUM or upbound != GPU_SEGMENT_UPBOUND:
        return None

    working = table[upbound:]
    working_min_index = len(working) - 1
    if working_min_index != GPU_WORKING_MIN_INDEX:
        errors.append(
            f'kernel working GPU OPP min index is {working_min_index}, expected {GPU_WORKING_MIN_INDEX}'
        )
    if working[0] != GPU_WORKING_MAX_FREQ_KHZ:
        errors.append(
            f'kernel working GPU OPP 0 is {working[0]} kHz, expected {GPU_WORKING_MAX_FREQ_KHZ}'
        )
    if working[-1] != GPU_WORKING_MIN_FREQ_KHZ:
        errors.append(
            f'kernel working GPU OPP {working_min_index} is {working[-1]} kHz, '
            f'expected {GPU_WORKING_MIN_FREQ_KHZ}'
        )
    return working


def parse_resource_gpu_values(resources_text):
    match = re.search(
        r'prefix\s*=\s*"MTK_GPU_MIN_";\s*values\s*=\s*\{([^}]*)\};', resources_text
    )
    if match is None:
        raise ValueError('MTK_GPU_MIN_ resource values not found in Resources.h')
    return [int(value.strip()) for value in match.group(1).split(',') if value.strip()]


def parse_props(text):
    props = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith('#') or '=' not in line:
            continue
        key, value = line.split('=', 1)
        props[key.strip().rstrip('?')] = value.strip()
    return props


def validate_common_cpu_actions_adpf(config, label, errors):
    nodes = {node['Name']: node for node in config['Nodes']}
    for name, path in CPU_NODES.items():
        node = nodes.get(name)
        if node is None:
            errors.append(f'{label}: node {name!r} is missing')
        elif node['Paths'] != [path]:
            errors.append(f'{label}: node {name!r} path is {node["Paths"]}, expected [{path!r}]')

    ddr = nodes.get(DDR_NODE)
    if ddr is None:
        errors.append(f'{label}: node {DDR_NODE!r} is missing')
    else:
        if ddr['Paths'] != [DDR_NODE_PATH]:
            errors.append(f'{label}: node {DDR_NODE!r} path is {ddr["Paths"]}, expected [{DDR_NODE_PATH!r}]')
        ddr_vals = []
        for raw in ddr['Values']:
            if not re.fullmatch(r'\d+', raw):
                errors.append(f'{label}: {DDR_NODE} value {raw!r} is not Hz integer')
                continue
            hz = int(raw)
            ddr_vals.append(hz)
            if hz not in DDR_VALID_FREQS_HZ:
                errors.append(f'{label}: {DDR_NODE} freq {hz} Hz not in MT6789 DVFSRC table')
        if ddr_vals != sorted(ddr_vals, reverse=True) or len(ddr_vals) != len(set(ddr_vals)):
            errors.append(f'{label}: {DDR_NODE} values {ddr["Values"]} must be strictly descending Hz')
        ddr_def = ddr.get('DefaultIndex')
        if (
            isinstance(ddr_def, bool)
            or not isinstance(ddr_def, int)
            or not 0 <= ddr_def < len(ddr_vals)
            or ddr_vals[ddr_def] != 0
        ):
            errors.append(f'{label}: {DDR_NODE} DefaultIndex {ddr_def!r} must select "0"')
        if ddr.get('ResetOnInit') is not True:
            errors.append(f'{label}: {DDR_NODE} ResetOnInit must be true')

    for action in config['Actions']:
        if action['Node'] not in nodes:
            errors.append(
                f'{label}: action {action["PowerHint"]!r} targets undefined node {action["Node"]!r}'
            )
            continue
        if action['Value'] not in nodes[action['Node']]['Values']:
            errors.append(
                f'{label}: action {action["PowerHint"]!r} writes {action["Value"]!r} which is not in the '
                f'{action["Node"]!r} value set'
            )

    for profile in config['AdpfConfig']:
        rate = profile.get('ReportingRateLimitNs')
        if rate is None:
            continue
        if rate < FRAME_NS:
            errors.append(
                f'{label}: AdpfConfig {profile["Name"]!r} ReportingRateLimitNs {rate} is below one '
                f'{REFRESH_RATE_HZ} Hz frame ({FRAME_NS} ns)'
            )
    return nodes


def validate(config, resources_text, working_table, errors):
    nodes = validate_common_cpu_actions_adpf(config, 'powerhint.json', errors)

    gpu = nodes.get(GPU_NODE)
    if gpu is None:
        errors.append(f'node {GPU_NODE!r} is missing')
        return
    if gpu['Paths'] != [GPU_NODE_PATH]:
        errors.append(f'node {GPU_NODE!r} path is {gpu["Paths"]}, expected [{GPU_NODE_PATH!r}]')

    indices = []
    for raw in gpu['Values']:
        if not re.fullmatch(r'\d+', raw):
            errors.append(f'{GPU_NODE} value {raw!r} is not a plain OPP index')
            continue
        index = int(raw)
        indices.append(index)
        if index > GPU_WORKING_MIN_INDEX:
            errors.append(
                f'{GPU_NODE} value {index} is below the MT6789 working OPP floor '
                f'{GPU_WORKING_MIN_INDEX}; ged_dvfs_custom_boost_gpu_freq would clamp it'
            )
    if indices != sorted(indices):
        errors.append(f'{GPU_NODE} values {gpu["Values"]} are not ordered from fastest to slowest')

    default_index = gpu.get('DefaultIndex')
    if not isinstance(default_index, int) or not 0 <= default_index < len(gpu['Values']):
        errors.append(f'{GPU_NODE} DefaultIndex {default_index!r} is out of range')
    elif indices and indices[default_index] != GPU_WORKING_MIN_INDEX:
        errors.append(
            f'{GPU_NODE} DefaultIndex selects {indices[default_index]}, which leaves a GPU '
            f'frequency floor after reset; expected the working floor {GPU_WORKING_MIN_INDEX}'
        )

    if gpu.get('ResetOnInit') is not True:
        errors.append(
            f'{GPU_NODE} ResetOnInit is {gpu.get("ResetOnInit")!r}, expected true so that '
            f'PowerHAL writes DefaultIndex to {GPU_NODE_PATH} at startup'
        )

    resource_values = parse_resource_gpu_values(resources_text)
    hint_values = {}
    for action in config['Actions']:
        if action['Node'] != GPU_NODE or not action['PowerHint'].startswith(GPU_HINT_PREFIX):
            continue
        suffix = action['PowerHint'][len(GPU_HINT_PREFIX):]
        if not re.fullmatch(r'\d+', suffix):
            errors.append(f'hint {action["PowerHint"]!r} does not end in an OPP index')
            continue
        hint_values[int(suffix)] = int(action['Value'])

    for value in resource_values:
        if value not in hint_values:
            errors.append(
                f'Resources.h offers {GPU_HINT_PREFIX}{value} but powerhint.json has no action for it'
            )
    for value in hint_values:
        if value not in resource_values:
            errors.append(
                f'powerhint.json acts on {GPU_HINT_PREFIX}{value} which Resources.h never emits'
            )

    for requested, written in sorted(hint_values.items()):
        expected = min(requested, GPU_WORKING_MIN_INDEX)
        if written != expected:
            errors.append(
                f'{GPU_HINT_PREFIX}{requested} writes OPP index {written}, expected {expected} '
                f'after the MT6789 working-table clamp'
            )

    if working_table is not None:
        for index in indices:
            if index >= len(working_table):
                errors.append(
                    f'{GPU_NODE} value {index} is outside the {len(working_table)}-entry working table'
                )

    gpu_max = nodes.get(GPU_MAX_NODE)
    if gpu_max is None:
        errors.append(f'node {GPU_MAX_NODE!r} is missing')
        return
    if gpu_max['Paths'] != [GPU_MAX_NODE_PATH]:
        errors.append(
            f'node {GPU_MAX_NODE!r} path is {gpu_max["Paths"]}, expected [{GPU_MAX_NODE_PATH!r}]'
        )
    max_indices = []
    for raw in gpu_max['Values']:
        if not re.fullmatch(r'\d+', raw):
            errors.append(f'{GPU_MAX_NODE} value {raw!r} is not a plain OPP index')
            continue
        index = int(raw)
        max_indices.append(index)
        if index > GPU_WORKING_MIN_INDEX:
            errors.append(
                f'{GPU_MAX_NODE} value {index} exceeds working OPP floor {GPU_WORKING_MIN_INDEX}'
            )
    if max_indices != sorted(max_indices, reverse=True) or len(max_indices) != len(set(max_indices)):
        errors.append(
            f'{GPU_MAX_NODE} values {gpu_max["Values"]} must be strictly descending OPP indices (strictest ceiling first)'
        )
    max_default = gpu_max.get('DefaultIndex')
    if not isinstance(max_default, int) or isinstance(max_default, bool) or not 0 <= max_default < len(max_indices):
        errors.append(f'{GPU_MAX_NODE} DefaultIndex {max_default!r} is out of range')
    elif max_indices and max_indices[max_default] != 0:
        errors.append(
            f'{GPU_MAX_NODE} DefaultIndex selects {max_indices[max_default]}, expected unconstrained ceiling 0'
        )
    if gpu_max.get('ResetOnInit') is not True:
        errors.append(f'{GPU_MAX_NODE} ResetOnInit must be true')
    if working_table is not None:
        for index in max_indices:
            if index >= len(working_table):
                errors.append(
                    f'{GPU_MAX_NODE} value {index} is outside the {len(working_table)}-entry working table'
                )

    inactive_caps = {
        a['Node']: int(a['Value'])
        for a in config['Actions']
        if a['PowerHint'] == 'DISPLAY_INACTIVE' and a['Node'] in (
            'CPULittleClusterMaxFreq', 'CPUBigClusterMaxFreq', GPU_MAX_NODE
        )
    }
    if inactive_caps.get(GPU_MAX_NODE, 0) > 25:
        errors.append(
            f'DISPLAY_INACTIVE {GPU_MAX_NODE}={inactive_caps.get(GPU_MAX_NODE)} starves screen-off projection (must be <= 25 / >= 700 MHz)'
        )
    if inactive_caps.get('CPULittleClusterMaxFreq', 2000000) < 1500000:
        errors.append('DISPLAY_INACTIVE CPULittleClusterMaxFreq < 1500000 starves screen-off projection')
    if inactive_caps.get('CPUBigClusterMaxFreq', 2200000) < 1600000:
        errors.append('DISPLAY_INACTIVE CPUBigClusterMaxFreq < 1600000 starves screen-off projection')
    defined_hints = {a['PowerHint'] for a in config['Actions']}
    for req_hint in ('GAME', 'GAME_LOADING', 'AUTOMOTIVE_PROJECTION'):
        if req_hint not in defined_hints:
            errors.append(f'powerhint.json missing required hint {req_hint!r}')


def validate_open_gpu(open_config, base_config, resources_text, working_table, errors):
    nodes = validate_common_cpu_actions_adpf(open_config, 'powerhint-open-gpu.json', errors)
    gpu = nodes.get(GPU_NODE)
    if gpu is None:
        errors.append(f'powerhint-open-gpu.json: node {GPU_NODE!r} is missing')
        return
    if gpu['Paths'] != [OPEN_GPU_NODE_PATH]:
        errors.append(
            f'powerhint-open-gpu.json: node {GPU_NODE!r} path is {gpu["Paths"]}, '
            f'expected [{OPEN_GPU_NODE_PATH!r}]'
        )

    min_hz = GPU_WORKING_MIN_FREQ_KHZ * 1000
    max_hz = GPU_WORKING_MAX_FREQ_KHZ * 1000
    freqs = []
    for raw in gpu['Values']:
        if not re.fullmatch(r'\d+', raw):
            errors.append(f'powerhint-open-gpu.json: {GPU_NODE} value {raw!r} is not Hz integer')
            continue
        hz = int(raw)
        freqs.append(hz)
        if not min_hz <= hz <= max_hz:
            errors.append(
                f'powerhint-open-gpu.json: {GPU_NODE} freq {hz} Hz outside [{min_hz}, {max_hz}]'
            )
    if freqs != sorted(freqs, reverse=True) or len(freqs) != len(set(freqs)):
        errors.append(
            f'powerhint-open-gpu.json: {GPU_NODE} values {gpu["Values"]} must be strictly descending Hz'
        )
    if freqs and (freqs[0] != max_hz or freqs[-1] != min_hz):
        errors.append(
            f'powerhint-open-gpu.json: {GPU_NODE} bounds {freqs[0]}..{freqs[-1]} Hz != {max_hz}..{min_hz} Hz'
        )
    default_index = gpu.get('DefaultIndex')
    if (
        isinstance(default_index, bool)
        or not isinstance(default_index, int)
        or not 0 <= default_index < len(freqs)
    ):
        errors.append(f'powerhint-open-gpu.json: {GPU_NODE} DefaultIndex {default_index!r} out of range')
    elif freqs[default_index] != min_hz:
        errors.append(
            f'powerhint-open-gpu.json: {GPU_NODE} DefaultIndex selects {freqs[default_index]} Hz, '
            f'expected floor {min_hz} Hz'
        )
    if gpu.get('ResetOnInit') is not True:
        errors.append(f'powerhint-open-gpu.json: {GPU_NODE} ResetOnInit must be true')

    resource_values = parse_resource_gpu_values(resources_text)
    hint_freqs = {}
    for action in open_config['Actions']:
        if action['Node'] != GPU_NODE or not action['PowerHint'].startswith(GPU_HINT_PREFIX):
            continue
        suffix = action['PowerHint'][len(GPU_HINT_PREFIX):]
        if not re.fullmatch(r'\d+', suffix):
            errors.append(f'powerhint-open-gpu.json: hint {action["PowerHint"]!r} invalid suffix')
            continue
        val_str = str(action.get('Value', ''))
        if not re.fullmatch(r'\d+', val_str):
            errors.append(f'powerhint-open-gpu.json: hint {action["PowerHint"]!r} non-numeric Value {val_str!r}')
            continue
        hint_freqs[int(suffix)] = int(val_str)

    for value in resource_values:
        if value not in hint_freqs:
            errors.append(
                f'powerhint-open-gpu.json: missing action for {GPU_HINT_PREFIX}{value}'
            )
    for value in hint_freqs:
        if value not in resource_values:
            errors.append(
                f'powerhint-open-gpu.json: action {GPU_HINT_PREFIX}{value} not in Resources.h'
            )
    if working_table is not None:
        for requested, written_hz in sorted(hint_freqs.items()):
            clamped = min(requested, GPU_WORKING_MIN_INDEX)
            expected_hz = working_table[clamped] * 1000
            if written_hz != expected_hz:
                errors.append(
                    f'powerhint-open-gpu.json: {GPU_HINT_PREFIX}{requested} writes {written_hz} Hz, '
                    f'expected {expected_hz} Hz (working OPP {clamped})'
                )

    gpu_max = nodes.get(GPU_MAX_NODE)
    if gpu_max is None:
        errors.append(f'powerhint-open-gpu.json: node {GPU_MAX_NODE!r} is missing')
    else:
        if gpu_max['Paths'] != [OPEN_GPU_MAX_NODE_PATH]:
            errors.append(
                f'powerhint-open-gpu.json: node {GPU_MAX_NODE!r} path is {gpu_max["Paths"]}, '
                f'expected [{OPEN_GPU_MAX_NODE_PATH!r}]'
            )
        max_freqs = []
        for raw in gpu_max['Values']:
            if not re.fullmatch(r'\d+', raw):
                errors.append(f'powerhint-open-gpu.json: {GPU_MAX_NODE} value {raw!r} is not Hz integer')
                continue
            hz = int(raw)
            max_freqs.append(hz)
            if not min_hz <= hz <= max_hz:
                errors.append(
                    f'powerhint-open-gpu.json: {GPU_MAX_NODE} freq {hz} Hz outside [{min_hz}, {max_hz}]'
                )
        if max_freqs != sorted(max_freqs) or len(max_freqs) != len(set(max_freqs)):
            errors.append(
                f'powerhint-open-gpu.json: {GPU_MAX_NODE} values {gpu_max["Values"]} must be strictly ascending Hz (strictest ceiling first)'
            )
        if max_freqs and (max_freqs[0] != min_hz or max_freqs[-1] != max_hz):
            errors.append(
                f'powerhint-open-gpu.json: {GPU_MAX_NODE} bounds {max_freqs[0]}..{max_freqs[-1]} Hz != {min_hz}..{max_hz} Hz'
            )
        max_default = gpu_max.get('DefaultIndex')
        if (
            isinstance(max_default, bool)
            or not isinstance(max_default, int)
            or not 0 <= max_default < len(max_freqs)
        ):
            errors.append(f'powerhint-open-gpu.json: {GPU_MAX_NODE} DefaultIndex {max_default!r} out of range')
        elif max_freqs[max_default] != max_hz:
            errors.append(
                f'powerhint-open-gpu.json: {GPU_MAX_NODE} DefaultIndex selects {max_freqs[max_default]} Hz, '
                f'expected unconstrained ceiling {max_hz} Hz'
            )
        if gpu_max.get('ResetOnInit') is not True:
            errors.append(f'powerhint-open-gpu.json: {GPU_MAX_NODE} ResetOnInit must be true')
        base_max_actions = [
            (a['PowerHint'], int(a['Value']), a['Duration'])
            for a in base_config['Actions']
            if a['Node'] == GPU_MAX_NODE
        ]
        open_max_actions = [
            (a['PowerHint'], int(a['Value']), a['Duration'])
            for a in open_config['Actions']
            if a['Node'] == GPU_MAX_NODE
        ]
        if len(base_max_actions) != len(open_max_actions):
            errors.append('powerhint-open-gpu.json: GPUMaxFreqIndex action count diverged from powerhint.json')
        else:
            for (bh, bi, bd), (oh, ohz, od) in zip(base_max_actions, open_max_actions):
                if bh != oh or bd != od or (
                    working_table is not None and ohz != working_table[bi] * 1000
                ):
                    errors.append(
                        f'powerhint-open-gpu.json: {GPU_MAX_NODE} action mismatch {(bh, bi, bd)} vs {(oh, ohz, od)}'
                    )

    base_non_gpu_nodes = [n for n in base_config['Nodes'] if n['Name'] not in GPU_NODES]
    open_non_gpu_nodes = [n for n in open_config['Nodes'] if n['Name'] not in GPU_NODES]
    if base_non_gpu_nodes != open_non_gpu_nodes:
        errors.append('powerhint-open-gpu.json: non-GPU Nodes diverged from powerhint.json')

    base_non_gpu_actions = [a for a in base_config['Actions'] if a['Node'] not in GPU_NODES]
    open_non_gpu_actions = [a for a in open_config['Actions'] if a['Node'] not in GPU_NODES]
    if base_non_gpu_actions != open_non_gpu_actions:
        errors.append('powerhint-open-gpu.json: non-GPU Actions diverged from powerhint.json')

    if base_config['AdpfConfig'] != open_config['AdpfConfig']:
        errors.append('powerhint-open-gpu.json: AdpfConfig diverged from powerhint.json')


def validate_ui_props(vendor_props, product_props, errors):
    def req_int(props, key, src):
        if key not in props or not re.fullmatch(r'-?\d+', props[key]):
            errors.append(f'{src}: missing or non-integer property {key}')
            return None
        return int(props[key])

    if vendor_props.get('debug.sf.use_phase_offsets_as_durations') != '1':
        errors.append('vendor.prop: debug.sf.use_phase_offsets_as_durations must be 1')
    if vendor_props.get('debug.sf.enable_adpf_cpu_hint') != 'true':
        errors.append('vendor.prop: debug.sf.enable_adpf_cpu_hint must be true')
    if vendor_props.get('debug.hwui.use_hint_manager') != 'true':
        errors.append('vendor.prop: debug.hwui.use_hint_manager must be true')

    late_app = req_int(vendor_props, 'debug.sf.late.app.duration', 'vendor.prop')
    late_sf = req_int(vendor_props, 'debug.sf.late.sf.duration', 'vendor.prop')
    early_app = req_int(vendor_props, 'debug.sf.early.app.duration', 'vendor.prop')
    early_sf = req_int(vendor_props, 'debug.sf.early.sf.duration', 'vendor.prop')
    early_gl_app = req_int(vendor_props, 'debug.sf.earlyGl.app.duration', 'vendor.prop')
    early_gl_sf = req_int(vendor_props, 'debug.sf.earlyGl.sf.duration', 'vendor.prop')
    late_app_96 = req_int(vendor_props, 'debug.sf.late.app.duration.96', 'vendor.prop')
    late_sf_96 = req_int(vendor_props, 'debug.sf.late.sf.duration.96', 'vendor.prop')
    early_app_96 = req_int(vendor_props, 'debug.sf.early.app.duration.96', 'vendor.prop')
    early_sf_96 = req_int(vendor_props, 'debug.sf.early.sf.duration.96', 'vendor.prop')
    early_gl_app_96 = req_int(vendor_props, 'debug.sf.earlyGl.app.duration.96', 'vendor.prop')
    early_gl_sf_96 = req_int(vendor_props, 'debug.sf.earlyGl.sf.duration.96', 'vendor.prop')
    hwc_min = req_int(vendor_props, 'debug.sf.hwc.min.duration', 'vendor.prop')
    sf_uclamp = req_int(vendor_props, 'ro.surface_flinger.uclamp.min', 'vendor.prop')

    if None not in (late_app, late_sf, early_app, early_sf, early_gl_app, early_gl_sf, hwc_min):
        for name, val in (
            ('late.app', late_app),
            ('early.app', early_app),
            ('earlyGl.app', early_gl_app),
        ):
            if not 0 < val < FRAME_60_NS:
                errors.append(
                    f'vendor.prop: debug.sf.{name}.duration={val} must be in (0, {FRAME_60_NS}) for 60 Hz'
                )
        if late_app + late_sf > FRAME_60_NS:
            errors.append(
                f'vendor.prop: late.app + late.sf ({late_app + late_sf} ns) exceeds 60 Hz frame ({FRAME_60_NS} ns)'
            )
        if late_sf <= 0:
            errors.append(f'vendor.prop: debug.sf.late.sf.duration={late_sf} must be > 0')
        if hwc_min < 0:
            errors.append(f'vendor.prop: debug.sf.hwc.min.duration={hwc_min} must be >= 0')
        if early_gl_app + early_gl_sf + hwc_min >= 2 * FRAME_60_NS:
            errors.append(
                f'vendor.prop: earlyGl.app + earlyGl.sf + hwc.min ({early_gl_app + early_gl_sf + hwc_min} ns) '
                f'must be < 2 * 60 Hz frame ({2 * FRAME_60_NS} ns)'
            )
        if early_sf < late_sf or early_gl_sf < early_sf:
            errors.append('vendor.prop: expected late.sf <= early.sf <= earlyGl.sf')

    if None not in (late_app_96, late_sf_96, early_app_96, early_sf_96, early_gl_app_96, early_gl_sf_96, hwc_min):
        for name, val in (
            ('late.app.duration.96', late_app_96),
            ('late.sf.duration.96', late_sf_96),
            ('early.app.duration.96', early_app_96),
            ('early.sf.duration.96', early_sf_96),
            ('earlyGl.app.duration.96', early_gl_app_96),
            ('earlyGl.sf.duration.96', early_gl_sf_96),
        ):
            if not 0 < val < FRAME_NS:
                errors.append(
                    f'vendor.prop: debug.sf.{name}={val} must be in (0, {FRAME_NS}) for 96 Hz'
                )
        if late_app_96 + late_sf_96 >= 2 * FRAME_NS:
            errors.append(
                f'vendor.prop: 96 Hz late.app + late.sf ({late_app_96 + late_sf_96} ns) must be < 2 * 96 Hz frame ({2 * FRAME_NS} ns)'
            )
        if early_gl_app_96 + early_gl_sf_96 + hwc_min >= 2 * FRAME_NS:
            errors.append(
                f'vendor.prop: 96 Hz earlyGl.app + earlyGl.sf + hwc.min ({early_gl_app_96 + early_gl_sf_96 + hwc_min} ns) '
                f'must be < 2 * 96 Hz frame ({2 * FRAME_NS} ns)'
            )
        if early_sf_96 < late_sf_96 or early_gl_sf_96 < early_sf_96:
            errors.append('vendor.prop: expected 96 Hz late.sf <= early.sf <= earlyGl.sf')

    if sf_uclamp is not None and not 192 <= sf_uclamp <= 348:
        errors.append(f'vendor.prop: ro.surface_flinger.uclamp.min={sf_uclamp} outside [192, 348] (must fit within A55 capacity 348; ADPF scales up under load)')

    if product_props is not None:
        if product_props.get('persist.device_config.runtime_native.usap_pool_enabled') != 'true':
            errors.append('product.prop: persist.device_config.runtime_native.usap_pool_enabled must be true')


def main():
    here = Path(__file__).resolve()
    dev_root = here.parents[2]
    parser = argparse.ArgumentParser(
        description='Validate powerhint configs and 60/96 Hz SurfaceFlinger phase invariants.'
    )
    parser.add_argument('--config', type=Path, default=here.parent / 'powerhint.json')
    parser.add_argument('--open-gpu-config', type=Path, default=here.parent / 'powerhint-open-gpu.json')
    parser.add_argument('--resources', type=Path, default=dev_root / 'mtkpower/Resources.h')
    parser.add_argument('--vendor-prop', type=Path, default=dev_root / 'vendor.prop')
    parser.add_argument('--product-prop', type=Path, default=dev_root / 'product.prop')
    parser.add_argument('--kernel-dir', type=Path, default=None)
    args = parser.parse_args()

    config = json.loads(args.config.read_text(encoding='utf-8'))
    resources_text = args.resources.read_text(encoding='utf-8')

    errors = []
    working_table = None
    if args.kernel_dir is not None:
        working_table = validate_kernel_opp_table(args.kernel_dir, errors)
    validate(config, resources_text, working_table, errors)

    checked_parts = ['powerhint.json']
    if args.open_gpu_config is not None:
        if args.open_gpu_config.is_file():
            open_config = json.loads(args.open_gpu_config.read_text(encoding='utf-8'))
            validate_open_gpu(open_config, config, resources_text, working_table, errors)
            checked_parts.append('powerhint-open-gpu.json')
        else:
            errors.append(f'missing open-gpu config: {args.open_gpu_config}')
    if args.vendor_prop is not None:
        if args.vendor_prop.is_file():
            vendor_props = parse_props(args.vendor_prop.read_text(encoding='utf-8'))
            product_props = None
            if args.product_prop is not None:
                if args.product_prop.is_file():
                    product_props = parse_props(args.product_prop.read_text(encoding='utf-8'))
                else:
                    errors.append(f'missing product prop: {args.product_prop}')
            validate_ui_props(vendor_props, product_props, errors)
            checked_parts.append('vendor.prop+product.prop' if product_props is not None else 'vendor.prop')
        else:
            errors.append(f'missing vendor prop: {args.vendor_prop}')

    if errors:
        raise SystemExit('powerhint_config_check FAILED:\n- ' + '\n- '.join(errors))

    scope = 'config only' if working_table is None else f'{len(working_table)} kernel working OPPs'
    print(
        'PASS powerhint_config_check: %s (%d nodes, %d actions, GPU floor index %d, %s)'
        % (', '.join(checked_parts), len(config['Nodes']), len(config['Actions']), GPU_WORKING_MIN_INDEX, scope)
    )


if __name__ == '__main__':
    main()
