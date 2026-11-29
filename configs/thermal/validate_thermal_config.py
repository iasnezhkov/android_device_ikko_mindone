# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import copy
import json
from pathlib import Path
import re

SENSOR_TYPES = frozenset({
    'UNKNOWN', 'CPU', 'GPU', 'BATTERY', 'SKIN', 'USB_PORT',
    'POWER_AMPLIFIER', 'BCL_VOLTAGE', 'BCL_CURRENT', 'BCL_PERCENTAGE',
    'NPU', 'TPU', 'DISPLAY', 'MODEM', 'SOC', 'WIFI', 'CAMERA', 'FLASHLIGHT',
    'SPEAKER', 'AMBIENT', 'POGO',
})
CDEV_TYPES = frozenset({
    'FAN', 'BATTERY', 'CPU', 'GPU', 'MODEM', 'NPU', 'COMPONENT', 'TPU',
    'POWER_AMPLIFIER', 'DISPLAY', 'SPEAKER', 'WIFI', 'CAMERA', 'FLASHLIGHT',
    'USB_PORT',
})
FORMULAS = frozenset({'COUNT_THRESHOLD', 'WEIGHTED_AVG', 'MAXIMUM', 'MINIMUM'})


def validate(config, init_text):
    errors = []
    if not isinstance(config, dict):
        return ['top-level JSON must be an object']

    sensors = config.get('Sensors')
    cdevs = config.get('CoolingDevices')
    rails = config.get('PowerRails', [])
    if not isinstance(sensors, list) or not sensors:
        errors.append('Sensors must be a non-empty list')
        return errors
    if not isinstance(cdevs, list) or not cdevs:
        errors.append('CoolingDevices must be a non-empty list')
        return errors
    if not isinstance(rails, list):
        errors.append('PowerRails must be a list')
        return errors

    sensor_map = {}
    for entry in sensors:
        name = entry.get('Name') if isinstance(entry, dict) else None
        if not isinstance(name, str) or not name:
            errors.append('sensor missing non-empty Name')
            continue
        if name in sensor_map:
            errors.append('duplicate sensor Name: ' + name)
            continue
        sensor_map[name] = entry
        if entry.get('Type') not in SENSOR_TYPES:
            errors.append('sensor %s has invalid Type: %r' % (name, entry.get('Type')))

    cdev_names = set()
    for entry in cdevs:
        name = entry.get('Name') if isinstance(entry, dict) else None
        if not isinstance(name, str) or not name:
            errors.append('cooling device missing non-empty Name')
            continue
        if name in cdev_names:
            errors.append('duplicate cooling device Name: ' + name)
            continue
        cdev_names.add(name)
        if entry.get('Type') not in CDEV_TYPES:
            errors.append('cooling device %s has invalid Type: %r' % (name, entry.get('Type')))

    rail_names = set()
    for entry in rails:
        name = entry.get('Name') if isinstance(entry, dict) else None
        if not isinstance(name, str) or not name:
            errors.append('power rail missing non-empty Name')
            continue
        if name in rail_names:
            errors.append('duplicate power rail Name: ' + name)
            continue
        rail_names.add(name)

    def check_cycle(name, visiting, visited):
        if name in visited:
            return
        if name in visiting:
            errors.append('virtual sensor cycle involving: ' + name)
            return
        visiting.add(name)
        entry = sensor_map.get(name, {})
        if entry.get('VirtualSensor'):
            for dep in entry.get('Combination', []):
                if dep in sensor_map:
                    check_cycle(dep, visiting, visited)
        visiting.remove(name)
        visited.add(name)

    bound_cdevs = set()
    visited = set()
    for name, entry in sensor_map.items():
        if entry.get('VirtualSensor'):
            formula = entry.get('Formula')
            if formula not in FORMULAS:
                errors.append('virtual sensor %s has invalid Formula: %r' % (name, formula))
            comb = entry.get('Combination')
            coeff = entry.get('Coefficient')
            if not isinstance(comb, list) or not comb:
                errors.append('virtual sensor %s must have non-empty Combination' % name)
            else:
                for dep in comb:
                    if dep not in sensor_map:
                        errors.append('virtual sensor %s references unknown sensor %r' % (name, dep))
                if coeff is not None and (not isinstance(coeff, list) or len(coeff) != len(comb)):
                    errors.append('virtual sensor %s Coefficient length mismatch' % name)
            check_cycle(name, set(), visited)

        if entry.get('Monitor'):
            ht = entry.get('HotThreshold')
            hh = entry.get('HotHysteresis')
            if not isinstance(ht, list) or len(ht) != 7:
                errors.append('monitored sensor %s HotThreshold must have 7 entries' % name)
            else:
                prev = None
                for item in ht:
                    if item == 'NAN':
                        continue
                    if not isinstance(item, (int, float)) or isinstance(item, bool):
                        errors.append('monitored sensor %s HotThreshold invalid item %r' % (name, item))
                        break
                    if prev is not None and item < prev:
                        errors.append('monitored sensor %s HotThreshold not non-decreasing' % name)
                        break
                    prev = item
            if not isinstance(hh, list) or len(hh) != 7 or any(
                isinstance(v, bool) or not isinstance(v, (int, float)) or v < 0 for v in hh
            ):
                errors.append('monitored sensor %s HotHysteresis must have 7 non-negative numbers' % name)
            for delay_key in ('PollingDelay', 'PassiveDelay'):
                delay = entry.get(delay_key)
                if isinstance(delay, bool) or not isinstance(delay, (int, float)) or delay <= 0:
                    errors.append('monitored sensor %s %s must be positive' % (name, delay_key))

        for b in entry.get('BindedCdevInfo', []):
            cdev = b.get('CdevRequest')
            if cdev not in cdev_names:
                errors.append('sensor %s binds unknown cooling device %r' % (name, cdev))
            else:
                bound_cdevs.add(cdev)
            lim = b.get('LimitInfo')
            if lim is not None:
                if not isinstance(lim, list) or len(lim) != 7 or any(
                    isinstance(v, bool) or not isinstance(v, int) or v < 0 for v in lim
                ):
                    errors.append('sensor %s BindedCdevInfo %s LimitInfo must be 7 non-negative ints' % (name, cdev))
            rail = b.get('BindedPowerRail')
            if rail and rail not in rail_names:
                errors.append('sensor %s BindedPowerRail unknown: %r' % (name, rail))

    unbound = sorted(cdev_names - bound_cdevs)
    if unbound:
        errors.append('unbound CoolingDevices (causes pixel-thermal request map error): ' + ', '.join(unbound))

    chown_set = set(re.findall(
        r'^\s*chown\s+system\s+system\s+/dev/thermal/cdev-by-name/([^/\s]+)/cur_state\s*$',
        init_text, re.M))
    chmod_set = set(re.findall(
        r'^\s*chmod\s+0?644\s+/dev/thermal/cdev-by-name/([^/\s]+)/cur_state\s*$',
        init_text, re.M))
    if chown_set != cdev_names:
        errors.append('init chown cdevs %s != CoolingDevices %s' % (sorted(chown_set), sorted(cdev_names)))
    if chmod_set != cdev_names:
        errors.append('init chmod cdevs %s != CoolingDevices %s' % (sorted(chmod_set), sorted(cdev_names)))

    return errors


