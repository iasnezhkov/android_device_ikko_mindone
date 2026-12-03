<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

<div align="center">

# iKKO MindOne

### Unofficial LineageOS 24 device tree: an independent research project

**Android 17 · MT6789 / MT8781 (Helio G99) · arm64 only · 96 Hz display**

</div>

---

> An independent, unofficial LineageOS source release.
> Read [Features](#-features) and keep a tested recovery route before installing.

## 🧬 Why this one is unusual

The device shipped with a Linux 5.10 vendor kernel. The companion kernel project ports
its device support to Google's **android17-6.18-2026-09_r15 GKI prebuilt** (**Linux 6.18.32**,
CI **16990439**, `6.18.32-android17-5-g3bdb5dacc0fd-ab16990439-4k`).
The core kernel is Google's prebuilt; device drivers are loadable vendor modules built
through Kleaf, with device DTB/DTBO outputs. Device code is not added to the GKI core.

This product builds **LineageOS 24 / Android 17**, uses **FCM 202604**, and inherits
`core_64_bit_only.mk`. It does not provide a 32-bit application runtime. Android HAL
interfaces use AIDL, including frontends over legacy backends where necessary.
Vendor-specific HIDL interfaces and proprietary backend libraries still remain. IMS
extraction also handles removed Android 17 APIs without a framework exception for IMS.

| Component maintained here | Implementation |
|---|---|
| Audio | AIDL primary service over the local AFE/tinyalsa backend (dual-speaker stereo, 180 Hz HPF, modem voice and BT SCO routing, sound-trigger) plus dedicated bit-perfect USB-C audio (`AUDIO_OUTPUT_FLAG_BIT_PERFECT`) for USB DACs / Snap-In Case |
| Sensors | AIDL service using `hf_manager` and device calibration |
| GNSS | AIDL frontend over the legacy receiver backend, with session-controlled receiver power |
| Camera provider | AIDL frontend over the proprietary HIDL camera backend; proprietary imaging libraries remain required |
| Video | In-tree `codec2/`, derived from the open V4L2 Codec2 implementation, with MediaTek format and buffer handling |
| Vibrator | Native AIDL service driving the AW862xx LRA directly with prebaked effects and amplitude control |
| LiveDisplay | Local service using the display CCORR controls |
| Secure element | Radio-backed AIDL service |
| Tethering offload | AIDL service with a native MDDP connection-mode backend |
| Gatekeeper / fingerprint | AIDL bridges to legacy implementations |
| Modem / Wi-Fi helpers | Rust `gsm0710muxd`, modem status and Wi-Fi-calling components, private gen4m commands; the open RIL lives beside the selected donor radio stack |
| MediaTek power interface | Local `vendor.mediatek.hardware.mtkpower@1.2` service for the vendor clients, with event-driven backend notifications instead of periodic polling |
| Battery gauge | Rust `mindone_gauged` shadow service reading status-carrying fuel-gauge samples beside the stock GM30 gauge, without replacing it |

The local services do not remove the need for proprietary radio, graphics, imaging,
receiver and firmware components. Only extraction lists, source and fixups belong here.

## Installing

Prebuilt Community releases (starting with `lineage-24.0-20261203`) can be installed from
Stock Android 15 (with optional MindTheGapps 17) directly in Chrome via the browser WebUSB
installer (works on macOS, Linux, and Windows) or via CLI:

- **Browser WebUSB installer:** [nonbiri.dev/mindone/install](https://nonbiri.dev/mindone/install) (local SHA-256 verification, 6-partition allowlist, interactive bootloader unlock and sideload guide)
- **GitHub Releases (downloads & SLSA provenance):** [github.com/iasnezhkov/android_device_ikko_mindone/releases](https://github.com/iasnezhkov/android_device_ikko_mindone/releases)
- **OTA updates (Cloudflare R2 streaming HTTP 206):** built-in LineageOS Updater reads `https://mindone.nonbiri.dev/updater/lineageos.json` and streams from `https://dl.nonbiri.dev/releases/<tag>/`
- [First-time installation from Stock Android 15 + GApps](docs/FLASHING.md#first-time-installation-from-stock-android-15-community-rc--gapps)
- [Known issues](docs/FLASHING.md#known-issues)
- [Return to Stock Android 15](docs/FLASHING.md#return-to-stock-android-15)
- [Builds, signing and release flow](docs/RELEASES.md)
- [Problem report template](.github/ISSUE_TEMPLATE/problem.md)

## 🏗️ Transparent builds and release flow

Community ROM releases are built on ephemeral **Google Compute Engine** Ubuntu 24.04 Spot VMs
(`us-central1`), driven by the public GitHub Actions workflow
[`.github/workflows/gcp-los24-build.yml`](.github/workflows/gcp-los24-build.yml) and builder
script [`ci/gcp/build-vm-runner.sh`](ci/gcp/build-vm-runner.sh). The companion 6.18 kernel
releases are built on GitHub-hosted `ubuntu-24.04` runners in `android_kernel_ikko_mindone`
against Google's pinned r15 GKI prebuilt (**Linux 6.18.32**, `CI 16990439`).

- **Audit the exact pipeline:** Every step from `repo sync` through signing and target-files
  gates lives in this repository. Each builder VM checks out the exact triggering Git SHA and
  self-deletes on exit (4-hour hard TTL).
- **Isolated signing keys:** Community release keys stay in GCP Secret Manager, unpack only
  into `/dev/shm` (`tmpfs`), and are shredded before VM shutdown. GitHub Actions uses OIDC
  Workload Identity Federation locked to `lineage-24.0` (no static JSON keys; PRs and forks
  cannot access GCP).
- **Verifiable outputs & R2 OTA mirroring:** Every release carries `SHA256SUMS`,
  `release-manifest.json` (13 ROM partitions, zero stock firmware), CMS whole-file signatures,
  and SLSA build provenance (`gh attestation verify <asset> --repo iasnezhkov/android_device_ikko_mindone`).
  Verified bundles are mirrored to Cloudflare R2 (`dl.nonbiri.dev`) with `HTTP/2 206` byte-range
  verification and retention pruning via [`ci/r2-release.py`](ci/r2-release.py) and
  [`.github/workflows/r2-maintenance.yml`](.github/workflows/r2-maintenance.yml).
- **Hardware gate before publication:** Changes accumulate in the rolling draft queue
  (`.github/workflows/release-queue.yml`). Candidate builds land as Draft Releases, pass
  testing on a physical MindOne first, and trigger `.github/workflows/release-verify.yml`
  automatically once published. See [docs/RELEASES.md](docs/RELEASES.md).

## 🚀 Build

Use a Linux x86_64 host with the LineageOS build prerequisites and sufficient disk space
for a complete Android checkout and outputs. Start with the `lineage-24.0` source branch:

```sh
mkdir lineage
cd lineage
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0
git clone https://github.com/iasnezhkov/android_device_ikko_mindone.git -b lineage-24.0 device/ikko/mindone
mkdir -p .repo/local_manifests
cp device/ikko/mindone/docs/local_manifest.xml .repo/local_manifests/mindone.xml
repo sync -c -j8
```

### Obtain proprietary inputs

Extract MindOne files from your own device or firmware backup using
`extract-files.py` in a synced LineageOS checkout. Current extraction also requires
three donor sources; extracting only factory MindOne files is insufficient.

| Donor | Required groups | Obtain locally |
|---|---|---|
| Samsung Galaxy A07 SM-A075F | `graphics,radio,video,drm,connsys` | `A075FXXU7DZJ5` (`samsung/a07xx/a07:17/CP2A.260605.016/A075FXXU7DZJ5:user/release-keys`, vendor SPL `2026-10-05`) |
| Lenovo TB351FU | `video` | `TB351FU_ROW_OPEN_USER_M15125.2_A16_ZUI_17.5.10.199_ST_260713` (Android 16 / ZUI 17.5, verified against SHA-1 pins in `proprietary-files-donor-lenovo-tb351fu-video.txt`) |
| Infinix X6853 | `ims` | `X6853-16.3.0.145SP06(OP005PF001AZ)` (`rama-firmware-dumps/infinix/Infinix-X6853`, commit `1eeb7da5f40c6ec2276c8d4495b8c59c9f1de559`) |

Obtain firmware from a source you are entitled to use. Unpack sparse/super images and
filesystems into roots containing paths such as `vendor/bin/...` and `system_ext/lib64/...`.
The extraction lists pin file hashes; a matching model name alone is insufficient.
Keep those files outside Git. Donor bootloaders and complete donor partitions are not
installation inputs for this phone.

Set the donor roots to those unpacked directories, then extract the MindOne files (add
`MINDONE_COMMUNITY_BUILD=true` for a firmware-free community build without stock radio/TEE
partitions; see [docs/BLOBS.md](docs/BLOBS.md)):

```sh
export MINDONE_COMMUNITY_BUILD=true
export MINDONE_DONOR_A075F_ROOT="$A075F_ROOT"
export MINDONE_DONOR_LENOVO_TB351FU_ROOT="$TB351FU_ROOT"
export MINDONE_DONOR_X6853_ROOT="$X6853_ROOT"
(cd device/ikko/mindone && ./extract-files.py "$STOCK_MINDONE_ROOT")
```

`A075F_ROOT`, `TB351FU_ROOT` and `X6853_ROOT` are local directories you supply.
Extraction verifies donor hashes and rejects conflicting destinations. When roots are
omitted, the extractor can also obtain the selected files from an already matching
source; a factory MindOne source does not contain the required donor set.
[Proprietary-file documentation](docs/BLOBS.md) describes the donor connsys cohorts
and extraction pins. Do not substitute arbitrary firmware.

### Stage the kernel set and build

Build device modules and DTB/DTBO in the companion kernel repository on
`android17-6.18`, following the build guide in that repository's documentation.
Use the r15 core image, its exact GKI modules and metadata, and the device modules built
against that base as one reviewed set. Do not mix outputs from different candidates.

Populate the ignored `kernel/` build inputs before building the ROM:

```text
kernel/Image.gz
kernel/dtb/mindone.dtb
kernel/dtbo.img
kernel/modules/*.ko
kernel/modules.load.ramdisk
kernel/modules.load.recovery
kernel/modules.load
kernel/modules.load.system
kernel/system_dlkm/flatten/lib/modules/*.ko
```

This device stages **21** first-stage modules in `kernel/modules.load.ramdisk`, **189**
vendor-DLKM modules in `kernel/modules.load` (a disjoint combined set of **210** source-built
vendor modules), **107** in `kernel/modules.load.recovery`, and **24** Google-signed GKI modules
in `kernel/modules.load.system` (`libarc4.ko` is staged in `system_dlkm`, total 234 loaded
modules). The unused `subaf`, `sub2af`, `main2af`, `main3af`, `spi_mt65xx`, `clk_bringup`,
`clk_disable_unused`, and `mindone_ufs_screen` modules are absent; `mainaf` and `ois_mindone`
remain. Counts exclude blank/comment lines and describe requested loading.

The load lists select the actual staged modules. Keep exactly one `.dtb` in `kernel/dtb/`;
concatenating multiple device trees can prevent boot. Preserve the paired DTBO and the
GKI `system_dlkm` modules, including the selected USB-network and PPP modules.

Apply and check the ordered framework/platform patches after syncing:

```sh
bash device/ikko/mindone/apply-patches.sh apply
bash device/ikko/mindone/apply-patches.sh check
source build/envsetup.sh
breakfast mindone
mka bacon
```

The patch helper requires Bash 4+, Python 3 and Git. The default media service is the
in-tree Codec2 implementation; the former external Codec2 patch series is no longer
its source. The resulting unofficial package must be signed with keys trusted by the
installed system before it can be installed as an update.

## 📊 Features

| Area | Implementation |
|---|---|
| Audio | AIDL primary service over the AFE/tinyalsa backend with **dual-speaker stereo** (bottom speaker + top earpiece via `DACL -> RCV Mux`, 180 Hz HPF, -1 dB limiter), cellular earpiece/speakerphone, headset mic, and modem Bluetooth HFP/SCO routing; plus dedicated **bit-perfect USB-C audio** (`AUDIO_OUTPUT_FLAG_BIT_PERFECT` + direct-ALSA `StreamUsb`) for USB DACs and the iKKO Snap-In Case (`CS43198`) |
| Video | In-tree V4L2 Codec2 with AVC/HEVC encoding (up to 2K / 60 fps) and AVC, HEVC, VP8, VP9, MPEG-4 and H.263 decoding |
| Camera | AIDL frontend over the stock camera backend, default sensor pixel mode and separate stock MDP/gralloc libraries beside donor graphics; recordable RGBA8888 EGL configs for CameraX video processing; camera IDs 0 and 1 share the flip IMX766 with its DW9800W soft-landing autofocus actuator and 0x5A30 hardware OIS (`ois_mindone`), serialized through a single-thread provider callback queue; `camcolor` ISP/DNG calibration (`persist.vendor.camera.color.enable=true`), gyro shim (`persist.vendor.camera.gyro_shim=true`), and true 50 MP default capture (`persist.vendor.camera.maxres=2`) are enabled by default, while 60 fps (`hfps60`) and flip exclusivity stay off by default |
| GNSS | AIDL extensions and session-controlled receiver power |
| Display | Notch-free 1080×1240, true 96 Hz default and VFP-only 60 Hz idle mode, hardware `HWVSYNC_ON`, SurfaceFlinger idle/touch timers, LiveDisplay calibration and Night Light integration; refresh rate capped to 60 Hz from thermal status SEVERE |
| Radio / IMS / secure element | Selected donor AIDL radio, 64-bit IMS (**4G VoLTE and VoWiFi**, live-verified on SoftBank Japan), Wi-Fi-calling helper and radio-backed AIDL secure-element service; radio powers off after 30 s without a subscription, never during calls or emergency modes |
| Wi-Fi | Upstream open-source `libwifi-hal-mediatek`, MediaTek gen4m private supplicant commands, and `wens`-signed Linux `wireless-regdb` 2026.09.03 in `/vendor/firmware` with cfg80211 keyring verification |
| Tethering offload | AIDL service with native MDDP connection-mode support; USB tethering uses NCM |
| USB-C and charging control | Type-C and USB PD through the kernel's TCPM, whose power supply the health HAL reads like the other chargers; LineageOS Health service with charging-control toggle and bypass through the charger's charge-disable control |
| Memory, scheduling & storage | zram managed by `mmd` (50 % of RAM, LZ4 with zstd recompression), MGLRU (`min_ttl_ms=1000`), 64 KiB mTHP, post-boot EAS `uclamp` / `cpu.shares` and `schedutil` rate limits, F2FS `gc_merge`/`checkpoint_merge`/`age_extent_cache`, and Virtual A/B `io_uring` |
| Sound trigger | Backend over the kernel voice-wakeup interface |
| Vibrator | In-tree AIDL service for the AW862xx haptics driver |
| Own radio HAL crates | Rust AT transport, registration/signal/SIM state, network/modem handlers, shared core and event-driven reactor beside the selected donor radio stack |

## 🔬 The interesting parts

The tree contains AIDL integration for legacy MediaTek backends, a primary audio
implementation, an event-driven sensor service, a GNSS frontend and the camera provider
frontend. `codec2/` maintains the V4L2 media implementation in-tree, including MediaTek
block-format conversion and Surface/YUV encoder handling. Its upstream notices remain
part of the source distribution.

LiveDisplay waits for boot completion before opening DRM and replays retained colour
on authenticated display events. Native
MDDP support supplies the tethering-offload backend. Gatekeeper and fingerprint bridges
keep legacy services reachable through the selected AIDL interfaces.

## ⚡ Device requirements

Use an unlocked bootloader and preserve a verified stock firmware/partition-table backup
and a signed known-good restore package before the initial installation. As on official
LineageOS and other unlocked custom ROMs, NFC hardware works, but **Google Wallet
tap-to-pay** and apps requiring strict Play Integrity (`MEETS_DEVICE_INTEGRITY` /
`MEETS_STRONG_INTEGRITY`) will not pass on an unlocked bootloader; this ROM does not ship
Play Integrity spoofing.

Deliver the paired `boot`, `vendor_boot`, `vendor_dlkm`, `system_dlkm` and DTBO
inside a full signed ROM. Sign the complete target-files archive and generate the full OTA without `--partial`, using the Android releasetools in [docs/FLASHING.md](docs/FLASHING.md#signing). The signing
certificate must match the installed trust store. Install the signed package using
**Settings → System → System updates → Local update** or the documented
`update_engine_client` path, and reboot only after successful installation.

Virtual A/B updates use snapshots over shared logical-partition extents. Keep the
kernel, DTB/DTBO, GKI modules, vendor modules, userspace and AVB descriptors paired.
Published Community RC builds ship 13 ROM partitions only and omit the
ten stock firmware images; first-time installation from stock copies the device's own
firmware across slots via `copy-partitions-mindone.zip`. Full self-built packages
can also carry the ten stock firmware images listed in
`proprietary-firmware.txt` (optionally pinned via `MINDONE_FIRMWARE_SET`); the two TEE
partitions have different sizes (5 MiB `tee_a`, 6 MiB `tee_b`), so a TEE image must fit
the smaller one. A partial-OTA partition list cannot carry a set that also changes DTBO
or `system_dlkm`.

Before snapshot merge, a failed trial may return to the retained successful slot.
After merge, restore an earlier build by installing a compatible signed known-good
package; merely switching slots is not a rollback. For initial installation or recovery
when OTA is unavailable, use a complete matched image set and the Linux-host fastboot
fallback in [docs/FLASHING.md](docs/FLASHING.md). Check current partition geometry,
AVB coverage and exact readback lengths before writing; never overwrite a mounted
`super` from the running system.

## 📚 Documentation

- [Flashing, signing and restore constraints](docs/FLASHING.md)
- [Builds, signing and release flow](docs/RELEASES.md)
- [Proprietary files and matching Wi-Fi firmware](docs/BLOBS.md)
- [Component background](docs/OWN-COMPONENTS.md)
- [Contributing](CONTRIBUTING.md)

## 🧩 What else you need

The companion kernel repository is
[`android_kernel_ikko_mindone`](https://github.com/iasnezhkov/android_kernel_ikko_mindone)
(branch `android17-6.18`). It supplies the device DTB/DTBO and loadable drivers over Google's
r15 GKI core. Firmware, proprietary userspace, and kernel build products must be obtained or
built separately; none belong in this Git tree.

## 🔎 Useful beyond this phone

The AFE audio backend, `hf_manager` sensors, AIDL frontends for legacy services,
MediaTek V4L2 Codec2 handling and gen4m private commands can inform other MT6789/MT8781
ports. Partition geometry, panel setup, calibration and donor compatibility remain
board-specific and must be measured again.

---

See [LICENSE](LICENSE) and individual file notices. Imported code retains its own
license, including the BSD notices in [codec2/NOTICE](codec2/NOTICE).
