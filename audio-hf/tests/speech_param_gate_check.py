#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLACEHOLDER = "@MINDONE_SPH_GATE_FUNCTIONS@"
PARAM_DIR_OVERRIDE = "MINDONE_SPEECH_PARAM_DIR"

SIGNATURES = [
    "static enum sph_param_source sph_param_source(",
    "static void sph_input_attr_for_route(",
    "static void sph_open_input_attr(",
    "static int sph_param_fetch_open(",
    "static int sph_param_fetch(",
]


def extract(source, signature):
    if source.count(signature) != 1:
        raise ValueError(f"Expected one production definition: {signature}")
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def extract_block(source, pattern, label):
    match = re.search(pattern, source, re.S)
    if match is None:
        raise ValueError(f"audio_hw.c no longer declares {label}")
    return match.group()


def build_rust_static(crate_dir, out_dir):
    rustc = os.environ.get("RUSTC", shutil.which("rustc"))
    if rustc is None:
        return None, "rustc is not on PATH"
    rlib = out_dir / "libmindone_speech_param.rlib"
    archive = out_dir / "libmindone_speech_param_ffi.a"
    steps = [
        [
            rustc, "--edition", "2021", "--crate-type", "rlib",
            "--crate-name", "mindone_speech_param", "-o", str(rlib),
            str(crate_dir / "src" / "lib.rs"),
        ],
        [
            rustc, "--edition", "2021", "--crate-type", "staticlib",
            "--crate-name", "mindone_speech_param_ffi",
            "--extern", f"mindone_speech_param={rlib}",
            "--print", "native-static-libs", "-o", str(archive),
            str(crate_dir / "ffi" / "lib.rs"),
        ],
    ]
    native = []
    for step in steps:
        done = subprocess.run(step, capture_output=True, text=True)
        if done.returncode != 0:
            return None, done.stdout + done.stderr
        for line in done.stderr.splitlines():
            marker = "native-static-libs:"
            if marker in line:
                native = line.split(marker, 1)[1].split()
    return (archive, native), None


def main():
    tests_dir = Path(__file__).resolve().parent
    audio_hf_dir = tests_dir.parent
    crate_dir = audio_hf_dir / "rust_speech"
    audio_hw = (audio_hf_dir / "audio_hw.c").read_text(encoding="utf-8")
    harness = (tests_dir / "speech_param_gate.c").read_text(encoding="utf-8")

    if PLACEHOLDER not in harness:
        raise ValueError("speech_param_gate.c lost its function placeholder")

    production_dir = re.search(r'#define SPH_OPEN_PARAM_DIR "([^"]+)"', audio_hw)
    if production_dir is None:
        raise ValueError("audio_hw.c no longer defines the open audio_param directory")
    param_dir = os.environ.get(PARAM_DIR_OVERRIDE) or production_dir.group(1)

    block = f'#define SPH_OPEN_PARAM_DIR "{param_dir}"\n\n'
    block += extract_block(audio_hw, r"enum sph_param_source \{.*?\n\};", "enum sph_param_source")
    block += "\n\n"
    block += extract_block(
        audio_hw,
        r"struct sp_input_attr \{.*?\n\} __attribute__\(\(packed\)\);",
        "struct sp_input_attr",
    )
    block += "\n\n"
    block += "\n\n".join(extract(audio_hw, signature) for signature in SIGNATURES)
    code = harness.replace(PLACEHOLDER, block)

    if "uint32_t ttyMode;" not in block or "uint16_t speechFeatureOn;" not in block:
        raise ValueError("struct sp_input_attr no longer carries the verified MediaTek ABI")
    if "mindone_speech_param_build(" not in block:
        raise ValueError("sph_param_fetch_open no longer calls the Rust packer")

    cc = os.environ.get("CC", shutil.which("clang") or "cc")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        built, failure = build_rust_static(crate_dir, tmp)
        if built is None:
            print("speech_param_gate_check FAILED to build the Rust static library",
                  file=sys.stderr)
            print(failure, file=sys.stderr)
            return 1
        archive, native = built
        print(f"  built {archive.name} ({archive.stat().st_size} bytes)")
        src = tmp / "gate.c"
        src.write_text(code, encoding="utf-8")
        for variant, extra in (("without MINDONE_AUDIO_RUST_ROUTES", []),
                               ("with MINDONE_AUDIO_RUST_ROUTES",
                                ["-DMINDONE_AUDIO_RUST_ROUTES"])):
            binary = tmp / f"gate-{len(extra)}"
            cmd = [
                cc, "-std=c11", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-function", f"-I{audio_hf_dir}",
            ] + extra + [str(src), str(archive)] + native + ["-o", str(binary)]
            build = subprocess.run(cmd, capture_output=True, text=True)
            if build.returncode != 0:
                print(f"speech_param_gate_check FAILED to build {variant}", file=sys.stderr)
                print(build.stdout + build.stderr, file=sys.stderr)
                return 1
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            sys.stdout.write(run.stdout)
            if run.returncode != 0:
                print(run.stdout + run.stderr, file=sys.stderr)
                print(f"speech_param_gate_check FAILED {variant}: exit {run.returncode}",
                      file=sys.stderr)
                return 1
            print(f"  built and ran {variant}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
