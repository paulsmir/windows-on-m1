# CAM-E2 (EXP2666): ISP firmware did not boot — offline analysis

Status: offline, 2026-11-17. Input: the E2 receipt
(`.local/experiments/EXP2665-cam-e1/evidence/appl0004-device-parameters-e2.txt`),
the stage-1 source at the package commit 64fbc53a, m1n1 `c6d10e04`
(`m1n1_windows`) plus the integration tree (`.local/m1n1-wt-int`, `hv.c`,
`hv_camera_isp.c`), the Asahi `isp-fw.c` / `isp-drv.c` / `isp-regs.h` (asahi
branch, read 2026-11-17 for behaviour only; GPL: nothing copied), and the
recorded J313 ADT (E0 tool output of EXP2417/EXP2426).

Labels:

- **OBS**: observed in a receipt, log, ADT or source.
- **HYP**: hypothesis.

## 0. What the receipt says

| Receipt | Value | Reading |
|---|---|---|
| AispBootError | `0xFFFFFFFD` = `AISP_E_TIMEOUT` | OBS |
| AispRevision | `0xb0090` | **OBS**: the read at `aisp_boot.c` (`st->revision`) ran, so the boot reached `aisp_boot_firmware` and the coprocessor block was powered. |
| AispChanCount, AispArgsOffset, AispExtraSize, AispTableIova | 0 | **OBS**: these are read only after the first GPIO7 answer. |
| AispBootPhase | 0 | **Artifact, not a phase.** `fail()` sets FAILED, then `AispHwShutdown` → `aisp_shutdown` sets `st->phase = OFF`. The receipt is written after that. Fixed for diagnostics: `AispDiagPhase` keeps the failing phase. |
| AispIspIrqs | 0 | **Not evidence.** Stage 1 never connects an interrupt; `IoConnectInterruptEx` runs only in stage 2 (`driver.c`). |

Only one `AISP_E_TIMEOUT` exit is possible before those four values are read:

- `asc_reset` failing returns `AISP_E_STATE`, so the ASC **did** reach WFI after reset (OBS).
- A revision mismatch returns `AISP_E_REVISION`.
- A mapping failure returns `AISP_E_NOMEM`.

So the failing point is the **stage-1 wait for the first GPIO7 magic**:
`drivers/webcam/protocol/src/aisp_boot.c:179-180` (line numbers as of 61ea7974).

## 1. The waiting point, side by side

| | Ours (stage 1) | Asahi `isp-fw.c` | m1n1 `proxyclient/m1n1/fw/isp/isp_base.py` |
|---|---|---|---|
| Register | GPIO7 = coproc `+0x2104170 + 0x1c` (`aisp_reg_gpio(soc, 7)`) | `ISP_GPIO_7` (gpio block `+0x1c`) | `ISP_GPIO_7` |
| Value | `0x8042006` (`AISP_FW_ACK_MAGIC`) | `0x8042006` | `0x8042006` (`:334`) |
| Budget | 1000 polls, `stall_us(1000)` each. Windows uses `KeDelayExecutionThread`, so ≥ 1 s, and up to ~16 s at a 15.6 ms tick. Then one final read (`aisp_boot.c:94-101`). | `ISP_FIRMWARE_MAX_TRIES` 1000 × `mdelay(ISP_FIRMWARE_MDELAY` = 1 ms), so ~1 s, in `isp_firmware_boot_stage1` | 100 × 10 ms = 1 s (`:333-338`) |
| GPIO7 write after the run | no (cleared before the run) | no (all GPIO0-7 = 0 before the run) | yes: `GPIO_7 = 0` right after `asc.boot()` (`:332`) |
| On timeout | `fail()`: mailbox IRQ enable 0, CONTROL 0, then shutdown powers the ISP-local domains off | `-ENODEV`; goes to `garbage_collect`, CONTROL is not written, `pm_runtime_put_sync` | assert |

The stage-1 order is the same in all three:

1. sensor `CLOCK_EN = 1` (`+0x2104190`);
2. `isp_reset_coproc`: EDPRCR `0x2`; FABRIC 0..3 `0xff00ff`; IRQ_MASK 0..5 `0xffffffff`; busy `0x818`/`0x81c` ×128; WFI poll ×1000;
3. GPIO0..7 = 0;
4. mailbox IRQ enable = 0;
5. CONTROL = 0, then CONTROL = `0x10`.

Ours: `aisp_boot.c:166-175`; Asahi: `isp_firmware_boot_stage1` + `isp_reset_coproc`.

