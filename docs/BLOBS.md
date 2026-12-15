<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Proprietary files

## How they get here

`proprietary-files.txt` lists stock iKKO MindOne inputs. The product also requires
pinned donor groups; a stock-only extraction is insufficient. No proprietary binaries
are distributed in this repository. Obtain the stock dump and donor firmware locally
from sources you are entitled to use, then unpack them into filesystem roots containing
paths such as `vendor/bin/...` and `system_ext/lib64/...`.

| Donor | Mandatory groups | Extraction lists |
|---|---|---|
| Samsung Galaxy A07 SM-A075F | `graphics`, `radio`, `video`, `drm`, `connsys` | `proprietary-files-donor-a075f-{graphics,radio,video,drm,connsys}.txt` |
| Lenovo TB351FU | `video` | `proprietary-files-donor-lenovo-tb351fu-video.txt` |
| Infinix X6853 | `ims` | `proprietary-files-donor-x6853-ims.txt` |

Each donor entry has a SHA-1 pin. Each list has a companion `.retire.txt` that identifies
stock entries replaced by that group; the Lenovo retirement list is currently empty.
All five Samsung Galaxy A07 `SM-A075F` groups (`graphics`, `radio`, `video`, `drm`, `connsys`)
originate from `samsung/a07xx/a07:17/CP2A.260605.016/A075FXXU7DZJ5:user/release-keys`
(vendor `BP2A.250605.031.A3/A075FXXU7DZJ5`, vendor security patch `2026-10-05`).
The Infinix `X6853` `ims` group originates from `X6853-16.3.0.145SP06(OP005PF001AZ)`
(`rama-firmware-dumps/infinix/Infinix-X6853`, commit `1eeb7da5f40c6ec2276c8d4495b8c59c9f1de559`).
The five Lenovo `TB351FU` `video` files originate from Android 16 / ZUI 17.5
(`TB351FU_ROW_OPEN_USER_M15125.2_A16_ZUI_17.5.10.199_ST_260713`) and are verified by
their pinned SHA-1 hashes.
A matching model name alone is insufficient.

Run extraction in a synced LineageOS checkout.

