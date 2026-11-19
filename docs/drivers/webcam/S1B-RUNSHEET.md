# Camera S1b: run sheet (ISP interrupt path live, camera off)

Status: prepared offline 2026-11-19. It runs the day the m1n1 image of `CAMERA-S1B-M1N1-REQUEST.md` exists (architect's notes folder). Plan: STAGE2-PLAN.md §3.

## Artifacts

| What | Value |
|---|---|
| Driver | **0.8.1.3** = stage 1 + diag + irq, commit `5cd17f32d709354519a6b541b0b2ca285ba56222` (main line `claude/driver-webcam-8e1efe`) |
| Location | `.local/experiments/webcam-pkg-5cd17f32/stage1-diag-irq/` (SHA256SUMS in the parent) |
| `AppleIsp.sys` | `51d31a9d1cf633864a2d1d3468af266c97002b68a0969463d553d3c12c207dff` |
| `AppleIsp.inf` | `5f00c163749a5477960ec4118697542e841f5df054f473b95d1e32e835b50c00` |
| `appleisp.cat` | `51bd0624938f5ddd1598512998a0d18121dfd4f911ed738dfcd0e8b16b14b47e` |
| Superseded, do not install | `webcam-pkg-s1b-c7046e1c` (same version 0.8.1.3, sys `6c5a2f64…`, built before the SHAREDMALLOC receipts and the DART-fault re-arm) |
| Signing | 35F48BAE (sys and cat); DriverVer = FileVersion = 0.8.1.3; infverif VALID |
| m1n1 | contract-v2 81c450e2 standing flags + `HV_CAMERA_ISP=1`, no `HV_CAMERA_ISP_DAPF`. **Hash from the m1n1 line; not yet built.** |
| Mu | MUCAMWIFI002-cam `abadb7e3` (EXP2740) |
| Recovery | m1n1 `f22f2186` + Mu `abadb7e3` without the package, or the standing pair |

## Variable against EXP2740

**The variable is "ISP interrupt path live".** The m1n1 routes (246, 251) come together with the driver's connect before detection and its ISR. Neither half alone changes any receipt.

The package also brings the main-line changes since 0.7.1.1. Each has its own offline test, and each is read from its own receipt:
- F2: plans moved off the stack;
- deadline waits;
- DART ERROR baseline + clear (`AispDartErrorAtInit`);
- the END predicate;
- the DART fault service (`AispDartFaults`).

The contract-v2 base itself was validated as step (b) of EXP2753.

## WHY THIS HYPOTHESIS

1. EXP2740 booted the firmware and detected the sensor with `AispIspIrqs` 0. Stage 1 connects no interrupt, and u-bench routes neither line. Every stage-2 frame arrives as a BUF_T2H doorbell, so the interrupt path is the next untested dependency.
2. `mbox_irq_enable` is set to ALL at the end of boot (`aisp_boot.c`), so the detection replies (`CONFIG_GET`, `CH_INFO_GET`, then `SUSPEND`) raise the ISP line without any sensor channel.
3. m1n1 81c450e2 `hv_vgic.c:652-666` unmasks an AIC line only for a registered route. `hv_camera_isp.c` registers 246 and 251 after checking the ADT.

## Steps

1. **BEFORE entry** in `investigation/EXPERIMENTS.md`: this sheet's hashes plus the m1n1 hash.
2. Check the observer. Pavel watches the indicator until the phone control has passed (LED-OBSERVER-CARD). The bench announces T, the device enable, 2 min ahead.
3. Launch the pair. Gate: `HV: camera ISP routes status=0 ISP AIC 246 -> vINTID 246, DART AIC 251 -> vINTID 251`, plus `CONTRACT_BUDGET cp2 maps=61/61 routes=15/15`.
4. Install 0.8.1.3 at T (same procedure as EXP2740) and read the receipts at T+30 s and T+70 s.
5. Remove the package; the dump-first rule applies on any bugcheck.

## Expected receipts (pass)

| Receipt | Expected | Why |
|---|---|---|
| AispStep / AispStatus | `detect-ok` / 0 | as EXP2740 |
| AispIrqConnect | 0 | `IoConnectInterruptEx` succeeded |
| AispIspIrqs | **≥ 1**; preregistered note if > 64 | doorbells after READY, from detection and the suspend handshake |
| AispDartFaults / AispDartFault | 0 / all zero | DAPF programmed, DART translation as in EXP2740 |
| AispSmMallocs / AispSmFrees | recorded (any) | firmware requests during boot and detection; first measurement |
| AispDartErrorAtInit | read and recorded; any value | baseline before the clear |
| AispDapfError / AispDapfProgrammed | 0 / ≥ 1 | as EXP2740 |
| FirmwareBoots, Revision, ChanCount, Channels, SensorVersion | 1, 0xb0090, 7, 1, 0x248 | as EXP2740 |
| BootPhase / BootError / DiagTaken | 0 / 0 / 0 | |
| QuiesceTimeouts / SvcFaulted | 0 / 0 | |

**HV log:**
- `HV: IRQ route enabled vINTID=246 AIC=246` and `vINTID=251 AIC=251` at the connect, if the transition log lets them through;
- no `IRQ PACED`, `IRQ STORM` or `UNHANDLED` for 246 or 251;
- `BUGCHECK code=0` at the restart.

**Indicator:** observed **dark** throughout, because no `CH_START` exists in a stage-1 build.

## Fail criteria and what each one means

| Observation | Meaning | Next |
|---|---|---|
| `AispIrqConnect` ≠ 0 | `_CRS` interrupt resources not accepted | ACPI `Interrupt` descriptors vs the m1n1 vINTIDs |
| `AispIspIrqs` 0, receipts otherwise OK | the route is not delivered or not unmasked | HV log route lines; m1n1 line |
| STORM or PACED on 246 | the acknowledge does not lower the line | compare the ISR acknowledge register (`+0x21043fc`) with Asahi |
| STORM or PACED on 251, or `AispDartFaults` > 0 | a DART fault | `AispDartFault` instance, ERROR and ADDR decode (t8020 word) |
| bugcheck in `AispIsr` | an access with the gate wrong | dump first |
| detection receipts differ from EXP2740 | the interrupt path disturbs the polled command path | stop and analyse |
| **indicator lit** | **privacy finding: stop the camera line** | PRIVACY.md |
