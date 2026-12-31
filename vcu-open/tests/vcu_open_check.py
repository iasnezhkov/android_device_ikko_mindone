#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 iKKO MindOne Open VCU Project

import os
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
VCU_OPEN_DIR = os.path.dirname(SCRIPT_DIR)

SOURCES = [
    os.path.join(SCRIPT_DIR, "vcu_open_test.c"),
    os.path.join(VCU_OPEN_DIR, "vcu_ipc.c"),
    os.path.join(VCU_OPEN_DIR, "venc_mt6789_hw.c"),
    os.path.join(VCU_OPEN_DIR, "venc_bitstream.c"),
    os.path.join(VCU_OPEN_DIR, "venc_rc.c"),
]

H264_EXPECT = {
    "h264_1080p_high_bt709_lim.h264": {
        "profile_idc": 100,
        "log2_max_frame_num_minus4": 12,
        "log2_max_pic_order_cnt_lsb_minus4": 12,
        "pic_width_in_mbs_minus1": 119,
        "pic_height_in_map_units_minus1": 67,
        "frame_cropping_flag": 1,
        "frame_crop_bottom_offset": 4,
        "colour_primaries": 1,
        "video_full_range_flag": 0,
        "entropy_coding_mode_flag": 1,
        "deblocking_filter_control_present_flag": 1,
    },
    "h264_1080p_chigh_bt709_lim.h264": {
        "profile_idc": 100,
        "constraint_set4_flag": 1,
        "constraint_set5_flag": 1,
        "log2_max_frame_num_minus4": 12,
        "log2_max_pic_order_cnt_lsb_minus4": 12,
        "pic_width_in_mbs_minus1": 119,
        "pic_height_in_map_units_minus1": 67,
    },
    "h264_720p_main_bt709_full.h264": {
        "profile_idc": 77,
        "pic_width_in_mbs_minus1": 79,
        "pic_height_in_map_units_minus1": 44,
        "frame_cropping_flag": 0,
        "colour_primaries": 1,
        "video_full_range_flag": 1,
        "entropy_coding_mode_flag": 1,
    },
    "h264_1080sq_high_bt601_full.h264": {
        "profile_idc": 100,
        "pic_width_in_mbs_minus1": 67,
        "pic_height_in_map_units_minus1": 67,
        "frame_cropping_flag": 1,
        "frame_crop_right_offset": 4,
        "frame_crop_bottom_offset": 4,
        "colour_primaries": 5,
        "video_full_range_flag": 1,
    },
    "h264_4k_high_bt2020_lim.h264": {
        "profile_idc": 100,
        "pic_width_in_mbs_minus1": 255,
        "pic_height_in_map_units_minus1": 143,
        "frame_cropping_flag": 0,
        "colour_primaries": 9,
        "video_full_range_flag": 0,
    },
    "h264_vga_cbase_bt601_lim.h264": {
        "profile_idc": 66,
        "constraint_set1_flag": 1,
        "pic_width_in_mbs_minus1": 39,
        "pic_height_in_map_units_minus1": 29,
        "frame_cropping_flag": 0,
        "colour_primaries": 6,
        "entropy_coding_mode_flag": 0,
    },
}

HEVC_EXPECT = {
    "hevc_1080p_bt709_lim.h265": {
        "general_profile_idc": 1,
        "pic_width_in_luma_samples": 1920,
        "pic_height_in_luma_samples": 1088,
        "conformance_window_flag": 1,
        "conf_win_bottom_offset": 4,
        "log2_min_luma_coding_block_size_minus3": 1,
        "log2_diff_max_min_luma_coding_block_size": 1,
        "log2_min_luma_transform_block_size_minus2": 1,
        "log2_diff_max_min_luma_transform_block_size": 1,
        "sample_adaptive_offset_enabled_flag": 1,
        "sps_temporal_mvp_enabled_flag": 1,
        "sign_data_hiding_enabled_flag": 1,
        "deblocking_filter_control_present_flag": 1,
        "deblocking_filter_override_enabled_flag": 1,
        "log2_parallel_merge_level_minus2": 3,
        "colour_primaries": 1,
        "video_full_range_flag": 0,
    },
    "hevc_720p_bt709_full.h265": {
        "general_profile_idc": 1,
        "pic_width_in_luma_samples": 1280,
        "pic_height_in_luma_samples": 720,
        "conformance_window_flag": 0,
        "colour_primaries": 1,
        "video_full_range_flag": 1,
    },
    "hevc_1080sq_bt601_full.h265": {
        "general_profile_idc": 1,
        "pic_width_in_luma_samples": 1088,
        "pic_height_in_luma_samples": 1088,
        "conformance_window_flag": 1,
        "conf_win_right_offset": 4,
        "conf_win_bottom_offset": 4,
        "colour_primaries": 5,
        "video_full_range_flag": 1,
    },
    "hevc_1240x1080_bt709_full.h265": {
        "general_profile_idc": 1,
        "pic_width_in_luma_samples": 1248,
        "pic_height_in_luma_samples": 1088,
        "conformance_window_flag": 1,
        "conf_win_right_offset": 4,
        "conf_win_bottom_offset": 4,
        "colour_primaries": 1,
        "video_full_range_flag": 1,
    },
    "hevc_4k_bt2020_lim.h265": {
        "general_profile_idc": 1,
        "pic_width_in_luma_samples": 4096,
        "pic_height_in_luma_samples": 2304,
        "conformance_window_flag": 0,
        "colour_primaries": 9,
        "video_full_range_flag": 0,
    },
}


