# Camera — after CAM-E2d (EXP2675): DART words, the DAPF step, the m1n1 falsifier

Status: offline, 2026-11-17. Nothing here has run. No bench order follows
from this file; the architect decides.

Inputs:

- the E2d receipt (`.local/experiments/EXP2675-cam-e2d/evidence/appl0004-device-parameters-e2d.txt`, as relayed by the architect);
- `docs/drivers/webcam/E2-ANALYSIS.md` and `DAPF.md`;
- m1n1 `c6d10e04` (`src/dart.c`, `src/dapf.c`, `proxyclient/m1n1/hw/dart8020.py`, `proxyclient/m1n1/fw/isp/isp_base.py`);
- the integration tree `.local/m1n1-wt-int`;
- the camera m1n1 review (`review-camera-m1n1.md`, drv-usb line, 2026-11-17).

Labels: **OBS** = observed in a receipt, log or source; **HYP** = hypothesis.

## 1. The DART ERROR words and the 16 s

**Field layout of the t8020 ERROR register**, from m1n1 `src/dart.c:17-26`
and `proxyclient/m1n1/hw/dart8020.py:11-24`:

| Bits | Field |
|---|---|
| 31 | FLAG |
| 27:24 | STREAM |
| 23:0 | CODE |
| 11 | NO_DAPF_MATCH |
| 10 | WRITE |
| 7 | SUBPAGE_PROT |
| 6 | PTE_READ_FAULT |
| 4 | READ_FAULT |
| 3 | WRITE_FAULT |
| 2 | NO_PTE |
| 1 | NO_PMD |
| 0 | NO_TTBR |

How m1n1 treats the register:

- It reports ERROR and ERROR_ADDR only when FLAG is set (`dart8020.py:278-281`).
- It clears the register by writing `0xffffffff` both after reporting and at DART init (`dart8020.py:270, 281`): write-1-to-clear.
- m1n1 `src/dart.c` defines the bits but never reads or clears the register.

(The Asahi `apple-dart.c` bit definitions were not re-read tonight; m1n1 is the cited source.)

**E2d decoded:**

| DART | ERROR | FLAG | STREAM | CODE bits | ADDR |
|---|---|---|---|---|---|
| 0 | `0x09000400` | 0 | 9 | 10 (WRITE) | `0x00000000d7d7ef0e` |
| 1 | `0x0f0b0000` | 0 | 0xf | 16, 17, 19 (not named in either source) | `0x00000000dd977f7b` |
| 2 | `0x0a000000` | 0 | 0xa | none | `0x00000000fe6328f7` |

Reading:

- **OBS.** FLAG is clear on all three, so none of them holds a latched fault.
- **OBS.** The stream fields (9, 0xf, 0xa) are not the ISP stream. Ours is sid 0 (`soc_t8103.dart_sid`), and TCR/TTBR0 were programmed for sid 0 only.
- **OBS.** The ADDR words are not 16 KiB-page-aligned and point at no mapping of ours.
- **OBS.** Our `DartInit` never clears ERROR (m1n1 `dart.c` has no clear either; only the proxyclient experiment clears).
- **HYP.** These words are power-on or stale contents of a register nobody cleared since ISP_SYS came up. They carry no information about this boot.

One consequence deserves stating:

- **OBS.** NO_DAPF_MATCH is a DART error code.
- **HYP.** If the coprocessor's accesses went through the DART and were refused by an empty filter, a DART would probably have latched FLAG + bit 11 for stream 0.
- Since nothing latched, the empty DAPF (**OBS**) is not yet shown to be the cause. Either the refusal is not reported this way, or the coprocessor never issued a DMA. The DAPF step below is the falsifier.

**Proposal, not in any package: a clean error baseline.** In `DartInit`, per instance, before the stream is enabled:

1. read ERROR / ADDR_LO / ADDR_HI into a receipt `AispDartErrorAtInit` (3 × 3 dwords);
2. then write `0xffffffff` to ERROR (write-1-to-clear, as `dart8020.py:270`).

