<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

<div align="center">

# iKKO MindOne · Android 17

**Unofficial Android 17 (LineageOS 24 &amp; crDroid 13.2) device tree for the iKKO MindOne on Linux 6.18 GKI.**

<p>
  <a href="https://github.com/iasnezhkov/android_device_ikko_mindone/releases"><img alt="Latest Release" src="https://img.shields.io/github/v/release/iasnezhkov/android_device_ikko_mindone?style=flat-square&label=release&color=2d4a6b&labelColor=18181b"></a>
  <img alt="Android" src="https://img.shields.io/badge/Android-17%20(64--bit%20only)-27272a?style=flat-square&labelColor=18181b">
  <img alt="SoC" src="https://img.shields.io/badge/SoC-MT6789%20%2F%20Helio%20G99-27272a?style=flat-square&labelColor=18181b">
  <img alt="Kernel" src="https://img.shields.io/badge/kernel-Linux%206.18%20GKI-27272a?style=flat-square&labelColor=18181b">
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/license-Apache--2.0-27272a?style=flat-square&labelColor=18181b"></a>
</p>

<p>
  <a href="https://nonbiri.dev/mindone/install">WebUSB Installer</a>
  &nbsp;&middot;&nbsp;
  <a href="https://github.com/iasnezhkov/android_device_ikko_mindone/releases">Releases</a>
  &nbsp;&middot;&nbsp;
  <a href="docs/FLASHING.md">Flashing Guide</a>
  &nbsp;&middot;&nbsp;
  <a href="docs/RELEASES.md">Builds &amp; Provenance</a>
  &nbsp;&middot;&nbsp;
  <a href="docs/BLOBS.md">Blobs &amp; Donors</a>
  &nbsp;&middot;&nbsp;
  <a href="https://github.com/iasnezhkov/android_kernel_ikko_mindone">Kernel 6.18</a>
</p>

</div>

