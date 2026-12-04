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
RUN_ID="$(meta run_id "")"
BUILD_VARIANT="$(meta build_variant "userdebug")"
DEVICE_BRANCH="$(meta device_branch "lineage-24.0")"
DEVICE_SHA="$(meta device_sha "")"
KERNEL_MANIFEST_REPO="$(meta kernel_manifest_repo "https://github.com/iasnezhkov/android_kernel_ikko_mindone_manifest.git")"
KERNEL_MANIFEST_BRANCH="$(meta kernel_manifest_branch "lineage-24.0")"
KERNEL_PREBUILT_TARBALL="$(meta kernel_prebuilt_tarball "kernel/mindone-kernel-6.18.tar.zst")"
KERNEL_RELEASE_TAG="$(meta kernel_release_tag "")"
KERNEL_CHECKSUM_OBJ=""
if [ -n "$KERNEL_RELEASE_TAG" ]; then
  KERNEL_PREBUILT_TARBALL="kernel/releases/${KERNEL_RELEASE_TAG}/mindone-kernel-${KERNEL_RELEASE_TAG}.tar.zst"
  KERNEL_CHECKSUM_OBJ="kernel/releases/${KERNEL_RELEASE_TAG}/SHA256SUMS"
fi
KEY_SECRET="$(meta key_secret "mindone-community-keys")"
VENDOR_TARBALL="$(meta vendor_tarball "blobs/proprietary_vendor_ikko_mindone.tar.zst")"
TOOLS_TARBALL="$(meta tools_tarball "scripts/mindone-release-tools.tar.zst")"
BUILD_KERNEL="$(meta build_kernel "0")"
UPDATER_URI="$(meta updater_uri "https://mindone.nonbiri.dev/updater/lineageos.json")"
PACKAGE_BASE_URL="$(meta package_base_url "https://github.com/iasnezhkov/android_device_ikko_mindone/releases/download/${RELEASE_TAG}")"
USE_CCACHE="$(meta use_ccache "1")"

BUILD_ROOT="/mnt/build"
SHM_KEYS="/dev/shm/mindone-keys"

