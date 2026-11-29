<!-- SPDX-FileCopyrightText: 2026 The LineageOS Project -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# libmtk-ril.so AT command and URC recovery notes

Target binary: stock `vendor/lib64/libmtk-ril.so` (ELF64 aarch64, 4,833,016 bytes, intact
dynamic symbol table with 10,703 entries and 10,163 defined symbols, debug info stripped).
Analysis was read-only against an unpacked local image.

## Method

1. **Symbol table.** `readelf -sW --dyn-syms libmtk-ril.so | c++filt` lists each exported
   symbol with its address and `st_size`. All 1,026 `Rmc*RequestHandler::*` `FUNC` symbols carry
   a non-zero size, so function boundaries are exact.
2. **Sections.** `readelf -SW` gives `.text = [0x1e6000, 0x460204)` and
   `.rodata = [0xffd30, 0x18c11c)` (flags `AMS`, string literal pool). Both `.text` and
   `.rodata` have zero VMA-to-file-offset delta, so literal addresses index directly into
   `.rodata`. (`.data` has a `0x1000` delta and is not used here.)
3. **Disassembly.** One `llvm-objdump -d --no-show-raw-insn --start-address=0x1e6000
   --stop-address=0x460204 libmtk-ril.so` run produces 649,345 instruction lines over `.text`.
4. **Per-method slicing.** Each method's disassembly is sliced by `[start, start + size)` via
   binary search over the single listing.
5. **adrp/add/ldr cross-reference.** A register-tracking pass records `page` on `adrp xN, #page`
   and resolves `page + imm` on the following `add xN, xN, #imm` or `ldr`/`ldrb xM, [xN, #imm]`,
   spot-checked by hand against raw disassembly.
6. **String resolution.** Resolved addresses inside `.rodata` read the NUL-terminated C string
   from that section.
7. **Classification.** Strings matching `^AT[+\-&A-Z0-9]` are recorded as AT commands (both
   proprietary `AT+E*`/`AT+STK*` and standard Hayes commands such as `ATD`, `ATE0`, `ATV0`).
   Strings matching `^\+[A-Z][A-Z0-9]{1,15}(:|=|$)` are recorded under
   `urcs_or_response_prefixes`. Static `adrp+add` resolution cannot distinguish a command
   response prefix check from an asynchronous URC. Most asynchronous URC parsers live in
   separate `Rmc*UrcHandler` classes outside the 39 `Rmc*RequestHandler` classes summarized
   below, so `urcs_or_response_prefixes` means literal prefix strings referenced by the handler.
8. **Confidence levels.**
   - `high`: direct `adrp+add` hit in a method of at most 150 instructions, or a method manually
     verified from raw disassembly (`"manually_spot_verified": true` in `at-map.json`).
   - `medium`: larger method or indirect `adrp+ldr` resolution.
   - `low`: no AT/URC literal resolved (getters, boilerplate, dispatchers, or large methods
     requiring deeper control-flow analysis).
   Tier A covers 20 core handler classes (623 methods); Tier B covers the remaining 19 classes
   (299 methods).
9. **Boot-handshake token sweep.** A regex sweep (`AT\+E[A-Z0-9]+`) across the 574 KB `.rodata`
   pool found 256 distinct `AT+E*` tokens. Candidate init tokens were traced globally across all
   classes back to their containing symbol.

## Summary table

All 39 distinct `Rmc*RequestHandler` classes exported by `libmtk-ril.so`:

| Handler | Tier | Methods | Methods w/ AT cmd | Unique AT cmds | high/med/low |
|---|---|---:|---:|---:|---|
| RmcAtciCommonRequestHandler | A | 5 | 0 | 0 | 0/0/5 |
| RmcAtciRequestHandler | A | 3 | 1 | 2 | 0/1/2 |
| RmcCallControlChldRequestHandler | A | 16 | 9 | 10 | 9/0/7 |
| RmcCallControlCommonRequestHandler | A | 43 | 24 | 37 | 18/8/17 |
| RmcCallControlSpecialRequestHandler | A | 10 | 4 | 3 | 4/0/6 |
| RmcCatCommonRequestHandler | A | 26 | 8 | 22 | 5/3/18 |
| RmcCommSimRequestHandler | A | 125 | 79 | 115 | 11/66/48 |
| RmcCommSmsRequestHandler | A | 6 | 2 | 7 | 2/0/4 |
| RmcGsmSimRequestHandler | A | 19 | 9 | 16 | 0/9/10 |
| RmcGsmSmsRequestHandler | A | 25 | 19 | 29 | 3/16/6 |
| RmcHardwareConfigRequestHandler | A | 10 | 0 | 0 | 0/0/10 |
| RmcModemRequestHandler | A | 9 | 2 | 4 | 0/2/7 |
| RmcNetworkRealTimeRequestHandler | A | 30 | 4 | 7 | 1/3/26 |
| RmcNetworkRequestHandler | A | 121 | 90 | 156 | 35/54/32 |
| RmcOemRequestHandler | A | 51 | 21 | 33 | 10/12/29 |
| RmcPhbRequestHandler | A | 40 | 22 | 28 | 4/17/19 |
| RmcPhbSimIoRequestHandler | A | 8 | 1 | 3 | 0/1/7 |
| RmcRadioRelatedRequestHandler | A | 8 | 2 | 5 | 1/1/6 |
| RmcRadioRequestHandler | A | 36 | 17 | 47 | 12/5/19 |
| RmcSuppServRequestHandler | A | 32 | 9 | 20 | 3/6/23 |
| **Tier A total** | | **623** | **323** | (commands overlap across classes) | 118/206/299 |
| RmcAtciSpecialRequestHandler | B | 4 | 0 | 0 | 0/0/4 |
| RmcBaseRequestHandler | B | 7 | 0 | 0 | 0/0/7 |
| RmcCallControlImsRequestHandler | B | 19 | 16 | 16 | 13/3/3 |
| RmcCapabilitySwitchRequestHandler | B | 34 | 7 | 17 | 5/2/27 |
| RmcCdmaSimRequestHandler | B | 12 | 5 | 7 | 0/5/7 |
| RmcElRequestHandler | B | 10 | 2 | 24 | 0/1/9 |
| RmcEmbmsRequestHandler | B | 46 | 24 | 45 | 4/20/22 |
| RmcGbaRequestHandler | B | 8 | 1 | 1 | 0/1/7 |
| RmcGwsdRequestHandler | B | 12 | 0 | 0 | 0/0/12 |
| RmcImsControlRequestHandler | B | 22 | 16 | 24 | 9/7/6 |
| RmcImsProvisioningRequestHandler | B | 8 | 2 | 3 | 2/0/6 |
| RmcImsRttControlRequestHandler | B | 10 | 5 | 4 | 5/0/5 |
| RmcImsVideoRingtoneRequestHandler | B | 7 | 1 | 2 | 0/1/6 |
| RmcMobileWifiRequestHandler | B | 24 | 14 | 14 | 12/2/10 |
| RmcNetworkNrtRequestHandler | B | 16 | 8 | 7 | 1/6/9 |
| RmcVsimRequestHandler | B | 22 | 6 | 17 | 3/3/16 |
| RmcWifiRelayRequestHandler | B | 10 | 4 | 4 | 3/1/6 |
| RmcWpModemRequestHandler | B | 9 | 0 | 0 | 0/0/9 |
| RmcWpRequestHandler | B | 19 | 4 | 8 | 4/0/15 |
| **Tier B total** | | **299** | **115** | | 61/50/188 |
| **Grand total** | | **922** | **438** | **684 unique AT cmds, 138 unique URC/prefix strings** | 179/256/487 |

Method counts deduplicate identical `(symbol, address)` aliases in `.dynsym`. The raw `nm -DC`
count including aliases and non-`FUNC` `OBJECT` symbols is 1,045.

## Boot-handshake findings

Exact literal search across the 574,444-byte `.rodata` pool for common MediaTek init tokens:

| Token | Present | Sender |
|---|---|---|
| `AT+ESIMS` | Yes (`AT+ESIMS=1`) | `RmcRadioRequestHandler::RmcRadioRequestHandler(int, int)` |
| `AT+EIND` | No | Not present in `libmtk-ril.so` |
| `AT+EMDSTATUS` | No | Not present in `libmtk-ril.so` |
| `AT+ECSRA` | Yes (`AT+ECSRA=1`) | `RmcWpRequestHandler::worldPhoneInitialize(int)` |
| `AT+ESBP` | Yes (`AT+ESBP=7,"SBP_GEMINI_LG_WG_MODE"` query; two `AT+ESBP=5,...` sets) | `RmcCapabilitySwitchRequestHandler::queryKeep3GMode()` and `RmcRadioRequestHandler` ctor |

The boot-time AT handshake runs inside `RmcRadioRequestHandler::RmcRadioRequestHandler(int
slotId, int mainSim)` (`0x424be4`, ~2,000 bytes / ~500 instructions), instantiated once per SIM
slot at RIL startup. It sends in order:

```
AT+EBOOT=1
AT+CMEE=1
AT+CMER=1,0,0,2,0
AT+ICCID=1
AT+ESIMS=1
AT+ECFGSET="disable_sms","0"   (or "1", depending on RfxRilUtils::isSmsSupport())
AT+ESBP=5,"SBP_ETWS_FOR_AOSP_DESIGN",1
AT+ESBP=5,"SBP_TERMINAL_CAPABILITY_FLEX",1
AT+CSCS="UCS2"
AT+EDSDA=1
AT+EPOC
AT+EFUN=0
AT+ESLOTSINFO=1
```

It then calls `sendERAT()` and `sendEGRAT()`, which issue `AT+ERAT=%d` and `AT+EGRAT=%d`.
`AT+ECSRA=1` runs separately inside `RmcWpRequestHandler::worldPhoneInitialize(int)`, alongside
the 20-byte `ecsraUrcParams` table exported by that class.

Other boot or configuration tokens found in the 256-token `AT+E*` sweep: `AT+EBOOT`, `AT+EFUN`,
`AT+EDSDA`, `AT+ESLOTSINFO`, `AT+ESLOTSMAP`, `AT+ECFGGET`, `AT+ECFGSET`, `AT+ECFGRESET`,
`AT+ESRVSTATE`, `AT+ESCREENSTATE`, `AT+EMDVER`, `AT+EMDT`, `AT+EPOF`, and `AT+ESIMPOWER`.

## Notable handler behaviors

- **ATCI relays.** `RmcAtciCommonRequestHandler`, `RmcAtciRequestHandler`, and
  `RmcAtciSpecialRequestHandler` carry almost no static `AT+` literals (only `"ATV0"` in
  `RmcAtciRequestHandler::handleOemHookAtciInternalRequest`), because they relay arbitrary AT
  strings supplied by userspace or the modem.
- **Zero-literal handlers.** `RmcHardwareConfigRequestHandler` constructs and emits a hardware
  configuration URC object (`sendHardwareConfigUrc`) rather than sending AT text.
  `RmcWpModemRequestHandler` also resolved zero literals and may format commands dynamically.
- **Mixed standard and proprietary OEM queries.** `RmcOemRequestHandler::requestGetImei()` sends
  standard `AT+CGSN` and `requestBasebandVersion()` sends `AT+CGMR`, while `requestSN()` uses
  `AT+EGMR=0,5` and `requestGetImeisv()` uses `AT+EGMR=0,9`.
- **Single-dispatcher multi-command handlers.** `RmcCommSimRequestHandler::smlSendAtSingleLine`
  dispatches roughly 10 `AT+ESMLRSU=...` SIM-lock variants and checks matching `+ESMLRSU:`
  response prefixes from one function.

## Files in this directory

- `at-map.json`: structured map of all 39 handlers (922 deduplicated methods), per-method AT
  commands, URC/prefix strings, confidence ratings, `adrp+add`/`ldr` references, and the boot
  handshake sequence.
- `AT-MAP-NOTES.md`: this file.