At a later failure, any FLAG then belongs to this boot. It is one register write per DART into a status register, outside the translation path. It is still a write, so it is listed as its own variable and is **not** bundled into the DAPF package.

**The 16.05 s budget:**

- **OBS:** `AispDiagElapsedUs` = 0xf4e497 = 16 049 303 µs, measured from before `aisp_power_on` to the snapshot.
- The stage-1 poll is 1000 × `stall_us(1000)`. The Windows `OpStall` is `KeDelayExecutionThread(1 ms)` (`hw.c:114` at ea912140). At the default 15.625 ms timer resolution, each wait ends on the next tick, about 15.6–16 ms, so 1000 × ≈16 ms ≈ 16 s.
- The budget is therefore ≥ 1 s as designed, and in practice about 16 s. Harmless for correctness, but StartDevice waits 15 s longer than Asahi.
- Later fix, its own change: poll by elapsed time (`KeQueryInterruptTime`) against a 1 s deadline.
- **OBS:** Busy1 (`+0x81c`) = 0xfff. It never read zero within 128 polls; Asahi and ours both continue regardless.

## 2. The DAPF step (DAPF.md option A), built

Status: built, signed, host-tested and self-reviewed; **cross-review by another line is pending.**

**One variable on top of stage 1:** the DAPF is programmed by the driver from this boot's ADT. It needs two artifacts, which change together:

- the Mu image (fills `IDAP`);
- the driver (writes the filter).

Each refuses to work with the other's old version:

- the new driver fails closed on a Mu without `IDAP` (receipt step `contract`);
- the old driver ignores `IDAP`.

**Data path:**

1. Mu `AispCameraAcpiDxe` (ReadyToBoot, after the ICFG fill) reads `/arm-io/dart-isp`:
   - `compatible` must be `dart,t8020`, otherwise it stops;
   - `filter-data-instance-0` is the property it copies.

   `aisp_idap_patch` (shared, host-tested) copies the property into the SSDT buffer `IDAP`:
   - magic `AISPDAP1`, v1, format 1 (t8020), 24-byte entries, capacity 32;
   - DAPF base relative to coproc `0x20ec000`;
   - the count field is an IPAT sentinel until filled.

   All checks run before the first byte changes: magic exactly once, header, sentinel present, whole entries, ≤ capacity. Entries are written first, count last.
2. The driver reads `IDAP` with the ICFG contract at StartDevice. `aisp_idap_decode` fails closed on:
   - a surviving sentinel (`AispDapfError` = -6);
   - a bad header;
   - start > end, or a nibble > 0xf;
   - bytes after count.
3. `_CRS` gains one `registers` window, `dapf` `0x22c0ec000 + 0x4000` (dart-isp reg[5]). `AispHwCheckWindows` proves that every slot's registers lie in one declared window.

**Registers written, power state, order.** `hw.c` `DapfProgram`, called from `AispHwPowerUpAndBoot`:

| | |
|---|---|
| When | After Mu `_PS0` has raised ps_rmx/ps_isp_sys (checked through `PSTA` before any MMIO) and `aisp_power_on` has raised the 13 ISP-local states with the actual-state poll. Before `DartInit`, before the firmware segment mappings, before `aisp_boot_firmware` (ASC reset and CONTROL `0x10`). On **every** boot: detect, and every stream start. |
| What | Per entry *i* (16 on J313), at DAPF base + `0x40·i`, in m1n1 `dapf_init_t8020` order (`src/dapf.c:22-43`, the code m1n1 runs before every Linux boot): `+0x04` = r4 (32-bit), `+0x08` = start (64-bit), `+0x10` = end (64-bit), `+0x00` = `(r0_hi << 4) \| r0_lo` (32-bit) **last**. 64 writes in total, all inside the one `dapf` page. |
| Verify | Every slot is read back (`+0x00` low byte, `+0x04`, `+0x08`, `+0x10`) against the entry. A mismatch sets `AispDapfError` = `0x100 + slot` and fails the boot with `STATUS_DEVICE_CONFIGURATION_ERROR` before the DART is touched and before any firmware runs; `AispHwShutdown` then powers the ISP-local domains off. |
| Undo at power-off | Nothing is written back. The filter only permits ranges. At shutdown the ASC is halted and all DART PTEs are zeroed and invalidated before the pages return to Windows, so a stale permissive filter grants nothing. HYP: Mu `_PS3` (ISP_SYS off) clears it, which is why it is reprogrammed every boot. |
| Not touched | The sensor domains ISPSENS*, the coprocessor, any firmware command. LED and privacy rules are unchanged. |

