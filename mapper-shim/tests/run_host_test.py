#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
SHIM_DIR = TESTS_DIR.parent
SHIM_SOURCE = SHIM_DIR / 'mapper_shim.cpp'
TEST_SOURCE = TESTS_DIR / 'mapper_shim_test.cpp'
STUB_INCLUDE = TESTS_DIR / 'include'
IMAPPER_RELATIVE = Path('android/hardware/graphics/mapper/IMapper.h')
IMAPPER_IN_TREE = Path('hardware/interfaces/graphics/mapper/stable-c/include') / IMAPPER_RELATIVE
SANITIZERS = [
    '-fsanitize=address,undefined',
    '-fno-sanitize-recover=all',
    '-fno-omit-frame-pointer',
]
WARNINGS = ['-Wall', '-Wextra', '-Werror']
REAL_MAPPER_PATH = '/vendor/lib64/hw/mt6789/mapper.mediatek.so'
NDK_API = '35'


def usage():
    print('usage: run_host_test.py')
    print()
    print('Builds mapper_shim.cpp as a host shared library against a fake AIMapper v5 vendor')
    print('library, loads both the way Gralloc5 loads a mapper, and asserts the SMPTE2094_50')
    print('short circuit never reaches the vendor mapper. Also compiles mapper_shim.cpp for')
    print('ARM64 Bionic with the Android NDK.')
    print()
    print('environment:')
    print('  MINDONE_IMAPPER_HEADER  path to AOSP android/hardware/graphics/mapper/IMapper.h')
    print('  ANDROID_BUILD_TOP       AOSP tree to take IMapper.h from')
    print('  CXX                     host C++ compiler, default clang++')
    print('  ANDROID_NDK_HOME        Android NDK to cross compile with')
    print('  MINDONE_NDK_OPTIONAL    set to 1 to skip the ARM64 compile when no NDK is found')


def find_imapper_header():
    override = os.environ.get('MINDONE_IMAPPER_HEADER')
    if override:
        path = Path(override)
        if not path.is_file():
            return None, f'MINDONE_IMAPPER_HEADER points at a missing {path}'
        return path, None
    build_top = os.environ.get('ANDROID_BUILD_TOP')
    if build_top:
        path = Path(build_top) / IMAPPER_IN_TREE
        if path.is_file():
            return path, None
    in_tree = SHIM_DIR.parents[3] / IMAPPER_IN_TREE
    if in_tree.is_file():
        return in_tree, None
    return None, ('cannot find AOSP IMapper.h, set MINDONE_IMAPPER_HEADER or ANDROID_BUILD_TOP')


def find_ndk_compiler():
    roots = []
    for name in ('ANDROID_NDK_HOME', 'ANDROID_NDK_ROOT', 'NDK_ROOT'):
        value = os.environ.get(name)
        if value:
            roots.append(Path(value))
    for sdk in (Path.home() / 'Library/Android/sdk/ndk', Path.home() / 'Android/Sdk/ndk',
                Path('/usr/local/lib/android/sdk/ndk')):
        if sdk.is_dir():
            roots.extend(sorted((entry for entry in sdk.iterdir() if entry.is_dir()),
                                key=lambda entry: entry.name, reverse=True))
    for root in roots:
        matches = sorted(root.glob(
            f'toolchains/llvm/prebuilt/*/bin/aarch64-linux-android{NDK_API}-clang++'))
        if matches:
            return matches[0]
    return None


def run(step, command, env=None):
    print(f'  {step}')
    done = subprocess.run(command, capture_output=True, text=True, env=env)
    if done.returncode != 0 or done.stderr.strip():
        print(f'    FAILED rc={done.returncode}')
        for line in (done.stdout + done.stderr).splitlines():
            print(f'    {line}')
        return False
    for line in done.stdout.splitlines():
        print(f'    {line}')
    return True