**Steps the working paths take before this point that E2 did not:**

| # | Step | Linux path (m1n1 kboot + Asahi) | m1n1 experiment (`isp_base.py`) | E2 (u-bench m1n1 + Mu 428bab9c + stage 1) |
|---|---|---|---|---|
| a | **DAPF**: 16 filter entries from ADT `dart-isp` `filter-data-instance-0` written at `reg[5]` | `kboot.c:2813` `dapf_init_all` → `dapf.c:87-137`. Runs right before the kernel. The recursive power-enable leaves ISP_SYS on (camera m1n1 review). | `write_dapf_tunables` (`:193-208`), every boot, after `power_on` | **none**. u-bench has no `HV_CAMERA_ISP_DAPF` (`hv.c:238-241` is gated on it; only the `b-camdapf` build has it). Mu and the driver do not program it. |
| b | Fabric tunables (`+0x00`, `+0x40`, `+0x44`, `+0x400`, `+0x600`, `0x738..0x858`, `+0x900`, `+0x410..0x430`, `+0x8000`, `+0x920`) and `POWER_UNK` 0..2 | not written (Asahi; `tunables_static.c` has no ISP entry) | `write_fabric_tunables` / `write_unk_power_tunables` (`:169-191`) | not written. Kept as `aisp_apply_m1n1_tunables`, unused. |
| c | DART tunables on dart1/dart2 (`+0xfc`, `+0x20`, `+0x34`, `+0x60`, `+0x68`, `+0x6c`, `+0x100`, `+0x13c`, `+0x2f0`) | not written (Linux `apple-dart`: TCR/TTBR per instance only) | `write_dart_tunables` (`:210-239`) | not written (our `DartInit` = the m1n1 `dart_init` subset: stream enable, TTBR0, TCR) |
| d | Firmware text/data DART mapping | `kboot.c:2772` `dt_reserve_asc_firmware(..., remap=false)`: IOVA = `seg.iova` (`kboot.c:1764`), so text at 0 and data at 0xa24000 on all three ISP DARTs | `iomap_at(text_iova/data_iova)` (`:310-311`) | same IOVAs, all three DARTs (`hw.c` `DartMap` per `seg[i].iova`) |
| e | Heap | `isp.c` `isp_init`: `top_of_memory_alloc`, IOVA seg end .. heap_top (13.5 → `0x1000000`) | `memalign` + zero, `0xa30000` (12.3) | `map_new` zeroed guest RAM, seg end .. heap_top of OS fw 3 (13.5) |
| f | Power | DT `power-domains`: ps_isp_sys parent, then ps_isp_set*, ascending (`apple_isp_power_up_domains`) | `pmgr_adt_clocks_enable(isp, dart-isp)` + PS `0x00..0x60` = 0xf | Mu `_PS0` (ps_rmx, ps_isp_sys), then `aisp_power_on` PS 0..12 = 0xf with actual-state poll |
| g | RVBAR / start address | not written (`ISP_COPROC_RVBAR` defined, unused) | not written | not written |
| h | "pre-loaded" handling | none: the `0xfeedbabe` reuse block is `#if 0`, so Asahi always resets | none | none |

Only (a) separates E2 from **both** working paths.

- (b) and (c) are written by the experiment only, and Linux works without them.
- (d)–(h) are equal in substance.

## 2. Candidate causes

Relevant observations:

- **O1.** Stage-1 GPIO7 timeout. The ASC was in WFI after reset and the revision read worked (receipt, §0).
- **O2.** No DAPF was programmed anywhere on this boot path (§1a).
- **O3.** In the recorded ADT, `segment-ranges`:
  - **text:** `remap == phys` (`0x800b0c000`);
  - **data:** `remap = 0xf00a24000`.

  DAPF entry 0 is exactly the text physical range. Entry 1 is the window `0xf00000000..0xfffffffff`, and data's remap lies inside it. ADT: `isp pre-loaded = 1`.
- **O4.** E0 (EXP2654): ps_isp_sys was 0/0 at m1n1 time. ISP_SYS was off before guest entry, so whatever iBoot left in the ISP_SYS domain was not carried over (HYP: the DAPF contents included).
- **O5.** The DART interrupt is not routed on u-bench, and stage 1 has no ISR anyway. A DART fault would not appear anywhere in E2.

Ranking:

| Rank | Cause | For | Against |
|---|---|---|---|
| 1 | **H1. The DAPF is unprogrammed and blocks the coprocessor's non-DART accesses.** HYP: the ASC fetches `__TEXT` at its physical address (`remap == phys`) through the filter, and reaches `__DATA` via the `0xf…` remap window; with no filter entries, the first fetch or store is refused and the firmware never reaches the GPIO7 write. | O2, O3, O4. It is the only step that separates E2 from both working paths. The firmware text range is the exact content of filter entry 0. | That the ASC uses the remap address and that an empty DAPF denies access are inferences, not measurements. |
| 2 | **H2. ISP DART translation fault** (wrong PTE/TTBR/TCR, an instance not enabled, or the dart1/dart2 tunables being needed). | O5: nothing in E2 can exclude it. Our DART code ran on hardware for the first time. | The mapping is designed equal to Linux (IOVAs, three instances); the format is from m1n1 `dart_t8020`; check-then-commit is host-tested. Linux works without the dart1/dart2 tunables. |
| 3 | **H3. The ASC was not started** (CONTROL `0x10` not latched, or a start address lost in the ISP_SYS power cycle). | O4. | Asahi releases with the same write and never writes RVBAR, including after its own deliberate power cycle. |
| 4 | **H4.** The experiment's fabric/`POWER_UNK` tunables are required. | The m1n1 experiment writes them. | Linux works without them. |
| 5 | **H5. Pre-loaded image not intact** (`__DATA` mutated since iBoot). | — | First ISP boot of this power cycle; the segments are outside guest RAM; nothing in m1n1 writes them. |
| 6 | **H6. Too short a budget.** | — | Ours is ≥ Asahi's. |

**The single read-only observation that splits H1 from H2:** the ERROR
register (`+0x40`) of the three ISP DARTs, read at the timeout while the ASC
still runs:

- **H2** predicts `ERROR_FLAG` (bit 31) with a fault address inside the firmware map (`< 0xe54000`).
- **H1** predicts 0 on all three.

The DAPF slot-0 readback, taken at the same moment, confirms H1's precondition:

- all zero: unprogrammed;
- equal to the ADT entry (`r0 = 0x11`, start `0x800b0c000`, end `0x80152ffff`): **H1 is rejected**.

## 3. The diagnostic build (stage 1, AISP_DIAG = 1)

**Build identity**

| | |
|---|---|
| Commit | `61ea7974f3bf6ecc9eeafdd60eecf125d40f1740` |
| Package | `.local/experiments/webcam-pkg-diag-61ea7974/stage1-diag/` |
| DriverVer / FileVersion | `0.1.1.1` |
| Signer | 35F48BAE |
| Toolchain | Inf2Cat 10_NI_ARM64; infverif VALID; WDK 26100, `/W4 /WX`, code analysis |
| `AppleIsp.sys` | `24af068ce6dff5f86857d9798d46bb5111f3df15b80d72b0bbf94019da2c6485` |
| `AppleIsp.inf` | `7c12f177df8fa5f8a7ef5c94fc826ac054806ef8b0742ccfa3a1d29862b49208` |
| `appleisp.cat` | `aaec8f1091423aaf56e9fc37f92e9aef4e7d041639a2d02b76bcc955d4fa44fa` |

**Behaviour.** It is the same stage 1:

- one start, no extra step, no extra write, LED rule unchanged;
- `test_boot_diag_snapshot` proves the boot's write sequence (FNV hash over every `(offset, value)` write) is identical with and without the snapshot, at each of the three handshake stages.

At the failing step, before the halt, it **reads**:

- the core registers (`aisp_diag_snapshot`);
- the three ISP DARTs;
- the DAPF page and the PMGR page. These two are outside `_CRS`: mapped read-only and unmapped right after. Addresses come from `aisp_diag_tables.c` and are checked against `config/j313-isp.json`.

Under the HV, `/arm-io` is pass-through (`hv/__init__.py:1786`) and the PMGR hooks cover only UART/ATC.

**Predicted receipts.** Value names are under the device's `Device Parameters` key.

