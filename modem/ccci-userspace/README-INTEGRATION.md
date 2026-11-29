<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# MindOne open CCCI userspace daemons: integration notes

Optional source-built CCCI userspace daemons (`mindone_mdinit`, `mindone_fsd`, `mindone_rpcd`).
The ROM ships the stock/donor modem services by default; these targets remain separate disabled
executables for development and incremental replacement.

## Implemented daemons

### 1. `mdinit/ccci_mdinit.c` (boot orchestrator and exception/reset/flight loop)

Aligned against the MT6789 kernel CCCI driver (`ccci_md_all/` in the companion kernel tree):

- `CCCI_IOC_*` ioctl numbers, `_IO*()` macro shapes, and the `strncmp(current->comm,
  "ccci_mdinit", ...)` check on `CCCI_IOC_DO_START_MD` (`fsm/ccci_fsm_ioctl.c:403,459-462`).
  The daemon sets its task name via `prctl(PR_SET_NAME, ...)` so it does not have to replace
  the stock executable path.
- `/dev/ccci_monitor` liveness handle (`fsm/ccci_fsm_monitor.c:35-52`), held open for the
  daemon's lifetime because closing it force-stops the modem.
- `struct ccci_header` monitor message format (`mtk_ccci_common.h:77-84`) and `CCCI_MD_MSG_*`
  enum (`fsm/ccci_fsm_internal.h:88-100`). `CCCI_MD_MSG_RESET_REQUEST` and
  `CCCI_MD_MSG_EXCEPTION` drive a stop, backoff, and restart cycle.
- `md_boot_data[16]` layout (`inc/ccci_modem.h:92-105`) for `CCCI_IOC_SET_BOOT_DATA`.
- Flight mode notifications (`CCCI_MD_MSG_FLIGHT_STOP_REQUEST` /
  `CCCI_MD_MSG_FLIGHT_START_REQUEST`) paired with `DO_STOP_MD(flight=1)` and `DO_START_MD()`.
- `CCCI_IOC_MD_RESET` is issued by external callers (mdlogger, META, muxreport); `mdinit`
  handles the resulting `CCCI_MD_MSG_RESET_REQUEST` monitor event.
- `vendor.mtk.md1.status` (`invalid`, `ready`, `reset`, `exception`) and
  `vendor.mtk.md1.starttime` properties.

Gated or best-effort behavior:

- MD_SBP NVRAM read (`NVM_GetLIDByName`, `GetFileDesc`, `CloseFileDesc`) targets the
  Sales/Branding code LID only, not IMEI or RF calibration. Read failures fall back to `sbp=0`.
- `NVM_RestoreFromBinRegion_OneFile` is compiled out by default
  (`MINDONE_ENABLE_BINREGION_RESTORE=0`).
- `/vendor/firmware/modem_1_*_n.img` probing for `CCCI_IOC_SET_MD_IMG_EXIST` sets metadata bits
  only and does not touch NVRAM.

Inapplicable on this hardware:

- SIM hot-plug (`CCCI_IOC_SIM_SWITCH*`): `switch_sim_mode()` and `get_sim_switch_type()` are
  `__weak` no-ops on this single-SIM board (`fsm/ccci_fsm_ioctl.c:29-39`).

### 2. `fsd/ccci_fsd.c` (`/dev/ccci_fs` file-service proxy)

Implements the confirmed directory-root table (8 roots plus `nvcfg`), strict path sanitization
(root allowlist and `..` rejection regardless of wire parse), the `file_handle` table, and
shared generic error codes (`FS_NO_ERROR` through `FS_MEM_OVERFLOW` from `port_rpc.h`).

**Unverified wire layout:** the exact byte ordering and field widths of `struct ccci_fs_req`
and `struct ccci_fs_resp` exchanged with MD1 baseband firmware on `/dev/ccci_fs` are inferred
from unstripped log strings (`{filename, opid_map, flag, offset, whence, length, file_handle}`)
because the stock 32-bit ARM/Thumb2 `ccci_fsd` binary is stripped without mapping symbols.
Every incoming packet is hex-dumped at `LOGI` before parsing so a live capture can confirm or
adjust field offsets.

`FS_CCCI_OP_BIN_REGION_ACCESS` is hard-stubbed to return `FS_NO_FEATURE` and never invokes
`NVM_RestoreFromBinRegion_OneFile`.

### 3. `rpcd/ccci_rpcd.c` (`/dev/ccci_rpc` userspace ops)

