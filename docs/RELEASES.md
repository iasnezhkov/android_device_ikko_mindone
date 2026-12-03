<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Builds, Signing and Release Flow

Every Community LineageOS 24 build for iKKO MindOne is built through an open GitHub Actions
pipeline rather than opaque local zips. The workflow definitions and VM builder script live
in this repository so anyone can inspect what runs from source checkout through signing and
packaging.

## Where builds run

- **ROM builds (Google Compute Engine):** triggered manually through
  [`.github/workflows/gcp-los24-build.yml`](../.github/workflows/gcp-los24-build.yml) using the
  public builder script [`ci/gcp/build-vm-runner.sh`](../ci/gcp/build-vm-runner.sh). Each run
  starts a fresh Ubuntu 24.04 Spot VM in `us-central1` (`c2d-standard-32` by default, matching
  project CPU quotas), checks out the exact Git commit SHA, builds and signs the release bundle,
  uploads outputs to a private GCS bucket, and deletes itself. A 4-hour control-plane TTL
  (`--max-run-duration=4h --instance-termination-action=DELETE`) and a gross-spend billing
  killswitch bound compute usage strictly inside monthly credits.
- **Kernel builds (GitHub Actions):** built on GitHub-hosted `ubuntu-24.04` runners in the
  companion kernel repository (`android_kernel_ikko_mindone`, branch `android17-6.18`) via Kleaf
  DDK against Google's pinned `android17-6.18-2026-09_r15` GKI prebuilt (**Linux 6.18.32**,
  CI `16990439`).
- **OTA CDN mirroring (Cloudflare R2):** verified release bundles are mirrored to Cloudflare R2
  (`https://dl.nonbiri.dev/releases/<tag>/`) with automated `SHA256SUMS` and `HTTP/2 206`
  byte-range verification via [`ci/r2-release.py`](../ci/r2-release.py) and
  [`.github/workflows/r2-maintenance.yml`](../.github/workflows/r2-maintenance.yml), serving the
  built-in LineageOS Updater feed at `https://mindone.nonbiri.dev/updater/lineageos.json`.

## Key isolation and supply-chain security

- **No static cloud credentials:** GitHub Actions authenticates to Google Cloud through OIDC
  Workload Identity Federation restricted to `iasnezhkov/android_device_ikko_mindone` on
  `refs/heads/lineage-24.0`. Pull requests and forks cannot reach GCP or Secret Manager.
- **RAM-only signing:** Community release keys stay in GCP Secret Manager, readable only by the
  ephemeral builder service account. During signing they are unpacked into `/dev/shm` (`tmpfs`,
  `chmod 700/600`) and shredded before the VM powers off. Keys never enter Git or GitHub Actions
  runners.
- **No stock firmware in community OTAs:** Both the GCS blob packer and `build-vm-runner.sh`
  abort if `proprietary-firmware.txt`, `radio/`, or any stock firmware partition (`lk`, `tee`,
  `md1img`, `scp`, `sspm`, `spmfw`, `mcupm`, `dpm`, `gz`, `pi_img`) appears in the vendor tree
  or target-files archive. Community OTAs carry 13 ROM partitions only.
- **Automated build gates:** Before staging a bundle, the builder verifies community partition
  layout, 64-bit ELF class, `DT_NEEDED` symbol resolution, init service binary coverage, CMS
  whole-file signatures on both the OTA package and `copy-partitions-mindone.zip`, and
  `SHA256SUMS`.

## Four-stage release lifecycle

1. **Accumulate on `lineage-24.0`:** Every commit runs `.github/workflows/lint.yml` (blob and
   binary guards, XML/JSON/thermal-config validation, Rust, C++ ASan/UBSan and Python host
   tests). `.github/workflows/release-queue.yml` updates the rolling `Next release queue
   (unreleased)` draft with changes grouped by subsystem since the last published tag.
2. **Cut a release candidate:** A maintainer manually dispatches `Build LineageOS 24 on GCP
   (Ephemeral)` (protected by the `community-release` GitHub Environment) with a release tag
   such as `lineage-24.0-20261203`. After the ephemeral VM completes and deletes itself,
   the `publish-draft` job downloads the staged bundle, checks `SHA256SUMS` and
   `release-manifest.json`, generates SLSA build provenance attestations
   (`actions/attest-build-provenance`), mirrors verified artifacts to Cloudflare R2
   (`dl.nonbiri.dev`), and creates a **Draft GitHub Release**.
3. **Verify on real hardware:** The maintainer downloads the Draft Release assets, verifies
   hashes and attestations, installs the package on a physical iKKO MindOne over the inactive
   A/B slot (or via live streaming OTA from `dl.nonbiri.dev`), and runs live checks (boot,
   SELinux enforcing, radio/VoLTE/Wi-Fi/camera/audio/charging/thermal). Nothing is published
   automatically without a hardware pass.
4. **Publish and re-verify:** The maintainer commits the updated `updater/lineageos.json` from
   the workflow artifact (mirrored to `https://mindone.nonbiri.dev/updater/lineageos.json` and
   validated by `lint.yml`) and publishes the Draft Release. Publishing automatically runs
   [`.github/workflows/release-verify.yml`](../.github/workflows/release-verify.yml), which
   re-downloads every public asset, checks `SHA256SUMS`, validates the 13-partition manifest,
   and cross-checks `updater/lineageos.json`.

## Verifying a downloaded release

After downloading assets from GitHub Releases:

```sh
sha256sum -c SHA256SUMS
gh attestation verify lineage-24.0-*-UNOFFICIAL-mindone.zip \
  --repo iasnezhkov/android_device_ikko_mindone
```

Check `release-manifest.json` for the exact `device_sha`, `kernel_sha`, `ota_cert_sha256`, and
the 13-partition `ab_partitions` list before flashing. See [FLASHING.md](FLASHING.md) for the
first-time installation and rollback rules.