def find_tool(name):
    found = shutil.which(name)
    if found:
        return found
    for prefix in ("/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"):
        cand = os.path.join(prefix, name)
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def parse_trace_fields(stderr_text):
    fields = {}
    for line in stderr_text.splitlines():
        m = re.search(r"\]\s+\d+\s+([A-Za-z0-9_\[\]]+)\s+[01]+\s*=\s*(-?\d+)", line)
        if m:
            fields[m.group(1)] = int(m.group(2))
    return fields


def verify_headers_with_ffmpeg(ffmpeg_bin, ffprobe_bin, dump_dir):
    for fmt, table in (("h264", H264_EXPECT), ("hevc", HEVC_EXPECT)):
        for fname, expected in table.items():
            fpath = os.path.join(dump_dir, fname)
            if not os.path.isfile(fpath):
                raise RuntimeError(f"missing dumped header {fpath}")

            res = subprocess.run(
                [
                    ffmpeg_bin,
                    "-v",
                    "info",
                    "-f",
                    fmt,
                    "-i",
                    fpath,
                    "-c",
                    "copy",
                    "-bsf:v",
                    "trace_headers",
                    "-f",
                    "null",
                    "-",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            stderr = res.stderr
            if "Failed to read unit" in stderr or "Invalid NAL" in stderr or "corrupted" in stderr.lower():
                raise RuntimeError(f"CBS parse error on {fname}:\n{stderr}")

            fields = parse_trace_fields(stderr)
            if not fields:
                raise RuntimeError(f"trace_headers produced no parsed fields for {fname}:\n{stderr}")

            for k, want in expected.items():
                got = fields.get(k)
                if got != want:
                    raise RuntimeError(
                        f"{fname}: field {k} mismatch: got={got}, want={want}\n{stderr}"
                    )

            if ffprobe_bin:
                pr = subprocess.run(
                    [
                        ffprobe_bin,
                        "-v",
                        "error",
                        "-f",
                        fmt,
                        "-show_entries",
                        "stream=codec_name",
                        "-of",
                        "default=nw=1:nk=1",
                        fpath,
                    ],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                out_codec = pr.stdout.strip()
                if out_codec != fmt:
                    raise RuntimeError(
                        f"ffprobe codec mismatch on {fname}: got={out_codec!r}, want={fmt!r}, err={pr.stderr}"
                    )

            print(f"[PASS] ffmpeg/ffprobe CBS verified {fname} ({len(expected)} fields)")


def main():
    clang = find_tool("clang") or find_tool("cc")
    if not clang:
        print("ERROR: clang/cc not found", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="vcu_open_test_") as tmpdir:
        bin_path = os.path.join(tmpdir, "vcu_open_test")
        dump_dir = os.path.join(tmpdir, "headers")
        os.makedirs(dump_dir, exist_ok=True)

        compile_cmd = [
            clang,
            "-std=c11",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            *SOURCES,
            "-lm",
            "-lpthread",
            "-o",
            bin_path,
        ]
        print("Compiling:", " ".join(compile_cmd))
        subprocess.run(compile_cmd, check=True)

        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1:abort_on_error=1"
        env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
        subprocess.run([bin_path, "--dump-dir", dump_dir], env=env, check=True)

        ffmpeg_bin = find_tool("ffmpeg")
        ffprobe_bin = find_tool("ffprobe")
        if ffmpeg_bin:
            verify_headers_with_ffmpeg(ffmpeg_bin, ffprobe_bin, dump_dir)
        else:
            print("[WARN] ffmpeg not found; skipped CBS bitstream verification")

    return 0


if __name__ == "__main__":
    sys.exit(main())
