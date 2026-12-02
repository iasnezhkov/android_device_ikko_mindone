# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import re
import subprocess
import tempfile


def extract(source, signature):
    if source.count(signature) != 1:
        raise ValueError(f"Expected one definition of {signature}")
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    tests_dir = Path(__file__).resolve().parent
    audio_hf_dir = tests_dir.parent
    audio_hw = (audio_hf_dir / "audio_hw.c").read_text(encoding="utf-8")
    harness = (tests_dir / "call_state.c").read_text(encoding="utf-8")
    out_enum = re.search(r"enum output_device \{.*?\n\};", audio_hw, re.S).group()
    in_enum = re.search(r"enum input_device \{.*?\n\};", audio_hw, re.S).group()
    fns = [
        extract(audio_hw, "static enum output_device output_device_from_mask("),
        extract(audio_hw, "static enum output_device voice_output_device_from_mask("),
        extract(audio_hw, "static enum input_device input_device_from_mask("),
        extract(audio_hw, "static int input_pcm_device("),
        extract(audio_hw, "static int voice_route_switch("),
        extract(audio_hw, "static enum output_device voice_output_device("),
        extract(audio_hw, "static int out_set_route("),
        extract(audio_hw, "static int in_set_route("),
        extract(audio_hw, "static int set_mode("),
        extract(audio_hw, "static audio_patch_handle_t alloc_patch_handle("),
        extract(audio_hw, "static int create_audio_patch("),
        extract(audio_hw, "static int release_audio_patch("),
    ]
    code = (
        harness
        .replace("PRODUCTION_ENUMS", out_enum + "\n\n" + in_enum)
        .replace("PRODUCTION_FUNCTIONS", "\n\n".join(fns))
    )
    cc = os.environ.get("CC", "clang")
    with tempfile.TemporaryDirectory(prefix="mindone-audio-call-state-") as tmp:
        src = Path(tmp) / "call_state.c"
        bin_path = Path(tmp) / "call_state"
        src.write_text(code, encoding="utf-8")
        subprocess.run([
            cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            str(src), "-o", str(bin_path),
        ], check=True, timeout=60)
        env = dict(
            os.environ,
            ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
            UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1",
        )
        subprocess.run([str(bin_path)], check=True, env=env, timeout=20)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