| Receipt | H1 DAPF | H2 DART | H3 not started | H6 slow / other |
|---|---|---|---|---|
| AispDiagTaken / AispDiagPhase / AispDiagError | 1 / 3 (STAGE1) / -3 | same | same | same |
| AispDiagElapsedUs | ≥ 1 000 000 | same | same | same |
| AispDiagGpio (8 dwords) | GPIO7 = 0, the rest 0 | GPIO7 = 0 | 0 | GPIO7 = `0x8042006` (late answer), or another non-zero word = the firmware ran and reported |
| AispDiagControl | `0x10` | `0x10` | not `0x10`: the write did not latch | `0x10` |
| AispDiagStatus | `status & 3 == 0`: left WFI (running, or stuck in an exception) | `& 3 == 0` | `& 3 != 0`: still in WFI, the `0x22`/`0x2a` reset values | — |
| AispDiagMboxIrqStatus | 0 | 0 | 0 | non-zero: the firmware raised a mailbox interrupt |
| AispDiagDart (3 × ERROR, ADDR_LO, ADDR_HI, TCR, TTBR0) | ERROR 0 on all; TCR `0x80`; TTBR0 = `0x80000000 \| L1>>12` on all three | ERROR bit 31 set; ADDR in `0..0xe54000` = the faulting IOVA; or TCR/TTBR0 not as written (DART config lost) | ERROR 0 | ERROR 0 |
| AispDiagDapfMapped / AispDiagDapf (slot 0, slot 1 × r0, r4, start lo/hi, end lo/hi) | 1 / slot 0 all zero (unprogrammed) | if slot 0 equals ADT entry 0 (r0 `0x11`, r4 1, start `0x800b0c000`, end `0x80152ffff`), H1 is rejected | any | any |
| AispDiagPs (13 dwords) / AispDiagPsIspSys / AispDiagPsRmx | actual state `[7:4] = 0xf` on all | same | same | not active: a power cause, outside H1–H6 |

**Stop.** Any bugcheck or HV abort line on the diag reads means removing the
package. The DAPF/PMGR reads are the only new accesses, and both pages are
powered and readable while the revision read succeeds.

## 4. E3 first?

- **No, for visibility.** The diag build reads the DART error registers directly, so routing AIC 251 (u-cam `1f2dfaf2`) adds nothing for stage 1. Stage 1 connects no ISR, so a routed DART line stays disabled at the vGIC.
- **Keep one variable.** The next camera run should be this package on the same u-bench m1n1 + Mu 428bab9c. Only the package changes (0.1.1.0 → 0.1.1.1, receipts only).
- **Sheet order: E2d is inserted before E3.** E3 (m1n1 variable) stays as written but is pointless while E2 fails: its pass criterion needs a booted firmware.
- **Stage 2 is not affected but has a caution.** With 251 routed, stage 2 connects both lines to `AispIsr`, and a DART fault is not handled yet (DESIGN.md U10). A latched DART error would be a level interrupt the ISR never clears. Stage 2 on u-cam therefore needs U10 first.

**If E2d confirms H1** (DART ERROR 0, DAPF slot 0 zero), the fix is DAPF
programming inside the driver's power window, as in `DAPF.md` option A:

- Mu `IDAP` buffer + `_CRS` window + core plan + the driver step;
- not the hypervisor (option B was rejected);
- not `HV_CAMERA_ISP_DAPF` (programs before guest entry, and ISP_SYS may be cycled before the driver runs; E2d's `AispDiagPsIspSys` and the DAPF readback show whether it was).

A faster falsifier would be one boot of the existing `b-camdapf` m1n1 image with this same diag package. It is valid only if `AispDiagDapf` slot 0 then reads back programmed. Two caveats:

- that image (`m1n1-int-628318e7-camdapf.macho`, `.local/experiments/m1n1-integration/artifact`) is built from integration commit 628318e7, not the u-bench line, so it changes more than the DAPF;
- it changes the m1n1 variable, so it is the architect's call.

## LED (EXP2666)

**Observation:** not observed by the operator. Pavel, 2026-11-17: "не видел горел или нет". This is not "off".

**Driver statement, not an observation.** Source: the stage-1 path at 64fbc53a, `AispHwPowerUpAndBoot` → `aisp_boot_firmware`.

What the driver touched:
- Mu `_PS0` raised `ps_isp_sys`.
- The driver turned on the ISP-local domains `isp_set0..12` (`aisp_power_on`).
- It wrote `SENSOR_CLOCK_0_EN = 1`.
- It reset and started the ISP coprocessor (`CONTROL` 0 → 0x10).
- It waited about 16 s for GPIO7, then shut down: `CONTROL = 0` and the domains off.

What the driver never touched:
- any command: the command channels exist only after the stage-1 answer, so no `CH_START` and no sensor query was possible;
- the PMGR sensor domains `ispsens0..3` (main PMGR +0x180..+0x198);
- any GPIO or pin outside the ISP's own eight GPIO mailbox registers;
- any PMU or I2C.

What the driver cannot state: what the firmware itself did on the coprocessor during those 16 s. The firmware owns the sensor supplies, reset and I2C (DESIGN.md §2.5).