if [ "${MINDONE_AS_BUILDER:-0}" != "1" ]; then
  export HOME="${HOME:-/root}"
  LOG_FILE="/tmp/mindone-build-${RELEASE_TAG}.log"
  exec > >(tee -a "$LOG_FILE") 2>&1

  cleanup() {
    local rc=$?
    if [ -d "$SHM_KEYS" ]; then
      find "$SHM_KEYS" -type f -exec shred -u {} + 2>/dev/null || true
      rm -rf "$SHM_KEYS"
    fi
    if [ -n "$ASSETS_BUCKET" ]; then
      if [ "$USE_CCACHE" = "1" ] && [ ! -f "$BUILD_ROOT/.ccache_saved" ] && [ -d "$BUILD_ROOT/ccache" ]; then
        local ccache_mb
        ccache_mb="$(du -sm "$BUILD_ROOT/ccache" 2>/dev/null | awk '{print $1}' || echo 0)"
        if [ "${ccache_mb:-0}" -ge 50 ]; then
          tar --zstd -cf - -C "$BUILD_ROOT/ccache" . | gcloud storage cp - "gs://${ASSETS_BUCKET}/ccache/los24-mindone.tar.zst" || true
        fi
      fi
      local exit_name="${RELEASE_TAG}.exitcode"
      [ -n "$RUN_ID" ] && exit_name="${RELEASE_TAG}-${RUN_ID}.exitcode"
      gcloud storage cp "$LOG_FILE" "gs://${ASSETS_BUCKET}/logs/${RELEASE_TAG}-rc${rc}.log" || true
      printf '%s\n' "$rc" | gcloud storage cp - "gs://${ASSETS_BUCKET}/logs/${exit_name}" || true
    fi
    sudo systemctl poweroff --no-block || sudo poweroff -f || true
  }
  trap cleanup EXIT

  export DEBIAN_FRONTEND=noninteractive
  sudo apt-get update -qq
  sudo apt-get install -y -qq \
    bc bison build-essential ccache curl flex fontconfig git git-lfs \
    gnupg gperf libelf-dev liblz4-tool libncurses6 libncurses-dev \
    libssl-dev libxml2 libxml2-utils lzop mdadm openssl python3 python3-pip \
    rsync schedtool squashfs-tools unzip xsltproc zip zlib1g-dev zstd

  sudo mkdir -p "$BUILD_ROOT"
  SCRATCH_DISK="/dev/disk/by-id/google-build-scratch"
  if [ -b "$SCRATCH_DISK" ]; then
    sudo mkfs.ext4 -F -O ^has_journal "$SCRATCH_DISK"
    sudo mount -o discard,defaults,noatime "$SCRATCH_DISK" "$BUILD_ROOT"
  else
    NVME_DEVS=($(ls /dev/nvme0n* 2>/dev/null | grep -E '^/dev/nvme0n[0-9]+$' | grep -v '^/dev/nvme0n1$' || true))
    if [ "${#NVME_DEVS[@]}" -ge 2 ]; then
      sudo mdadm --create /dev/md0 --level=0 --raid-devices="${#NVME_DEVS[@]}" "${NVME_DEVS[@]}"
      sudo mkfs.ext4 -F -O ^has_journal /dev/md0
      sudo mount -o discard,defaults,noatime /dev/md0 "$BUILD_ROOT"
    elif [ "${#NVME_DEVS[@]}" -eq 1 ]; then
      sudo mkfs.ext4 -F -O ^has_journal "${NVME_DEVS[0]}"
      sudo mount -o discard,defaults,noatime "${NVME_DEVS[0]}" "$BUILD_ROOT"
    else
      echo "FATAL: no scratch disk found at $SCRATCH_DISK or /dev/nvme0n[2+]" >&2
      exit 1
    fi
  fi

  id -u builder >/dev/null 2>&1 || sudo useradd -m -d /home/builder -s /bin/bash builder
  mkdir -p /home/builder "$BUILD_ROOT/tmp" "$BUILD_ROOT/bin" "$BUILD_ROOT/los" "$BUILD_ROOT/ccache" "$BUILD_ROOT/tools" "$BUILD_ROOT/out-release" "$SHM_KEYS"
  cp -f "$0" "$BUILD_ROOT/run-as-builder.sh"
  chmod 755 "$BUILD_ROOT/run-as-builder.sh"
  chown -R builder:builder /home/builder "$BUILD_ROOT" "$SHM_KEYS"
  chmod 700 "$SHM_KEYS"
  df -h / "$BUILD_ROOT"

  su -s /bin/bash builder -c "export HOME='/home/builder' USER='builder' MINDONE_AS_BUILDER=1; bash '$BUILD_ROOT/run-as-builder.sh'"
  exit $?
fi

export HOME="/home/builder"
export USER="builder"
export TMPDIR="$BUILD_ROOT/tmp"
export PATH="$BUILD_ROOT/bin:$PATH"
ulimit -n 65536 || true

if [ "${#UPDATER_URI}" -gt 91 ]; then
  echo "FATAL: UPDATER_URI exceeds Android PROP_VALUE_MAX (91 bytes): ${#UPDATER_URI} (${UPDATER_URI})" >&2
  exit 1
fi

gcloud storage ls "gs://${ASSETS_BUCKET}/${VENDOR_TARBALL}" >/dev/null
gcloud storage cp "gs://${ASSETS_BUCKET}/${TOOLS_TARBALL}" "$BUILD_ROOT/tools.tar.zst"
if [ "$BUILD_KERNEL" != "1" ]; then
  gcloud storage ls "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}" >/dev/null
fi
gcloud secrets versions access latest --secret="$KEY_SECRET" --project="$PROJECT_ID" --out-file="$SHM_KEYS/keys.tgz"
tar -tzf "$SHM_KEYS/keys.tgz" | grep -q 'releasekey\.x509\.pem'
shred -u "$SHM_KEYS/keys.tgz"
echo "Pre-flight GCS and Secret Manager checks passed as builder (HOME=$HOME)"

curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo -o "$BUILD_ROOT/bin/repo"
chmod +x "$BUILD_ROOT/bin/repo"

git config --global user.name "MindOne Community Builder"
git config --global user.email "builder@nonbiri.dev"
git config --global color.ui false
git lfs install --skip-repo

