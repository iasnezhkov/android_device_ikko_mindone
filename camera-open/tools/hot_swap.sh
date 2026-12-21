#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

usage() {
    cat >&2 <<'EOF'
usage: hot_swap.sh <profile|lut|shader|hal-lib|stack> <arg>
  profile <file.json>        Push sensor profile JSON to /data/vendor/camera/mindone/ and send SIGUSR1
  lut <file.cube>            Push 3D LUT .cube to /data/vendor/camera/mindone/luts/ and send SIGUSR1
  shader <file.spv|file.comp> Compile (if .comp via glslc+spirv-val) and push SPIR-V shader, send SIGUSR1
  hal-lib <file.so>          Push libmindone_isp_core.so or libmindone_open_camera_hal.so and restart HAL
  stack <open|legacy>        Toggle persist.vendor.camera.stack between open and legacy HAL
EOF
    exit 2
}

[ $# -eq 2 ] || usage
MODE="$1"
ARG="$2"
DEST="/data/vendor/camera/mindone"
SVC="vendor.camera-provider-mindone-open"
BIN="android.hardware.camera.provider-service.mindone.open"

reload_assets() {
    adb shell "chown -R cameraserver:camera ${DEST} && chmod -R u+rwX,g+rX,o-rwx ${DEST} && restorecon -R ${DEST} 2>/dev/null || true"
    adb shell "pkill -USR1 -f ${BIN} 2>/dev/null || true"
}

find_shader_tool() {
    local tool="$1"
    if command -v "${tool}" >/dev/null 2>&1; then
        command -v "${tool}"
        return 0
    fi
    if [ -n "${ANDROID_NDK_HOME:-}" ]; then
        for cand in "${ANDROID_NDK_HOME}"/shader-tools/*/"${tool}"; do
            if [ -x "$cand" ]; then
                echo "$cand"
                return 0
            fi
        done
    fi
    for cand in "${HOME}"/Library/Android/sdk/ndk/*/shader-tools/*/"${tool}"; do
        if [ -x "$cand" ]; then
            echo "$cand"
            return 0
        fi
    done
    return 1
}

case "$MODE" in
    profile)
        [ -f "$ARG" ] || { echo "missing file: $ARG" >&2; exit 1; }
        adb root
        adb shell "mkdir -p ${DEST}"
        adb push "$ARG" "${DEST}/$(basename "$ARG")"
        reload_assets
        ;;
    lut)
        [ -f "$ARG" ] || { echo "missing file: $ARG" >&2; exit 1; }
        adb root
        adb shell "mkdir -p ${DEST}/luts"
        adb push "$ARG" "${DEST}/luts/$(basename "$ARG")"
        reload_assets
        ;;
    shader)
        [ -f "$ARG" ] || { echo "missing file: $ARG" >&2; exit 1; }
        adb root
        SPV_FILE="$ARG"
        if [[ "$ARG" == *.comp ]]; then
            GLSLC="$(find_shader_tool glslc || true)"
            SVAL="$(find_shader_tool spirv-val || true)"
            [ -n "$GLSLC" ] || { echo "glslc not found" >&2; exit 1; }
            BASE="$(basename "$ARG" .comp)"
            TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/mindone-shader.XXXXXX")"
            trap 'rm -rf "${TMP_DIR}"' EXIT
            SPV_FILE="${TMP_DIR}/${BASE}.spv"
            "$GLSLC" --target-env=vulkan1.1 -O "$ARG" -o "$SPV_FILE"
            if [ -n "$SVAL" ]; then
                "$SVAL" --target-env vulkan1.1 "$SPV_FILE"
                "$SVAL" --target-env vulkan1.3 "$SPV_FILE"
            fi
        fi
        adb shell "mkdir -p ${DEST}/shaders"
        adb push "$SPV_FILE" "${DEST}/shaders/$(basename "$SPV_FILE")"
        reload_assets
        ;;
    hal-lib)
        [ -f "$ARG" ] || { echo "missing file: $ARG" >&2; exit 1; }
        adb root
        adb remount
        adb push "$ARG" "/vendor/lib64/$(basename "$ARG")"
        adb shell "stop ${SVC} && start ${SVC}"
        ;;
    stack)
        [ "$ARG" = "open" ] || [ "$ARG" = "legacy" ] || usage
        adb root
        adb shell "setprop persist.vendor.camera.stack ${ARG}"
        ;;
    *)
        usage
        ;;
esac
