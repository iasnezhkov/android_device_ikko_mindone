#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def extract_block(text, start_pattern, end_pattern):
    m_start = re.search(start_pattern, text, re.MULTILINE)
    if not m_start:
        raise RuntimeError(f"start pattern not found: {start_pattern}")
    m_end = re.search(end_pattern, text[m_start.start():], re.MULTILINE)
    if not m_end:
        raise RuntimeError(f"end pattern not found: {end_pattern}")
    return text[m_start.start():m_start.start() + m_end.start()]


def main():
    tests_dir = Path(__file__).resolve().parent
    audio_dir = tests_dir.parent
    src = (audio_dir / "audio_hw.c").read_text(encoding="utf-8")
    template = (tests_dir / "speaker_dsp.c").read_text(encoding="utf-8")

    dsp_block = extract_block(
        src,
        r"^#define SPK_HPF_HZ",
        r"^static int pcm_transfer_frames\(",
    )
    vol_block = extract_block(
        src,
        r"^static void output_volume_process\(",
        r"^static int aidl_pcm_ioctl\(",
    )
    rendered = template.replace("PRODUCTION_DSP", dsp_block).replace("PRODUCTION_VOLUME", vol_block)

    with tempfile.TemporaryDirectory(prefix="mindone-spk-dsp-") as tmp:
        c_path = Path(tmp) / "speaker_dsp_test.c"
        bin_path = Path(tmp) / "speaker_dsp_test"
        c_path.write_text(rendered, encoding="utf-8")
        cc = os.environ.get("CC", "clang")
        subprocess.run(
            [
                cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                str(c_path), "-lm", "-o", str(bin_path),
            ],
            check=True,
        )
        subprocess.run([str(bin_path)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