if [ "$USE_CCACHE" = "1" ]; then
  export USE_CCACHE=1
  export CCACHE_EXEC=/usr/bin/ccache
  export CCACHE_DIR="$BUILD_ROOT/ccache"
  export CCACHE_COMPRESS=1
  if gcloud storage ls "gs://${ASSETS_BUCKET}/ccache/los24-mindone.tar.zst" >/dev/null 2>&1; then
    gcloud storage cp "gs://${ASSETS_BUCKET}/ccache/los24-mindone.tar.zst" "$BUILD_ROOT/ccache.tar.zst"
    tar --zstd -xf "$BUILD_ROOT/ccache.tar.zst" -C "$BUILD_ROOT/ccache"
    rm -f "$BUILD_ROOT/ccache.tar.zst"
  fi
  ccache -M 40G
fi

cd "$BUILD_ROOT/los"
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0 --git-lfs --depth=1 </dev/null

mkdir -p .repo/local_manifests
cat >.repo/local_manifests/mindone.xml <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<manifest>
  <remote name="mindone-gh" fetch="https://github.com/" />
  <project name="iasnezhkov/android_device_ikko_mindone" path="device/ikko/mindone" remote="mindone-gh" revision="${DEVICE_BRANCH}" />
  <project name="LineageOS/android_hardware_mediatek" path="hardware/mediatek" remote="github" revision="lineage-24.0" />
  <project name="LineageOS/android_device_mediatek_sepolicy_vndr" path="device/mediatek/sepolicy_vndr" remote="github" revision="lineage-24.0" />
</manifest>
EOF