def main():
    if len(sys.argv) > 1:
        usage()
        return 0 if sys.argv[1] in ('-h', '--help') else 2

    header, error = find_imapper_header()
    if header is None:
        print(f'mapper_shim_host_test FAILED: {error}')
        return 2
    compiler = os.environ.get('CXX') or shutil.which('clang++')
    if compiler is None:
        print('mapper_shim_host_test FAILED: no host C++ compiler, set CXX')
        return 2
    print(f'mapper_shim_host_test: IMapper.h from {header}')

    suffix = '.dylib' if sys.platform == 'darwin' else '.so'
    failures = 0
    with tempfile.TemporaryDirectory(prefix='mindone-mapper-shim-') as directory:
        work = Path(directory)
        staged = work / 'include' / IMAPPER_RELATIVE
        staged.parent.mkdir(parents=True)
        shutil.copyfile(header, staged)
        includes = ['-I', str(work / 'include'), '-I', str(STUB_INCLUDE)]
        vendor_library = work / f'libmindone_fake_mapper{suffix}'
        shim_library = work / f'libmapper_shim{suffix}'
        binary = work / 'mapper_shim_test'
        shared = ['-shared', '-fPIC']
        if sys.platform == 'darwin':
            shared = ['-dynamiclib', '-fPIC']

        steps = [
            ('compile the fake AIMapper v5 vendor library', [
                compiler, '-std=c++20', *WARNINGS, *SANITIZERS, *shared,
                '-DMINDONE_FAKE_VENDOR_MAPPER=1', *includes,
                '-o', str(vendor_library), str(TEST_SOURCE),
            ]),
            ('compile mapper_shim.cpp as a host shared library', [
                compiler, '-std=c++20', *WARNINGS, *SANITIZERS, *shared,
                f'-DMINDONE_REAL_MAPPER_PATH="{vendor_library}"', *includes,
                '-o', str(shim_library), str(SHIM_SOURCE),
            ]),
            ('compile the host test', [
                compiler, '-std=c++20', *WARNINGS, *SANITIZERS, *includes,
                '-o', str(binary), str(TEST_SOURCE),
            ]),
        ]
        for step, command in steps:
            if not run(step, command):
                return 1

        environment = dict(os.environ)
        environment['ASAN_OPTIONS'] = 'detect_leaks=0:abort_on_error=1'
        environment['UBSAN_OPTIONS'] = 'print_stacktrace=1:halt_on_error=1'
        print('  run the host test under AddressSanitizer and UndefinedBehaviorSanitizer')
        done = subprocess.run([str(binary), str(shim_library), str(vendor_library)],
                              capture_output=True, text=True, env=environment)
        for line in (done.stdout + done.stderr).splitlines():
            print(f'  {line}')
        if done.returncode != 0:
            print(f'  host test exited {done.returncode}')
            failures += 1

        ndk = find_ndk_compiler()
        if ndk is None:
            if os.environ.get('MINDONE_NDK_OPTIONAL') == '1':
                print('  SKIPPED the ARM64 Bionic compile, no Android NDK found')
            else:
                print('  FAILED: no Android NDK found, set ANDROID_NDK_HOME or '
                      'MINDONE_NDK_OPTIONAL=1')
                failures += 1
        else:
            print(f'  NDK {ndk}')
            if not run(f'compile mapper_shim.cpp for aarch64-linux-android{NDK_API}', [
                str(ndk), '-std=c++20', *WARNINGS, '-shared', '-fPIC', *includes,
                '-o', str(work / 'mapper.mediatek.so'), str(SHIM_SOURCE),
            ]):
                failures += 1

    if failures:
        print(f'mapper_shim_host_test FAILED: {failures} step(s)')
        return 1
    source = SHIM_SOURCE.read_text(encoding='utf-8')
    if REAL_MAPPER_PATH not in source:
        print(f'mapper_shim_host_test FAILED: mapper_shim.cpp no longer defaults to '
              f'{REAL_MAPPER_PATH}')
        return 1
    print(f'PASS mapper_shim_host_test: the AIMapper v5 shim answers StandardMetadataType 24 '
          f'with UNSUPPORTED without entering the vendor mapper, forwards every other get, set, '
          f'import and free, copies only version and v5 out of a vendor AIMapper that stops '
          f'before v6, and compiles clean for ARM64 Bionic; shipping builds load '
          f'{REAL_MAPPER_PATH}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
