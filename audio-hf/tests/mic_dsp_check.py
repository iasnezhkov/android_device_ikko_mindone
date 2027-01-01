#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> int:
    tests_dir = Path(__file__).resolve().parent
    audio_hf_dir = tests_dir.parent
    mic_dsp_dir = audio_hf_dir / "mic_dsp"
    rnnoise_dir = mic_dsp_dir / "rnnoise"
    cc = os.environ.get("CC", "clang")
    raw_args = sys.argv[1:]
    compile_only = "--compile-only" in raw_args
    no_sanitizers = "--no-sanitizers" in raw_args
    run_args = [a for a in raw_args if a not in ("--compile-only", "--no-sanitizers")]
    san_flags = [] if no_sanitizers else ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

    with tempfile.TemporaryDirectory(prefix="mindone-mic-dsp-test-") as td:
        tmp = Path(td)
        objs = []
        for c_name in ("celt_lpc.c", "denoise.c", "kiss_fft.c", "pitch.c", "rnn.c", "rnn_data.c"):
            obj = tmp / f"{c_name}.o"
            subprocess.run([
                cc, "-O2", "-g", "-c", f"-I{rnnoise_dir}",
                "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-parameter", "-Wno-unused-function",
                "-Wno-unused-variable", "-Wno-sign-compare",
                *san_flags,
                str(rnnoise_dir / c_name), "-o", str(obj),
            ], check=True)
            objs.append(str(obj))

        mic_obj = tmp / "mic_dsp.o"
        subprocess.run([
            cc, "-std=c11", "-O2", "-g", "-c",
            "-Wall", "-Wextra", "-Werror",
            *san_flags,
            f"-I{mic_dsp_dir}", f"-I{rnnoise_dir}",
            str(mic_dsp_dir / "mic_dsp.c"), "-o", str(mic_obj),
        ], check=True)

        bin_path = tmp / "mic_dsp_test"
        subprocess.run([
            cc, "-std=c11", "-O2", "-g",
            "-Wall", "-Wextra", "-Werror",
            "-pthread", *san_flags,
            f"-I{mic_dsp_dir}",
            str(tests_dir / "mic_dsp_test.c"),
            str(mic_obj),
            *objs,
            "-lm",
            "-o", str(bin_path),
        ], check=True)

        if compile_only:
            return 0

        asan_opts = (
            "detect_leaks=0:abort_on_error=1"
            if sys.platform == "darwin"
            else "abort_on_error=1"
        )
        env = dict(
            os.environ,
            ASAN_OPTIONS=asan_opts,
            UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1",
        )
        cmd = [str(bin_path)] + run_args
        subprocess.run(cmd, check=True, env=env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
