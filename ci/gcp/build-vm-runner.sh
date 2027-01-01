#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:/snap/bin:${PATH:-}"

META="http://metadata.google.internal/computeMetadata/v1/instance/attributes"
meta() {
  curl -fsS -H "Metadata-Flavor: Google" "${META}/$1" 2>/dev/null || echo "${2:-}"
}

PROJECT_ID="$(curl -fsS -H "Metadata-Flavor: Google" "http://metadata.google.internal/computeMetadata/v1/project/project-id")"
ASSETS_BUCKET="$(meta assets_bucket)"
RELEASE_TAG="$(meta release_tag "lineage-24.0-$(date -u +%Y%m%d)-gcp")"
ROM_FLAVOR="$(meta rom_flavor "lineage")"
case "$ROM_FLAVOR" in
  lineage|crdroid|both) ;;
  *) echo "FATAL: unsupported rom_flavor $ROM_FLAVOR" >&2; exit 1 ;;
esac
CCACHE_MODE="$(meta ccache_mode "")"
if [ -z "$CCACHE_MODE" ]; then
  if [ "$ROM_FLAVOR" = "both" ]; then
    CCACHE_MODE="shared"
  else
    CCACHE_MODE="per_flavor"
  fi
fi
case "$CCACHE_MODE" in
  shared|per_flavor) ;;
  *) echo "FATAL: unsupported ccache_mode $CCACHE_MODE" >&2; exit 1 ;;
esac
if [ "$CCACHE_MODE" = "shared" ]; then
  CCACHE_OBJ="ccache/android17-mindone.tar.zst"
  CCACHE_SEED_FALLBACKS=("ccache/los24-mindone.tar.zst" "ccache/crdroid13-mindone.tar.zst")
elif [ "$ROM_FLAVOR" = "crdroid" ]; then
  CCACHE_OBJ="ccache/crdroid13-mindone.tar.zst"
  CCACHE_SEED_FALLBACKS=("ccache/android17-mindone.tar.zst" "ccache/los24-mindone.tar.zst")
else
  CCACHE_OBJ="ccache/los24-mindone.tar.zst"
  CCACHE_SEED_FALLBACKS=("ccache/android17-mindone.tar.zst" "ccache/crdroid13-mindone.tar.zst")
fi
RELEASE_TAG_LINEAGE="$(meta release_tag_lineage "")"
RELEASE_TAG_CRDROID="$(meta release_tag_crdroid "")"
if [ "$ROM_FLAVOR" = "both" ]; then
  if [ -z "$RELEASE_TAG_LINEAGE" ]; then
    case "$RELEASE_TAG" in
      lineage-*) RELEASE_TAG_LINEAGE="$RELEASE_TAG" ;;
      crdroid-13.2-*) RELEASE_TAG_LINEAGE="lineage-24.0-${RELEASE_TAG#crdroid-13.2-}" ;;
      *) RELEASE_TAG_LINEAGE="lineage-24.0-${RELEASE_TAG}" ;;
    esac
  fi
  if [ -z "$RELEASE_TAG_CRDROID" ]; then
    case "$RELEASE_TAG" in
      crdroid-*) RELEASE_TAG_CRDROID="$RELEASE_TAG" ;;
      lineage-24.0-*) RELEASE_TAG_CRDROID="crdroid-13.2-${RELEASE_TAG#lineage-24.0-}" ;;
      *) RELEASE_TAG_CRDROID="crdroid-13.2-${RELEASE_TAG}" ;;
    esac
  fi
fi
RUN_ID="$(meta run_id "")"
MONTH_PREFIX="$(meta month_prefix "$(date -u +%Y%m)")"
BUILD_VARIANT="$(meta build_variant "userdebug")"
DEVICE_BRANCH="$(meta device_branch "lineage-24.0")"
DEVICE_SHA="$(meta device_sha "")"
BUILD_KERNEL_LEGACY="$(meta build_kernel "0")"
BUILD_MODE="$(meta build_mode "")"
if [ -z "$BUILD_MODE" ]; then
  if [ "$BUILD_KERNEL_LEGACY" = "1" ]; then
    BUILD_MODE="kernel_and_rom"
  else
    BUILD_MODE="rom_only"
  fi
fi
KERNEL_SOURCE_GCS="$(meta kernel_source_gcs "")"
KERNEL_REPO_URL="$(meta kernel_repo_url "https://github.com/iasnezhkov/android_kernel_ikko_mindone.git")"
KERNEL_REF="$(meta kernel_ref "android17-6.18")"
KERNEL_RELEASE_TAG="$(meta kernel_release_tag "")"
PROMOTE_KERNEL_LATEST="$(meta promote_kernel_latest "true")"
KERNEL_PREBUILT_TARBALL_EXPLICIT="$(meta kernel_prebuilt_tarball "")"
KERNEL_PREBUILT_TARBALL="${KERNEL_PREBUILT_TARBALL_EXPLICIT:-kernel/mindone-kernel-6.18.tar.zst}"
KERNEL_CHECKSUM_OBJ=""
if [ -n "$KERNEL_RELEASE_TAG" ]; then
  KERNEL_PREBUILT_TARBALL="kernel/releases/${KERNEL_RELEASE_TAG}/mindone-kernel-${KERNEL_RELEASE_TAG}.tar.zst"
  KERNEL_CHECKSUM_OBJ="kernel/releases/${KERNEL_RELEASE_TAG}/SHA256SUMS"
fi
KEY_SECRET="$(meta key_secret "mindone-community-keys")"
VENDOR_TARBALL="$(meta vendor_tarball "blobs/proprietary_vendor_ikko_mindone.tar.zst")"
CAMERA_AI_TARBALL="$(meta camera_ai_tarball "blobs/mindone-camera-ai.tar.zst")"
OPEN_CL_TARBALL="$(meta open_cl_tarball "blobs/mindone-open-cl.tar.zst")"
TOOLS_TARBALL="$(meta tools_tarball "scripts/mindone-release-tools.tar.zst")"
DEFAULT_UPDATER_URI_LINEAGE="https://mindone.nonbiri.dev/updater/{device}/{type}/{incr}"
DEFAULT_UPDATER_URI_CRDROID="https://mindone.nonbiri.dev/updater/crdroid/{device}/{incr}"
UPDATER_URI_OVERRIDE="$(meta updater_uri "")"
UPDATER_URI_LINEAGE="$(meta updater_uri_lineage "${UPDATER_URI_OVERRIDE:-$DEFAULT_UPDATER_URI_LINEAGE}")"
UPDATER_URI_CRDROID="$(meta updater_uri_crdroid "${UPDATER_URI_OVERRIDE:-$DEFAULT_UPDATER_URI_CRDROID}")"
if [ "$ROM_FLAVOR" = "crdroid" ]; then
  UPDATER_URI="$UPDATER_URI_CRDROID"
else
  UPDATER_URI="$UPDATER_URI_LINEAGE"
fi
PACKAGE_BASE_URL="$(meta package_base_url "https://github.com/iasnezhkov/android_device_ikko_mindone/releases/download/${RELEASE_TAG}")"
PACKAGE_BASE_URL_LINEAGE="$(meta package_base_url_lineage "")"
PACKAGE_BASE_URL_CRDROID="$(meta package_base_url_crdroid "")"
USE_CCACHE="$(meta use_ccache "1")"
HAL_PROFILE="$(meta hal_profile "stable")"
OPEN_HAL_FLAGS_RAW="$(meta open_hal_flags "")"
KERNEL_OPTIN_MODULES_RAW="$(meta kernel_optin_modules "")"
CREATE_DRAFT_RELEASE="$(meta create_draft_release "false")"
MIRROR_TO_R2="$(meta mirror_to_r2 "false")"

case "$HAL_PROFILE" in
  stable|experimental) ;;
  *) echo "FATAL: unsupported hal_profile $HAL_PROFILE" >&2; exit 1 ;;
esac
if [[ "$OPEN_HAL_FLAGS_RAW" == *$'\n'* || "$OPEN_HAL_FLAGS_RAW" == *$'\r'* ]]; then
  echo "FATAL: open_hal_flags must not contain newlines" >&2
  exit 1
fi
if [[ "$KERNEL_OPTIN_MODULES_RAW" == *$'\n'* || "$KERNEL_OPTIN_MODULES_RAW" == *$'\r'* ]]; then
  echo "FATAL: kernel_optin_modules must not contain newlines" >&2
  exit 1
fi

OPEN_HAL_PAIR_LIST=()
OPEN_HAL_SEEN_KEYS=" "
OPEN_CAMERA_MODE="vendor"
OPEN_GPU_MODE="mali_ddk"
OPEN_GPU_VULKAN_MODE="none"
OPEN_GRALLOC_MODE="vendor"
OPEN_VOWIFI_MODE="false"
if [ -n "$OPEN_HAL_FLAGS_RAW" ]; then
  OPEN_HAL_RAW_TOKS=()
  IFS=$' \t' read -r -a OPEN_HAL_RAW_TOKS <<< "$OPEN_HAL_FLAGS_RAW" || true
  if [ "${#OPEN_HAL_RAW_TOKS[@]}" -gt 0 ]; then
    for tok in "${OPEN_HAL_RAW_TOKS[@]}"; do
      [ -n "$tok" ] || continue
      if [[ "$tok" != *=* ]]; then
        echo "FATAL: invalid open_hal_flags token (expected KEY=VALUE): $tok" >&2
        exit 1
      fi
      k="${tok%%=*}"
      v="${tok#*=}"
      case "$k" in
        MINDONE_OPEN_HWC|MINDONE_OPEN_MDP_DIRECT|MINDONE_OPEN_FINGERPRINT|MINDONE_OPEN_TEE_REE|MINDONE_OPEN_GNSS_DIRECT|MINDONE_OPEN_CONNSYS_WMT|MINDONE_OPEN_BT_VENDOR|MINDONE_OPEN_MODEM_PLUMBING|MINDONE_OPEN_MODEM_BOOT|MINDONE_OPEN_RADIO|MINDONE_OPEN_SENSORS_RUST|MINDONE_OPEN_FUELGAUGE|MINDONE_OPEN_VIDEO_SHIMS|MINDONE_OPEN_VCU|MINDONE_OPEN_SPEECH_PARSER)
          case "$v" in
            true|false) ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        MINDONE_OPEN_VOWIFI)
          case "$v" in
            true|false) OPEN_VOWIFI_MODE="$v" ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        MINDONE_OPEN_GRALLOC)
          case "$v" in
            vendor|minigbm) OPEN_GRALLOC_MODE="$v" ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        MINDONE_OPEN_GPU)
          case "$v" in
            mali_ddk|panfrost) OPEN_GPU_MODE="$v" ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        MINDONE_OPEN_GPU_VULKAN)
          case "$v" in
            none|panvk) OPEN_GPU_VULKAN_MODE="$v" ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        MINDONE_OPEN_CAMERA)
          case "$v" in
            vendor|open) OPEN_CAMERA_MODE="$v" ;;
            *) echo "FATAL: invalid value for ${k}: ${v}" >&2; exit 1 ;;
          esac
          ;;
        *)
          echo "FATAL: disallowed open_hal_flags key: ${k}" >&2
          exit 1
          ;;
      esac
      if [[ "$OPEN_HAL_SEEN_KEYS" == *" ${k} "* ]]; then
        echo "FATAL: duplicate open_hal_flags key: ${k}" >&2
        exit 1
      fi
      OPEN_HAL_SEEN_KEYS="${OPEN_HAL_SEEN_KEYS}${k} "
      OPEN_HAL_PAIR_LIST+=("${k}=${v}")
    done
  fi
fi
OPEN_HAL_FLAGS="${OPEN_HAL_PAIR_LIST[*]:-}"
if [ "$OPEN_GPU_VULKAN_MODE" = "panvk" ] && [ "$OPEN_GPU_MODE" != "panfrost" ]; then
  echo "FATAL: MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost" >&2
  exit 1
fi

KERNEL_OPTIN_LIST=()
KERNEL_OPTIN_SEEN=" "
if [ -n "$KERNEL_OPTIN_MODULES_RAW" ]; then
  KERNEL_OPTIN_RAW_TOKS=()
  IFS=$' \t' read -r -a KERNEL_OPTIN_RAW_TOKS <<< "$KERNEL_OPTIN_MODULES_RAW" || true
  if [ "${#KERNEL_OPTIN_RAW_TOKS[@]}" -gt 0 ]; then
    for tok in "${KERNEL_OPTIN_RAW_TOKS[@]}"; do
      [ -n "$tok" ] || continue
      case "$tok" in
        mindone_cam_v4l2|panfrost_mt6789) ;;
        *) echo "FATAL: disallowed kernel_optin_modules token: ${tok}" >&2; exit 1 ;;
      esac
      if [[ "$KERNEL_OPTIN_SEEN" == *" ${tok} "* ]]; then
        echo "FATAL: duplicate kernel_optin_modules token: ${tok}" >&2
        exit 1
      fi
      KERNEL_OPTIN_SEEN="${KERNEL_OPTIN_SEEN}${tok} "
      KERNEL_OPTIN_LIST+=("$tok")
    done
  fi
fi
if [ "$OPEN_GPU_MODE" = "panfrost" ] && [[ "$KERNEL_OPTIN_SEEN" != *" panfrost_mt6789 "* ]]; then
  KERNEL_OPTIN_SEEN="${KERNEL_OPTIN_SEEN}panfrost_mt6789 "
  KERNEL_OPTIN_LIST+=("panfrost_mt6789")
fi
if [ "$OPEN_CAMERA_MODE" = "open" ] && [[ "$KERNEL_OPTIN_SEEN" != *" mindone_cam_v4l2 "* ]]; then
  KERNEL_OPTIN_SEEN="${KERNEL_OPTIN_SEEN}mindone_cam_v4l2 "
  KERNEL_OPTIN_LIST+=("mindone_cam_v4l2")
fi
KERNEL_OPTIN_MODULES="${KERNEL_OPTIN_LIST[*]:-}"

if [ "$HAL_PROFILE" = "stable" ] && { [ -n "$OPEN_HAL_FLAGS" ] || [ -n "$KERNEL_OPTIN_MODULES" ]; }; then
  echo "FATAL: open_hal_flags and kernel_optin_modules require hal_profile=experimental" >&2
  exit 1
fi
if [ "$HAL_PROFILE" = "experimental" ] || [ -n "$OPEN_HAL_FLAGS" ] || [ -n "$KERNEL_OPTIN_MODULES" ]; then
  PROMOTE_KERNEL_LATEST="false"
  CREATE_DRAFT_RELEASE="false"
  MIRROR_TO_R2="false"
  if [ "$BUILD_MODE" = "rom_only" ] && [ -z "$KERNEL_RELEASE_TAG" ] && [ -z "$KERNEL_PREBUILT_TARBALL_EXPLICIT" ]; then
    echo "FATAL: experimental rom_only requires kernel_release_tag (or build_mode=kernel_and_rom) so it cannot pull the stable latest kernel" >&2
    exit 1
  fi
fi

BUILD_ROOT="/mnt/build"
SHM_KEYS="/dev/shm/mindone-keys"
BUILDER_HOME="/home/builder"