**Receipts** (Device Parameters):

- `AispDapfEntries`;
- `AispDapfError`;
- `AispDapfProgrammed` (count of verified programs);
- `AispDapfReadback`: 12 dwords, slots 0–1 as r0, r4, start lo, start hi, end lo, end hi.

The E2d diagnostics (`AispDiag*`) stay on: the package is stage 1 with `AISP_DIAG=1`.

**Artifacts**

| Artifact | Identity |
|---|---|
| Commit | `ea91214017a9b3917172e5c037b33d9846961aa4` (claude/driver-webcam-8e1efe), on top of the E2d diag commit `61ea7974` |
| Driver | `.local/experiments/webcam-pkg-dapf-ea912140/stage1-diag/` — **0.2.1.1**, DriverVer = FileVersion, signer 35F48BAE (sys and cat), Inf2Cat 10_NI_ARM64, infverif VALID; WDK 26100, `/W4 /WX` + code analysis clean |
| `AppleIsp.sys` | `4b69690f4185d60d8120e03176cc79fd191514c916c10ca2cf0a74dcfd03b7ad` |
| `AppleIsp.inf` | `a72ae6c2e165d8c7797c93c52dd87f0ad83681b04e9e28234949792682d3f8e7` |
| `appleisp.cat` | `dfb9c50b7fd1c1c0652a961338e696e222230a31560433aacd07866d25844a39` |
| Mu | **MUCAMWIFI002-cam** `abadb7e3b6d1d21c0f5ae5562405a24b60376847c850e581a922530bba17bf17` (`.local/experiments/MUCAMWIFI002/`, `mu-build-info.json`): MUCAMWIFI001 + the four changed patch files, same docker procedure, camera variant only |
| SSDT / DXE | `J313AppleIspSsdt.aml` `608918d9…`, `AispCameraAcpiDxe.efi` `d2b2713b…` |
| Unchanged ACPI | DSDT `b554d708` and Wi-Fi SSDT `44a069da`, identical to MUCAMWIFI001 |
| m1n1 | u-bench `f22f2186` (unchanged) |
| Recovery | m1n1 `f22f2186` + Mu `fd94b781` |

**Offline proof:**

- Host suite: 1497 checks, ASan/UBSan clean. It feeds the recorded 16-entry ADT property (EXP2417 = EXP2426) through `aisp_idap_patch` → `aisp_idap_decode` → `aisp_dapf_plan` and checks:
  - every refusal leaves the table untouched;
  - "exactly once" holds;
  - entry 0 = the firmware `__TEXT` range;
  - plan offsets, widths and the r0-last order;
  - the read-back check rejects E2d's all-zero slot.
- The **built** `J313AppleIspSsdt.aml`, patched with that property by the same C code, decodes to 16 entries, base `0x20ec000`, with:
  - slot 0 `0x800b0c000..0x80152ffff`, r0 `0x11`, r4 1;
  - slot 1 `0xf00000000..0xfffffffff`, r0 `0x33`, r4 1.
- Contract tests:
  - iasl keeps all `0x328` bytes of IDAP in the AML;
  - after the ICFG fill exactly one IPAT sentinel (IDAP count) remains;
  - INF TimeStamp = VERSIONINFO;
  - the generated files and the Mu patch copies are current.

## 3. The single-variable m1n1 falsifier

