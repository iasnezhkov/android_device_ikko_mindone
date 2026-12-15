#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

usage() {
    cat >&2 <<'EOF'
usage: compile_shaders.sh [output_dir]
  Compiles all GLSL 450 compute shaders in gpu/shaders/*.comp to Vulkan 1.1 SPIR-V
  using glslc (-O) and validates every .spv with spirv-val under both
  --target-env vulkan1.1 and --target-env vulkan1.3, so one binary runs on the
  Mali-G57 DDK (Vulkan 1.3) and on Mesa PanVK (Vulkan 1.1).
EOF
    exit 2
}

if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
    usage
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SHADER_DIR="${SCRIPT_DIR}/shaders"
OUT_DIR="${1:-/tmp/camera-open-build/shaders}"
mkdir -p "${OUT_DIR}"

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

COMPILER="$(find_shader_tool glslc || true)"
if [ -z "${COMPILER}" ]; then
    echo "glslc not found in PATH or Android NDK" >&2
    exit 1
fi

VALIDATOR="$(find_shader_tool spirv-val || true)"
if [ -z "${VALIDATOR}" ]; then
    echo "spirv-val not found in PATH or Android NDK" >&2
    exit 1
fi

for src in "${SHADER_DIR}"/*.comp; do
    base="$(basename "${src}" .comp)"
    out="${OUT_DIR}/${base}.spv"
    "${COMPILER}" --target-env=vulkan1.1 -O "${src}" -o "${out}"
    "${VALIDATOR}" --target-env vulkan1.1 "${out}"
    "${VALIDATOR}" --target-env vulkan1.3 "${out}"
    echo "OK ${base}.spv ($(wc -c < "${out}" | tr -d ' ') bytes, vulkan1.1+1.3)"
done
