# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile


def extract(source, signature):
    if source.count(signature) != 1:
        raise ValueError(f"Expected one definition of {signature}")
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def build_sco_rust_static(crate_dir, out_dir):
    rustc = os.environ.get("RUSTC", shutil.which("rustc") or "rustc")
    rlib = out_dir / "libmindone_sco_codec.rlib"
    archive = out_dir / "libmindone_sco_codec_ffi.a"
    subprocess.run([
        rustc, "--edition=2021", "-Dwarnings", "--crate-type=rlib",
        "--crate-name=mindone_sco_codec", str(crate_dir / "src" / "lib.rs"),
        "-o", str(rlib),
    ], check=True, timeout=60)
    linked = subprocess.run([
        rustc, "--edition=2021", "-Dwarnings", "-Dunsafe_op_in_unsafe_fn",
        "--crate-type=staticlib", "--crate-name=mindone_sco_codec_ffi",
        "--extern", f"mindone_sco_codec={rlib}",
        "--print=native-static-libs", str(crate_dir / "ffi" / "lib.rs"),
        "-o", str(archive),
    ], capture_output=True, text=True, check=True, timeout=60)
    native = []
    for line in linked.stderr.splitlines():
        if "native-static-libs:" in line:
            native = list(dict.fromkeys(shlex.split(line.split("native-static-libs:", 1)[1])))
    return archive, native


def main():
    tests_dir = Path(__file__).resolve().parent
    audio_hf_dir = tests_dir.parent
    audio_hw = (audio_hf_dir / "audio_hw.c").read_text(encoding="utf-8")
    audio_backend = (audio_hf_dir / "AudioBackend.h").read_text(encoding="utf-8")
    harness = (tests_dir / "input_capture.c").read_text(encoding="utf-8")
    cmd_enum = re.search(r"enum mindone_audio_command \{.*?\n\};", audio_backend, re.S).group()
    out_enum = re.search(r"enum output_device \{.*?\n\};", audio_hw, re.S).group()
    out_count = re.search(r"^#define OUT_DEVICE_COUNT .+$", audio_hw, re.M).group()
    in_enum = re.search(r"enum input_device \{.*?\n\};", audio_hw, re.S).group()
    in_count = re.search(r"^#define IN_DEVICE_COUNT .+$", audio_hw, re.M).group()
    structs = "\n\n".join(
        re.search(r"struct " + name + r" \{.*?\n\};", audio_hw, re.S).group()
        for name in ("mindone_audio_device", "mindone_stream_out", "mindone_stream_in")
    )
    sco_defs = "\n".join(
        re.search(r"^#define " + name + r" .+$", audio_hw, re.M).group()
        for name in ("IN_DMIC_S32_MAX_BYTES",
                     "SCO_TX_PERIOD_FRAMES", "SCO_TX_PERIOD_COUNT",
                     "SCO_RX_PERIOD_FRAMES", "SCO_RX_PERIOD_COUNT")
    )
    fns = [
        sco_defs,
        extract(audio_hw, "static enum output_device output_device_from_mask("),
        extract(audio_hw, "static uint32_t sco_rate("),
        extract(audio_hw, "static void sco_pcm_config("),
        extract(audio_hw, "static void bt_sco_configure("),
        extract(audio_hw, "static int pcm_transfer_frames("),
        extract(audio_hw, "static bool sco_tx_error_is_transient("),
        extract(audio_hw, "static void sco_out_pace_transient("),
        extract(audio_hw, "static int sco_out_write_encoded("),
        extract(audio_hw, "static int pcm_write_recovering("),
        extract(audio_hw, "static int out_aidl_state(struct mindone_stream_out *out, enum mindone_audio_command command)\n{"),
        extract(audio_hw, "static ssize_t out_write("),
        extract(audio_hw, "int mindone_audio_output_command("),
        extract(audio_hw, "ssize_t mindone_audio_output_write("),
        extract(audio_hw, "static enum input_device input_device_from_mask("),
        extract(audio_hw, "static int input_pcm_device("),
        extract(audio_hw, "static const char *input_path_name("),
        extract(audio_hw, "static const char *input_path_off_name("),
        extract(audio_hw, "static void apply_input_route("),
        extract(audio_hw, "static void teardown_input_route("),
        extract(audio_hw, "static uint32_t in_get_sample_rate("),
        extract(audio_hw, "static size_t in_get_buffer_size("),
        extract(audio_hw, "static int in_capture_position_locked("),
        extract(audio_hw, "static int do_in_standby("),
        extract(audio_hw, "static int in_standby("),
        extract(audio_hw, "static void in_refresh_mic_dsp("),
        extract(audio_hw, "static void apply_input_pga_gain("),
        extract(audio_hw, "static int start_input_stream("),
        extract(audio_hw, "static void apply_dmic_anti_pop("),
        extract(audio_hw, "static ssize_t in_read("),
        extract(audio_hw, "static int in_get_capture_position("),
        extract(audio_hw, "static int open_input_stream("),
        extract(audio_hw, "static void close_input_stream("),
        extract(audio_hw, "static int set_mic_mute("),
        extract(audio_hw, "int mindone_audio_input_set_source("),
        extract(audio_hw, "int mindone_audio_input_get_config("),
        extract(audio_hw, "static int in_set_gain("),
        extract(audio_hw, "int mindone_audio_input_gain("),
    ]
    code = (
        harness
        .replace("PRODUCTION_ENUMS", "\n".join([cmd_enum, out_enum, out_count, in_enum, in_count]))
        .replace("PRODUCTION_STRUCTS", structs)
        .replace("PRODUCTION_FUNCTIONS", "\n\n".join(fns))
    )
    cc = os.environ.get("CC", "clang")
    with tempfile.TemporaryDirectory(prefix="mindone-audio-input-capture-") as tmp:
        tmp_path = Path(tmp)
        archive, native = build_sco_rust_static(audio_hf_dir / "rust_sco", tmp_path)
        src = tmp_path / "input_capture.c"
        bin_path = tmp_path / "input_capture"
        src.write_text(code, encoding="utf-8")
        mic_dsp_dir = audio_hf_dir / "mic_dsp"
        rnnoise_dir = mic_dsp_dir / "rnnoise"
        rnnoise_objs = []
        for c_name in ("celt_lpc.c", "denoise.c", "kiss_fft.c", "pitch.c", "rnn.c", "rnn_data.c"):
            obj = tmp_path / f"{c_name}.o"
            subprocess.run([
                cc, "-O2", "-g", "-c", f"-I{rnnoise_dir}",
                "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-parameter", "-Wno-unused-function",
                "-Wno-unused-variable", "-Wno-sign-compare",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                str(rnnoise_dir / c_name), "-o", str(obj),
            ], check=True, timeout=60)
            rnnoise_objs.append(str(obj))
        mic_dsp_obj = tmp_path / "mic_dsp.o"
        subprocess.run([
            cc, "-std=c11", "-O2", "-g", "-c",
            "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            f"-I{mic_dsp_dir}", f"-I{rnnoise_dir}",
            str(mic_dsp_dir / "mic_dsp.c"), "-o", str(mic_dsp_obj),
        ], check=True, timeout=60)
        subprocess.run([
            cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            f"-I{audio_hf_dir}", str(src), str(mic_dsp_obj), *rnnoise_objs,
            str(archive), *native, "-lm", "-o", str(bin_path),
        ], check=True, timeout=60)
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
        subprocess.run([str(bin_path)], check=True, env=env, timeout=20)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