| | |
|---|---|
| Built | `.local/experiments/m1n1-integration/camdapf-falsifier/`: tonight's procedure (`tonight/build.sh` flags, untagged working copy of `m1n1-wt-int`, clean, HEAD `acd87ec0`; 0ee428cc..HEAD changes only a test file). The same run first rebuilt **u-bench bit-identical (`f22f2186…`)**, then **u-bench + `HV_CAMERA_ISP_DAPF=1` = `5a11b077038face0e88cf7b17ad5027fd336651bb4e31b79b4d3ad0d11929aaf`**. Same 66 warnings, LLD path OK. |
| What it adds | `hv.c:238-241` → `hv_camera_isp_dapf()` → `dapf_init("/arm-io/dart-isp", 5)` at HV init. It writes exactly the same 64 values as the driver step, from the ADT, through upstream m1n1 code. |
| Reviewed? | Yes: the camera m1n1 review covered flag B. All values come from the live ADT. It powers before writing (bounded 10 ms polls); no sensor domain, no firmware command. Verdict **NO-GO as written** for its power handling, not for the writes. |
| Power state | `pmgr_adt_power_enable(dart-isp)`: clock gate 329 `ISP-SYS-DART` is virtual, so the enable recurses to its parent ISP_SYS (id 100, `0x23b700400`) and checks RMX, with an actual-state poll. Any write happens only after a successful power-on. E0's ISP_SYS-off was observed **before** this code runs, so **m1n1 does not write to an unpowered block**. Not dropped. |
| Side effect | The matching disable is non-recursive and writes nothing, so ISP_SYS stays **on** at guest entry. Mu `_PS0` then finds it on. The LED/sensor baseline is unaffected (ISPSENS* are untouched). |
| Validity condition | The filter survives only if nothing turns ISP_SYS off between HV init and the driver's boot. Unmeasured: whether Windows sends `_PS3` to APPL0004 before or at the package install. Pair it with the **E2d package 0.1.1.1** (`24af068c…`, same Mu 428bab9c): if the boot fails again, `AispDiagDapf` slot 0 shows whether the filter was still programmed at the timeout. |
| Comparison | One artifact changes (m1n1); Mu and driver equal E2d exactly. It answers "is the DAPF the cause?" with less new code than option A. Option A remains the production design (driver-owned, reprogrammed after every `_PS0`). |

## 4. Expected receipts

**Option A run:** u-bench `f22f2186` + Mu `abadb7e3` + package 0.2.1.1.

DAPF part, before any firmware runs:

| Receipt | Expected |
|---|---|
| AispDapfEntries | 16 |
| AispDapfError | 0 |
| AispDapfProgrammed | 1 |
| AispDapfReadback slot 0 | `0x11, 1, 0x00b0c000, 0x8, 0x0152ffff, 0x8` |
| AispDapfReadback slot 1 | `0x33, 1, 0x0, 0xf, 0xffffffff, 0xf` |

Outcomes:

| Outcome | Receipts |
|---|---|
| **Firmware boots, sensor detected** | AispStep `detect-ok`, Status 0; AispFirmwareBoots 1; ChanCount 7, ArgsOffset non-zero (m1n1 trace: 0xef40), ExtraSize non-zero (trace: 0x2200000), TableIova inside the IPC window; AispSensorVersion non-zero and in the sensor table; LastCmdOpcode 0; AispDiagTaken 0. |
| **Boots, sensor unknown or detect fails** | Step `detect`, Status `0xC0000182`; ChanCount 7 (handshake passed); LastCmdOpcode/Status name the failed command, or SensorVersion is non-zero but not in the table. |
| **DAPF verified, still the stage-1 timeout: H1 rejected** | DapfError 0; DiagTaken 1, DiagPhase 3, GPIO all 0; AispDiagDapf slot 0 now the programmed values. Next: DART (with the clear-at-init proposal above) or the ASC start (DiagStatus/Control). |
| **Stage-2 timeout: the firmware ran** | DiagPhase 4; ChanCount 7; DiagGpio[7] = `0xf7fbdff9` (kick not acknowledged). Boot args, extra heap, or the platform id. |
| **Stage-3 timeout** | DiagPhase 5; DiagGpio[3] = `0x8042006`, not cleared. Channel table or ring priming. |
| **Read-back mismatch** | DapfError `0x100 + slot`, Status `0xC0000182`; DiagTaken 0 and FirmwareBoots 0 (no ASC start); AispDapfReadback shows what the hardware returned. Stop: the package stays out until the mismatch is understood. |
| **Mu not filled** | Step `contract`, DapfError `0xfffffffa` (-6), no MMIO at all. |

