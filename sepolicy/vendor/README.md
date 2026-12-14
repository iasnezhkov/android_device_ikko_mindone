# sepolicy/vendor - rules on top of `device/mediatek/sepolicy_vndr` (MT6789 baseline)

Device-specific policy additions for MindOne hardware and vendor services:
genfs_contexts (vibrator, charger, display, sensors), media/codec2, camera, audio,
modem/IMS netlink xperms, and vendor_init properties.

Rules here are scoped strictly to this board's services and hardware nodes. Do not copy
another device's `.te` files in without auditing every rule against MindOne.

## Security & Treble Audit Rationale

Full Android 17 `sepolicy_neverallows` and `treble_sepolicy_tests` pass on both LineageOS 24
and crDroid 13.2 builds (`Enforcing`, zero `permissive` domains, zero `dac_override` /
`sys_admin` / `sys_module` / `mmap_zero` grants).

- **`vsim_adaptor` (`system_ext/private/vsim_adaptor.te`):** Lives in `system_ext` (`coredomain`)
  because Android Treble forbids `coredomain` (`radio`) from connecting to a vendor Unix stream
  socket while permitting `hal_client_domain(vsim_adaptor, hal_telephony)` over VINTF AIDL.
  Socket access is restricted to `radio` (plus `shell`/`su` strictly inside `userdebug_or_eng`).
- **`vendor_dp_prop` & `vendor_mindone_ged_kpi_prop` (`donor_graphics.te`, `property.te`):**
  Declared `vendor_restricted_prop` (least privilege vs `vendor_public_prop`) so only the exact
  platform domains that load `libgpu_aux` (`surfaceflinger`) or `libgui` GED KPI can
  read them. `/proc/ged` access is restricted via `allowxperm` to the single read/hint ioctl
  `GED_BRIDGE_IO_HINT_FRAME_INFO` (`0x6711`).
- **`hal_power_default` (`hal_power_default.te`):** Uses `mlstrustedsubject` + `sys_nice` solely
  for ADPF/PowerHAL `getsched`/`setsched` on app and compositor threads across MLS categories,
  matching AOSP Pixel `power-libperfmgr` policy.
- **`mtk_hal_camera` (`mtk_hal_camera.te`):** `fwk_sensor_service` find is required by
  `camera-aidl/SensorManagerShim.cpp` to consume gyroscope samples for OIS/EIS metadata.
- **`dontaudit` inventory (13 rules):**
  - `audioserver`, `cameraserver`, `surfaceflinger` (`vendor_default_prop`): vendor graphics/audio
    libraries probing optional `vendor.*` debug flags inside platform media processes.
  - `mtk_hal_camera`, `vpud_native` (`default_prop`), `bip` (`net_dns_prop`): vendor blobs probing
    optional system properties without functional impact when denied.
  - `mtk_hal_c2` (`logdr_socket`, `logd`): `libchrome` / V4L2 codec2 fallback logger probe.
  - `init_insmod_sh` (`debugfs_fb`, `kmsg_device` ioctl): `modprobe` / shell `isatty()` on `/dev/kmsg`.
  - `kernel` (`debugfs_mmc`), `nfc` (`nfc_data_vendor_file`), `bluetooth` (`privapp_data_file`):
    harmless upstream/HAL directory probes suppressed to keep `logcat`/`dmesg` audit logs clean.
