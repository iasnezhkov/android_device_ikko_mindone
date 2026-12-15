# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import json
from pathlib import Path
import re

GPU_NODE = 'GPUMinFreqIndex'
GPU_NODE_PATH = '/sys/kernel/ged/hal/custom_boost_gpu_freq'
GPU_HINT_PREFIX = 'MTK_GPU_MIN_'
GPU_SEGMENT_UPBOUND = 7
GPU_SIGNED_OPP_NUM = 45
GPU_WORKING_MIN_INDEX = GPU_SIGNED_OPP_NUM - 1 - GPU_SEGMENT_UPBOUND
GPU_WORKING_MIN_FREQ_KHZ = 390000
GPU_WORKING_MAX_FREQ_KHZ = 1003000

CPU_NODES = {
    'CPULittleClusterMinFreq': '/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq',
    'CPULittleClusterMaxFreq': '/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq',
    'CPUBigClusterMinFreq': '/sys/devices/system/cpu/cpufreq/policy6/scaling_min_freq',
    'CPUBigClusterMaxFreq': '/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq',
}

REFRESH_RATE_HZ = 96
FRAME_NS = 1_000_000_000 // REFRESH_RATE_HZ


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


def validate(config, resources_text, working_table, errors):
    nodes = {node['Name']: node for node in config['Nodes']}

    for name, path in CPU_NODES.items():
        node = nodes.get(name)
        if node is None:
            errors.append(f'node {name!r} is missing')
        elif node['Paths'] != [path]:
            errors.append(f'node {name!r} path is {node["Paths"]}, expected [{path!r}]')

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

    for action in config['Actions']:
        if action['Node'] not in nodes:
            errors.append(f'action {action["PowerHint"]!r} targets undefined node {action["Node"]!r}')
            continue
        if action['Value'] not in nodes[action['Node']]['Values']:
            errors.append(
                f'action {action["PowerHint"]!r} writes {action["Value"]!r} which is not in the '
                f'{action["Node"]!r} value set'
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

    adpf = config['AdpfConfig']
    for profile in adpf:
        rate = profile.get('ReportingRateLimitNs')
        if rate is None:
            continue
        if rate < FRAME_NS:
            errors.append(
                f'AdpfConfig {profile["Name"]!r} ReportingRateLimitNs {rate} is below one '
                f'{REFRESH_RATE_HZ} Hz frame ({FRAME_NS} ns)'
            )

    if working_table is not None:
        for index in indices:
            if index >= len(working_table):
                errors.append(
                    f'{GPU_NODE} value {index} is outside the {len(working_table)}-entry working table'
                )


def main():
    here = Path(__file__).resolve()
    dev_root = here.parents[2]
    parser = argparse.ArgumentParser(
        description='Validate powerhint.json GPU OPP indices against the MT6789 gpufreq working table.'
    )
    parser.add_argument('--config', type=Path, default=here.parent / 'powerhint.json')
    parser.add_argument('--resources', type=Path, default=dev_root / 'mtkpower/Resources.h')
    parser.add_argument('--kernel-dir', type=Path, default=None)
    args = parser.parse_args()

    config = json.loads(args.config.read_text(encoding='utf-8'))
    resources_text = args.resources.read_text(encoding='utf-8')

    errors = []
    working_table = None
    if args.kernel_dir is not None:
        working_table = validate_kernel_opp_table(args.kernel_dir, errors)
    validate(config, resources_text, working_table, errors)

    if errors:
        raise SystemExit('powerhint_config_check FAILED:\n- ' + '\n- '.join(errors))

    scope = 'config only' if working_table is None else f'{len(working_table)} kernel working OPPs'
    print(
        'PASS powerhint_config_check: %d nodes, %d actions, GPU floor index %d (%s)'
        % (len(config['Nodes']), len(config['Actions']), GPU_WORKING_MIN_INDEX, scope)
    )


if __name__ == '__main__':
    main()