**Falsifier run:** m1n1 `5a11b077` + Mu 428bab9c + E2d package 0.1.1.1.

| Outcome | Receipts |
|---|---|
| Boots | `detect-ok` as above; no `AispDapf*` values (old package). |
| Same timeout with the filter present | DiagTaken 1, DiagPhase 3, AispDiagDapf slot 0 = `0x11, 1, 0x00b0c000, 0x8, 0x0152ffff, 0x8`. H1 rejected. |
| Same timeout with slot 0 zero | ISP_SYS was cycled before the driver; inconclusive about H1, and m1n1 B is confirmed unsuitable. |

**Stop for any run:**

- any bugcheck;
- an HV abort or UNHANDLED line;
- PACED/STORM.

On any of these, remove the package. Recovery is m1n1 `f22f2186` + Mu `fd94b781`.

## 5. Cross-review of ea912140 (drv-usb, `review-camera-dapf.md`) and the run package

**Run package (replaces 0.2.1.1 for the bench).**

| | |
|---|---|
| Driver | **0.5.1.1** (stage 1, `AISP_DIAG=1`) |
| Commit | `e8f411706f76a1ed313165da76e15a60961283a0` on branch `claude/driver-webcam-dapf-run` = ea912140 + this section's F1/F3/F4/tests only |
| Excluded | The DART-error-baseline (2e283e42) and deadline-wait (7ab29044) lines are **not** in it |
| Location | `.local/experiments/webcam-pkg-dapfrun-e8f41170/stage1-diag/` |
| Build | Signer 35F48BAE (sys and cat); DriverVer = FileVersion = 0.5.1.1; infverif VALID; WDK 26100 `/W4 /WX` + code analysis clean |
| `AppleIsp.sys` | `f06cb458114bc52ec574fdf9abf3a8a181c93e209cb35db19d7ea27c369a36f1` |
| `AppleIsp.inf` | `4bab0035fb8a5a64310855923ac25c63e1198088e49f22fd35206f1453014241` |
| `appleisp.cat` | `3e4eaf290eea3c0f97b5411a76fc03a97e659130d5fd656e0db0f803d9b5b0cb` |
| Mu | unchanged: **MUCAMWIFI002-cam `abadb7e3…`**. The run branch's header copy is synced into the patch; a rebuild of MUCAMWIFI002 with that header is bit-identical (`J313_EFI-mucamwifi002-cam-hdrcheck-run.fd` = abadb7e3). The main-branch header was checked the same way. |
| m1n1 | u-bench `f22f2186` |

**Variable against EXP2675:** still exactly one, "DAPF programmed by the driver from this boot's ADT" (Mu `abadb7e3` + driver 0.5.1.1, together). F1, F3 and F4 add receipts and refusals only:

- F1 records more read-back;
- F3 refuses a power-up with ps_isp_sys off, which on the expected path is on (`AispParentPowerRefusals` 0);
- F4 refuses an IDAP that disagrees with ICFG, which on the expected path agrees.

None of them changes a register write on the expected path.

**Findings.**

