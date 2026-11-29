<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# MindOne minimal RIL: AT map and HIDL reference skeleton

Reference AT-command map and HIDL `@1.6` skeleton (`android.hardware.radio@1.6-service.mindone`).
The ROM ships the donor AIDL radio stack by default; this component is disabled and does not
implement emergency calling. It sits beside `modem/ccci-userspace/`, `modem/mux/`, and
`modem/radio/` as a static reference of the AT commands issued by the stock RIL handler classes.

## Contents

```
at-map.json                          Per-method AT-command and URC/prefix map across 39
                                     Rmc*RequestHandler classes (922 methods) with adrp/add/ldr
                                     references.
AT-MAP-NOTES.md                      Summary table, extraction method, boot-handshake sequence,
                                     and per-handler notes.
src/
  at_tok.{h,c}                       Verbatim copy of hardware/ril/reference-ril/at_tok.{h,c}
                                     (Apache-2.0, AOSP).
  AtChannel.{h,cpp}                  AT command queue, reader thread, and intermediate/final/URC
                                     line classifier adapted for separate command and URC mux
                                     channels.
  RadioImpl.h                        MindoneRadio class implementing IRadio@1.6 (201 methods).
  RadioImpl_core.cpp                 AtChannel-backed implementation for core methods and the
                                     boot handshake.
  RadioImpl_stubs.cpp                Remaining methods returning REQUEST_NOT_SUPPORTED through
                                     the matching IRadioResponse callback.
  service.cpp                        Opens the command and URC channels, registers
                                     IRadio@1.6/slot1, and joins the HIDL threadpool.
Android.bp                           cc_binary android.hardware.radio@1.6-service.mindone
                                     (vendor: true, 64-bit).
init.mindone_ril.rc                  Service definition for vendor.mindone_ril (disabled).
manifest_mindone_ril.xml             Non-additive VINTF fragment for slot1 (conflicts with the
                                     active donor manifest if installed simultaneously).
README-INTEGRATION.md                This file.
```

## Derived artifacts omitted

The stock `libmtk-ril.so` binary, raw section dumps, full `.text` disassembly, and generated
AOSP HIDL headers are not stored in this tree. Only the compact JSON map, notes, and C/C++
reference sources are committed.

## HAL version background

This reference skeleton targets `android.hardware.radio@1.6::IRadio` (`slot1`) because the
stock MediaTek `librilfusion.so` binary links `android.hardware.radio@1.0.so` through `@1.6.so`.
LineageOS 24 builds ship the donor AIDL radio stack by default, while `modem/radio/` carries the
newer Rust AIDL radio crates.

## Integration prerequisites

Both slots boot through Virtual A/B updates. Before installing a candidate, verify the
current slot metadata and snapshot state. Shared logical-partition extents do not provide an
independent rescue copy after snapshot merge; see [FLASHING.md](../../docs/FLASHING.md).

The module `android.hardware.radio@1.6-service.mindone` installs separately at
`/vendor/bin/hw/android.hardware.radio@1.6-service.mindone`. Its init service is
`vendor.mindone_ril`, disabled by default. Keep the default radio stack and product entries
intact; do not overwrite live vendor executables.

Resolve VINTF ownership of `IRadio/slot1` and mux-channel names before enabling this service
so two RILs do not compete for the same instance or channels, and keep SELinux enforcing.

## Modem command safety

Never send an `AT+EGMR` write form (IMEI or factory calibration). Do not send `AT+ECFGSET` or
`AT+ESBP` variants beyond the read-safe values observed in the boot handshake. Treat the rest
of the `AT+E*` proprietary surface as write-capable until each command's handler is individually
audited, since `at-map.json` resolves invoking call sites and literal strings rather than full
side effects.