From a running MindOne already carrying the paired ROM, no donor environment variables are
required (`extract-files.py` selects all mandatory donor groups by default and verifies
every pinned donor file's SHA-1 hash against the device):

```sh
./extract-files.py --adb
```

For firmware-free community or `TheMuppets/proprietary_vendor_ikko_mindone` extraction
(no stock bootloader/modem `.img` files; users sync the inactive slot with
`copy-partitions-mindone.zip`), add `MINDONE_COMMUNITY_BUILD=true`:

```sh
MINDONE_COMMUNITY_BUILD=true ./extract-files.py --adb
```

For a fresh extraction from unpacked local stock and donor firmware dumps, set the three
donor root directories (the mandatory `MINDONE_DONOR_*_GROUPS` variables default
automatically):

```sh
export MINDONE_DONOR_A075F_ROOT="$A075F_ROOT"
export MINDONE_DONOR_LENOVO_TB351FU_ROOT="$TB351FU_ROOT"
export MINDONE_DONOR_X6853_ROOT="$X6853_ROOT"
./extract-files.py "$STOCK_ROOT"
```

`A075F_ROOT`, `TB351FU_ROOT`, `X6853_ROOT` and `STOCK_ROOT` are local directories you supply.
`extract-files.py` verifies SHA-1 pins, rejects conflicting destinations or changed mandatory
group selections, omits retired stock entries from `vendor/ikko/mindone/proprietary/` (so
replaced 32-bit stock binaries such as `v3avpud` and `volte_*` are never staged), and writes
the resulting files under `vendor/ikko/mindone/`; `setup-makefiles.py` generates their
makefiles.

LineageOS Charter hygiene verified across all staged vendor binaries: zero non-PIE
(`ET_EXEC`) ELF executables, zero Megvii/SenseTime blobs, and exact SHA-1 pinning across
all 135 donor entries (122 Samsung `SM-A075F` `A075FXXU7DZJ5`, 8 Infinix `X6853`
`X6853-16.3.0.145SP06(OP005PF001AZ)`, 5 Lenovo `TB351FU` video binaries).

This product inherits `core_64_bit_only.mk`: there is no 32-bit application runtime.
The pinned Infinix IMS group is required for this configuration. Donor bootloaders and
whole donor partitions are not installation inputs for the MindOne.

IMS extraction fixes removed Android 17 APIs and receiver export flags in the APK/jars;
no framework exception for the IMS package is required. Camera extraction fixes the IMX766
stream table, removes the fixed 300 ms sensor power-on sleep and names the IMX766 in the
lens list of the second sensor index, so camera 1 drives the same DW9800W actuator as
camera 0, using hash-checked fixups. The AIDL camera service loads the
HIDL backend in-process; there is no optional camera-proxy extraction path or instance rename.

The stock camera stack (the only one tuned for this IMX766 module) was built against the stock
`libdpframework`, `libaiselector` and `libgralloc_extra`, which the donor graphics group replaces
under the same names. Extraction therefore also ships those three stock libraries as
`libdpfw_cam`, `libaisel_cam` and `libgrextra_cam` and points the stock camera libraries at them;
the camera's gralloc helper comes from the donor so it can use the AIDL allocator. Every other
process keeps the donor graphics libraries. `libged` is no longer extracted from either side:
`libged/` builds it from source as open C against the GED ABI the stock and donor libraries
share, so every consumer links the same in-tree `libged.so` and the `libged_cam` copy is retired.

The Samsung graphics list installs its pinned `libtinyxml2.so` as
`libtinyxml2-mtk.so` and fixes its SONAME. `extract-files.py` rewrites the donor
`hwcomposer.mtk_common.so`, `libpqxmlflagparser.so`, `libpqxmlparser.so` and
`libsilkybrightnesscore.so` dependencies to that name; the stock `librt_extamp_intf.so`
fixup uses it too. This keeps these graphics/PQ users on the donor ABI.
The graphics entry pins both the original file SHA-1
`aaa4a64a000c3f3cf718becc81b56b9476c9a216` and post-fixup SHA-1
`9d3a778ffc34ffc9944a62ef27a4b3a60015d1c7`. The extractor requires a post-fixup
pin for each donor file modified by a fixup, in addition to its input SHA-1.

The Samsung `connsys` group replaces all eight MCU, BT and Wi-Fi firmware files for
soc2_2 revisions 1d and 1e. Each revision is taken as a complete cohort; mixing revisions
across MCU, BT and Wi-Fi binaries prevents connsys power-on. Keep the stock `WMT_SOC.cfg` and `BT_FW.cfg`
for the board antenna and TX-power configuration. The selected Samsung donor Wi-Fi RAM
firmware (`WIFI_RAM_CODE_soc2_2_1d_1.bin`, 722508 bytes, input SHA-1
`221fe26b93156569cccbd5a1f2e7e87e5c017bb1`, SHA-256
`b01ef53c5baeb56f5c60a910bb074a604b8cb10a16c0f4660b015b813e08e953`) receives a hash-checked
extraction fixup (`wifi_suspend_action_fixup.py`, post-fixup SHA-1
`1ff30989047ee185adbe5b547a6711e8cae2a233`, SHA-256
`46fe4da19d3c9d4bb7e237f6048f07fc0625ddafe037347f95b79db1db71ade0`) that drops unassociated
Action frames in `rxmProcessActionFrame` during suspend unless P2P/SoftAP/NAN is active.

## Firmware partitions (`MINDONE_FIRMWARE_SET` and community builds)

`proprietary-firmware.txt` lists 10 stock MediaTek bootloader, baseband, and co-processor
partitions (`dpm`, `gz`, `lk`, `mcupm`, `md1img`, `pi_img`, `scp`, `spmfw`, `sspm`, `tee`).
There are two build profiles:

- **Community builds (13 A/B partitions, zero stock firmware):** ship only the 13 Android and
  kernel partitions (`boot`, `dtbo`, `odm_dlkm`, `product`, `system`, `system_dlkm`,
  `system_ext`, `vbmeta`, `vbmeta_system`, `vbmeta_vendor`, `vendor`, `vendor_boot`,
  `vendor_dlkm`). Set `MINDONE_COMMUNITY_BUILD=true` or `MINDONE_NO_FIRMWARE=1` before
  running `extract-files.py` to skip `proprietary-firmware.txt` so `vendor/ikko/mindone/`
  carries no `radio/*.img` or `add-radio-file` rules. Users populate the inactive slot from
  their own device's stock firmware with `copy-partitions-mindone.zip` (see
  [Flashing](FLASHING.md)).
- **Private full-firmware builds (23 A/B partitions):** include all 10 partitions from
  `proprietary-firmware.txt` alongside the 13 Android/kernel partitions. Setting
  `MINDONE_FIRMWARE_SET=<dir>` points `extract-files.py` at a directory with a
  `firmware-set.json` manifest (partitioning all 10 images into `replaced` and `unchanged`
  with exact byte sizes and SHA-256 hashes) so verified firmware replacements are applied
  reproducibly.

## What is deliberately not taken

A number of entries in the list are commented out, each with the reason next to it. The largest
group is the stock MediaTek audio HAL: the AIDL audio service links the local
`audio-hf/` backend. No legacy primary module or selector property is installed.
Video codec and OMX blobs are excluded the same way now that
hardware decode/encode goes through the open V4L2 Codec2 HAL by default (see
[docs/OWN-COMPONENTS.md](OWN-COMPONENTS.md)).

Read the comments before re-enabling anything. A line commented out here usually means something
in the tree replaces it, not that it was forgotten.

## Versions

The supported userspace combines the stock iKKO dump with all mandatory donor groups
above. Keep their exact SHA-1 pins and extraction fixups together with the kernel,
DTB/DTBO and module set; arbitrary substitutions can break graphics, radio, video or IMS.
Record the stock firmware identity with your private extraction records. Where a donor
release identifier is unknown, identify its files by the hashes in the extraction lists.

Kernel modules for `system_dlkm` come separately from Google's pinned
`android17-6.18-2026-09_r15` GKI archive, CI `16990439`
(`system_dlkm_staging_archive.tar.gz`). They are not stock MindOne or donor userspace
blobs. Stage the selected modules and load list with the exact GKI image and matching
vendor modules before building a full signed ROM. See [Flashing](FLASHING.md).