| # | Verdict | Change |
|---|---|---|
| F1 | **CONFIRMED, fixed** (e8f41170; main 3886b44c) | Every slot is read back and recorded before the verdict. `AispDapfReadback` = count × 6 dwords (r0, r4, start lo/hi, end lo/hi). `AispDapfError` = `0x100 + first mismatching slot`. A coarse-bounds DAPF (slots 2–15 have non-page-aligned ends) now shows what it stores in one run. |
| F2 | **CONFIRMED, fixed on main only** (e9963999); precedes any stage-2 package; not in the run package (stage 1 fits, about 13.5 KB) | Plans and the DAPF write table move to a per-device `AISP_SCRATCH` (nonpaged, StateLock). Build-time bound: `AppleIsp.ruleset` (WDK DriverMinimumRules + C6262 = error) with `/analyze:stacksize4096`. RED on the old tree: C6262 at `AispHwStartStream` 9856 B and `AispHwPowerUpAndBoot` 9512 B. GREEN at stage 0/1/2. The contract test `test_stack_frame_bound_is_enforced` keeps it. |
| F3 | **PLAUSIBLE, fixed** (e8f41170; main 3886b44c) | `AispHwPowerUpAndBoot` re-evaluates PSTA at every power-up before the first ISP-domain access. On refusal it returns `STATUS_DEVICE_POWER_FAILURE` with nothing powered, and counts `AispParentPowerRefusals`. |
| F4 | **Fixed** (e8f41170; main 3886b44c) | `aisp_dapf_check_machine` runs in the contract: entry 0 must equal ICFG text segment 0 (start and inclusive end), and no entry may overlap identity guest RAM or the low window's backing PA. `AispDapfError` = `0x200 - rc` (`0x206` entry 0 differs, `0x207` RAM overlap); start refused before any MMIO. Host tests cover the accept case, text moved or resized, an entry inside RAM, touching the first RAM byte, ending just below RAM, and the low window. |
| F5 | **Accepted as documented, no change now** | If `InstallAcpiTable` fails after `UninstallAcpiTable`, the camera SSDT is gone for that boot. Windows then has no `APPL0004` device: no driver load, no MMIO, no camera. That is fail-safe, not silent on the bench: the Mu vUART line `AISP: camera SSDT replaced: <status>` shows the error, and the E1-style check (problem code / device present) catches it. A rollback (reinstall the saved original copy on failure) is a small Mu follow-up, not needed for the run. |
| Tests | **Added** (e8f41170) | Decode refusals for count 0, count 33, base 0, base not 16 KiB aligned, version 2, format 2, entry size 48, capacity 31, wrong magic; the unmodified copy still decodes. Host suite on the run branch: 1514 checks; on main, with the other lines: 1709. |

**Expected receipts, revised for 0.5.1.1:**

- `AispDapfEntries` 16; `AispDapfError` 0; `AispDapfProgrammed` 1; `AispParentPowerRefusals` 0.
- `AispDapfReadback` = 96 dwords:
  - slot 0 = `0x11, 1, 0x00b0c000, 0x8, 0x0152ffff, 0x8`;
  - slot 1 = `0x33, 1, 0x0, 0xf, 0xffffffff, 0xf`;
  - slots 2–15 = the ADT entries with r0 `0x31` and r4 1.
- Slot 0 follows the run's own ADT (firmware placement), so F4 already ties it to that boot's ICFG text.
- Everything else as in section 4.

## 6. EXP2687 and run package 0.7.1.1

**EXP2687 (0.5.1.1)**
- The filter was written: all 16 slots hold the plan's r0, r4 and START.
- The read-back check rejected slot 0 (`AispDapfError` 0x100, `AispDapfProgrammed` 0), so no firmware boot was attempted.
- The END register keeps only bits 63:2:
  - `0x80152ffff` reads as `0x80152fffc`, and `0xfffffffff` as `0xffffffffc`;
  - a single-word slot reads start = end.
- START, r0 and r4 read back exactly.

**Read-back rule**
- r0 (low byte), r4 and START are compared exactly.
- END is compared as `(read & ~3) == (plan & ~3)` for every entry, including entries whose end is not 3 mod 4.
- A 4-byte difference still fails.
- What is written is unchanged: the end exactly as the ADT gives it, as m1n1 does.

**Run package**

| | |
|---|---|
| Driver | **0.7.1.1** (stage 1, `AISP_DIAG=1`) |
| Commit | `9d1db4a53b836f060297a7ec1e11c7e1ecbbb9c1` on `claude/driver-webcam-dapf-run` = e8f41170 + the predicate (main line: b5d8bd87, no version bump) |
| Location | `.local/experiments/webcam-pkg-dapfrun7-9d1db4a5/stage1-diag/` |
| `AppleIsp.sys` | `37a1281daa9b937c5695c4533b177243fb5ab4a6c86a14bb56646c6e7715d5b5` |
| `AppleIsp.inf` | `12774df3a4294ad72b877e50c42f4345d509e87050f0d9cd6bf59ad89783c7e7` |
| `appleisp.cat` | `ef1f07c1b0525368aee51794b241a5730e4e97c3a68657d8ed295559db325805` |
| Build | Signer 35F48BAE (sys and cat); DriverVer = FileVersion = 0.7.1.1; infverif VALID |
| Mu / m1n1 | MUCAMWIFI002-cam `abadb7e3` unchanged (the header copy in the patch differs only by a comment and an unused macro) / `f22f2186` |