repo_sync_with_retry() {
  local jobs="$1"
  local attempt=1
  local max_attempts=5
  while true; do
    if repo sync -c -j"$jobs" --force-sync --no-clone-bundle --no-tags </dev/null; then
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

repo_sync_with_retry 8

if [ -n "$DEVICE_SHA" ] && [ "$(git -C device/ikko/mindone rev-parse HEAD)" != "$DEVICE_SHA" ]; then
  git -C device/ikko/mindone fetch --depth=1 mindone-gh "$DEVICE_SHA"
  git -C device/ikko/mindone checkout --detach "$DEVICE_SHA"
fi
RESOLVED_DEVICE_SHA="$(git -C device/ikko/mindone rev-parse HEAD)"
echo "Device tree commit: ${RESOLVED_DEVICE_SHA}"

mkdir -p vendor/ikko/mindone
gcloud storage cp "gs://${ASSETS_BUCKET}/${VENDOR_TARBALL}" "$BUILD_ROOT/vendor.tar.zst"
tar --zstd -xf "$BUILD_ROOT/vendor.tar.zst" -C vendor/ikko/mindone
rm -f "$BUILD_ROOT/vendor.tar.zst"
if [ -f vendor/ikko/mindone/proprietary-firmware.txt ] || [ -d vendor/ikko/mindone/radio ]; then
  echo "FATAL: vendor tarball contains forbidden firmware definitions or radio images" >&2
  exit 1
fi
if grep -qE 'add-radio-file|\b(dpm|gz|lk|mcupm|md1img|pi_img|scp|spmfw|sspm|tee)\b' \
  vendor/ikko/mindone/Android.mk vendor/ikko/mindone/BoardConfigVendor.mk 2>/dev/null; then
  echo "FATAL: vendor makefiles reference forbidden stock firmware partitions" >&2
  exit 1
fi

tar --zstd -xf "$BUILD_ROOT/tools.tar.zst" -C "$BUILD_ROOT/tools"
rm -f "$BUILD_ROOT/tools.tar.zst"
if [ -d "$BUILD_ROOT/tools/lineage-extra" ]; then
  mkdir -p vendor/extra
  cp -a "$BUILD_ROOT/tools/lineage-extra/." vendor/extra/
fi

if [ -x device/ikko/mindone/apply-patches.sh ]; then
  bash device/ikko/mindone/apply-patches.sh apply --root "$BUILD_ROOT/los"
  bash device/ikko/mindone/apply-patches.sh check --root "$BUILD_ROOT/los"
fi

RESOLVED_KERNEL_SHA=""
if [ "$BUILD_KERNEL" = "1" ]; then
  mkdir -p "$BUILD_ROOT/kleaf"
  cd "$BUILD_ROOT/kleaf"
  repo init -u "$KERNEL_MANIFEST_REPO" -b "$KERNEL_MANIFEST_BRANCH" --depth=1 </dev/null
  repo_sync_with_retry 8
  bash ./build_mindone.sh
  if [ -d "$BUILD_ROOT/kleaf/common/.git" ]; then
    RESOLVED_KERNEL_SHA="$(git -C "$BUILD_ROOT/kleaf/common" rev-parse HEAD)"
  fi
  mkdir -p "$BUILD_ROOT/los/device/ikko/mindone-kernels/6.18"
  cp -Lf "$BUILD_ROOT/kleaf/out/mindone/dist/"* "$BUILD_ROOT/los/device/ikko/mindone-kernels/6.18/"
  cp -f "$BUILD_ROOT/tools/kernel-load-lists/"*.modules.load* "$BUILD_ROOT/los/device/ikko/mindone-kernels/6.18/"
  cd "$BUILD_ROOT/los"
elif gcloud storage ls "gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL}" >/dev/null 2>&1; then
  KERNEL_DL="$BUILD_ROOT/$(basename "$KERNEL_PREBUILT_TARBALL")"
  KERNEL_STAGE="$BUILD_ROOT/kernel-stage"
  rm -rf "$KERNEL_STAGE" device/ikko/mindone/kernel
  mkdir -p "$KERNEL_STAGE" device/ikko/mindone/kernel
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
    *.tar.zst|*.tzst) tar --zstd -xf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
    *.tar.gz|*.tgz) tar -xzf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
    *) tar -xf "$KERNEL_DL" -C "$KERNEL_STAGE" ;;
  esac
  rm -f "$KERNEL_DL"
  if [ -f "$KERNEL_STAGE/Image.gz" ]; then
    cp -a "$KERNEL_STAGE/." device/ikko/mindone/kernel/
  else
    SUB_KIT="$(find "$KERNEL_STAGE" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
    [ -n "$SUB_KIT" ] && [ -f "$SUB_KIT/Image.gz" ] || { echo "FATAL: Image.gz not found in kernel archive" >&2; exit 1; }
    cp -a "$SUB_KIT/." device/ikko/mindone/kernel/
  fi
  rm -rf "$KERNEL_STAGE"
  if [ ! -f device/ikko/mindone/kernel/modules.load.system ] && [ -f device/ikko/mindone/kernel/system_dlkm.modules.load ]; then
    cp -f device/ikko/mindone/kernel/system_dlkm.modules.load device/ikko/mindone/kernel/modules.load.system
  fi
  if [ -f device/ikko/mindone/kernel/vendor_dlkm.modules.load ]; then
    cp -f device/ikko/mindone/kernel/vendor_dlkm.modules.load device/ikko/mindone/kernel/modules.load
  fi
  if [ -f device/ikko/mindone/kernel/build-manifest.json ]; then
    RESOLVED_KERNEL_SHA="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("source_commit",""))' device/ikko/mindone/kernel/build-manifest.json 2>/dev/null || true)"
  fi
  for req in Image.gz dtb/mindone.dtb dtbo.img modules.load modules.load.ramdisk modules.load.recovery modules.load.system; do
    if [ ! -f "device/ikko/mindone/kernel/${req}" ]; then
      echo "FATAL: missing prebuilt kernel input device/ikko/mindone/kernel/${req}" >&2
      exit 1
    fi
  done
else
  echo "FATAL: BUILD_KERNEL=0 and gs://${ASSETS_BUCKET}/${KERNEL_PREBUILT_TARBALL} not found" >&2
  exit 1
fi

export BUILD_USERNAME="lineage"
export BUILD_HOSTNAME="nonbiri"
export MINDONE_COMMUNITY_BUILD="true"
export MINDONE_PERSONAL_BUILD="false"
export MINDONE_UPDATER_URI="$UPDATER_URI"
export SKIP_KERNEL_BUILD="1"
unset WITH_ADB_INSECURE

set +u
source build/envsetup.sh
source vendor/lineage/vars/aosp_target_release
export LINEAGE_BUILD="mindone"
lunch "lineage_mindone-${aosp_target_release}-${BUILD_VARIANT}"
set -u

mka -j"$(nproc)" target-files-package otatools signapk

if [ "$USE_CCACHE" = "1" ]; then
  if tar --zstd -cf - -C "$BUILD_ROOT/ccache" . | gcloud storage cp - "gs://${ASSETS_BUCKET}/ccache/los24-mindone.tar.zst"; then
    touch "$BUILD_ROOT/.ccache_saved"
  fi
