# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

bridge = Path(__file__).resolve().parents[1]
tests_dir = Path(__file__).resolve().parent
stub = tests_dir / 'stub'
stub_reset = tests_dir / 'stub_reset'
harness = tests_dir / 'reset-contract-harness.cpp'


def run_cmd(argv, env, expect_fail=False):
    res = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, timeout=120)
    if not expect_fail and res.returncode != 0:
        raise RuntimeError(f'Command failed ({res.returncode}): {argv}\n{res.stdout.decode(errors="replace")}')
    if expect_fail and (res.returncode == 0 or not any(
        tok in res.stdout for tok in (b'FAIL ', b'runtime error: signed integer overflow')
    )):
        raise RuntimeError(f'Mutant not rejected: {argv}\n{res.stdout.decode(errors="replace")}')
    return res.stdout.decode(errors='replace')


def extract_function(text, signature):
    start = text.index(signature)
    begin = text.index('{', start)
    depth, end = 1, begin + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


with tempfile.TemporaryDirectory(prefix='mindone-reset-contract-') as temporary:
    root = Path(temporary)
    env = dict(os.environ)
    env['ASAN_OPTIONS'] = ('detect_leaks=0' if sys.platform == 'darwin' else 'detect_leaks=1') + ':abort_on_error=1'
    env['UBSAN_OPTIONS'] = 'halt_on_error=1:print_stacktrace=1'

    hat_val_src = (bridge / 'HatValidation.h').read_text()
    session_src = (bridge / 'SessionBridge.cpp').read_text()
    direct_src = (bridge / 'DirectFingerprintService.cpp').read_text()
    harness_src = harness.read_text()

    for label, src, sig in (
        ('SessionBridge', session_src, 'ndk::ScopedAStatus SessionBridge::resetLockout('),
        ('DirectSession', direct_src, 'ndk::ScopedAStatus DirectSession::resetLockout('),
    ):
        body = extract_function(src, sig)
        for token in (
            'validateResetLockoutHat(',
            'ro.vendor.mindone.fp.tee_hat_verify',
            'TkKeyMintHatVerifier',
            'cb_->onError(fp::Error::UNABLE_TO_PROCESS, 0);',
            'lockout_->reset(cb_);',
        ):
            if token not in body:
                raise RuntimeError(f'{label}::resetLockout missing required contract token: {token}')

    mutations = {
        'actual': None,
        'negative_guard': ('timestampMs < 0 || ', ''),
        'future_guard': ('timestampMs > nowMs ||', 'false ||'),
        'age_guard': ('nowMs - timestampMs > kMaxResetLockoutHatAgeMs', 'false'),
        'age_boundary': ('nowMs - timestampMs > kMaxResetLockoutHatAgeMs', 'nowMs - timestampMs >= kMaxResetLockoutHatAgeMs'),
        'user_id_guard': ('hat.userId == 0 || ', ''),
        'password_auth_guard': ('!passwordAuth || ', '(false && !passwordAuth) || '),
        'mac_size_guard': ('hat.mac.size() != 32 || ', ''),
        'mac_nonzero_guard': ('|| !nonZeroMac', '|| (false && !nonZeroMac)'),
        'failure_callback': ('cb_->onError(fp::Error::UNABLE_TO_PROCESS, 0);', 'cb_->onLockoutCleared();'),
    }

    targets = [
        ('SessionBridge', extract_function(session_src, 'ndk::ScopedAStatus SessionBridge::resetLockout(')),
        ('DirectSession', extract_function(direct_src, 'ndk::ScopedAStatus DirectSession::resetLockout(')
         .replace('DirectSession::resetLockout(const km::HardwareAuthToken&', 'SessionBridge::resetLockout(const HardwareAuthToken&')),
    ]

    obj_verifier = root / 'TkKeyMintHatVerifier.o'
    obj_teec = root / 'TkTeecClient.o'
    for src_cpp, out_obj in (
        (bridge / 'TkKeyMintHatVerifier.cpp', obj_verifier),
        (bridge / 'TkTeecClient.cpp', obj_teec),
    ):
        run_cmd([
            'clang++', '-std=c++20', '-O1', '-g', '-pthread', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-c',
            '-I', str(stub_reset), '-I', str(stub), '-I', str(bridge),
            str(src_cpp), '-o', str(out_obj),
        ], env)

    for target_name, target_body in targets:
        for mut_name, mut_spec in mutations.items():
            var_dir = root / f'{target_name}_{mut_name}'
            var_dir.mkdir()
            data_dir = var_dir / 'data'
            data_dir.mkdir()
            var_hat = hat_val_src
            var_body = target_body
            if mut_spec is not None:
                old, new = mut_spec
                if mut_name == 'failure_callback':
                    if var_body.count(old) != 1:
                        raise RuntimeError(f'Missing mutation site {mut_name} in {target_name}')
                    var_body = var_body.replace(old, new, 1)
                else:
                    if var_hat.count(old) != 1:
                        raise RuntimeError(f'Missing mutation site {mut_name} in HatValidation.h')
                    var_hat = var_hat.replace(old, new, 1)
            (var_dir / 'HatValidation.h').write_text(var_hat)
            cpp_path = var_dir / 'test.cpp'
            bin_path = var_dir / 'test'
            cpp_path.write_text(harness_src.replace('PRODUCTION_FUNCTION', var_body))
            run_cmd([
                'clang++', '-std=c++20', '-O1', '-g', '-pthread', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined',
                '-I', str(var_dir), '-I', str(stub_reset), '-I', str(stub), '-I', str(bridge),
                str(cpp_path), str(obj_verifier), str(obj_teec),
                '-o', str(bin_path),
            ], env)
            run_env = dict(env, MINDONE_FP_TEST_DATA=str(data_dir))
            out = run_cmd([str(bin_path)], run_env, expect_fail=(mut_name != 'actual'))
            if mut_name == 'actual':
                m = re.search(r'^PASS cases=([1-9][0-9]*)$', out, re.M)
                if not m:
                    raise RuntimeError(f'Missing PASS marker for {target_name}: {out}')
                print(f'PASS {target_name}::resetLockout actual cases={m.group(1)}')
        print(f'PASS {target_name}::resetLockout rejected all {len(mutations) - 1} mutants')