def self_test(config, init_text):
    mut_unbound = copy.deepcopy(config)
    mut_unbound['CoolingDevices'].append({'Name': 'gpufreq', 'Type': 'GPU'})
    if not validate(mut_unbound, init_text):
        raise SystemExit('self-test failed: unbound cdev was accepted')

    mut_bad_ref = copy.deepcopy(config)
    mut_bad_ref['Sensors'][0] = {
        'Name': 'bad_virt', 'Type': 'CPU', 'VirtualSensor': True,
        'Formula': 'MAXIMUM', 'Combination': ['nonexistent_sensor'], 'Coefficient': [1],
    }
    if not validate(mut_bad_ref, init_text):
        raise SystemExit('self-test failed: unknown virtual sensor reference was accepted')

    mut_unsorted = copy.deepcopy(config)
    for s in mut_unsorted['Sensors']:
        if s.get('Monitor'):
            s['HotThreshold'] = ['NAN', 90.0, 80.0, 95.0, 100.0, 105.0, 110.0]
            break
    if not validate(mut_unsorted, init_text):
        raise SystemExit('self-test failed: decreasing HotThreshold was accepted')

    mut_init = re.sub(r'.*mutt-pa1/cur_state.*\n?', '', init_text)
    if not validate(config, mut_init):
        raise SystemExit('self-test failed: missing init chown/chmod was accepted')


def main():
    here = Path(__file__).resolve()
    dev_root = here.parents[2]
    parser = argparse.ArgumentParser(description='Validate thermal_info_config.json against pixel-thermal and init.mt8781.rc contracts.')
    parser.add_argument('--config', type=Path, default=here.parent / 'thermal_info_config.json')
    parser.add_argument('--init-rc', type=Path, default=dev_root / 'rootdir/etc/init.mt8781.rc')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()

    config = json.loads(args.config.read_text(encoding='utf-8'))
    init_text = args.init_rc.read_text(encoding='utf-8')
    errors = validate(config, init_text)
    if errors:
        raise SystemExit('thermal_config_check FAILED:\n- ' + '\n- '.join(errors))
    if args.self_test:
        self_test(config, init_text)
    print('PASS thermal_config_check: %d sensors, %d bound cooling devices' % (
        len(config['Sensors']), len(config['CoolingDevices'])))


if __name__ == '__main__':
    main()