if [ "${MINDONE_AS_BUILDER:-0}" != "1" ]; then
  umask 077
  export HOME="${HOME:-/root}"
  LOG_FILE="/tmp/mindone-build-${RELEASE_TAG}.log"
  exec > >(tee -a "$LOG_FILE") 2>&1
  T_BOOT="$(date +%s)"

  cleanup() {
    local rc=$?
    if [ -d "$SHM_KEYS" ]; then
      find "$SHM_KEYS" -type f -exec shred -u {} + 2>/dev/null || true
      rm -rf "$SHM_KEYS"
    fi
    if [ -n "$ASSETS_BUCKET" ]; then
      local log_stem="${RELEASE_TAG}"
      [ -n "$RUN_ID" ] && log_stem="${RELEASE_TAG}-${RUN_ID}"
      printf '%s\n' "$rc" | gcloud storage cp - "gs://${ASSETS_BUCKET}/logs/${MONTH_PREFIX}/${log_stem}.exitcode" || true
      gcloud storage cp "$LOG_FILE" "gs://${ASSETS_BUCKET}/logs/${log_stem}-rc${rc}.log" || true
      if [ "$rc" -ne 143 ] && [ "$BUILD_MODE" != "kernel_only" ] && [ "$USE_CCACHE" = "1" ] && [ -f "$BUILD_ROOT/.mka_started" ] && [ ! -f "$BUILD_ROOT/.ccache_saved" ] && [ -d "$BUILD_ROOT/ccache" ]; then
        local ccache_mb ccache_tmp
        ccache_mb="$(du -sm "$BUILD_ROOT/ccache" 2>/dev/null | awk '{print $1}' || echo 0)"
        if [ "${ccache_mb:-0}" -ge 50 ]; then
          ccache_tmp="gs://${ASSETS_BUCKET}/${CCACHE_OBJ}.tmp.${RUN_ID:-$$}"
          if tar -I 'zstd -T0 -1' -cf - -C "$BUILD_ROOT/ccache" . | gcloud storage cp - "$ccache_tmp"; then
            gcloud storage mv "$ccache_tmp" "gs://${ASSETS_BUCKET}/${CCACHE_OBJ}" || true
          else
            gcloud storage rm "$ccache_tmp" >/dev/null 2>&1 || true
          fi
        fi
      fi
      sleep 1
      gcloud storage cp "$LOG_FILE" "gs://${ASSETS_BUCKET}/logs/${log_stem}-rc${rc}.log" || true
    fi
    sudo systemctl poweroff --no-block || sudo poweroff -f || true
  }
  trap 'exit 143' TERM INT
  trap cleanup EXIT

  export DEBIAN_FRONTEND=noninteractive
  sudo apt-get update -qq
  if [ "$BUILD_MODE" = "kernel_only" ]; then
    sudo apt-get install -y -qq --no-install-recommends \
      ca-certificates curl device-tree-compiler git kmod mdadm python3 tar zstd
  else
    ROM_APT_PKGS=(
      bc bison build-essential ca-certificates ccache curl device-tree-compiler flex fontconfig git git-lfs
      gnupg gperf kmod libelf-dev liblz4-tool libncurses6 libncurses-dev
      libssl-dev libxml2 libxml2-utils lzop mdadm openssl python3 python3-pip
      rsync schedtool squashfs-tools tar unzip xsltproc zip zlib1g-dev zstd
    )
    if [ "$OPEN_GPU_MODE" = "panfrost" ]; then
      ROM_APT_PKGS+=(ninja-build pkg-config python3-mako python3-packaging python3-yaml)
    fi
    sudo apt-get install -y -qq --no-install-recommends "${ROM_APT_PKGS[@]}"
  fi

  sudo mkdir -p "$BUILD_ROOT"
  SCRATCH_DISK="/dev/disk/by-id/google-build-scratch"
  if [ -b "$SCRATCH_DISK" ]; then
    sudo mkfs.ext4 -F -O ^has_journal "$SCRATCH_DISK"
    sudo mount -o discard,defaults,noatime "$SCRATCH_DISK" "$BUILD_ROOT"
  else
    NVME_DEVS=()
    for dev in /dev/disk/by-id/google-local-nvme-ssd-*; do
      case "$dev" in
        *-part*) continue ;;
      esac
      if [ -b "$dev" ]; then
        NVME_DEVS+=("$(readlink -f "$dev")")
      fi
    done
    if [ "${#NVME_DEVS[@]}" -eq 0 ]; then
      ROOT_SRC="$(findmnt -no SOURCE / 2>/dev/null || true)"
      ROOT_PK="$(lsblk -no PKNAME "$ROOT_SRC" 2>/dev/null | head -n 1 || true)"
      if [ -n "$ROOT_PK" ]; then
        for dev in /dev/nvme*n*; do
          case "$dev" in
            *p*) continue ;;
          esac
          [ -b "$dev" ] || continue
          [ "$(basename "$dev")" = "$ROOT_PK" ] && continue
          [ -z "$(lsblk -nrpo MOUNTPOINT "$dev" 2>/dev/null | tr -d '[:space:]')" ] || continue
          NVME_DEVS+=("$dev")
        done
      fi
    fi
    if [ "${#NVME_DEVS[@]}" -ge 2 ]; then
      sudo mdadm --create /dev/md0 --run --force --level=0 --raid-devices="${#NVME_DEVS[@]}" "${NVME_DEVS[@]}" </dev/null
      sudo mkfs.ext4 -F -O ^has_journal /dev/md0
      sudo mount -o discard,defaults,noatime /dev/md0 "$BUILD_ROOT"
    elif [ "${#NVME_DEVS[@]}" -eq 1 ]; then
      sudo mkfs.ext4 -F -O ^has_journal "${NVME_DEVS[0]}"
      sudo mount -o discard,defaults,noatime "${NVME_DEVS[0]}" "$BUILD_ROOT"
    else
      echo "FATAL: no scratch disk found at $SCRATCH_DISK or google-local-nvme-ssd-*" >&2
      exit 1
    fi
  fi

  id -u builder >/dev/null 2>&1 || sudo useradd -m -d "$BUILDER_HOME" -s /bin/bash builder
  mkdir -p "$BUILDER_HOME" "$BUILD_ROOT/tmp" "$BUILD_ROOT/bin" "$BUILD_ROOT/los" "$BUILD_ROOT/ccache" "$BUILD_ROOT/tools" "$BUILD_ROOT/out-release" "$BUILD_ROOT/kernel-out" "$SHM_KEYS"
  cp -f "$0" "$BUILD_ROOT/run-as-builder.sh"
  chmod 755 "$BUILD_ROOT/run-as-builder.sh"
  chown -R builder:builder "$BUILDER_HOME" "$BUILD_ROOT" "$SHM_KEYS"
  chmod 700 "$SHM_KEYS"
  df -h / "$BUILD_ROOT"
  T_SETUP_DONE="$(date +%s)"
  echo "[timing] root_setup=$((T_SETUP_DONE - T_BOOT))s mode=${BUILD_MODE} hal_profile=${HAL_PROFILE}"

  su -s /bin/bash builder -c "export HOME='${BUILDER_HOME}' USER='builder' MINDONE_AS_BUILDER=1 T_BOOT='${T_BOOT}'; bash '${BUILD_ROOT}/run-as-builder.sh'"
  exit $?
fi

export HOME="$BUILDER_HOME"
export USER="builder"
export TMPDIR="$BUILD_ROOT/tmp"
export PATH="$BUILD_ROOT/bin:$PATH"
ulimit -n 65536 || true

T_START="${T_BOOT:-$(date +%s)}"
T_KERNEL_SEC=0
T_SYNC_SEC=0
T_MKA_SEC=0
T_SIGN_OTA_SEC=0
T_UPLOAD_SEC=0
CCACHE_RESTORE_PID=""
CCACHE_SAVE_PID=""

builder_cleanup() {
  if [ -n "$CCACHE_RESTORE_PID" ] && kill -0 "$CCACHE_RESTORE_PID" 2>/dev/null; then
    kill "$CCACHE_RESTORE_PID" 2>/dev/null || true
    wait "$CCACHE_RESTORE_PID" 2>/dev/null || true
  fi
  if [ -n "$CCACHE_SAVE_PID" ] && kill -0 "$CCACHE_SAVE_PID" 2>/dev/null; then
    wait "$CCACHE_SAVE_PID" 2>/dev/null || true
  fi
}
trap builder_cleanup EXIT

curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo -o "$BUILD_ROOT/bin/repo"
chmod +x "$BUILD_ROOT/bin/repo"

git config --global user.name "MindOne Community Builder"
git config --global user.email "builder@nonbiri.dev"
git config --global color.ui false
git lfs install --skip-repo 2>/dev/null || true

repo_sync_with_retry() {
  local jobs="$1"
  local attempt=1
  local max_attempts=5
  while true; do
    if repo sync -c -j"$jobs" --force-sync --no-clone-bundle --no-tags --optimized-fetch </dev/null; then
      return 0
    fi
    if [ "$attempt" -ge "$max_attempts" ]; then
      echo "FATAL: repo sync failed after ${attempt} attempts" >&2
      return 1
    fi
    local delay=$((attempt * 30))
    if [ "$jobs" -gt 4 ]; then
      jobs=$((jobs / 2))
    else
      jobs=2
    fi
    echo "WARN: repo sync attempt ${attempt}/${max_attempts} failed; retrying in ${delay}s with -j${jobs}" >&2
    sleep "$delay"
    attempt=$((attempt + 1))
  done
}

build_kernel_ddk() {
  local t0 t1
  t0="$(date +%s)"
  local kleaf_root="$BUILD_ROOT/kleaf"
  local gki_dir="$kleaf_root/gki-prebuilt"
  local rel_dir="$BUILD_ROOT/kernel-out"
  local out_tag="$KERNEL_RELEASE_TAG"
  if [ -z "$out_tag" ]; then
    out_tag="k618-${RELEASE_TAG}"
  fi
  local kit_name="mindone-kernel-${out_tag}"
  local kit="$kleaf_root/$kit_name"
  local gcs_src_commit=""

  rm -rf "$kleaf_root" "$rel_dir"
  mkdir -p "$kleaf_root/src" "$gki_dir" "$rel_dir"

  if [ -n "$KERNEL_SOURCE_GCS" ]; then
    local src_obj="gs://${ASSETS_BUCKET}/${KERNEL_SOURCE_GCS}"
    local src_dl="$kleaf_root/kernel-source.tar.zst"
    gcloud storage cp "$src_obj" "$src_dl"
    gcloud storage cp "${src_obj}.sha256" "$kleaf_root/kernel-source.sha256"
    local expected_sha actual_sha
    expected_sha="$(awk '{print $1}' "$kleaf_root/kernel-source.sha256")"
    printf '%s' "$expected_sha" | grep -Eq '^[0-9a-fA-F]{64}$' || {
      echo "FATAL: invalid kernel source sha256 manifest" >&2
      exit 1
    }
    actual_sha="$(sha256sum "$src_dl" | awk '{print $1}')"
    if [ "${expected_sha,,}" != "${actual_sha,,}" ]; then
      echo "FATAL: kernel source sha256 mismatch: $actual_sha != $expected_sha" >&2
      exit 1
    fi
    rm -f "$kleaf_root/kernel-source.sha256"
    local commit_obj="${src_obj%.tar.zst}.commit"
    if gcloud storage ls "$commit_obj" >/dev/null 2>&1; then
      gcs_src_commit="$(gcloud storage cat "$commit_obj" | tr -d '[:space:]')"
    fi
    case "$src_obj" in
      *.tar.zst|*.tzst) tar -I 'zstd -d -T0' -xf "$src_dl" -C "$kleaf_root/src" ;;
      *.tar.gz|*.tgz) tar -xzf "$src_dl" -C "$kleaf_root/src" ;;
      *) tar -xf "$src_dl" -C "$kleaf_root/src" ;;
    esac
    rm -f "$src_dl"
  else
    git init -q "$kleaf_root/src"
    git -C "$kleaf_root/src" fetch --depth=1 "$KERNEL_REPO_URL" "$KERNEL_REF"
    git -C "$kleaf_root/src" checkout -q --detach FETCH_HEAD
  fi

  local gki_meta
  gki_meta="$(python3 -B - "$kleaf_root/src/mindone/gki-base.json" <<'PY'
import json
import sys
from pathlib import Path

pin = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
print(pin["ack_tag"])
print(pin["ack_commit"])
print(pin["gki_build_id"])
print(pin["gki_target"])
PY
)"
  local ack_tag ack_commit gki_build_id gki_target
  ack_tag="$(printf '%s\n' "$gki_meta" | sed -n '1p')"
  ack_commit="$(printf '%s\n' "$gki_meta" | sed -n '2p')"
  gki_build_id="$(printf '%s\n' "$gki_meta" | sed -n '3p')"
  gki_target="$(printf '%s\n' "$gki_meta" | sed -n '4p')"
  local ack_short="${ack_commit:0:12}"
  echo "Building Kleaf 6.18 kernel tag=${out_tag} ack=${ack_tag} gki=${gki_build_id} target=${gki_target}"

  local gki_cache="gs://${ASSETS_BUCKET}/kernel-cache/gki-prebuilt-${gki_build_id}.tar.zst"
  local gki_hit=0
  if gcloud storage ls "$gki_cache" >/dev/null 2>&1; then
    echo "Restoring GKI prebuilts from $gki_cache"
    if gcloud storage cat "$gki_cache" | tar -I 'zstd -d -T0' -xf - -C "$gki_dir"; then
      gki_hit=1
    else
      echo "WARN: GKI prebuilts cache restore failed; re-fetching" >&2
      rm -rf "$gki_dir"
      mkdir -p "$gki_dir"
    fi
  fi
  if [ "$gki_hit" != "1" ]; then
    python3 -B "$kleaf_root/src/mindone/modules/tools/scripts/fetch-gki-prebuilt.py" \
      --gki-base "$kleaf_root/src/mindone/gki-base.json" \
      --dest "$gki_dir"
    local gki_tmp="${gki_cache}.tmp.${RUN_ID:-$$}"
    if tar -I 'zstd -T0 -3' -cf - -C "$gki_dir" . | gcloud storage cp - "$gki_tmp"; then
      gcloud storage mv "$gki_tmp" "$gki_cache" || true
    else
      gcloud storage rm "$gki_tmp" >/dev/null 2>&1 || true
    fi
  fi

  python3 -B - "$gki_dir/manifest.xml" "$ack_commit" <<'PY'
import sys
import xml.etree.ElementTree as ET

root = ET.parse(sys.argv[1]).getroot()
rev = next(p.get("revision") for p in root.iter("project") if p.get("name") == "kernel/common")
if rev != sys.argv[2]:
    raise SystemExit(f"manifest kernel/common revision {rev} != gki-base.json ack_commit {sys.argv[2]}")