**Variable against EXP2687:** one, the read-back predicate.

**Expected receipts**
- `AispDapfError` 0, `AispDapfProgrammed` 1.
- `AispDapfReadback` matches EXP2687: END values `…fffc`.
- The boot then reaches the stage-1 handshake: BootPhase > 0, or a `AispDiag*` snapshot with `DiagTaken` 1 if GPIO7 still times out.

**LED rule:** unchanged.

## 7. LED in EXP2666, EXP2675 and EXP2687

**Observation in all three runs:** not observed by the operator. Pavel, 2026-11-17: "не видел горел или нет". This is not "off". EXP2666 is in E2-ANALYSIS.md, "LED (EXP2666)".

**EXP2675 (0.1.1.1, diag) — driver statement, not an observation.**
- The path is the same as EXP2666:
  - `ps_isp_sys` (Mu `_PS0`) and `isp_set0..12` were on;
  - `SENSOR_CLOCK_0_EN = 1` was written;
  - the coprocessor was started;
  - GPIO7 timed out after about 16 s;
  - then shutdown.
- The diag snapshot at the timeout: `AispDiagControl` 0x10, all eight GPIO 0, `AispDiagSensorClockEn` 1, the 13 ISP-local domains on, `AispDiagPsIspSys` 0x20ff.
- Never touched: any command (no channels, so no `CH_START`), `ispsens0..3`, any PMU, I2C or non-ISP GPIO.
- Unknown: what the firmware did during those 16 s.

**EXP2687 (0.5.1.1) — driver statement, not an observation.**
- Order in `AispHwPowerUpAndBoot`:
  1. `AispParentPowered` (`ps_isp_sys` on through Mu `_PS0`);
  2. `aisp_power_on` (`isp_set0..12` on);
  3. `aisp_svc_boot` (software only);
  4. `DapfProgram` wrote the DAPF page and its read-back refused slot 0;
  5. shutdown.
- `aisp_boot_firmware` was never entered, so:
  - `SENSOR_CLOCK_0_EN` was not written;
  - the coprocessor was not started (`CONTROL` never 0x10) and no firmware instruction ran;
  - no command was sent.
- Not touched: the sensor clock, the coprocessor, `ispsens0..3`, any PMU, I2C or GPIO.
- What was powered: `ps_isp_sys` and the ISP-local domains, for the duration of the DAPF writes and the read-back.
- This run would light the LED only if the indicator follows ISP power rather than the sensor (U7 alternative).

## 8. Operator card: Windows block with 0.7.1.1 (2026-11-18, attended)

The bench runs §6: driver 0.7.1.1 (`9d1db4a5`, sys `37a1281d…`), Mu MUCAMWIFI002-cam `abadb7e3`, m1n1 as in §6.

**Павел:**
- Стенд объявляет время T включения устройства камеры за 2 минуты.
- С T−10 с до T+60 с смотреть на верхнюю рамку ноутбука, на место рядом с объективом камеры, где загорается зелёная точка. Стадия 1 с ожиданием занимает не больше ~20 с, потом выключение.
- Сказать одно из двух:
  - «не горел»;
  - «горел с ЧЧ:ММ:СС до ЧЧ:ММ:СС» — время по часам Mac стенда, которые объявляет стенд.
- Ожидается «не горел»: на стадии 1 `CH_START` не отправляется. «Горел» — находка по приватности: линия камеры останавливается.

**Phone observer.** In parallel the bench runs the observer series (`--width 3968`, every 4 s, from T−20 s to T+80 s). It is not counted: the control has not passed yet. Pavel's report is the record of this run.
