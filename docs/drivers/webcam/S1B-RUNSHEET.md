# Camera S1a2 + S1b: run sheets (camera off)

> **Rev 5, 2026-11-20 (after EXP2800):** packages **0.16.1.1 / 0.16.1.3** (`.local/experiments/webcam-pkg-v16-35ef20d5/`, commit `35ef20d5`; sys `21e15a97…` / `f29f34b5…`). Each start must be armed at T:
>
> ```
> reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0004\0\Device Parameters" /v AispArm /t REG_DWORD /d 1 /f
> ```
>
> - **S1b m1n1 = `m1n1-7737b19e-cam.macho`**, sha256 `26e5e1dfc2b4cb267d190be60e39aab929ab2b8d772607939e9b0622b0b2a5b0` (`.local/experiments/m1n1-integration/pace-optin/artifact/`). It is 4dc2bcce plus the IRQ_PACE opt-in for 246 and 251, and **replaces 4dc2bcce**. Budget 61/15.
> - **Every camera package is removed and verified before any reboot that is not an observed step.** S1b boots the 7737b19e pair with no camera package installed.
> - **S1b pass adds:** `AispArmed` = 1, `AispIrqStorms` = 0, `AispDartStatusAtStart` recorded, no `IRQ STORM` and no `IRQ PACED` line for 246/251.
> - **S1b stop:** any `IRQ PACED` or `IRQ STORM` line for 251, or `AispIrqStorms` ≥ 1.
> - Details: `CAMERA-EXP2800-REPORT.md` (architect's notes).

> **Rev 4, 2026-11-19 evening:** tonight's runs use **0.12.1.1 / 0.12.1.3** (`webcam-pkg-v12-708ea71a`, commit `708ea71a`). The pass lines below are unchanged except the DAPF line: `AispDapfVerifyPass` = 1, `AispDapfVerifiedSlots` = 16. The 0.10 hashes in the table below are superseded. Order and the S2a/S2/S3 steps: `NIGHT-2026-11-19.md`.

Status: prepared offline 2026-11-19. Revision 2 replaces the bundled single step of revision 1 (architect's decision 2026-11-19).

**ATOMIC CONTRACT: none between the main-line fixes and the interrupt path — they are separate steps.** The main-line fixes do not need the interrupt path, and the interrupt path does not need them. So they run first, alone, on EXP2740's pair (S1a2); then the interrupt path runs alone (S1b).

Inside S1b there is one **ATOMIC CONTRACT: "m1n1 route + driver connect".** Reason: a routed line without a connected ISR stays masked at the vGIC (`hv_vgic.c:652-666`, unmask only on the guest's ISENABLER), and a connected ISR without a route never fires. Neither half alone changes any receipt, so neither is observable alone.

Every step boots the ISP firmware, so the **indicator must be observed**: by Pavel until the phone observer's control has passed. Expected **dark** in both steps; no `CH_START` exists in a stage-1 build. Lit = privacy finding, stop the camera line (PRIVACY.md).

**Indicator evidence for the 0.10.1.x packages: not observed.** EXP2740 observed dark with 0.7.1.1 only; nothing about 0.10.1.1 or 0.10.1.3 has been seen on hardware. "Dark" below is the pass criterion the operator checks, not a result.

**Diagnostic receipts stay on the bench.** Both packages are diagnostic builds, so their receipts carry firmware physical addresses and register snapshots. They stay in `.local` on the bench Mac; only counts, status codes and pass/fail go into EXPERIMENTS.md or CHANGES.csv.

## Packages (one source, commit `91f279769fb966bb36e5feee82851554d487eb83`; registry `drivers/webcam/windows/PACKAGES.json`)

| Step | Version | Location | `AppleIsp.sys` | `.inf` | `.cat` |
|---|---|---|---|---|---|
| S1a2 | **0.10.1.1** stage 1 + diag | `.local/experiments/webcam-pkg-v10-91f27976/stage1-diag/` | `8c80eded0b4066f3e79cd66849268113fd15fa20c664ddd1d3b12935fbca7cc1` | `5f9d930c…` | `ff1c158b…` |
| S1b | **0.10.1.3** stage 1 + diag + irq | `…/stage1-diag-irq/` | `f514dcc280acc516cf24ecc86aa32d302b3116b4677e8b7892d3fd24a86f663b` | `5bcd09be…` | `b25a2e27…` |

- Both packages: signer 35F48BAE (sys and cat), DriverVer = FileVersion, infverif VALID, and the same source. The only difference is the build flag `AISP_IRQ`.
- **Withdrawn or superseded, do not install:** every 0.8.x and 0.9.x package, all under `.local/experiments/webcam-withdrawn/`.
- 0.10 carries the privacy review fixes P1–P8.

## S1a2: the main-line fixes, alone

- **Pair (rev 3, owner's rule 2026-11-19: Wi-Fi and Bluetooth up in every launch):**
  - m1n1 = **standing-v2** `m1n1-81c450e2-standing.macho`, sha256 `68993d140c8fe68b24470f9c920698ca955dae1acdb6e6f40bd10919c6be2920` (STANDING.json; validated in EXP2753), not EXP2740's `f22f2186`;
  - Mu = MUCAMWIFI002-cam `abadb7e3` (= MUCPCWIFI001 `fd94b781` + the camera DXE/SSDT; Wi-Fi and AGX tables identical, mu-build-info.json).
  - The standing launcher, its knobs and its Wi-Fi/BT gates apply unchanged.
- **Variable against EXP2740:** package 0.7.1.1 → 0.10.1.1, without the interrupt path. EXP2740's m1n1 `f22f2186` → standing-v2 `68993d14` is the owner's standing profile (validated in EXP2753 with the Wi-Fi/BT gates) and adds no camera feature. A detection difference therefore points at the package first.

**WHY THIS HYPOTHESIS:** EXP2740 passed stage 1 with 0.7.1.1. The main line since then carries changes that each have an offline RED→GREEN, and none of them needs interrupts:
- F2: plans moved off the stack, C6262 bound;
- deadline waits;
- the DART ERROR baseline with read-then-clear;
- the DART fault service (inert in stage 1 without a connect);
- the SHAREDMALLOC counters;
- the privacy review fixes P1–P8 (session sequencer, scrub, receipts without identifiers, setfile state).

Before any of them ships under the interrupt step, they must reproduce EXP2740 on its own pair.

| Pass line | Expected | Fix it checks |
|---|---|---|
| AispStep / AispStatus | `detect-ok` / 0 | everything (EXP2740 shape) |
| FirmwareBoots, Revision, ChanCount, Channels, SensorVersion | 1, 0xb0090, 7, 1, 0x248 | unchanged boot |
| AispDapfError / AispDapfProgrammed | 0 / 1 | END predicate, as EXP2740 |
| AispDartErrorAtInit | recorded (any value, 3×3 words) | DART baseline clear: first measurement |
| AispSmMallocs / AispSmFrees | recorded (any) | counters: first measurement |
| AispSensorSerialRead / AispSensorSerialLength | 1 / recorded; **no** `AispSensorSerial` value exists any more | P5 (no identifiers in receipts) |
| AispSetfileState | 0 (absent; no setfile is installed) | P7 |
| AispIrqConnect / AispIspIrqs / AispDartFaults | 0 / 0 / 0 | no interrupt path in this build |
| BootError / DiagTaken / QuiesceTimeouts / SvcFaulted | 0 | deadline waits did not fire early |
| No bugcheck, device OK at T+30 s and T+70 s, clean removal | — | F2 (stack) and teardown |
| Indicator (pass criterion; evidence for 0.10.1.1: not observed) | dark, observed by the operator | — |

**Fail:** any EXP2740 receipt differs, any bugcheck, or DiagTaken 1. The first differing receipt names the fix.

**Recovery:** remove the package (EXP2740 procedure); the standing pair `68993d14` + `fd94b781`.

## S1b: the interrupt path, alone (after S1a2 passed)

- **Pair:** m1n1 = contract-v2 81c450e2 with the standing flags + `HV_CAMERA_ISP=1` = `m1n1-81c450e2-standing-cam.macho`, sha256 `4dc2bcce6806421c86fbe26465e00ea24e689101b752a895526a1a50820505a7` (`.local/experiments/m1n1-integration/contract-v2-cam/artifact/`, SHA256SUMS beside it; proxy client = archive 81c450e2 `proxyclient` + `tools`) + Mu `abadb7e3`.
- **Variable against S1a2:** the atomic contract "route + connect":
  - m1n1 `68993d14` → `4dc2bcce`. Same tree 81c450e2 and the same flags plus `HV_CAMERA_ISP=1`. The flag-off control built in the same run is byte-identical to standing `68993d14` (`contract-v2-cam/matrix.txt`).
  - package 0.10.1.1 → 0.10.1.3 (same source, `AISP_IRQ`).
- **Review state of the image:** `HV_CAMERA_ISP` (`hv_camera_isp.c`, unchanged since 649487cf) was reviewed GO as "m1n1 A" (`review-camera-m1n1.md`, drv-usb, 2026-11-17). Contract v2 was reviewed GO (`review-launch-contract-v2.md`). The m1n1 line built the image and confirmed the unrouted-vINTID reading.

**WHY THIS HYPOTHESIS:**
1. Every stage-2 frame arrives as a BUF_T2H doorbell, so the interrupt path is the next untested dependency.
2. `mbox_irq_enable` = ALL at the end of boot, so detection replies raise AIC 246 without any sensor channel.
3. m1n1 `hv_camera_isp.c` registers 246/251 after an ADT check, and the vGIC unmasks on the guest's enable.

**Gate before install:** `HV: camera ISP routes status=0 ISP AIC 246 -> vINTID 246, DART AIC 251 -> vINTID 251` and `CONTRACT_BUDGET cp2 maps=61/61 routes=15/15`.

| Pass line | Expected |
|---|---|
| everything of S1a2 | identical (same source) |
| AispIrqConnect | 0 |
| AispIspIrqs | **≥ 1**; note if > 64 |
| AispDartFaults / AispDartFault | 0 / zero |
| HV log | the 10 s census `HV: IRQSTAT … v246=n` with n ≥ 1 in a window after the install (hypervisor-side delivery; it lists the top 8 per window, so a quiet 251 may be absent); no PACED, STORM or UNHANDLED for 246/251; `BUGCHECK code=0` at restart. The `IRQ route enabled` lines are **not** a criterion: the counter is shared and used up by the standing boot |
| Indicator (pass criterion; evidence for 0.10.1.3: not observed) | dark, observed by the operator |

| Fail | Meaning | Next |
|---|---|---|
| AispIrqConnect ≠ 0 | `_CRS` interrupts not accepted | ACPI descriptors vs vINTIDs; HW-MEASUREMENTS A2 |
| AispIspIrqs 0, otherwise as S1a2 | route not delivered or not unmasked | IRQSTAT v246 > 0 means the guest side, v246 absent means the route; m1n1 line (unmask evidence would need a small m1n1 change) |
| STORM/PACED on 246 | the acknowledge does not lower the line | ISR ack register vs Asahi |
| STORM/PACED on 251, or AispDartFaults > 0 | a DART fault | decode `AispDartFault` |
| bugcheck in `AispIsr` | gate wrong | dump first |
| any S1a2 receipt differs | the interrupt path disturbs the polled command path | stop and analyse |
| indicator lit | privacy finding | stop the camera line |

**Recovery:** the standing pair `68993d14` + `fd94b781` without the package (or S1a2's pair).