print(f"Verified GKI manifest kernel/common == {rev}")
PY

  local ddk_cache="gs://${ASSETS_BUCKET}/kernel-cache/kleaf-ddk-${gki_build_id}-${ack_short}.tar.zst"
  local ddk_hit=0
  mkdir -p "$kleaf_root/ws"
  cd "$kleaf_root/ws"
  if gcloud storage ls "$ddk_cache" >/dev/null 2>&1; then
    echo "Restoring Kleaf DDK workspace from $ddk_cache"
    if gcloud storage cat "$ddk_cache" | tar -I 'zstd -d -T0' -xf - -C "$kleaf_root/ws"; then
      ddk_hit=1
    else
      echo "WARN: Kleaf DDK cache restore failed; re-syncing" >&2
      cd "$kleaf_root"
      rm -rf "$kleaf_root/ws"
      mkdir -p "$kleaf_root/ws"
      cd "$kleaf_root/ws"
    fi
  fi
  if [ "$ddk_hit" != "1" ]; then
    repo init --standalone-manifest -u "file://$gki_dir/manifest.xml" --depth=1 --no-tags </dev/null
    mkdir -p .repo/local_manifests
    cat > .repo/local_manifests/prune-non-ddk.xml <<'XML'
<?xml version="1.0" encoding="UTF-8"?>
<manifest>
  <remove-project name="kernel/common" />
  <remove-project name="kernel/common-modules/wonder" />
  <remove-project name="kernel/common-modules/trusty" />
  <remove-project name="platform/external/virtio-media" />
  <remove-project name="kernel/common-modules/virtual-device" />
  <remove-project name="kernel/devices/google/raviole" />
  <remove-project name="platform/prebuilts/jdk/jdk11" />
  <remove-project name="platform/external/ltp" />
  <remove-project name="platform/bootable/libbootloader" />
  <remove-project name="platform/external/arm-trusted-firmware" />
  <remove-project name="platform/external/boringssl" />
  <remove-project name="platform/external/compiler-rt" />
  <remove-project name="platform/system/libufdt" />
  <remove-project name="platform/external/open-dice" />
  <remove-project name="platform/external/elfutils" />
  <remove-project name="platform/external/googletest" />
  <remove-project name="platform/external/mtools" />
  <remove-project name="platform/prebuilts/fuchsia_sdk" />
  <remove-project name="device/google/cuttlefish_vmm" />
  <remove-project name="platform/prebuilts/gcc/linux-x86/aarch64/aarch64-linux-android-4.9" />
  <remove-project name="platform/prebuilts/gcc/linux-x86/x86/x86_64-linux-android-4.9" />
  <remove-project name="platform/external/u-boot" />
</manifest>
XML
    repo_sync_with_retry 16
    local ddk_tmp="${ddk_cache}.tmp.${RUN_ID:-$$}"
    if tar --exclude='.repo' --exclude='.git' -I 'zstd -T0 -3' -cf - -C "$kleaf_root/ws" . | gcloud storage cp - "$ddk_tmp"; then
      gcloud storage mv "$ddk_tmp" "$ddk_cache" || true
    else
      gcloud storage rm "$ddk_tmp" >/dev/null 2>&1 || true
    fi
  fi

  mv "$kleaf_root/src" "$kleaf_root/ws/common"
  printf 'common --host_platform=@platforms//host\n' > "$kleaf_root/ws/user.bazelrc"

  python3 -B - "$kleaf_root/ws/build/kernel" "$gki_dir" <<'PY'
import sys
from pathlib import Path

bk = Path(sys.argv[1])
gki_dir = sys.argv[2]

vk = bk / "abi/verify_ksymtab.py"
text = vk.read_text(encoding="utf-8")
old = 'if export_type.startswith("EXPORT_SYMBOL") and object in args.objects:'
new = 'if export_type.startswith("EXPORT_SYMBOL") and (object in args.objects or os.path.basename(object) in args.objects):'
if new not in text:
    if old not in text:
        raise SystemExit("verify_ksymtab.py pattern not found")
    vk.write_text(text.replace(old, new, 1), encoding="utf-8")

zlib_build = bk / "kleaf/bzlmod/fake_modules/zlib/BUILD.bazel"
zlib_build.write_text(
    'alias(\n'
    '    name = "zlib",\n'
    '    actual = "@@+_repo_rules+zlib//:zlib",\n'
    '    visibility = ["//visibility:public"],\n'
    ')\n',
    encoding="utf-8",
)

mod_bazel = bk / "kleaf/bzlmod/bazel.MODULE.bazel"
mtext = mod_bazel.read_text(encoding="utf-8")
anchor = 'register_toolchains(\n    "@kleaf_clang_toolchain//:all",'
expected_path = f'local_artifact_path = "{gki_dir}"'
if "declare_kernel_prebuilts" in mtext:
    if expected_path not in mtext:
        raise SystemExit("bazel.MODULE.bazel has mismatched local_artifact_path")
else:
    if anchor not in mtext:
        raise SystemExit("bazel.MODULE.bazel anchor not found")
    snippet = (
        'kernel_prebuilt_ext = use_extension(\n'
        '    "//build/kernel/kleaf:kernel_prebuilt_ext.bzl",\n'
        '    "kernel_prebuilt_ext",\n'
        ')\n'
        'kernel_prebuilt_ext.declare_kernel_prebuilts(\n'
        '    name = "gki_prebuilts",\n'
        f'    {expected_path},\n'
        '    target = "kernel_aarch64",\n'
        ')\n'
        'use_repo(kernel_prebuilt_ext, "gki_prebuilts")\n\n'
    )
    mod_bazel.write_text(mtext.replace(anchor, snippet + anchor, 1), encoding="utf-8")