Follows the kernel/userspace op-id split in `port_rpc_recv_match()` (`port/port_rpc.c:1416-1480`):

- `IPC_RPC_QUERY_AP_SYS_PROPERTY`: standard `property_get` lookup.
- `IPC_RPC_SAR_TABLE_IDX_QUERY_OP`: delegates to unmodified `libsysenv.so`
  (`mtk_sar_table_id_get()`) to avoid re-deriving RF SAR calibration selection.
- `IPC_RPC_SAVE_MD_CAPID`: log-only, matching the write permissions granted to `ccci_rpcd.te`.
- `IPC_RPC_AMMS_DRDI_CONTROL`: returns not-implemented (`md1drdi` AGPS delta-reference image
  handling is not required for core telephony boot, registration, or SMS).

### 4. `mux/n_gsm_ldisc_setup.c` (reference draft)

`mux/n_gsm_ldisc_setup.c` is a reference draft of `TIOCSETD(N_GSM0710)` and `GSMIOC_SETCONF`
against mainline `n_gsm`. It is not wired into the build: the stock/donor `mtkfusionrild` opens
`/dev/radio/ptty*` and `atci*` PTYs rather than `/dev/gsmttyN`. The shipped open userspace
07.10 multiplexer lives separately in `modem/mux/` (installed as `gsm0710muxd`).

## Risk register: IMEI and calibration

| Item | Risk | Mitigation |
|---|---|---|
| `NVM_RestoreFromBinRegion_OneFile` (`mdinit`) | Silent IMEI or calibration corruption if signature or target is wrong | Compiled out by default (`MINDONE_ENABLE_BINREGION_RESTORE=0`); failure is logged and non-fatal |
| `ccci_fsd` wire struct | Misparsed MD firmware requests breaking SIM or calibration file access | Every packet hex-dumped before parsing; path sandboxed to confirmed roots; bin-region op hard-stubbed |
| `FS_CCCI_OP_BIN_REGION_ACCESS` (`fsd`) | Reaches NVRAM restore from a wire-decoded target | Hard-stubbed to return `FS_NO_FEATURE` |
| MD_SBP NVRAM read (`mdinit`) | Low: targets Sales/Branding code, not IMEI | Read-only; falls back to `sbp=0` |
| `/vendor/firmware/modem_1_*.img` bit order (`mdinit`) | Low: metadata bitmap only | Visible in properties and logs |

## Integration prerequisites

Both slots boot through Virtual A/B updates. Shared logical-partition extents do not make an
inactive slot an independent rescue copy: verify the current slot metadata and snapshot state
before an update, and do not assume the old system remains available after snapshot merge.
See [FLASHING.md](../../docs/FLASHING.md).

The Soong modules produce separate executables:

| Module | Executable |
|---|---|
| `mindone_mdinit` | `/vendor/bin/mindone_mdinit` |
| `mindone_fsd` | `/vendor/bin/mindone_fsd` |
| `mindone_rpcd` | `/vendor/bin/mindone_rpcd` |

The adjacent init fragments name the stock `ccci_mdinit`, `ccci_fsd`, and `vendor.ccci_rpcd`
services and executable paths. Do not install them unchanged alongside the default services,
and do not run both implementations against the same modem channels. In particular, the stock
file server may run as a thread inside its modem-init process rather than a separately
stoppable service. Preserve stock executable files and their product entries.

## SELinux prerequisites

The device tree labels `/vendor/bin/mindone_*` with `ccci_mdinit_exec`, `ccci_fsd_exec`, and
`ccci_rpcd_exec`. Before enabling a candidate service, compile and validate its init
configuration and SELinux policy, confirm installed executable labels and process domains, and
keep SELinux enforcing.

## Files

```
modem/ccci-userspace/common/ccci_ioctl.h
modem/ccci-userspace/common/ccci_rpc.h
modem/ccci-userspace/common/nvram_shim.h
modem/ccci-userspace/mdinit/ccci_mdinit.c
modem/ccci-userspace/mdinit/init.mindone_mdinit.rc
modem/ccci-userspace/fsd/ccci_fsd.c
modem/ccci-userspace/fsd/init.mindone_fsd.rc
modem/ccci-userspace/rpcd/ccci_rpcd.c
modem/ccci-userspace/rpcd/init.mindone_rpcd.rc
modem/ccci-userspace/mux/n_gsm_ldisc_setup.c
modem/ccci-userspace/Android.bp
modem/ccci-userspace/README-INTEGRATION.md
```
