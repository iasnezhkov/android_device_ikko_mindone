#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

usage() {
    cat >&2 <<'EOF'
usage: live_bringup_verify.sh [--build-dir /tmp/camera-open-build-android] [--out-dir ~/Downloads/mindone-open-bringup] [--live-vcm] [--skip-build]
  Deploys ARM64 API 35 mindone-cam-cli, unit tests, 7 Vulkan 1.1/1.3 .spv shaders, sensor profiles and look LUTs
  into /data/local/tmp/mindone-cam-open/ on a USB-connected iKKO MindOne (non-destructive, zero /vendor edits),
  verifies Vulkan 1.1/1.3 Mali-G57 MC2 + kernel nodes + Bionic ARM64 unit tests, and saves logs locally.
EOF
    exit 2
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CAM_OPEN_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="/tmp/camera-open-build-android"
OUT_DIR="${HOME}/Downloads/mindone-open-bringup-$(date +%Y%m%d-%H%M%S)"
LIVE_VCM=0
SKIP_BUILD=0

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --live-vcm) LIVE_VCM=1; shift ;;
        --skip-build) SKIP_BUILD=1; shift ;;
        -h|--help) usage ;;
        *) usage ;;
    esac
done

find_ndk() {
    if [ -n "${ANDROID_NDK_HOME:-}" ] && [ -f "${ANDROID_NDK_HOME}/build/cmake/android.toolchain.cmake" ]; then
        echo "${ANDROID_NDK_HOME}"
        return 0
    fi
    for d in "${HOME}"/Library/Android/sdk/ndk/*; do
        if [ -f "${d}/build/cmake/android.toolchain.cmake" ]; then
            echo "${d}"
            return 0
        fi
    done
    return 1
}

if [ "${SKIP_BUILD}" -eq 0 ]; then
    NDK_ROOT="$(find_ndk || true)"
    [ -n "${NDK_ROOT}" ] || { echo "Android NDK not found; set ANDROID_NDK_HOME" >&2; exit 1; }
    cmake -S "${CAM_OPEN_DIR}" -B "${BUILD_DIR}" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="${NDK_ROOT}/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a \
        -DANDROID_PLATFORM=android-35 \
        -DCMAKE_BUILD_TYPE=Release
    cmake --build "${BUILD_DIR}"
fi

adb get-state >/dev/null 2>&1 || { echo "No adb device detected; connect MindOne via USB" >&2; exit 1; }
adb root >/dev/null 2>&1 || true
adb wait-for-device

mkdir -p "${OUT_DIR}"
REMOTE="/data/local/tmp/mindone-cam-open"
adb shell "rm -rf ${REMOTE} && mkdir -p ${REMOTE}/shaders ${REMOTE}/profiles/looks"

for bin in mindone-cam-cli mindone_sim test_isp_core test_hal_and_3a test_comp_photo test_its_cts_contract test_v4l2_and_provider; do
    if [ -f "${BUILD_DIR}/${bin}" ]; then
        adb push "${BUILD_DIR}/${bin}" "${REMOTE}/${bin}" >/dev/null
    fi
done
for spv in "${BUILD_DIR}"/shaders/*.spv; do
    [ -f "${spv}" ] && adb push "${spv}" "${REMOTE}/shaders/$(basename "${spv}")" >/dev/null
done
for f in "${CAM_OPEN_DIR}"/profiles/*.json; do
    [ -f "${f}" ] && adb push "${f}" "${REMOTE}/profiles/$(basename "${f}")" >/dev/null
done
for f in "${CAM_OPEN_DIR}"/profiles/looks/*; do
    [ -f "${f}" ] && adb push "${f}" "${REMOTE}/profiles/looks/$(basename "${f}")" >/dev/null
done
adb shell "chmod 0755 ${REMOTE}/mindone-cam-cli ${REMOTE}/mindone_sim ${REMOTE}/test_* 2>/dev/null || true"

echo "[1/4] Probing hardware + Mali-G57 Vulkan 1.1/1.3 SPIR-V on device..."
adb shell "${REMOTE}/mindone-cam-cli probe --json --shader-dir ${REMOTE}/shaders" | tee "${OUT_DIR}/probe.json"

echo "[2/4] Running ARM64 Bionic unit tests on device..."
for t in test_isp_core test_hal_and_3a test_comp_photo test_its_cts_contract test_v4l2_and_provider; do
    if adb shell "[ -x ${REMOTE}/${t} ]" >/dev/null 2>&1; then
        adb shell "TMPDIR=${REMOTE} MINDONE_SHADER_DIR=${REMOTE}/shaders MINDONE_PROFILES_DIR=${REMOTE}/profiles ${REMOTE}/${t}" | tee "${OUT_DIR}/${t}.log"
    fi
done

echo "[3/4] Checking kernel camera nodes and V4L2/Media topology..."
adb shell "ls -la /dev/media* /dev/video* /dev/v4l-subdev* /dev/camera-* /dev/MAINAF /dev/hf_manager /sys/bus/nvmem/devices/4-0050/nvmem /sys/devices/platform/soc/10010000.kp/hall_position 2>&1 || true" \
    | tee "${OUT_DIR}/dev_nodes.log"

if [ "${LIVE_VCM}" -eq 1 ]; then
    echo "[4/4] Running live DW9800WAF VCM sweep (pausing legacy HAL briefly)..."
    adb shell "stop vendor.camera-provider-mindone 2>/dev/null || true"
    adb shell "${REMOTE}/mindone-cam-cli af-sweep --vcm-min 220 --vcm-max 520 --step 30 --out ${REMOTE}/af_sweep.csv" \
        | tee "${OUT_DIR}/af_sweep.json" || true
    adb pull "${REMOTE}/af_sweep.csv" "${OUT_DIR}/af_sweep.csv" >/dev/null 2>&1 || true
    adb shell "start vendor.camera-provider-mindone 2>/dev/null || true"
else
    echo "[4/4] Synthetic burst + UltraHDR smoke check on ARM64 device..."
    adb shell "${REMOTE}/mindone-cam-cli grab-burst --synthetic --frames 4 --out ${REMOTE}/smoke.mraw && ${REMOTE}/mindone-cam-cli develop --in ${REMOTE}/smoke.mraw --mode hdrplus --look iphone_like --out ${REMOTE}/smoke_hdr.png --ultrahdr ${REMOTE}/smoke_gm.pgm --shader-dir ${REMOTE}/shaders" \
        | tee "${OUT_DIR}/smoke_develop.json"
fi

adb shell "input keyevent KEYCODE_SLEEP 2>/dev/null || true"
echo "Bring-up verification complete. Artifacts saved to: ${OUT_DIR}"