> [!IMPORTANT]
> Unofficial LineageOS 24 and crDroid 13.2 source release built without vendor support.
> Read [Features](#features) and [Device requirements](#device-requirements), and keep a verified
> stock backup and tested recovery route before installing.

## Overview

The MindOne shipped with a Linux 5.10 vendor kernel. The
[kernel repository](https://github.com/iasnezhkov/android_kernel_ikko_mindone) builds its device
support on Google's **`android17-6.18-2026-12_r1` GKI prebuilt** (**Linux 6.18.39**, CI `17093686`,
`6.18.39-android17-6-g17b650a4e41b-ab17093686-4k`). The core kernel is Google's binary; all board
drivers are loadable vendor modules built via Kleaf with paired DTB/DTBO outputs.

This tree targets **Android 17 (LineageOS 24 and crDroid 13.2)**, uses **FCM 202604**, and inherits
`core_64_bit_only.mk` (no 32-bit app runtime). Local HAL services implement Android AIDL interfaces,
bridging legacy proprietary backends where needed. Proprietary radio, graphics, imaging, receiver,
and firmware binaries are never committed to Git; only extraction lists, source, and fixups live
here.

## Installing

Prebuilt Community releases can be installed from Stock Android 15 (with optional MindTheGapps 17)
in Chrome via the browser WebUSB installer (macOS, Linux, Windows) or via CLI:

- **Browser WebUSB installer:** [nonbiri.dev/mindone/install](https://nonbiri.dev/mindone/install)
  (local SHA-256 verification, 6-partition allowlist, guided bootloader unlock and sideload).
- **GitHub Releases (downloads &amp; SLSA provenance):**
  [github.com/iasnezhkov/android_device_ikko_mindone/releases](https://github.com/iasnezhkov/android_device_ikko_mindone/releases).
- **OTA updates (Cloudflare R2 streaming `HTTP/2 206`):** built-in Updater tracks
  `https://mindone.nonbiri.dev/updater/lineageos.json` (LineageOS 24) or
  `https://mindone.nonbiri.dev/updater/crdroid.json` (crDroid 13.2) and streams from
  `https://dl.nonbiri.dev/releases/<tag>/`.
- **Guides:** [First-time install](docs/FLASHING.md#first-time-installation-from-stock-android-15-community-rc--gapps) · [Known issues](docs/FLASHING.md#known-issues) · [Return to Stock Android 15](docs/FLASHING.md#return-to-stock-android-15) · [Problem report template](.github/ISSUE_TEMPLATE/problem.md).

## Transparent builds and release flow

Community ROM releases are compiled on ephemeral **Google Compute Engine** Ubuntu 24.04 VMs
(`us-central1`), driven by [`.github/workflows/gcp-los24-build.yml`](.github/workflows/gcp-los24-build.yml)
and [`ci/gcp/build-vm-runner.sh`](ci/gcp/build-vm-runner.sh). Matching 6.18 kernel releases build
against Google's pinned `2026-12_r1` GKI prebuilt (`CI 17093686`).

- **Auditable pipeline:** Every step from `repo sync` through signing and `target-files` checks
  lives in this repository. Each VM checks out the triggering Git SHA and deletes itself on exit
  (4-hour TTL).
- **Isolated signing keys:** Release keys stay in GCP Secret Manager, unpack only into `/dev/shm`
  (`tmpfs`), and are shredded before shutdown. GitHub Actions authenticates via OIDC Workload
  Identity Federation locked to `lineage-24.0` (no static JSON keys; PRs and forks have no access).
- **Verifiable artifacts &amp; R2 OTA:** Every release includes `SHA256SUMS`, `release-manifest.json`
  (13 ROM partitions, zero stock firmware), CMS whole-file signatures, and SLSA build provenance
  (`gh attestation verify <asset> --repo iasnezhkov/android_device_ikko_mindone`). Published bundles
  mirror to Cloudflare R2 (`dl.nonbiri.dev`) with `HTTP/2 206` checks via [`ci/r2-release.py`](ci/r2-release.py).
- **Hardware gate:** Commits accumulate in the rolling draft queue
  (`.github/workflows/release-queue.yml`); candidate builds land as Draft Releases, pass physical
  MindOne testing first, and run `.github/workflows/release-verify.yml` on publish. See
  [docs/RELEASES.md](docs/RELEASES.md).

## Features

| Area | Implementation |
|---|---|
| **Audio** | AIDL primary service over AFE/tinyalsa with **dual-speaker stereo** (bottom speaker + top earpiece via `DACL -> RCV Mux`, 180 Hz HPF, -1 dB limiter), cellular voice, headset mic, and modem BT HFP/SCO; dedicated **bit-perfect USB-C audio** (`AUDIO_OUTPUT_FLAG_BIT_PERFECT` + direct-ALSA `StreamUsb`) for USB DACs and the Snap-In Case (`CS43198`). |
| **Video** | In-tree V4L2 Codec2 (`codec2/`) with AVC/HEVC encoding (up to 2K / 60 fps) and AVC, HEVC, VP8, VP9, MPEG-4, and H.263 decoding. |
| **Camera** | AIDL provider over the stock camera backend beside donor graphics; recordable RGBA8888 EGL configs for CameraX; single flip IMX766 shared across IDs 0 and 1 with DW9800W soft-landing AF and `0x5A30` hardware OIS (`ois_mindone`), `camcolor` ISP/DNG calibration, gyro shim, and true 50 MP default capture. |
| **Display** | Notch-free 1080x1240, 96 Hz default and VFP-only 60 Hz idle mode, hardware `HWVSYNC_ON`, tuned SurfaceFlinger/ADPF frame pacing, LiveDisplay CCORR calibration, Night Light, and thermal cap at SEVERE. |
| **Radio, IMS &amp; SE** | Selected donor AIDL radio, 64-bit IMS (**4G VoLTE and VoWiFi**, live-verified on SoftBank Japan), Rust `gsm0710muxd`, Wi-Fi-calling helper, and radio-backed AIDL secure element; radio powers off after 30 s with no active SIM subscription. |
| **Wi-Fi** | Upstream open-source `libwifi-hal-mediatek`, MediaTek gen4m private supplicant commands, and `wens`-signed Linux `wireless-regdb` 2026.09.03 verified by the kernel `cfg80211` keyring. |
| **Sensors, GNSS &amp; Haptics** | Native AIDL sensors over `hf_manager` with device calibration, AIDL GNSS frontend with session-controlled receiver power, and native AIDL AW862xx LRA vibrator service. |
| **USB-C, Power &amp; Gauge** | Kernel TCPM Type-C / USB PD power supply, LineageOS Health charging-control bypass, event-driven `mtkpower@1.2`, NCM USB tethering + native MDDP offload, and Rust `mindone_gauged` shadow telemetry beside GM30. |
| **Memory &amp; Storage** | `mmd`-managed zram (50% RAM, LZ4 + zstd recompression), MGLRU, 64 KiB mTHP, EAS `uclamp`/schedutil tuning, F2FS write barriers with `gc_merge`/`checkpoint_merge`/`age_extent_cache`, and Virtual A/B `io_uring`. |

## Device requirements

- **Unlocked bootloader &amp; Play Integrity:** Keep a verified stock partition-table/firmware backup
  and a signed known-good restore package before installing. NFC hardware works, but **Google Wallet
  tap-to-pay** and apps requiring `MEETS_DEVICE_INTEGRITY` / `MEETS_STRONG_INTEGRITY` do not pass on
  an unlocked bootloader; this ROM ships no Play Integrity spoofing.
- **Paired Virtual A/B updates:** Keep `boot`, `vendor_boot`, `vendor_dlkm`, `system_dlkm`, and DTBO
  paired inside a full signed OTA (without `--partial`). Published Community builds carry 13 ROM
  partitions and zero stock firmware; first-time installation copies the phone's own stock firmware
  across slots with `copy-partitions-mindone.zip`.
- **Rollback discipline:** Before snapshot merge, a failed boot can return to the previous slot.
  After merge, restore an earlier build by installing a signed known-good package rather than
  switching slots. Never write a mounted `super` partition from a running system.

<details>
<summary><strong>Build from source (repo sync, donor extraction, kernel staging, patches)</strong></summary>

Use a Linux `x86_64` host with LineageOS build prerequisites and sufficient disk space:

```sh
mkdir lineage
cd lineage
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0
git clone https://github.com/iasnezhkov/android_device_ikko_mindone.git -b lineage-24.0 device/ikko/mindone
mkdir -p .repo/local_manifests
cp device/ikko/mindone/docs/local_manifest.xml .repo/local_manifests/mindone.xml
repo sync -c -j8
```

### Proprietary inputs &amp; donor pins

Extract MindOne files from your own device or backup together with the three pinned donor firmware
trees (obtain firmware only from sources you are entitled to use; keep blobs outside Git):

| Donor | Required groups | Pinned build |
|---|---|---|
| Samsung Galaxy A07 `SM-A075F` | `graphics,radio,video,drm,connsys` | `A075FXXU7DZJ5` (`samsung/a07xx/a07:17/CP2A.260605.016/A075FXXU7DZJ5:user/release-keys`, SPL `2026-10-05`) |
| Lenovo `TB351FU` | `video` | `TB351FU_ROW_OPEN_USER_M15125.2_A16_ZUI_17.5.10.199_ST_260713` (Android 16 / ZUI 17.5, verified against SHA-1 pins in `proprietary-files-donor-lenovo-tb351fu-video.txt`) |
| Infinix `X6853` | `ims` | `X6853-16.3.0.145SP06(OP005PF001AZ)` (`rama-firmware-dumps/infinix/Infinix-X6853`, commit `1eeb7da5f40c6ec2276c8d4495b8c59c9f1de559`) |

```sh
export MINDONE_COMMUNITY_BUILD=true
export MINDONE_DONOR_A075F_ROOT="$A075F_ROOT"
export MINDONE_DONOR_LENOVO_TB351FU_ROOT="$TB351FU_ROOT"
export MINDONE_DONOR_X6853_ROOT="$X6853_ROOT"
(cd device/ikko/mindone && ./extract-files.py "$STOCK_MINDONE_ROOT")
```

See [docs/BLOBS.md](docs/BLOBS.md) for donor `connsys` cohorts and SHA-1/SHA-256 verification rules.
Full self-built packages can optionally include the ten stock firmware images in
`proprietary-firmware.txt` (`tee_a` is 5 MiB, `tee_b` is 6 MiB, so any TEE image must fit 5 MiB).

### Stage the kernel set and build

Build device modules and DTB/DTBO in
[`android_kernel_ikko_mindone`](https://github.com/iasnezhkov/android_kernel_ikko_mindone) on
`android17-6.18`, keeping the `r1` core image, GKI `system_dlkm`, and device modules from one
reviewed set:

```text
kernel/Image.gz
kernel/dtb/mindone.dtb
kernel/dtbo.img
kernel/modules/*.ko
kernel/modules.load.ramdisk       (21 first-stage vendor modules)
kernel/modules.load.recovery      (107 recovery modules)
kernel/modules.load               (189 vendor_dlkm modules; 210 combined source-built)
kernel/modules.load.system        (24 Google-signed GKI modules, incl. libarc4.ko)
kernel/system_dlkm/flatten/lib/modules/*.ko
```

Keep exactly one `.dtb` in `kernel/dtb/` (concatenating multiple DTBs can prevent boot). Apply and
verify the ordered platform patches, then build:

```sh
bash device/ikko/mindone/apply-patches.sh apply
bash device/ikko/mindone/apply-patches.sh check
source build/envsetup.sh
breakfast mindone
mka bacon
```

The resulting package must be signed with keys trusted by the installed system before OTA install.

</details>

## Documentation &amp; related repositories

| Resource | Purpose |
|---|---|
| [docs/FLASHING.md](docs/FLASHING.md) | First-time install, signing, Virtual A/B rules, fastboot recovery, return to stock |
| [docs/RELEASES.md](docs/RELEASES.md) | GCE build pipeline, OIDC signing, R2 OTA mirroring, hardware verification gate |
| [docs/BLOBS.md](docs/BLOBS.md) | Proprietary files, donor firmware pins, matching Wi-Fi firmware |
| [docs/OWN-COMPONENTS.md](docs/OWN-COMPONENTS.md) | Background on custom AIDL HALs, in-tree V4L2 Codec2, LiveDisplay, and Rust daemons |
| [android_kernel_ikko_mindone](https://github.com/iasnezhkov/android_kernel_ikko_mindone) | Linux 6.18 GKI kernel, board modules, and DTB/DTBO (`android17-6.18`) |
| [kumi](https://github.com/iasnezhkov/kumi) | Custom Rust `no_std` firmware and Android app for the iKKO Snap keyboard &amp; DAC case |
| [pockd](https://github.com/iasnezhkov/pockd) | Native Linux container daemon and terminal app for rooted Android |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Patch rules and submission checklist |

The AFE audio backend, `hf_manager` sensors, AIDL frontends, MediaTek V4L2 Codec2 handling, and
gen4m commands can inform other MT6789/MT8781 ports; partition geometry, panel calibration, and
donor compatibility remain board-specific.

---

See [LICENSE](LICENSE) and individual file notices. Imported code retains its own license, including
the BSD notices in [codec2/NOTICE](codec2/NOTICE).