print("Configured Kleaf build/kernel for prebuilt GKI")
PY

  tools/bazel --output_user_root="$kleaf_root/bazel-cache" build \
    --config=stamp \
    //common:gki_aarch64_protected_module_names \
    //common/mindone:mindone \
    //common/mindone:mindone_modules_install \
    //common/mindone:mindone_dtbo

  mkdir -p "$kit/dtb" "$kit/modules" "$kit/system_dlkm/flatten/lib/modules"
  local staging dups
  staging="$(find -L bazel-bin/common/mindone/mindone_modules_install/staging/lib/modules -mindepth 1 -maxdepth 1 -type d)"
  [ "$(printf '%s\n' "$staging" | wc -l)" = "1" ]
  dups="$(find -L "$staging" -name '*.ko' -type f -printf '%f\n' | LC_ALL=C sort | LC_ALL=C uniq -d)"
  [ -z "$dups" ] || { echo "FATAL: duplicate .ko names: $dups" >&2; exit 1; }
  find -L "$staging" -name '*.ko' -type f -exec cp -Lf {} "$kit/modules/" \;

  gkiko() {
    local name="$1" cand found
    for cand in "$name" "$(echo "$name" | tr _ -)" "$(echo "$name" | tr - _)"; do
      found="$(find -L "$gki_dir/system_dlkm" -name "$cand" -type f -not -path '*/unstripped/*' | head -n 1)"
      [ -n "$found" ] && { echo "$found"; return 0; }
    done
    return 1
  }

  cp -f common/mindone/vendor_dlkm.modules.load "$kit/modules.load"
  cp -f common/mindone/vendor_boot.modules.load "$kit/modules.load.ramdisk"
  cp -f common/mindone/vendor_boot.modules.load.recovery "$kit/modules.load.recovery"
  cp -f common/mindone/vendor_dlkm.modules.load "$kit/vendor_dlkm.modules.load"
  cp -f common/mindone/system_dlkm.modules.load "$kit/modules.load.system"
  cp -f common/mindone/system_dlkm.modules.load "$kit/system_dlkm.modules.load"
  cp -f "$gki_dir/system_dlkm.modules.blocklist" "$kit/system_dlkm.modules.blocklist"
  : > "$kit/modules.load.exclude"

  local lf mod found pm base cand gf gb
  for lf in "$kit/modules.load" "$kit/modules.load.ramdisk" "$kit/modules.load.recovery"; do
    while IFS= read -r mod; do
      [ -n "$mod" ] || continue
      [ -f "$kit/modules/$mod" ] && continue
      found="$(gkiko "$mod")" && cp -Lf "$found" "$kit/modules/$mod"
    done < "$lf"
  done

  local prot="bazel-bin/common/gki/aarch64/protected_module_names"
  [ -s "$prot" ]
  while IFS= read -r pm; do
    [ -n "$pm" ] || continue
    base="$(basename "$pm" .ko).ko"
    for cand in $(printf '%s\n' "$base" "$(echo "$base" | tr _ -)" "$(echo "$base" | tr - _)" | sort -u); do
      [ -f "$kit/modules/$cand" ] || continue
      found="$(gkiko "$base")"
      cp -Lf "$found" "$kit/modules/$cand"
      modinfo -F sig_id "$kit/modules/$cand" | grep -q .
    done
  done < "$prot"

  for gf in "$gki_dir/system_dlkm/flatten/lib/modules"/*.ko; do
    [ -f "$gf" ] || continue
    cp -Lf "$gf" "$kit/system_dlkm/flatten/lib/modules/"
    gb="$(basename "$gf")"
    for cand in $(printf '%s\n' "$gb" "$(echo "$gb" | tr _ -)" "$(echo "$gb" | tr - _)" | sort -u); do
      [ -f "$kit/modules/$cand" ] || continue
      cmp -s "$gf" "$kit/modules/$cand" || cp -Lf "$gf" "$kit/modules/$cand"
    done
  done

  local a
  for a in Image Image.gz System.map vmlinux.symvers modules.builtin modules.builtin.modinfo gki-info.txt; do
    cp -Lf "$gki_dir/$a" "$kit/$a"
  done
  cp -Lf bazel-bin/common/mindone/mindone/mindone.dtb "$kit/dtb/mindone.dtb"
  cp -Lf bazel-bin/common/mindone/mindone_dtbo/dtbo.img "$kit/dtbo.img"
  cp -Lf bazel-bin/common/mindone/mindone/Module.symvers "$kit/Module.symvers"
  cp -Lf bazel-bin/common/mindone/mindone_config/out_dir/.config "$kit/kernel.config"

  python3 -B common/mindone/tests/thermal-dt-check.py \
    bazel-bin/common/mindone/mindone/mindone.dtb \
    bazel-bin/common/mindone/mindone/mindone-overlay.dtbo

  if [ "${#KERNEL_OPTIN_LIST[@]}" -gt 0 ]; then
    local optin_bazel_targets=()
    local optin_work="$kleaf_root/optin-work"
    local grp grp_target dtso_src dtbo_name grp_dir dt_cc dt_cand ko_path ko_name found_ko
    rm -rf "$optin_work"
    mkdir -p "$optin_work" "$kit/optin"
    for grp in "${KERNEL_OPTIN_LIST[@]}"; do
      case "$grp" in
        mindone_cam_v4l2) optin_bazel_targets+=("//common/mindone/modules:mindone_open_camera_modules") ;;
        panfrost_mt6789) optin_bazel_targets+=("//common/mindone/modules:mindone_open_gpu_modules") ;;
        *) echo "FATAL: unsupported opt-in kernel group: $grp" >&2; exit 1 ;;
      esac
    done
    tools/bazel --output_user_root="$kleaf_root/bazel-cache" build \
      --config=stamp \
      "${optin_bazel_targets[@]}"

    dt_cc=""
    for dt_cand in \
      prebuilts/clang/host/linux-x86/clang-*/bin/clang.real \
      prebuilts/clang/host/linux-x86/clang-*/bin/clang-[0-9]* \
      "$(command -v cpp 2>/dev/null || true)" \
      "$(command -v gcc 2>/dev/null || true)" \
      "$(command -v clang 2>/dev/null || true)" \
      prebuilts/clang/host/linux-x86/clang-*/bin/clang; do
      [ -n "$dt_cand" ] && [ -x "$dt_cand" ] || continue
      if "$dt_cand" -E -nostdinc -undef -D__DTS__ -x assembler-with-cpp - </dev/null >/dev/null 2>&1; then
        dt_cc="$dt_cand"
        break
      fi
    done
    if [ -z "$dt_cc" ]; then
      echo "FATAL: no working C preprocessor available for opt-in DTBO compilation" >&2
      exit 1
    fi
    echo "Using opt-in DTBO preprocessor: ${dt_cc}"

    for grp in "${KERNEL_OPTIN_LIST[@]}"; do
      local expected_kos=()
      case "$grp" in
        mindone_cam_v4l2)
          grp_target="//common/mindone/modules:mindone_open_camera_modules"
          expected_kos=(mindone_imx766.ko dw9800w_vcm.ko mtk_seninf_isp6s.ko mtk_isp6s_v4l2.ko mindone_flash_gpio.ko)
          dtso_src="common/mindone/dts/mindone-camera-open.dtso"
          dtbo_name="mindone-camera-open.dtbo"
          ;;
        panfrost_mt6789)
          grp_target="//common/mindone/modules:mindone_open_gpu_modules"
          expected_kos=(gpu-sched.ko panfrost_mt6789.ko mtk_regulator_coupler_mt6789.ko)
          dtso_src="common/mindone/dts/mindone-panfrost.dtso"
          dtbo_name="mindone-panfrost.dtbo"
          ;;
      esac
      grp_dir="$kit/optin/$grp"
      mkdir -p "$grp_dir"
      while IFS= read -r ko_path; do
        [ -n "$ko_path" ] || continue
        case "$ko_path" in
          *.ko)
            case "$ko_path" in
              */unstripped/*) continue ;;
            esac
            [ -f "$ko_path" ] && cp -Lf "$ko_path" "$grp_dir/"
            ;;
        esac
      done < <(tools/bazel --output_user_root="$kleaf_root/bazel-cache" cquery --config=stamp --output=files "$grp_target")
      for ko_name in "${expected_kos[@]}"; do
        if [ ! -f "$grp_dir/$ko_name" ]; then
          found_ko="$(find -L bazel-bin/common/mindone/modules -name "$ko_name" -type f -not -path '*/unstripped/*' | head -n 1 || true)"
          if [ -n "$found_ko" ]; then
            cp -Lf "$found_ko" "$grp_dir/$ko_name"
          else
            echo "FATAL: opt-in kernel module ${ko_name} not produced for ${grp}" >&2
            exit 1
          fi
        fi
      done
      if [ ! -f "$dtso_src" ]; then
        echo "FATAL: missing opt-in DTBO source ${dtso_src} for ${grp}" >&2
        exit 1
      fi
      "$dt_cc" -E -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
        -I common/mindone/dts \
        -I common/mindone/dts/include \
        -I common/include \
        "$dtso_src" -o "$optin_work/${grp}.pp"
      dtc -@ -I dts -O dtb -o "$grp_dir/$dtbo_name" "$optin_work/${grp}.pp"
      if command -v fdtoverlay >/dev/null 2>&1; then
        fdtoverlay -i "$kit/dtb/mindone.dtb" -o "$optin_work/merged-${grp}.dtb" \
          bazel-bin/common/mindone/mindone/mindone-overlay.dtbo "$grp_dir/$dtbo_name"
      fi
    done
    rm -rf "$optin_work"
  fi

  local src_commit krel
  src_commit="$(git -C common rev-parse HEAD 2>/dev/null || true)"
  if [ -z "$src_commit" ] && [ -n "$gcs_src_commit" ]; then
    src_commit="$gcs_src_commit"
  fi
  [ -n "$src_commit" ] || src_commit="unknown"
  krel="$(sed -n 's/^kernel_release=//p' "$kit/gki-info.txt")"
  grep -aFq "Linux version $krel" "$kit/Image"

  local depmod_stage="$kleaf_root/depmod-stage"
  local depmod_log="$kleaf_root/depmod.log"
  rm -rf "$depmod_stage"
  mkdir -p "$depmod_stage/lib/modules/$krel"
  cp -f "$kit/modules"/*.ko "$depmod_stage/lib/modules/$krel/"
  cp -f "$kit/modules.builtin" "$kit/modules.builtin.modinfo" "$depmod_stage/lib/modules/$krel/"
  : > "$depmod_stage/lib/modules/$krel/modules.order"
  local depmod_bin="prebuilts/kernel-build-tools/linux-x86/bin/depmod"
  if [ ! -x "$depmod_bin" ]; then
    depmod_bin="$(PATH="$PATH:/usr/sbin:/sbin" command -v depmod)"
  fi
  if ! "$depmod_bin" -b "$depmod_stage" -e -E "$kit/vmlinux.symvers" -F "$kit/System.map" "$krel" >"$depmod_log" 2>&1; then
    cat "$depmod_log" >&2
    exit 1
  fi
  if grep -vE 'rust_binder\.ko disagrees about version of symbol _R[A-Za-z0-9_]+' "$depmod_log" \
    | grep -iE 'unknown[[:space:]]+symbol|unresolved[[:space:]]+symbol|needs[[:space:]]+unknown|disagrees|disagreement|version[[:space:]]+(mismatch|conflict)'; then
    cat "$depmod_log" >&2
    exit 1
  fi
  rm -rf "$depmod_stage"

  if [ "${#KERNEL_OPTIN_LIST[@]}" -gt 0 ]; then
    local optin_depmod_stage="$kleaf_root/depmod-optin-stage"
    local optin_depmod_log="$kleaf_root/depmod-optin.log"
    rm -rf "$optin_depmod_stage"
    mkdir -p "$optin_depmod_stage/lib/modules/$krel"
    cp -f "$kit/modules"/*.ko "$optin_depmod_stage/lib/modules/$krel/"
    find "$kit/optin" -name '*.ko' -type f -exec cp -f {} "$optin_depmod_stage/lib/modules/$krel/" \;
    cp -f "$kit/modules.builtin" "$kit/modules.builtin.modinfo" "$optin_depmod_stage/lib/modules/$krel/"
    : > "$optin_depmod_stage/lib/modules/$krel/modules.order"
    if ! "$depmod_bin" -b "$optin_depmod_stage" -e -E "$kit/vmlinux.symvers" -F "$kit/System.map" "$krel" >"$optin_depmod_log" 2>&1; then
      cat "$optin_depmod_log" >&2
      exit 1
    fi
    if grep -vE 'rust_binder\.ko disagrees about version of symbol _R[A-Za-z0-9_]+' "$optin_depmod_log" \
      | grep -iE 'unknown[[:space:]]+symbol|unresolved[[:space:]]+symbol|needs[[:space:]]+unknown|disagrees|disagreement|version[[:space:]]+(mismatch|conflict)'; then
      cat "$optin_depmod_log" >&2
      exit 1
    fi
    rm -rf "$optin_depmod_stage"
  fi

  python3 -B - "$kit" "$krel" "$out_tag" "$src_commit" "$ack_tag" "$ack_commit" "$gki_build_id" "$KERNEL_OPTIN_MODULES" <<'PY'
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

kit = Path(sys.argv[1])
krel = sys.argv[2]
tag, src_commit, ack_tag, ack_commit, gki_build_id = sys.argv[3:8]
optin_groups = sys.argv[8].split() if len(sys.argv) > 8 and sys.argv[8].strip() else []

m_kmi = re.match(r"^(\d+\.\d+\.\d+-android\d+-\d+)-.*(-4k)$", krel)
if not m_kmi:
    raise SystemExit(f"unexpected GKI kernel_release format: {krel!r}")
kmi_prefix, page_suffix = m_kmi.group(1), m_kmi.group(2)
vendor_vm_re = re.compile(
    rf"^{re.escape(kmi_prefix)}(-g[0-9a-f]{{7,40}})?(-ab\d+)?{re.escape(page_suffix)} "
    r"SMP preempt mod_unload modversions aarch64$"
)

mod_dir = kit / "modules"
kos = sorted(mod_dir.glob("*.ko"))
assert kos, "no .ko files staged"
ko_names = {p.name for p in kos}
ko_norm = {p.name.replace("-", "_"): p.name for p in kos}
for ko in kos:
    vm = subprocess.check_output(["modinfo", "-F", "vermagic", str(ko)], text=True).strip()
    if not vendor_vm_re.match(vm):
        raise SystemExit(f"vermagic mismatch in {ko.name}: {vm!r}")

sys_dir = kit / "system_dlkm/flatten/lib/modules"
sys_kos = sorted(sys_dir.glob("*.ko"))
assert sys_kos, "no system_dlkm .ko files staged"
sys_names = {p.name for p in sys_kos}
sys_norm = {p.name.replace("-", "_"): p.name for p in sys_kos}
for ko in sys_kos:
    vm = subprocess.check_output(["modinfo", "-F", "vermagic", str(ko)], text=True).strip()
    if not vm or vm.split()[0] != krel:
        raise SystemExit(f"system_dlkm vermagic mismatch in {ko.name}: {vm!r} != {krel!r}")
    sig = subprocess.check_output(["modinfo", "-F", "sig_id", str(ko)], text=True).strip()
    if not sig:
        raise SystemExit(f"system_dlkm module missing GKI signature: {ko.name}")

list_counts = {}
for list_file in ("modules.load", "modules.load.ramdisk", "modules.load.recovery", "vendor_dlkm.modules.load"):
    entries = [l.strip() for l in (kit / list_file).read_text().splitlines() if l.strip() and not l.strip().startswith("#")]
    missing = [e for e in entries if e not in ko_names and e.replace("-", "_") not in ko_norm]
    if missing:
        raise SystemExit(f"{list_file} missing staged modules: {missing[:10]}")
    list_counts[list_file] = len(entries)
sys_entries = [l.strip() for l in (kit / "modules.load.system").read_text().splitlines() if l.strip() and not l.strip().startswith("#")]
sys_missing = [e for e in sys_entries if e not in sys_names and e.replace("-", "_") not in sys_norm]
if sys_missing:
    raise SystemExit(f"modules.load.system missing staged modules: {sys_missing[:10]}")
list_counts["modules.load.system"] = len(sys_entries)

def sha256_of(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1048576):
            h.update(chunk)
    return h.hexdigest()

manifest = {
    "schema": "mindone-kernel-release-v1",
    "tag": tag,
    "source_commit": src_commit,
    "ack_tag": ack_tag,
    "ack_commit": ack_commit,
    "gki_build_id": gki_build_id,
    "kernel_release": krel,
    "staged_vendor_ko_count": len(kos),
    "staged_system_dlkm_ko_count": len(sys_kos),
    "load_list_counts": list_counts,
    "sha256": {
        "Image.gz": sha256_of(kit / "Image.gz"),
        "Image": sha256_of(kit / "Image"),
        "mindone.dtb": sha256_of(kit / "dtb/mindone.dtb"),
        "dtbo.img": sha256_of(kit / "dtbo.img"),
    },
}
if optin_groups:
    optin_targets = {
        "mindone_cam_v4l2": "//common/mindone/modules:mindone_open_camera_modules",
        "panfrost_mt6789": "//common/mindone/modules:mindone_open_gpu_modules",
    }
    optin_summary = {}
    for grp in optin_groups:
        gdir = kit / "optin" / grp
        assert gdir.is_dir(), f"missing optin dir for {grp}"
        g_kos = sorted(gdir.glob("*.ko"))
        g_dtbos = sorted(gdir.glob("*.dtbo"))
        assert g_kos, f"no opt-in .ko staged for {grp}"
        assert g_dtbos, f"no opt-in .dtbo staged for {grp}"
        mod_entries = []
        dtbo_entries = []
        sum_lines = []
        for ko in g_kos:
            vm = subprocess.check_output(["modinfo", "-F", "vermagic", str(ko)], text=True).strip()
            if not vendor_vm_re.match(vm):
                raise SystemExit(f"opt-in vermagic mismatch in {grp}/{ko.name}: {vm!r}")
            digest = sha256_of(ko)
            mod_entries.append({"file": ko.name, "vermagic": vm, "sha256": digest})
            sum_lines.append(f"{digest}  {ko.name}")
        for dtbo in g_dtbos:
            digest = sha256_of(dtbo)
            dtbo_entries.append({"file": dtbo.name, "sha256": digest})
            sum_lines.append(f"{digest}  {dtbo.name}")
        g_manifest = {
            "schema": "mindone-kernel-optin-v1",
            "group": grp,
            "bazel_target": optin_targets[grp],
            "tag": tag,
            "kernel_release": krel,
            "modules": mod_entries,
            "dtbos": dtbo_entries,
        }
        (gdir / "manifest.json").write_text(json.dumps(g_manifest, indent=2) + "\n", encoding="utf-8")
        sum_lines.append(f"{sha256_of(gdir / 'manifest.json')}  manifest.json")
        (gdir / "SHA256SUMS").write_text("\n".join(sorted(sum_lines)) + "\n", encoding="utf-8")
        optin_summary[grp] = {
            "bazel_target": optin_targets[grp],
            "modules": [m["file"] for m in mod_entries],
            "dtbos": [d["file"] for d in dtbo_entries],
            "manifest_sha256": sha256_of(gdir / "manifest.json"),
        }
    manifest["optin_modules"] = optin_summary
(kit / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
print(json.dumps(manifest, indent=2))
PY

  if [ -d "$kit/optin" ]; then
    for grp in "${KERNEL_OPTIN_LIST[@]}"; do
      (cd "$kit/optin/$grp" && sha256sum -c SHA256SUMS)
    done
  fi

  tar -I 'zstd -T0 -3' -C "$kit" -cf "$rel_dir/${kit_name}.tar.zst" .
  cp -f "$kit/Image.gz" "$rel_dir/Image.gz"
  cp -f "$kit/dtb/mindone.dtb" "$rel_dir/mindone.dtb"
  cp -f "$kit/dtbo.img" "$rel_dir/dtbo.img"
  cp -f "$kit/build-manifest.json" "$rel_dir/build-manifest.json"
  (
    cd "$rel_dir"
    sha256sum "${kit_name}.tar.zst" Image.gz mindone.dtb dtbo.img build-manifest.json > SHA256SUMS
    sha256sum -c SHA256SUMS
  )

  local zst_sha dest
  zst_sha="$(sha256sum "$rel_dir/${kit_name}.tar.zst" | awk '{print $1}')"
  dest="gs://${ASSETS_BUCKET}/kernel/releases/${out_tag}"
  gcloud storage cp "$rel_dir/${kit_name}.tar.zst" "${dest}/${kit_name}.tar.zst"
  gcloud storage cp "$rel_dir/build-manifest.json" "${dest}/build-manifest.json"
  gcloud storage cp "$rel_dir/SHA256SUMS" "${dest}/SHA256SUMS"
  if [ -d "$kit/optin" ]; then
    gcloud storage cp -r "$kit/optin" "${dest}/"
  fi
  if [ "$PROMOTE_KERNEL_LATEST" = "true" ] && [ "$HAL_PROFILE" = "stable" ] && [ -z "$OPEN_HAL_FLAGS" ] && [ -z "$KERNEL_OPTIN_MODULES" ]; then
    printf '%s  mindone-kernel-6.18.tar.zst\n' "$zst_sha" > "$rel_dir/mindone-kernel-6.18.tar.zst.sha256"
    gcloud storage cp "$rel_dir/${kit_name}.tar.zst" "gs://${ASSETS_BUCKET}/kernel/mindone-kernel-6.18.tar.zst"
    gcloud storage cp "$rel_dir/mindone-kernel-6.18.tar.zst.sha256" "gs://${ASSETS_BUCKET}/kernel/mindone-kernel-6.18.tar.zst.sha256"
    gcloud storage cp "$rel_dir/build-manifest.json" "gs://${ASSETS_BUCKET}/kernel/latest-manifest.json"
  fi

  BUILT_KERNEL_TARBALL="$rel_dir/${kit_name}.tar.zst"
  RESOLVED_KERNEL_SHA="$src_commit"
  tools/bazel --output_user_root="$kleaf_root/bazel-cache" shutdown || true
  cd "$BUILD_ROOT"
  chmod -R u+w "$kleaf_root" 2>/dev/null || true
  rm -rf "$kleaf_root"
  t1="$(date +%s)"
  T_KERNEL_SEC=$((t1 - t0))
  echo "SUCCESS: kernel ${out_tag} verified and uploaded to ${dest}/ (${T_KERNEL_SEC}s)"
}

BUILT_KERNEL_TARBALL=""
RESOLVED_KERNEL_SHA=""

if [ "$BUILD_MODE" = "kernel_only" ] || [ "$BUILD_MODE" = "kernel_and_rom" ]; then
  build_kernel_ddk
  if [ "$BUILD_MODE" = "kernel_only" ]; then
    T_END="$(date +%s)"
    echo "[timing] mode=${BUILD_MODE} kernel=${T_KERNEL_SEC}s total=$((T_END - T_START))s"
    exit 0
  fi
fi

flavor_release_tag() {
  local fl="$1"
  if [ "$ROM_FLAVOR" = "both" ]; then
    if [ "$fl" = "crdroid" ]; then
      printf '%s\n' "$RELEASE_TAG_CRDROID"
    else
      printf '%s\n' "$RELEASE_TAG_LINEAGE"
    fi
  else
    printf '%s\n' "$RELEASE_TAG"
  fi
}

flavor_updater_uri() {
  local fl="$1"
  if [ "$fl" = "crdroid" ]; then
    printf '%s\n' "$UPDATER_URI_CRDROID"
  else
    printf '%s\n' "$UPDATER_URI_LINEAGE"
  fi
}

flavor_package_base_url() {
  local fl="$1"
  local tag="$2"
  if [ "$ROM_FLAVOR" = "both" ]; then
    if [ "$fl" = "crdroid" ] && [ -n "$PACKAGE_BASE_URL_CRDROID" ]; then
      printf '%s\n' "$PACKAGE_BASE_URL_CRDROID"
      return
    fi
    if [ "$fl" = "lineage" ] && [ -n "$PACKAGE_BASE_URL_LINEAGE" ]; then
      printf '%s\n' "$PACKAGE_BASE_URL_LINEAGE"
      return
    fi
    printf '%s\n' "https://github.com/iasnezhkov/android_device_ikko_mindone/releases/download/${tag}"
  else
    printf '%s\n' "$PACKAGE_BASE_URL"
  fi
}

if [ "$ROM_FLAVOR" = "both" ]; then
  BUILD_FLAVORS=(lineage crdroid)
else
  BUILD_FLAVORS=("$ROM_FLAVOR")
fi

for fl in "${BUILD_FLAVORS[@]}"; do
  fl_uri="$(flavor_updater_uri "$fl")"
  if [ "${#fl_uri}" -gt 91 ]; then
    echo "FATAL: UPDATER_URI for ${fl} exceeds Android PROP_VALUE_MAX (91 bytes): ${#fl_uri} (${fl_uri})" >&2
    exit 1
  fi
done

gcloud storage ls "gs://${ASSETS_BUCKET}/${VENDOR_TARBALL}" >/dev/null
gcloud storage cp "gs://${ASSETS_BUCKET}/${TOOLS_TARBALL}" "$BUILD_ROOT/tools.tar.zst"
if [ -z "$BUILT_KERNEL_TARBALL" ]; then
  gcloud storage ls "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}" >/dev/null
fi
gcloud secrets versions access latest --secret="$KEY_SECRET" --project="$PROJECT_ID" --out-file="$SHM_KEYS/keys.tgz"
tar -tzf "$SHM_KEYS/keys.tgz" | grep -q 'releasekey\.x509\.pem'
shred -u "$SHM_KEYS/keys.tgz"
echo "Pre-flight GCS and Secret Manager checks passed as builder (HOME=$HOME flavors=${BUILD_FLAVORS[*]} hal_profile=${HAL_PROFILE})"

if [ "$USE_CCACHE" = "1" ]; then
  export USE_CCACHE=1
  export CCACHE_EXEC=/usr/bin/ccache
  export CCACHE_DIR="$BUILD_ROOT/ccache"
  export CCACHE_COMPRESS=1
  CCACHE_RESTORE_OBJ=""
  for cand in "$CCACHE_OBJ" "${CCACHE_SEED_FALLBACKS[@]}"; do
    if gcloud storage ls "gs://${ASSETS_BUCKET}/${cand}" >/dev/null 2>&1; then
      CCACHE_RESTORE_OBJ="$cand"
      break
    fi
  done
  if [ -n "$CCACHE_RESTORE_OBJ" ]; then
    echo "Restoring ccache from gs://${ASSETS_BUCKET}/${CCACHE_RESTORE_OBJ} (save target: ${CCACHE_OBJ})"
    (
      set -euo pipefail
      gcloud storage cat "gs://${ASSETS_BUCKET}/${CCACHE_RESTORE_OBJ}" \
        | tar -I 'zstd -d -T0' -xf - -C "$BUILD_ROOT/ccache"
    ) &
    CCACHE_RESTORE_PID=$!
  fi
fi

tar -I 'zstd -d -T0' -xf "$BUILD_ROOT/tools.tar.zst" -C "$BUILD_ROOT/tools"
rm -f "$BUILD_ROOT/tools.tar.zst"

VENDOR_STAGE="$BUILD_ROOT/vendor-blobs"
rm -rf "$VENDOR_STAGE"
mkdir -p "$VENDOR_STAGE"
gcloud storage cat "gs://${ASSETS_BUCKET}/${VENDOR_TARBALL}" | tar -I 'zstd -d -T0' -xf - -C "$VENDOR_STAGE"
if [ -f "$VENDOR_STAGE/proprietary-firmware.txt" ] || [ -d "$VENDOR_STAGE/radio" ]; then
  echo "FATAL: vendor tarball contains forbidden firmware definitions or radio images" >&2
  exit 1
fi
if grep -qE 'add-radio-file|\b(dpm|gz|lk|mcupm|md1img|pi_img|scp|spmfw|sspm|tee)\b' \
  "$VENDOR_STAGE/Android.mk" "$VENDOR_STAGE/BoardConfigVendor.mk" 2>/dev/null; then
  echo "FATAL: vendor makefiles reference forbidden stock firmware partitions" >&2
  exit 1
fi
HWC_COMMON_SO="$VENDOR_STAGE/donor-a075f/graphics/vendor/lib64/hw/hwcomposer.mtk_common.so"
if [ -f "$HWC_COMMON_SO" ]; then
  python3 - "$HWC_COMMON_SO" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
data = bytearray(p.read_bytes())
offset = 0x118244
expected_v0 = bytes.fromhex(
    "28d18a522846a672df00086be1070054"
    "48134bb9081942d31f450071c2040054"
    "e91d9c522900a0722925c81a49040036"
)
expected_v1 = bytes.fromhex(
    "28d18a522846a672df00086be1070054"
    "48134bb9081942d31f450071c2040054"
    "c91d9c522900a0722925c81a49040036"
)
replacement = bytes.fromhex(
    "28cb8a522846a672df00086be1070054"
    "48134bb9081942d31f450071c2040054"
    "c91d9c522900a0722925c81a490b0036"
)
actual = bytes(data[offset:offset + len(replacement)])
if actual != replacement:
    if actual == expected_v0:
        matched = expected_v0
    elif actual == expected_v1:
        matched = expected_v1
    else:
        raise SystemExit(f"FATAL: hwcomposer.mtk_common.so CM bitmask mismatch at {hex(offset)}")
    if data.count(matched) != 1:
        raise SystemExit(f"FATAL: hwcomposer.mtk_common.so unexpected CM bitmask count at {hex(offset)}")
    data[offset:offset + len(replacement)] = replacement
    p.write_bytes(data)
    print("Applied HWC untagged 0x23/YV12 MM-layer fixup to staged hwcomposer.mtk_common.so")
PY
fi

CAMERA_AI_STAGE="$BUILD_ROOT/camera-ai-stage"
rm -rf "$CAMERA_AI_STAGE"
if [ "$OPEN_CAMERA_MODE" = "open" ] && [ -n "$CAMERA_AI_TARBALL" ]; then
  if gcloud storage ls "gs://${ASSETS_BUCKET}/${CAMERA_AI_TARBALL}" >/dev/null 2>&1; then
    mkdir -p "$CAMERA_AI_STAGE"
    gcloud storage cat "gs://${ASSETS_BUCKET}/${CAMERA_AI_TARBALL}" \
      | tar -I 'zstd -d -T0' -xf - -C "$CAMERA_AI_STAGE"
    if [ ! -f "$CAMERA_AI_STAGE/camera-ai.mk" ] || [ ! -f "$CAMERA_AI_STAGE/Android.bp" ]; then
      echo "FATAL: camera-ai tarball missing camera-ai.mk or Android.bp" >&2
      exit 1
    fi
    if [ ! -f "$CAMERA_AI_STAGE/SHA256SUMS" ]; then
      echo "FATAL: camera-ai tarball missing SHA256SUMS" >&2
      exit 1
    fi
    (cd "$CAMERA_AI_STAGE" && sha256sum -c SHA256SUMS)
    echo "Verified open-camera AI bundle from gs://${ASSETS_BUCKET}/${CAMERA_AI_TARBALL}"
  else
    echo "WARN: gs://${ASSETS_BUCKET}/${CAMERA_AI_TARBALL} not found; building MINDONE_OPEN_CAMERA=open without prebuilt MNN AI bundle" >&2
  fi
fi

OPEN_CL_STAGE="$BUILD_ROOT/open-cl-stage"
rm -rf "$OPEN_CL_STAGE"
if [ "$OPEN_GPU_VULKAN_MODE" = "panvk" ] && [ -n "$OPEN_CL_TARBALL" ]; then
  if gcloud storage ls "gs://${ASSETS_BUCKET}/${OPEN_CL_TARBALL}" >/dev/null 2>&1; then
    mkdir -p "$OPEN_CL_STAGE"
    gcloud storage cat "gs://${ASSETS_BUCKET}/${OPEN_CL_TARBALL}" \
      | tar -I 'zstd -d -T0' -xf - -C "$OPEN_CL_STAGE"
    if [ ! -f "$OPEN_CL_STAGE/open-cl.mk" ] || [ ! -f "$OPEN_CL_STAGE/Android.bp" ]; then
      echo "FATAL: open-cl tarball missing open-cl.mk or Android.bp" >&2
      exit 1
    fi
    if [ ! -f "$OPEN_CL_STAGE/SHA256SUMS" ]; then
      echo "FATAL: open-cl tarball missing SHA256SUMS" >&2
      exit 1
    fi
    (cd "$OPEN_CL_STAGE" && sha256sum -c SHA256SUMS)
    echo "Verified open-cl bundle from gs://${ASSETS_BUCKET}/${OPEN_CL_TARBALL}"
  else
    echo "WARN: gs://${ASSETS_BUCKET}/${OPEN_CL_TARBALL} not found; building MINDONE_OPEN_GPU_VULKAN=panvk without OpenCL clvk bundle" >&2
  fi
fi

KERNEL_CACHED_STAGE="$BUILD_ROOT/kernel-staged"
KERNEL_STAGE="$BUILD_ROOT/kernel-stage"
rm -rf "$KERNEL_CACHED_STAGE" "$KERNEL_STAGE"
mkdir -p "$KERNEL_CACHED_STAGE" "$KERNEL_STAGE"
if [ -n "$BUILT_KERNEL_TARBALL" ] && [ -f "$BUILT_KERNEL_TARBALL" ]; then
  tar -I 'zstd -d -T0' -xf "$BUILT_KERNEL_TARBALL" -C "$KERNEL_STAGE"
else
  KERNEL_DL="$BUILD_ROOT/$(basename "$KERNEL_PREBUILT_TARBALL")"
  gcloud storage cp "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}" "$KERNEL_DL"
  if [ -n "$KERNEL_CHECKSUM_OBJ" ]; then
    gcloud storage cp "gs://${ASSETS_BUCKET}/${KERNEL_CHECKSUM_OBJ}" "$BUILD_ROOT/kernel.sha256"
    (
      cd "$BUILD_ROOT"
      grep -F "  $(basename "$KERNEL_DL")" kernel.sha256 | sha256sum -c -
    )
    rm -f "$BUILD_ROOT/kernel.sha256"
  elif gcloud storage ls "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}.sha256" >/dev/null 2>&1; then
    gcloud storage cp "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}.sha256" "$BUILD_ROOT/kernel.sha256"
    (
      cd "$BUILD_ROOT"
      sha256sum -c kernel.sha256
    )
    rm -f "$BUILD_ROOT/kernel.sha256"
  fi
  case "$KERNEL_DL" in
    *.tar.zst|*.tzst) tar -I 'zstd -d -T0' -xf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
    *.tar.gz|*.tgz) tar -xzf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
    *) tar -xf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
  esac
  rm -f "$KERNEL_DL"
fi
if [ -f "$KERNEL_STAGE/Image.gz" ]; then
  cp -a "$KERNEL_STAGE/." "$KERNEL_CACHED_STAGE/"
else
  SUB_KIT="$(find "$KERNEL_STAGE" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
  [ -n "$SUB_KIT" ] && [ -f "$SUB_KIT/Image.gz" ] || { echo "FATAL: Image.gz not found in kernel archive" >&2; exit 1; }
  cp -a "$SUB_KIT/." "$KERNEL_CACHED_STAGE/"
fi
rm -rf "$KERNEL_STAGE"
if [ ! -f "$KERNEL_CACHED_STAGE/modules.load.system" ] && [ -f "$KERNEL_CACHED_STAGE/system_dlkm.modules.load" ]; then
  cp -f "$KERNEL_CACHED_STAGE/system_dlkm.modules.load" "$KERNEL_CACHED_STAGE/modules.load.system"
fi
if [ -f "$KERNEL_CACHED_STAGE/vendor_dlkm.modules.load" ]; then
  cp -f "$KERNEL_CACHED_STAGE/vendor_dlkm.modules.load" "$KERNEL_CACHED_STAGE/modules.load"
fi
if [ -z "$RESOLVED_KERNEL_SHA" ] && [ -f "$KERNEL_CACHED_STAGE/build-manifest.json" ]; then
  RESOLVED_KERNEL_SHA="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("source_commit",""))' "$KERNEL_CACHED_STAGE/build-manifest.json" 2>/dev/null || true)"
fi
for req in Image.gz dtb/mindone.dtb dtbo.img modules.load modules.load.ramdisk modules.load.recovery modules.load.system; do
  if [ ! -f "${KERNEL_CACHED_STAGE}/${req}" ]; then
    echo "FATAL: missing prebuilt kernel input ${KERNEL_CACHED_STAGE}/${req}" >&2
    exit 1
  fi
done
if [ "$OPEN_GPU_MODE" = "panfrost" ]; then
  for req_opt in gpu-sched.ko panfrost_mt6789.ko mtk_regulator_coupler_mt6789.ko mindone-panfrost.dtbo; do
    if [ ! -f "${KERNEL_CACHED_STAGE}/optin/panfrost_mt6789/${req_opt}" ]; then
      echo "FATAL: MINDONE_OPEN_GPU=panfrost requires optin/panfrost_mt6789/${req_opt} in kernel archive (use kernel_and_rom or an opt-in kernel_release_tag)" >&2
      exit 1
    fi
  done
fi
if [ "$OPEN_CAMERA_MODE" = "open" ]; then
  for req_opt in mindone_imx766.ko dw9800w_vcm.ko mtk_seninf_isp6s.ko mtk_isp6s_v4l2.ko mindone_flash_gpio.ko mindone-camera-open.dtbo; do
    if [ ! -f "${KERNEL_CACHED_STAGE}/optin/mindone_cam_v4l2/${req_opt}" ]; then
      echo "FATAL: MINDONE_OPEN_CAMERA=open requires optin/mindone_cam_v4l2/${req_opt} in kernel archive (use kernel_and_rom or an opt-in kernel_release_tag)" >&2
      exit 1
    fi
  done
fi

TOTAL_FLAVORS="${#BUILD_FLAVORS[@]}"
FLAVOR_IDX=0
for CUR_FLAVOR in "${BUILD_FLAVORS[@]}"; do
  FLAVOR_IDX=$((FLAVOR_IDX + 1))
  CUR_RELEASE_TAG="$(flavor_release_tag "$CUR_FLAVOR")"
  CUR_UPDATER_URI="$(flavor_updater_uri "$CUR_FLAVOR")"
  CUR_PACKAGE_BASE_URL="$(flavor_package_base_url "$CUR_FLAVOR" "$CUR_RELEASE_TAG")"
  echo "=== Building flavor ${FLAVOR_IDX}/${TOTAL_FLAVORS}: ${CUR_FLAVOR} (tag=${CUR_RELEASE_TAG}) ==="

  cd "$BUILD_ROOT/los"
  if [ "$FLAVOR_IDX" -gt 1 ]; then
    rm -rf out "$BUILD_ROOT/out-release" vendor/ikko/mindone vendor/extra device/ikko/mindone/kernel external/strongswan
    mkdir -p "$BUILD_ROOT/out-release"
    repo forall -c 'git reset --hard -q HEAD && git clean -fdx -q' </dev/null || true
  fi

  T_FL_SYNC_START="$(date +%s)"
  if [ "$CUR_FLAVOR" = "crdroid" ]; then
    repo init -u https://github.com/crdroidandroid/android.git -b 17.0 --git-lfs --depth=1 </dev/null
  else
    repo init -u https://github.com/LineageOS/android.git -b lineage-24.0 --git-lfs --depth=1 </dev/null
  fi

  mkdir -p .repo/local_manifests
  {
    cat <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<manifest>
  <remote name="mindone-gh" fetch="https://github.com/" />
  <project name="iasnezhkov/android_device_ikko_mindone" path="device/ikko/mindone" remote="mindone-gh" revision="${DEVICE_BRANCH}" />
  <project name="LineageOS/android_hardware_mediatek" path="hardware/mediatek" remote="github" revision="lineage-24.0" />
  <project name="LineageOS/android_device_mediatek_sepolicy_vndr" path="device/mediatek/sepolicy_vndr" remote="github" revision="lineage-24.0" />
EOF
    if [ "$OPEN_GPU_MODE" = "panfrost" ]; then
      cat <<'EOF'
  <project name="LineageOS/android_external_mesa" path="external/mesa" remote="mindone-gh" revision="lineage-24.0" />
  <project name="LineageOS/android_prebuilts_mesa-build-dep" path="prebuilts/mesa-build-dep" remote="mindone-gh" revision="lineage-24.0" />
EOF
    fi
    if [ "$OPEN_GRALLOC_MODE" = "minigbm" ]; then
      cat <<'EOF'
  <project name="LineageOS/android_external_minigbm-upstream" path="external/minigbm-upstream" remote="mindone-gh" revision="lineage-24.0" />
EOF
    fi
    echo "</manifest>"
  } >.repo/local_manifests/mindone.xml

  repo_sync_with_retry 16
  T_FL_SYNC_END="$(date +%s)"
  T_SYNC_SEC=$((T_SYNC_SEC + T_FL_SYNC_END - T_FL_SYNC_START))

  if [ -n "$CCACHE_RESTORE_PID" ]; then
    if ! wait "$CCACHE_RESTORE_PID"; then
      echo "WARN: background ccache restore failed; clearing ccache directory" >&2
      rm -rf "$BUILD_ROOT/ccache"/*
    fi
    CCACHE_RESTORE_PID=""
  fi
  if [ "$USE_CCACHE" = "1" ]; then
    if [ "$CCACHE_MODE" = "shared" ]; then
      ccache -M 50G
    else
      ccache -M 40G
    fi
  fi

  if [ -n "$DEVICE_SHA" ] && [ "$(git -C device/ikko/mindone rev-parse HEAD)" != "$DEVICE_SHA" ]; then
    git -C device/ikko/mindone fetch --depth=1 mindone-gh "$DEVICE_SHA"
    git -C device/ikko/mindone checkout --detach "$DEVICE_SHA"
  fi
  RESOLVED_DEVICE_SHA="$(git -C device/ikko/mindone rev-parse HEAD)"
  echo "Device tree commit: ${RESOLVED_DEVICE_SHA}"

  rm -rf vendor/ikko/mindone
  mkdir -p vendor/ikko/mindone
  cp -a "$VENDOR_STAGE/." vendor/ikko/mindone/
  if [ -n "$OPEN_HAL_FLAGS" ] && [ ! -f device/ikko/mindone/ci/gcp/prune-open-hal-vendor.py ]; then
    echo "FATAL: missing device/ikko/mindone/ci/gcp/prune-open-hal-vendor.py for open_hal_flags" >&2
    exit 1
  fi
  if [ -f device/ikko/mindone/ci/gcp/prune-open-hal-vendor.py ]; then
    python3 device/ikko/mindone/ci/gcp/prune-open-hal-vendor.py \
      --vendor-dir vendor/ikko/mindone \
      --extract-files device/ikko/mindone/extract-files.py \
      --sync-lists \
      --flags "$OPEN_HAL_FLAGS"
  fi
  rm -rf vendor/ikko/mindone/camera-ai vendor/ikko/mindone/open-cl
  if [ "$OPEN_CAMERA_MODE" = "open" ] && [ -f "$CAMERA_AI_STAGE/camera-ai.mk" ]; then
    mkdir -p vendor/ikko/mindone/camera-ai
    cp -a "$CAMERA_AI_STAGE/." vendor/ikko/mindone/camera-ai/
    echo "Staged vendor/ikko/mindone/camera-ai for MINDONE_OPEN_CAMERA=open"
  fi
  if [ "$OPEN_GPU_VULKAN_MODE" = "panvk" ] && [ -f "$OPEN_CL_STAGE/open-cl.mk" ]; then
    mkdir -p vendor/ikko/mindone/open-cl
    cp -a "$OPEN_CL_STAGE/." vendor/ikko/mindone/open-cl/
    echo "Staged vendor/ikko/mindone/open-cl for MINDONE_OPEN_GPU_VULKAN=panvk"
  fi
  if [ -f device/ikko/mindone/camera_metastore_fixup.py ]; then
    if [ ! -f vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_metastore.so ]; then
      if [ "$OPEN_CAMERA_MODE" = "open" ]; then
        echo "Skipping camera_metastore_fixup.py: libmtkcam_metastore.so pruned by MINDONE_OPEN_CAMERA=open"
      else
        echo "FATAL: missing vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_metastore.so for camera_metastore_fixup.py" >&2
        exit 1
      fi
    else
      python3 device/ikko/mindone/camera_metastore_fixup.py vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_metastore.so
      echo "Verified libmtkcam_metastore.so v2 fixup"
    fi
  fi
  if [ -f device/ikko/mindone/volte_ua_fixup.py ]; then
    if [ ! -f vendor/ikko/mindone/donor-x6853/ims/vendor/bin/volte_ua ]; then
      echo "FATAL: missing vendor/ikko/mindone/donor-x6853/ims/vendor/bin/volte_ua for volte_ua_fixup.py" >&2
      exit 1
    fi
    python3 device/ikko/mindone/volte_ua_fixup.py vendor/ikko/mindone/donor-x6853/ims/vendor/bin/volte_ua
    echo "Verified volte_ua T311 fixup"
  fi
  if [ -f device/ikko/mindone/camera_4cell_threshold_fixup.py ]; then
    if [ ! -f vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_3rdparty.mtk.so ]; then
      if [ "$OPEN_CAMERA_MODE" = "open" ]; then
        echo "Skipping camera_4cell_threshold_fixup.py: libmtkcam_3rdparty.mtk.so pruned by MINDONE_OPEN_CAMERA=open"
      else
        echo "FATAL: missing vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_3rdparty.mtk.so for camera_4cell_threshold_fixup.py" >&2
        exit 1
      fi
    else
      python3 device/ikko/mindone/camera_4cell_threshold_fixup.py vendor/ikko/mindone/proprietary/vendor/lib64/libmtkcam_3rdparty.mtk.so
      echo "Verified libmtkcam_3rdparty.mtk.so 4Cell ISO 400 fixup"
    fi
  fi
  if [ -f device/ikko/mindone/camera_af_assist_fixup.py ]; then
    if [ ! -f vendor/ikko/mindone/proprietary/vendor/lib64/lib3a.af.assist.so ]; then
      if [ "$OPEN_CAMERA_MODE" = "open" ]; then
        echo "Skipping camera_af_assist_fixup.py: lib3a.af.assist.so pruned by MINDONE_OPEN_CAMERA=open"
      else
        echo "FATAL: missing vendor/ikko/mindone/proprietary/vendor/lib64/lib3a.af.assist.so for camera_af_assist_fixup.py" >&2
        exit 1
      fi
    else
      python3 device/ikko/mindone/camera_af_assist_fixup.py vendor/ikko/mindone/proprietary/vendor/lib64/lib3a.af.assist.so
      echo "Verified lib3a.af.assist.so PDAF ROI bounds fixup"
    fi
  fi
  if [ -f device/ikko/mindone/camera_pdbuf_fixup.py ]; then
    if [ ! -f vendor/ikko/mindone/proprietary/vendor/lib64/libcamera.custom.pd_buf_mgr.so ]; then
      if [ "$OPEN_CAMERA_MODE" = "open" ]; then
        echo "Skipping camera_pdbuf_fixup.py: libcamera.custom.pd_buf_mgr.so pruned by MINDONE_OPEN_CAMERA=open"
      else
        echo "FATAL: missing vendor/ikko/mindone/proprietary/vendor/lib64/libcamera.custom.pd_buf_mgr.so for camera_pdbuf_fixup.py" >&2
        exit 1
      fi
    else
      python3 device/ikko/mindone/camera_pdbuf_fixup.py vendor/ikko/mindone/proprietary/vendor/lib64/libcamera.custom.pd_buf_mgr.so
      echo "Verified libcamera.custom.pd_buf_mgr.so IMX766 PDAF fixup"
    fi
  fi

  if [ -d "$BUILD_ROOT/tools/lineage-extra" ]; then
    rm -rf vendor/extra
    mkdir -p vendor/extra
    cp -a "$BUILD_ROOT/tools/lineage-extra/." vendor/extra/
  fi

  if [ -x device/ikko/mindone/apply-patches.sh ]; then
    bash device/ikko/mindone/apply-patches.sh apply --root "$BUILD_ROOT/los" --flavor "$CUR_FLAVOR"
    bash device/ikko/mindone/apply-patches.sh check --root "$BUILD_ROOT/los" --flavor "$CUR_FLAVOR"
  fi

  if [ "$OPEN_VOWIFI_MODE" = "true" ]; then
    STRONGSWAN_VER="6.0.7"
    STRONGSWAN_SHA256="e518e34e159514f4c6ba80d1f926cb151e0dd4e3a1d94213171234b8b9ae6f55"
    STRONGSWAN_TB="$BUILD_ROOT/strongswan-${STRONGSWAN_VER}.tar.bz2"
    STRONGSWAN_OVERLAY="device/ikko/mindone/vowifi-open/strongswan"
    if [ ! -f "$STRONGSWAN_TB" ]; then
      if gcloud storage ls "gs://${ASSETS_BUCKET}/blobs/strongswan-${STRONGSWAN_VER}.tar.bz2" >/dev/null 2>&1; then
        gcloud storage cp "gs://${ASSETS_BUCKET}/blobs/strongswan-${STRONGSWAN_VER}.tar.bz2" "$STRONGSWAN_TB"
      else
        curl -fsSL "https://download.strongswan.org/strongswan-${STRONGSWAN_VER}.tar.bz2" -o "$STRONGSWAN_TB"
      fi
    fi
    printf '%s  %s\n' "$STRONGSWAN_SHA256" "$STRONGSWAN_TB" | sha256sum -c -
    rm -rf external/strongswan
    mkdir -p external/strongswan
    tar -xjf "$STRONGSWAN_TB" --strip-components=1 -C external/strongswan
    patch -d external/strongswan -p1 < "${STRONGSWAN_OVERLAY}/strongswan-${STRONGSWAN_VER}-mindone.patch"
    cp -f "${STRONGSWAN_OVERLAY}/Android.bp.in" external/strongswan/Android.bp
    cp -f "${STRONGSWAN_OVERLAY}/config.h" external/strongswan/config.h
    cp -f "${STRONGSWAN_OVERLAY}/plugin_constructors.c" external/strongswan/plugin_constructors.c
    mkdir -p external/strongswan/src/libcharon/plugins/wod_attr external/strongswan/src/libcharon/plugins/eap_simaka_wod
    cp -a "${STRONGSWAN_OVERLAY}/plugins/wod_attr/." external/strongswan/src/libcharon/plugins/wod_attr/
    cp -a "${STRONGSWAN_OVERLAY}/plugins/eap_simaka_wod/." external/strongswan/src/libcharon/plugins/eap_simaka_wod/
    echo "Staged external/strongswan ${STRONGSWAN_VER} with MindOne VICI/BoringSSL overlay"
  fi

  rm -rf device/ikko/mindone/kernel
  mkdir -p device/ikko/mindone/kernel
  cp -a "$KERNEL_CACHED_STAGE/." device/ikko/mindone/kernel/
  OPTIN_DTBO_LIST=()
  if [ "$OPEN_GPU_MODE" = "panfrost" ]; then
    OPTIN_GPU_DIR="device/ikko/mindone/kernel/optin/panfrost_mt6789"
    for req_opt in gpu-sched.ko panfrost_mt6789.ko mtk_regulator_coupler_mt6789.ko mindone-panfrost.dtbo; do
      if [ ! -f "${OPTIN_GPU_DIR}/${req_opt}" ]; then
        echo "FATAL: MINDONE_OPEN_GPU=panfrost requires ${OPTIN_GPU_DIR}/${req_opt} in kernel archive" >&2
        exit 1
      fi
    done
    cp -f "${OPTIN_GPU_DIR}/gpu-sched.ko" \
      "${OPTIN_GPU_DIR}/panfrost_mt6789.ko" \
      "${OPTIN_GPU_DIR}/mtk_regulator_coupler_mt6789.ko" \
      device/ikko/mindone/kernel/modules/
    rm -f \
      device/ikko/mindone/kernel/modules/mtk_gpu_hal.ko \
      device/ikko/mindone/kernel/modules/mtk_gpufreq_wrapper.ko \
      device/ikko/mindone/kernel/modules/mtk_gpufreq_mt6789.ko \
      device/ikko/mindone/kernel/modules/mtk_gpu_qos.ko \
      device/ikko/mindone/kernel/modules/ged.ko \
      device/ikko/mindone/kernel/modules/mali_kbase_mt6789.ko
    python3 -B - device/ikko/mindone/kernel <<'PY'
import sys
from pathlib import Path

kdir = Path(sys.argv[1])

for boot_name in ("modules.load.ramdisk", "modules.load.recovery"):
    boot_list = kdir / boot_name
    if not boot_list.is_file():
        raise SystemExit(f"FATAL: {boot_name} not found in staged kernel dir")
    boot_lines = [l.strip() for l in boot_list.read_text(encoding="utf-8").splitlines() if l.strip()]
    if "mt6358_regulator.ko" not in boot_lines:
        raise SystemExit(f"FATAL: mt6358_regulator.ko not found in {boot_name}")
    boot_lines = [l for l in boot_lines if l != "mtk_regulator_coupler_mt6789.ko"]
    reg_idx = boot_lines.index("mt6358_regulator.ko")
    boot_lines.insert(reg_idx, "mtk_regulator_coupler_mt6789.ko")
    boot_list.write_text("\n".join(boot_lines) + "\n", encoding="utf-8")

drop_vendor_gpu = {
    "mtk_gpu_hal.ko",
    "mtk_gpufreq_wrapper.ko",
    "mtk_gpufreq_mt6789.ko",
    "mtk_gpu_qos.ko",
    "ged.ko",
    "mali_kbase_mt6789.ko",
}
add_open_gpu = ["gpu-sched.ko", "panfrost_mt6789.ko"]
for fname in ("modules.load", "vendor_dlkm.modules.load"):
    p = kdir / fname
    if not p.is_file():
        continue
    lines = [l.strip() for l in p.read_text(encoding="utf-8").splitlines() if l.strip()]
    if "mali_kbase_mt6789.ko" not in lines:
        raise SystemExit(f"FATAL: mali_kbase_mt6789.ko not found in {fname}")
    kept = []
    inserted = False
    for line in lines:
        if line in add_open_gpu:
            continue
        if line in drop_vendor_gpu:
            if not inserted:
                kept.extend(add_open_gpu)
                inserted = True
            continue
        kept.append(line)
    p.write_text("\n".join(kept) + "\n", encoding="utf-8")
PY
    OPTIN_DTBO_LIST+=("${OPTIN_GPU_DIR}/mindone-panfrost.dtbo")
    echo "Staged opt-in panfrost_mt6789 kernel modules and load lists"
  fi
  if [ "$OPEN_CAMERA_MODE" = "open" ]; then
    OPTIN_CAM_DIR="device/ikko/mindone/kernel/optin/mindone_cam_v4l2"
    for req_opt in mindone_imx766.ko dw9800w_vcm.ko mtk_seninf_isp6s.ko mtk_isp6s_v4l2.ko mindone_flash_gpio.ko mindone-camera-open.dtbo; do
      if [ ! -f "${OPTIN_CAM_DIR}/${req_opt}" ]; then
        echo "FATAL: MINDONE_OPEN_CAMERA=open requires ${OPTIN_CAM_DIR}/${req_opt} in kernel archive" >&2
        exit 1
      fi
    done
    cp -f "${OPTIN_CAM_DIR}/mindone_imx766.ko" \
      "${OPTIN_CAM_DIR}/dw9800w_vcm.ko" \
      "${OPTIN_CAM_DIR}/mtk_seninf_isp6s.ko" \
      "${OPTIN_CAM_DIR}/mtk_isp6s_v4l2.ko" \
      "${OPTIN_CAM_DIR}/mindone_flash_gpio.ko" \
      device/ikko/mindone/kernel/modules/
    rm -f \
      device/ikko/mindone/kernel/modules/camera_eeprom.ko \
      device/ikko/mindone/kernel/modules/camera_mem.ko \
      device/ikko/mindone/kernel/modules/camera_fdvt_isp51.ko \
      device/ikko/mindone/kernel/modules/cam_qos.ko \
      device/ikko/mindone/kernel/modules/camera_isp.ko \
      device/ikko/mindone/kernel/modules/camera_rsc_isp60.ko \
      device/ikko/mindone/kernel/modules/camera_dip_isp6s.ko \
      device/ikko/mindone/kernel/modules/imgsensor_isp6s.ko \
      device/ikko/mindone/kernel/modules/flashlight.ko \
      device/ikko/mindone/kernel/modules/flashlights-dummy-gpio.ko \
      device/ikko/mindone/kernel/modules/mainaf.ko
    python3 -B - device/ikko/mindone/kernel <<'PY'
import sys
from pathlib import Path

kdir = Path(sys.argv[1])
drop_legacy_cam = {
    "camera_eeprom.ko",
    "camera_mem.ko",
    "camera_fdvt_isp51.ko",
    "cam_qos.ko",
    "camera_isp.ko",
    "camera_rsc_isp60.ko",
    "camera_dip_isp6s.ko",
    "imgsensor_isp6s.ko",
    "flashlight.ko",
    "flashlights-dummy-gpio.ko",
    "mainaf.ko",
}
add_open_cam = [
    "mindone_imx766.ko",
    "dw9800w_vcm.ko",
    "mindone_flash_gpio.ko",
    "mtk_seninf_isp6s.ko",
    "mtk_isp6s_v4l2.ko",
]
for fname in ("modules.load", "vendor_dlkm.modules.load"):
    p = kdir / fname
    if not p.is_file():
        continue
    lines = [l.strip() for l in p.read_text(encoding="utf-8").splitlines() if l.strip()]
    if "imgsensor_isp6s.ko" not in lines:
        raise SystemExit(f"FATAL: imgsensor_isp6s.ko not found in {fname}")
    had_ois = "ois_mindone.ko" in lines
    kept = []
    inserted = False
    for line in lines:
        if line in add_open_cam or line == "ois_mindone.ko":
            continue
        if line in drop_legacy_cam:
            if not inserted and line == "imgsensor_isp6s.ko":
                if had_ois:
                    kept.append("ois_mindone.ko")
                kept.extend(add_open_cam)
                inserted = True
            continue
        kept.append(line)
    if not inserted:
        if had_ois:
            kept.append("ois_mindone.ko")
        kept.extend(add_open_cam)
    p.write_text("\n".join(kept) + "\n", encoding="utf-8")
PY
    OPTIN_DTBO_LIST+=("${OPTIN_CAM_DIR}/mindone-camera-open.dtbo")
    echo "Staged opt-in mindone_cam_v4l2 kernel modules and load lists"
  fi
  if [ "$OPEN_CAMERA_MODE" = "open" ] || [ "${#OPTIN_DTBO_LIST[@]}" -gt 0 ]; then
    if ! command -v fdtoverlay >/dev/null 2>&1 || ! command -v fdtget >/dev/null 2>&1 || ! command -v fdtput >/dev/null 2>&1; then
      echo "FATAL: fdtoverlay/fdtget/fdtput not available to merge opt-in DTBOs" >&2
      exit 1
    fi
    if [ "$OPEN_CAMERA_MODE" = "open" ]; then
      DTBO_WORK="$(mktemp -d)"
      python3 -B - device/ikko/mindone/kernel/dtbo.img "$DTBO_WORK/stock-overlay.dtbo" "$DTBO_WORK/dtbo-meta.json" <<'PY'
import json
import pathlib
import struct
import sys

raw = pathlib.Path(sys.argv[1]).read_bytes()
if len(raw) < 64:
    raise SystemExit(f"FATAL: dtbo.img too small ({len(raw)} B)")
magic, total_size, hdr_size, ent_size, ent_cnt, ent_off, page_size, version = struct.unpack(">8I", raw[:32])
if magic != 0xD7B7AB1E or ent_cnt != 1 or ent_size < 32 or ent_off + ent_size > len(raw):
    raise SystemExit(f"FATAL: invalid dtbo.img header (magic={magic:#x}, cnt={ent_cnt})")
dt_size, dt_off, dt_id, dt_rev, c0, c1, c2, c3 = struct.unpack(">8I", raw[ent_off:ent_off + 32])
entry = raw[dt_off:dt_off + dt_size]
if len(entry) != dt_size or entry[:4] != b"\xd0\x0d\xfe\xed":
    raise SystemExit("FATAL: dtbo.img entry 0 is not a valid FDT")
pathlib.Path(sys.argv[2]).write_bytes(entry)
pathlib.Path(sys.argv[3]).write_text(json.dumps({
    "page_size": page_size,
    "version": version,
    "id": dt_id,
    "rev": dt_rev,
    "custom": [c0, c1, c2, c3],
}), encoding="utf-8")
PY
      fdtoverlay -i device/ikko/mindone/kernel/dtb/mindone.dtb \
        -o device/ikko/mindone/kernel/dtb/mindone.dtb.merged \
        "$DTBO_WORK/stock-overlay.dtbo" \
        "${OPTIN_DTBO_LIST[@]}"
      if ! fdtget -l device/ikko/mindone/kernel/dtb/mindone.dtb.merged /__symbols__ >/dev/null 2>&1; then
        rm -rf "$DTBO_WORK"
        echo "FATAL: merged mindone.dtb lost /__symbols__ required for runtime dtbo.img overlay" >&2
        exit 1
      fi
      cp -f "$DTBO_WORK/stock-overlay.dtbo" "$DTBO_WORK/lk-open-camera.dtbo"
      python3 -B - "$DTBO_WORK/stock-overlay.dtbo" "$DTBO_WORK/lk-open-camera.dtbo" <<'PY'
import pathlib
import subprocess
import sys

stock_fdt = sys.argv[1]
fdt_path = sys.argv[2]

stock_fixups = set(
    subprocess.check_output(["fdtget", "-p", stock_fdt, "/__fixups__"], text=True).split()
)

disable_targets = ("kd_camera_hw1", "gpio_flashled")
disable_compats = {
    "mediatek,camera_eeprom",
    "mediatek,camera_main",
    "mediatek,camera_main_af",
    "mediatek,camera_sub",
    "mediatek,lm3643",
}
patched = []
kd_camera_hw1_ov = None

for sym in disable_targets:
    try:
        refs = subprocess.check_output(
            ["fdtget", "-t", "s", fdt_path, "/__fixups__", sym],
            text=True,
        ).split()
    except subprocess.CalledProcessError:
        continue
    for ref in refs:
        parts = ref.split(":", 2)
        if len(parts) >= 2 and parts[1] == "target":
            ov = parts[0] + "/__overlay__"
            subprocess.run(["fdtput", "-t", "s", fdt_path, ov, "status", "disabled"], check=True)
            patched.append((sym, ov))
            if sym == "kd_camera_hw1":
                kd_camera_hw1_ov = ov

def walk(path):
    try:
        props = subprocess.check_output(["fdtget", "-p", fdt_path, path], text=True).split()
    except subprocess.CalledProcessError:
        return
    if "compatible" in props:
        comp = subprocess.check_output(
            ["fdtget", "-t", "s", fdt_path, path, "compatible"],
            text=True,
        ).strip()
        if any(c in disable_compats for c in comp.split()):
            subprocess.run(["fdtput", "-t", "s", fdt_path, path, "status", "disabled"], check=True)
            patched.append((comp, path))
    try:
        subs = subprocess.check_output(["fdtget", "-l", fdt_path, path], text=True).split()
    except subprocess.CalledProcessError:
        subs = []
    for s in subs:
        walk((path.rstrip("/") + "/" + s) if path != "/" else "/" + s)

walk("/")
if len(patched) < 7:
    raise SystemExit(f"FATAL: expected >=7 legacy camera DTBO nodes neutralized, got {patched!r}")
if not kd_camera_hw1_ov:
    raise SystemExit("FATAL: kd_camera_hw1 target overlay not found in stock DTBO")

for sym_name in ("camera_main_ois", "camera_pins_cam0_mclk_off", "camera_pins_cam0_mclk_6ma"):
    node_path = subprocess.check_output(
        ["fdtget", "-t", "s", fdt_path, "/__symbols__", sym_name], text=True
    ).strip()
    subprocess.run(["fdtput", "-r", fdt_path, node_path], check=True)
    subprocess.run(["fdtput", "-d", fdt_path, "/__symbols__", sym_name], check=True)

for prop in ("pinctrl-5", "pinctrl-8"):
    subprocess.run(["fdtput", "-d", fdt_path, kd_camera_hw1_ov, prop], check=True)
    subprocess.run(["fdtput", "-d", fdt_path, "/__local_fixups__" + kd_camera_hw1_ov, prop], check=True)

new_fixups = set(
    subprocess.check_output(["fdtget", "-p", fdt_path, "/__fixups__"], text=True).split()
)
extra_fixups = sorted(new_fixups - stock_fixups)
if extra_fixups:
    raise SystemExit(f"FATAL: LK open-camera DTBO introduced non-bl2_ext fixups {extra_fixups!r}")

blob = pathlib.Path(fdt_path).read_bytes()
if blob[:4] != b"\xd0\x0d\xfe\xed":
    raise SystemExit("FATAL: lk-open-camera.dtbo is not a valid FDT")
for marker in (b"sd5302h,dsi,vdo,amoled", b"panel3@0", b"pio\x00", b"gpio_init_default\x00"):
    if marker not in blob:
        raise SystemExit(f"FATAL: LK-compatible open-camera DTBO missing required marker {marker!r}")
PY
      fdtoverlay -i device/ikko/mindone/kernel/dtb/mindone.dtb.merged \
        -o "$DTBO_WORK/post-lk.dtb" "$DTBO_WORK/lk-open-camera.dtbo"
      python3 -B - "$DTBO_WORK/post-lk.dtb" "$OPEN_GPU_MODE" <<'PY'
import subprocess
import sys

dtb, gpu_mode = sys.argv[1], sys.argv[2]

def fdt_str(path, prop):
    return subprocess.check_output(["fdtget", "-t", "s", dtb, path, prop], text=True).strip()

def fdt_u32(path, prop):
    return [int(x, 16) for x in subprocess.check_output(["fdtget", "-t", "x", dtb, path, prop], text=True).split()]

for sym in (
    "mindone_imx766",
    "mindone_dw9800w",
    "camera_main_ois",
    "mtk_seninf_isp6s_v4l2",
    "mtk_isp6s_v4l2",
    "mindone_flash",
):
    p = fdt_str("/__symbols__", sym)
    st = fdt_str(p, "status")
    if st != "okay":
        raise SystemExit(f"FATAL: post-LK DTB {sym} ({p}) status={st!r}, expected 'okay'")

imx_p = fdt_str("/__symbols__", "mindone_imx766")
for prop, target in (
    ("pinctrl-0", "camera_pins_cam0_mclk_6ma"),
    ("pinctrl-1", "camera_pins_cam0_mclk_off"),
    ("mindone,ois", "camera_main_ois"),
    ("lens-focus", "mindone_dw9800w"),
    ("flash-leds", "mindone_flash"),
    ("vcamio-supply", "mindone_vcamio_reg"),
    ("vcamaf-supply", "mindone_vcamaf_reg"),
):
    tp = fdt_str("/__symbols__", target)
    want_ph = fdt_u32(tp, "phandle")
    got_ph = fdt_u32(imx_p, prop)
    if not want_ph or got_ph != want_ph:
        raise SystemExit(f"FATAL: post-LK DTB mindone_imx766 {prop}={got_ph} != {target} phandle {want_ph}")

for a_sym, b_sym in (
    ("imx766_out", "seninf_in"),
    ("seninf_out_raw", "isp6s_in_raw"),
    ("seninf_out_pdaf", "isp6s_in_pdaf"),
    ("seninf_out_cama", "isp6s_in_cama"),
):
    pa, pb = fdt_str("/__symbols__", a_sym), fdt_str("/__symbols__", b_sym)
    if fdt_u32(pa, "remote-endpoint") != fdt_u32(pb, "phandle"):
        raise SystemExit(f"FATAL: post-LK DTB graph endpoint mismatch {a_sym} -> {b_sym}")
    if fdt_u32(pb, "remote-endpoint") != fdt_u32(pa, "phandle"):
        raise SystemExit(f"FATAL: post-LK DTB graph endpoint mismatch {b_sym} -> {a_sym}")

for sym in (
    "kd_camera_hw1",
    "camera_main_mtk",
    "camera_sub_mtk",
    "camera_main_af_mtk",
    "mtk_camera_eeprom0",
    "gpio_flashled",
    "lm3643",
    "seninf_top",
    "camisp_legacy",
    "cam1_legacy",
    "camsv2_legacy",
    "camsv3_legacy",
):
    p = fdt_str("/__symbols__", sym)
    st = fdt_str(p, "status")
    if st != "disabled":
        raise SystemExit(f"FATAL: post-LK DTB legacy {sym} ({p}) status={st!r}, expected 'disabled'")

if gpu_mode == "panfrost":
    mali_p = fdt_str("/__symbols__", "mali")
    if fdt_str(mali_p, "status") != "okay":
        raise SystemExit("FATAL: post-LK DTB mali status is not 'okay'")
    mali_ph = fdt_u32(mali_p, "phandle")[0]
    for tz in ("gpu1", "gpu2"):
        cd = fdt_u32(f"/thermal-zones/{tz}/cooling-maps/map0", "cooling-device")
        if not cd or cd[0] != mali_ph:
            raise SystemExit(f"FATAL: post-LK DTB thermal {tz} cooling-device={cd} != mali phandle {mali_ph:#x}")
    for sym in ("gpufreq", "ged"):
        if fdt_str(fdt_str("/__symbols__", sym), "status") != "disabled":
            raise SystemExit(f"FATAL: post-LK DTB {sym} status is not 'disabled'")
PY
      python3 -B - "$DTBO_WORK/lk-open-camera.dtbo" "$DTBO_WORK/dtbo-meta.json" device/ikko/mindone/kernel/dtbo.img <<'PY'
import json
import pathlib
import struct
import sys

dtbo = pathlib.Path(sys.argv[1]).read_bytes()
meta = json.loads(pathlib.Path(sys.argv[2]).read_text(encoding="utf-8"))
hdr_size, ent_size, ent_cnt, ent_off = 32, 32, 1, 32
dt_off = hdr_size + ent_size
total_size = dt_off + len(dtbo)
hdr = struct.pack(
    ">8I",
    0xD7B7AB1E,
    total_size,
    hdr_size,
    ent_size,
    ent_cnt,
    ent_off,
    int(meta["page_size"]),
    int(meta["version"]),
)
c0, c1, c2, c3 = (int(x) for x in meta["custom"])
ent = struct.pack(
    ">8I",
    len(dtbo),
    dt_off,
    int(meta["id"]),
    int(meta["rev"]),
    c0,
    c1,
    c2,
    c3,
)
pathlib.Path(sys.argv[3]).write_bytes(hdr + ent + dtbo)
PY
      mv -f device/ikko/mindone/kernel/dtb/mindone.dtb.merged device/ikko/mindone/kernel/dtb/mindone.dtb
      rm -rf "$DTBO_WORK"
      echo "Merged opt-in DTBOs into mindone.dtb and packed bl2_ext-compatible open-camera dtbo.img"
    else
      fdtoverlay -i device/ikko/mindone/kernel/dtb/mindone.dtb \
        -o device/ikko/mindone/kernel/dtb/mindone.dtb.merged \
        "${OPTIN_DTBO_LIST[@]}"
      if ! fdtget -l device/ikko/mindone/kernel/dtb/mindone.dtb.merged /__symbols__ >/dev/null 2>&1; then
        echo "FATAL: merged mindone.dtb lost /__symbols__ required for runtime dtbo.img overlay" >&2
        exit 1
      fi
      mv -f device/ikko/mindone/kernel/dtb/mindone.dtb.merged device/ikko/mindone/kernel/dtb/mindone.dtb
      echo "Merged opt-in DTBOs into mindone.dtb"
    fi
  fi

  touch "$BUILD_ROOT/.mka_started"
  T_FL_MKA_START="$(date +%s)"
  (
    export BUILD_USERNAME="lineage"
    export BUILD_HOSTNAME="nonbiri"
    export MINDONE_COMMUNITY_BUILD="true"
    export MINDONE_PERSONAL_BUILD="false"
    export MINDONE_UPDATER_URI="$CUR_UPDATER_URI"
    export SKIP_KERNEL_BUILD="1"
    if [ "${#OPEN_HAL_PAIR_LIST[@]}" -gt 0 ]; then
      for pair in "${OPEN_HAL_PAIR_LIST[@]}"; do
        export "${pair%%=*}=${pair#*=}"
      done
    fi
    unset WITH_ADB_INSECURE
    set +u
    source build/envsetup.sh
    source vendor/lineage/vars/aosp_target_release
    export LINEAGE_BUILD="mindone"
    lunch "lineage_mindone-${aosp_target_release}-${BUILD_VARIANT}"
    set -u
    if [ "${#OPEN_HAL_PAIR_LIST[@]}" -gt 0 ]; then
      mka -j"$(nproc)" "${OPEN_HAL_PAIR_LIST[@]}" target-files-package otatools signapk
    else
      mka -j"$(nproc)" target-files-package otatools signapk
    fi
  )
  T_FL_MKA_END="$(date +%s)"
  T_MKA_SEC=$((T_MKA_SEC + T_FL_MKA_END - T_FL_MKA_START))

  if [ "$USE_CCACHE" = "1" ] && [ "$FLAVOR_IDX" -eq "$TOTAL_FLAVORS" ]; then
    ccache -s || true
    (
      set -euo pipefail
      ccache_tmp="gs://${ASSETS_BUCKET}/${CCACHE_OBJ}.tmp.${RUN_ID:-$$}"
      if tar -I 'zstd -T0 -1' -cf - -C "$BUILD_ROOT/ccache" . | gcloud storage cp - "$ccache_tmp"; then
        if gcloud storage mv "$ccache_tmp" "gs://${ASSETS_BUCKET}/${CCACHE_OBJ}"; then
          touch "$BUILD_ROOT/.ccache_saved"
        fi
      else
        gcloud storage rm "$ccache_tmp" >/dev/null 2>&1 || true
        exit 1
      fi
    ) &
    CCACHE_SAVE_PID=$!
  fi

  T_FL_SIGN_START="$(date +%s)"
  SIGN_PATH="$PWD/prebuilts/jdk/jdk21/linux-x86/bin:$PWD/out/host/linux-x86/bin:$PATH"

  gcloud secrets versions access latest --secret="$KEY_SECRET" --project="$PROJECT_ID" --out-file="$SHM_KEYS/keys.tgz"
  tar -xzf "$SHM_KEYS/keys.tgz" -C "$SHM_KEYS"
  shred -u "$SHM_KEYS/keys.tgz"
  chmod 600 "$SHM_KEYS"/*

  UNSIGNED_TF="$(ls -1t out/target/product/mindone/obj/PACKAGING/target_files_intermediates/*-target_files*.zip 2>/dev/null | head -n 1 || true)"
  if [ -z "$UNSIGNED_TF" ]; then
    TF_DIR="$(ls -1dt out/target/product/mindone/obj/PACKAGING/target_files_intermediates/*-target_files 2>/dev/null | head -n 1 || true)"
    [ -d "$TF_DIR" ] || { echo "FATAL: target_files output not found" >&2; exit 1; }
    UNSIGNED_TF="$BUILD_ROOT/out-release/unsigned-target_files.zip"
    (cd "$TF_DIR" && zip -0 -r -q -y -X "$UNSIGNED_TF" .)
  fi
  SIGNED_TF="$BUILD_ROOT/out-release/signed-target_files.zip"
  if [ "$CUR_FLAVOR" = "crdroid" ]; then
    CR_VER="$(grep -m1 '^CR_VERSION[[:space:]]*:=' vendor/lineage/config/version.mk 2>/dev/null | sed 's/.*:=[[:space:]]*//' | tr -d '[:space:]' || true)"
    [ -n "$CR_VER" ] || CR_VER="13.2"
    SIGNED_OTA="$BUILD_ROOT/out-release/crDroidAndroid-17.0-$(date -u +%Y%m%d)-mindone-v${CR_VER}.zip"
  else
    SIGNED_OTA="$BUILD_ROOT/out-release/lineage-24.0-$(date -u +%Y%m%d)-UNOFFICIAL-mindone.zip"
  fi

  PATH="$SIGN_PATH" out/host/linux-x86/bin/sign_target_files_apks -o -d "$SHM_KEYS" "$UNSIGNED_TF" "$SIGNED_TF"

  if [ -f "$BUILD_ROOT/tools/tf-service-check.py" ]; then
    python3 "$BUILD_ROOT/tools/tf-service-check.py" "$SIGNED_TF"
  fi
  if [ -f "$BUILD_ROOT/tools/tf-elf-class-check.py" ]; then
    python3 "$BUILD_ROOT/tools/tf-elf-class-check.py" "$SIGNED_TF"
  fi
  if [ -f "$BUILD_ROOT/tools/tf-needed-check.py" ]; then
    python3 "$BUILD_ROOT/tools/tf-needed-check.py" "$SIGNED_TF"
  fi
  if [ -f "$BUILD_ROOT/tools/tf-elf-align-check.py" ]; then
    ELF_ALIGN_PREBUILTS=(--prebuilt-path vendor/lib64/libutils-v32.so)
    for plist in device/ikko/mindone/proprietary-files.txt device/ikko/mindone/proprietary-files-donor-*.txt; do
      case "$plist" in
        *.retire.txt) continue ;;
      esac
      if [ -f "$plist" ]; then
        ELF_ALIGN_PREBUILTS+=(--prebuilts "$plist")
      fi
    done
    python3 "$BUILD_ROOT/tools/tf-elf-align-check.py" "$SIGNED_TF" "${ELF_ALIGN_PREBUILTS[@]}" --quiet
  fi
  if [ ! -f "$BUILD_ROOT/tools/tf-community-check.py" ]; then
    echo "FATAL: missing $BUILD_ROOT/tools/tf-community-check.py" >&2
    exit 1
  fi
  python3 "$BUILD_ROOT/tools/tf-community-check.py" "$SIGNED_TF" --updater-uri "$CUR_UPDATER_URI"

  PATH="$SIGN_PATH" out/host/linux-x86/bin/add_img_to_target_files -a --path out/host/linux-x86 "$SIGNED_TF"
  python3 "$BUILD_ROOT/tools/tf-community-check.py" "$SIGNED_TF" --updater-uri "$CUR_UPDATER_URI"
  PATH="$SIGN_PATH" out/host/linux-x86/bin/check_target_files_vintf --path out/host/linux-x86 "$SIGNED_TF"

  PATH="$SIGN_PATH" out/host/linux-x86/bin/ota_from_target_files \
    --path out/host/linux-x86 \
    -k "$SHM_KEYS/releasekey" \
    "$SIGNED_TF" "$SIGNED_OTA"

  COPY_PARTS_ZIP=""
  if [ -f "$BUILD_ROOT/tools/copy-partitions-gen.py" ]; then
    COPY_PARTS_UNSIGNED="$BUILD_ROOT/out-release/copy-partitions-mindone-unsigned.zip"
    COPY_PARTS_ZIP="$BUILD_ROOT/out-release/copy-partitions-mindone.zip"
    python3 "$BUILD_ROOT/tools/copy-partitions-gen.py" "$COPY_PARTS_UNSIGNED"
    PATH="$SIGN_PATH" java -Djava.library.path="$PWD/out/host/linux-x86/lib64" \
      -jar out/host/linux-x86/framework/signapk.jar -w \
      "$SHM_KEYS/releasekey.x509.pem" "$SHM_KEYS/releasekey.pk8" \
      "$COPY_PARTS_UNSIGNED" "$COPY_PARTS_ZIP"
    rm -f "$COPY_PARTS_UNSIGNED"
  fi

  cp -f "$SHM_KEYS/releasekey.x509.pem" "$BUILD_ROOT/out-release/releasekey.x509.pem"
  find "$SHM_KEYS" -type f -exec shred -u {} +

  BUNDLE_DIR="$BUILD_ROOT/out-release/bundle"
  mkdir -p "$BUNDLE_DIR"
  if [ -f "$BUILD_ROOT/tools/gitlab-release-prep.py" ]; then
    PREP_ARGS=(
      --target-files "$SIGNED_TF"
      --ota-zip "$SIGNED_OTA"
      --release-key-cert "$BUILD_ROOT/out-release/releasekey.x509.pem"
      --release-tag "$CUR_RELEASE_TAG"
      --updater-uri "$CUR_UPDATER_URI"
      --package-base-url "$CUR_PACKAGE_BASE_URL"
      --out-dir "$BUNDLE_DIR"
    )
    if python3 "$BUILD_ROOT/tools/gitlab-release-prep.py" --help 2>&1 | grep -Fq -- '--rom-flavor'; then
      PREP_ARGS+=(--rom-flavor "$CUR_FLAVOR")
    fi
    [ -n "$RESOLVED_DEVICE_SHA" ] && PREP_ARGS+=(--device-sha "$RESOLVED_DEVICE_SHA")
    [ -n "$RESOLVED_KERNEL_SHA" ] && PREP_ARGS+=(--kernel-sha "$RESOLVED_KERNEL_SHA")
    EXISTING_FEED="device/ikko/mindone/updater/lineageos.json"
    if [ "$CUR_FLAVOR" = "crdroid" ]; then
      EXISTING_FEED="device/ikko/mindone/updater/crdroid.json"
    fi
    [ -f "$EXISTING_FEED" ] && PREP_ARGS+=(--existing-feed "$EXISTING_FEED")
    [ -n "$COPY_PARTS_ZIP" ] && PREP_ARGS+=(--copy-partitions "$COPY_PARTS_ZIP")
    [ -f "$BUILD_ROOT/tools/mindone-install.py" ] && PREP_ARGS+=(--installer "$BUILD_ROOT/tools/mindone-install.py")
    python3 "$BUILD_ROOT/tools/gitlab-release-prep.py" "${PREP_ARGS[@]}"
  else
    cp -f "$SIGNED_OTA" "$BUNDLE_DIR/"
    (cd "$BUNDLE_DIR" && sha256sum * > SHA256SUMS)
  fi

  (cd "$BUNDLE_DIR" && sha256sum -c SHA256SUMS)
  T_FL_SIGN_END="$(date +%s)"
  T_SIGN_OTA_SEC=$((T_SIGN_OTA_SEC + T_FL_SIGN_END - T_FL_SIGN_START))

  T_FL_UP_START="$(date +%s)"
  gcloud storage cp -r "$BUNDLE_DIR/"* "gs://${ASSETS_BUCKET}/releases/${CUR_RELEASE_TAG}/"
  if [ -n "$RUN_ID" ] && [ -f "$BUNDLE_DIR/SHA256SUMS" ]; then
    sha256sum "$BUNDLE_DIR/SHA256SUMS" | awk '{print $1}' \
      | gcloud storage cp - "gs://${ASSETS_BUCKET}/logs/${CUR_RELEASE_TAG}-${RUN_ID}.sha256sums.sha256"
  fi
  T_FL_UP_END="$(date +%s)"
  T_UPLOAD_SEC=$((T_UPLOAD_SEC + T_FL_UP_END - T_FL_UP_START))
  echo "SUCCESS: release uploaded to gs://${ASSETS_BUCKET}/releases/${CUR_RELEASE_TAG}/ (flavor=${CUR_FLAVOR})"
done

if [ -n "$CCACHE_SAVE_PID" ]; then
  wait "$CCACHE_SAVE_PID" || echo "WARN: background ccache upload failed" >&2
  CCACHE_SAVE_PID=""
fi
T_UP_END="$(date +%s)"

echo "[timing] mode=${BUILD_MODE} flavors=${ROM_FLAVOR} kernel=${T_KERNEL_SEC}s sync=${T_SYNC_SEC}s mka=${T_MKA_SEC}s sign_ota=${T_SIGN_OTA_SEC}s upload=${T_UPLOAD_SEC}s total=$((T_UP_END - T_START))s"
echo "SUCCESS: all requested releases uploaded (${BUILD_FLAVORS[*]})"