fi

export PATH="$PWD/prebuilts/jdk/jdk21/linux-x86/bin:$PWD/out/host/linux-x86/bin:$PATH"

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
SIGNED_OTA="$BUILD_ROOT/out-release/lineage-24.0-$(date -u +%Y%m%d)-UNOFFICIAL-mindone.zip"

out/host/linux-x86/bin/sign_target_files_apks -o -d "$SHM_KEYS" "$UNSIGNED_TF" "$SIGNED_TF"

if [ -f "$BUILD_ROOT/tools/tf-service-check.py" ]; then
  python3 "$BUILD_ROOT/tools/tf-service-check.py" "$SIGNED_TF"
fi
if [ -f "$BUILD_ROOT/tools/tf-elf-class-check.py" ]; then
  python3 "$BUILD_ROOT/tools/tf-elf-class-check.py" "$SIGNED_TF"
fi
if [ -f "$BUILD_ROOT/tools/tf-needed-check.py" ]; then
  python3 "$BUILD_ROOT/tools/tf-needed-check.py" "$SIGNED_TF"
fi
if [ -f "$BUILD_ROOT/tools/tf-community-check.py" ]; then
  python3 "$BUILD_ROOT/tools/tf-community-check.py" "$SIGNED_TF" --updater-uri "$UPDATER_URI"
fi

out/host/linux-x86/bin/add_img_to_target_files -a --path out/host/linux-x86 "$SIGNED_TF"
if [ -f "$BUILD_ROOT/tools/tf-community-check.py" ]; then
  python3 "$BUILD_ROOT/tools/tf-community-check.py" "$SIGNED_TF" --updater-uri "$UPDATER_URI"
fi
out/host/linux-x86/bin/check_target_files_vintf --path out/host/linux-x86 "$SIGNED_TF"

out/host/linux-x86/bin/ota_from_target_files \
  --path out/host/linux-x86 \
  -k "$SHM_KEYS/releasekey" \
  "$SIGNED_TF" "$SIGNED_OTA"

COPY_PARTS_ZIP=""
if [ -f "$BUILD_ROOT/tools/copy-partitions-gen.py" ]; then
  COPY_PARTS_UNSIGNED="$BUILD_ROOT/out-release/copy-partitions-mindone-unsigned.zip"
  COPY_PARTS_ZIP="$BUILD_ROOT/out-release/copy-partitions-mindone.zip"
  python3 "$BUILD_ROOT/tools/copy-partitions-gen.py" "$COPY_PARTS_UNSIGNED"
  java -Djava.library.path="$PWD/out/host/linux-x86/lib64" \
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
    --release-tag "$RELEASE_TAG"
    --updater-uri "$UPDATER_URI"
    --package-base-url "$PACKAGE_BASE_URL"
    --out-dir "$BUNDLE_DIR"
  )
  [ -n "$RESOLVED_DEVICE_SHA" ] && PREP_ARGS+=(--device-sha "$RESOLVED_DEVICE_SHA")
  [ -n "$RESOLVED_KERNEL_SHA" ] && PREP_ARGS+=(--kernel-sha "$RESOLVED_KERNEL_SHA")
  [ -f device/ikko/mindone/updater/lineageos.json ] && PREP_ARGS+=(--existing-feed device/ikko/mindone/updater/lineageos.json)
  [ -n "$COPY_PARTS_ZIP" ] && PREP_ARGS+=(--copy-partitions "$COPY_PARTS_ZIP")
  [ -f "$BUILD_ROOT/tools/mindone-install.py" ] && PREP_ARGS+=(--installer "$BUILD_ROOT/tools/mindone-install.py")
  python3 "$BUILD_ROOT/tools/gitlab-release-prep.py" "${PREP_ARGS[@]}"
else
  cp -f "$SIGNED_OTA" "$BUNDLE_DIR/"
  (cd "$BUNDLE_DIR" && sha256sum * > SHA256SUMS)
fi

(cd "$BUNDLE_DIR" && sha256sum -c SHA256SUMS)
gcloud storage cp -r "$BUNDLE_DIR/"* "gs://${ASSETS_BUCKET}/releases/${RELEASE_TAG}/"

echo "SUCCESS: release uploaded to gs://${ASSETS_BUCKET}/releases/${RELEASE_TAG}/"
