# Camera — preregistered run sheets (hardware-ready, not run)

Status 2026-11-17: every artifact below is built and hash-recorded; nothing
has run on hardware. These sheets take the CAM-E* drafts in
`EXPERIMENTS_BEFORE.md` and fill in the artifacts. Run them in this order and
one at a time. Each run changes exactly one artifact against the run it
follows. An experiment ID (`t2d-next`) is taken only when the run is
scheduled, after the GPU gate (GPU within 5 % of macOS) opens. The bench is
the standard in `.local/experiments/BENCH-M1N1.json`.

## Fixed artifacts

| Name | Path (`.local/experiments/…`) | SHA-256 |
|---|---|---|
| bench m1n1 (recovery) | `m1n1-benchint-54c329a4/m1n1-benchint-54c329a4-scale.macho` | `6a9c2435257e20bacbe078e54d71e0dfd79101c3ea3ac739b3eed8dac13e209f` |
| bench Mu (recovery) | `MUCPC001-d9fe3a34/J313_EFI-mucpc001.fd` | `d9fe3a3483663f355e341c79f52f5a7a6eca25d6e726b9bce9138552765e8238` |
| Mu camera candidate | `MUISP001/J313_EFI-muisp001-cam.fd` | `b9ad298e544790d50231d2b67ce2e5aa521a8fe2017b99ed3e32a76ae7de14f1` |
| Mu default rebuild (= bench) | `MUISP001/J313_EFI-muisp001-default.fd` | `d9fe3a34…8238` (identical) |
| camera SSDT (in the Mu image) | `MUISP001/acpi-cam/J313AppleIspSsdt.aml` | `046b2a9aeaf23da04b539806822b14437b401705116e867a11e47de90f0d5f25` |
| Mu DXE `AispCameraAcpiDxe.efi` | `MUISP001/acpi-cam/AispCameraAcpiDxe.efi` | `7cc3b5531ae0ba3ba69d7358c103f968af1b05a7d166ab1014b3bcee5f53b606` |
| m1n1 A (routes) | `m1n1-webcam-cec68a61/m1n1-webcam-cec68a61-A.macho` | `a0d8df060f2c584ee0a82913a8d733b574b032fb1cddc29115ab3b6380ba72e4` |
| m1n1 B (DAPF) | `m1n1-webcam-cec68a61/m1n1-webcam-cec68a61-B.macho` | `f3b79c455b41fb39c6697876fbc9cbf9a8057c94a6211efb3e8b4d622ccbb4cd` |
| m1n1 ctl (no camera flag) | `m1n1-webcam-cec68a61/m1n1-webcam-cec68a61-ctl.macho` | `21cf31aae92e377ea706f8921b4f1a1bcb7a486f1c05c2d3993f0936be2ba9fd` |
| AppleIsp stage 0 (0.1.0.0), **superseded for hardware** | `webcam-pkg-37ad361a/stage0/` sys / cat | `9762e3115895f2eecaf1d44472f632e5e63a5f9ad893c94de34fbb68fe4dd3c4` / `876308e647b5a9aeee1bfc50dacbb7c6160d81956bf7fe1a15cb6bec0c543404` |
| AppleIsp stage 1 (0.1.1.0), **superseded for hardware** | `webcam-pkg-37ad361a/stage1/` sys / cat | `f785d7c95e44416367cca628ead8f2fe45d185171b57cdfec151e26ba06a32c9` / `72ae2ca0022f485a91def04ab1b2a4e87a03b574d4e421b09e4dec343cb8a293` |
| AppleIsp stage 2 (0.1.2.0), **superseded for hardware** | `webcam-pkg-37ad361a/stage2/` sys / cat | `68137e64c9a1e0d1d27ccdac87b23d2dfd9aabab0f7b38be1b18424a47fa6e0b` / `c1c86fde16025c14ed515b6879bfaf75071a106a1689c3214b0c4c5327cb65b0` |
| capture probe | `webcam-pkg-37ad361a/aisp-capture.exe` | `8961f542c11a62242bd8d90ba510d298744b8d87ce9371c9a63b1f3ee55b1abb` |

**Tonight (2026-11-17 evening): `TONIGHT.md` supersedes this section.**
It has the signed packages from `64fbc53a`, today's bench base (m1n1
`f22f2186`/`1f2dfaf2`, Mu MUCAMWIFI001) and the operator card.

**Packages for hardware.** The packages for these runs are built and signed
from `b42e7f71` (or a later commit recorded here), and only after the Mu/m1n1
approvals exist. No `webcam-pkg-37ad361a`, `2a72392f`, `b143e08e` or
`fccc1c07` build may be staged:

- `37ad361a` predates the core privacy gate;
- `2a72392f` and `b143e08e` predate the review fixes;
- `fccc1c07` has the lost SHAREDMALLOC wakeup and the teardown under a live
  work item (third review N1/N2).

In `b42e7f71`, service ownership and teardown follow the core model
`aisp_svc`, which is checked breadth-first by `test_svc_model`.

The unsigned compile check of `b42e7f71` (WDK 26100, `/W4 /WX`, code
analysis, pinned `WindowsTargetPlatformVersion`, 0 warnings) gave these
`.sys` hashes:

| Stage | SHA-256 |
|---|---|
| 0 | `e743ad9fb8b7ce87fb0fdc85c4b7efc9ac7a417409c6c06095083626ef026896` |
| 1 | `7b76aa537e179fa808a4c3c3728982a252fd5462c8ddbe2200880f5ac97d42a2` |
| 2 | `bba7768007aad9d25c49b0bd1a8521bf30c391f80ab562e08585d950469a7ae2` |

The CAM-E2/E4 receipts gain `AispQuiesceTimeouts` (expected 0).

The signed hashes replace these in the preregistration. Stage 2 offers
exactly one format (1280×720 NV12, `AISP_FIXED_FORMAT=1`).

All m1n1 images are built from m1n1 `cec68a61` (base `54c329a4` = bench
branch) with the bench flags `AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1
AGX_BROKER_LOCK_SPLIT=1 AGX_SCANOUT_TWO_LAYERS=1 CPPC_CAPACITY_SCALE=1`; A
adds `HV_CAMERA_ISP=1`, B adds `HV_CAMERA_ISP_DAPF=1` and has no routes. All
three images also carry two extra route-table slots, so even ctl is not
byte-identical to the bench image. The packages are signed with the trusted
AppleAns test certificate `35F48BAE`, and their catalogs come from Inf2Cat
`10_NI_ARM64`. `webcam-pkg-37ad361a/SHA256SUMS` lists every file, the INFs
included. Every package carries `AispStage` in its receipt, so a receipt from
the wrong stage shows up.

Receipts live in
`HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0004\<inst>\Device Parameters`
(`AispStep`, `AispStatus`, `AispBootPhase`, `AispBootError`, `AispRevision`,
`AispChanCount`, `AispSensorVersion`, `AispLastCmdOpcode`, `AispIspIrqs`,
`AispFramesDelivered`, …). Read them with `reg query … /s` over SSH.

Common recovery: remove the package from the same guest
(`pnputil /remove-device "ACPI\APPL0004\0"` and `pnputil /delete-driver
oemNN.inf /uninstall`). If the guest hangs, use the guest watchdog and the
normal `recover.sh`. If the image is at fault, go back to the bench pair
m1n1 `6a9c2435` + Mu `d9fe3a34`. No run touches NVRAM, SPI or boot policy.

Estimated boots: CAM-E0 0 (read at proxy, same chainload as E1), E1 1,
E2 0 (same guest), E2a +1 only if needed, E3 1, E4 0 (same guest). That is 2–3 boots plus one recovery boot back to
the bench pair. Operator actions: one LED photo each in E2 (must be off) and
E4 (on while streaming, off after).

---

## 0. CAM-E0 — live ADT and PMGR read (measurement, no variable)

- Read-only at `Running proxy`, before the CAM-E1 chainload. Dump
  `/arm-io/isp` and `/arm-io/dart-isp` (`reg`, `interrupts`,
  `segment-ranges`) and `/chosen/firmware-version`; read PMGR
  `0x23b700350`/`0x23b700400`. Do not import `m1n1.setup` (it writes the PMU
  panic counter).
- Expected: the `config/j313-isp.json` values, AIC 246/251, two segments
  outside guest RAM, firmware iBoot-8422.141.2(.700.1) → 13.5, `ps_isp_sys`
  off.
- Failure: any difference stops the line. Fix the config, regenerate,
  rebuild, then preregister CAM-E1 again.

## 1. CAM-E1 — ACPI device and boot values (power-up, no MMIO)

- WHY THIS HYPOTHESIS: (1) the camera SSDT built into `muisp001-cam` passed
  the offline gate: `APPL0004` appears once, ICFG equals the generated
  buffer, each of the 7 sentinels occurs once, the reference patch fills
  them, and the DSDT is identical to the bench build; (2) `aisp_icfg_patch`
  is all-or-nothing and is covered by the host test (606 checks); (3) a
  stage-0 driver maps no MMIO, so only the ACPI description is tested.
- Single variable: Mu `d9fe3a34` → `b9ad298e` (m1n1 = bench `6a9c2435`).
  The stage-0 package is installed in the bench guest beforehand (inert
  without the ACPI device).
- Expected: Mu log line
  `AISP: ICFG fill rc=0 text 0x… data 0x… fw 3` and then `camera SSDT
  replaced: Success`. Windows boots as usual. `ACPI\APPL0004\0` is Started
  (problem 0), with receipt `AispStep=stage0-ok`, `AispStage=0`,
  `AispSocId`, `AispOsFirmware`, and `AispFwTextPhys`/`AispFwDataPhys`
  equal to CAM-E0.
- Failure: `AispStep=contract` or `resources` with
  `STATUS_DEVICE_CONFIGURATION_ERROR` (unpatched sentinel or window
  mismatch) means a Mu patch defect. No APPL0004 means the SSDT was not
  installed (check the Mu log). Any change to another device (GPU, ANS,
  input, kbd backlight) means revert Mu immediately.
- Evidence: Mu/m1n1 serial log, `pnputil /enum-devices /instanceid
  "ACPI\APPL0004\0" /properties`, receipt registry dump, setupapi.dev.log
  excerpt.
- Recovery: bench Mu `d9fe3a34`.

## 2. CAM-E2 — firmware boots and answers (stage 1, polling)

- WHY THIS HYPOTHESIS: (1) CAM-E1 proved the contract and segment values;
  (2) the handshake, channel table and command processor match the m1n1 and
  Asahi sequence that streams on t8103, and the host test reproduces them
  with a firmware simulator; (3) stage 1 needs no interrupt (polling).
- Single variable: package stage 0 → stage 1 (`f785d7c9…`), replaced in the
  CAM-E1 guest. Images unchanged.
- Expected receipt: `AispStep=detect-ok`, `AispStage=1`, `AispRevision=0xb0090`,
  `AispChanCount=7`, `AispSensorVersion=0x248`, `AispSensorSerialRead`=1 (the serial itself is never recorded),
  `AispFirmwareBoots=1`, `AispLastCmdOpcode=0` (no command timed out or
  was refused; a refused CH_START would show `0x100` with
  `STATUS_ACCESS_DENIED`, which stage 1 must never produce). The device stays Started.
  **The LED stays off** (no CH_START is ever sent). The operator photographs
  it during the install.
- Failure: `AispStep=parent-power` (PSTA: the `_PS0` parent domain is off)
  means a Mu power method defect. `detect` with `AispBootPhase`/
  `AispBootError` set to a handshake timeout means U3 (heap top) or U6
  (DAPF), so run CAM-E2a next. A DART fault, SError or guest hang is a
  power/parent-domain defect. **LED on** is a privacy defect and stops the
  line.
- Evidence: receipt dump, System event log, LED photo.
- Recovery: remove the package in the same guest. On a hang, run the watchdog
  and then `recover.sh`.

## 2a. CAM-E2a — DAPF (only if CAM-E2 fails at the DART or goes silent)

- WHY THIS HYPOTHESIS: (1) Asahi never programs the ISP DAPF; m1n1
  `kboot_boot` does it before Linux; (2) the HV launch path has no DAPF call;
  (3) the CAM-E2 receipt shows a DART fault or a firmware timeout after the
  boot-args kick.
- Single variable: m1n1 `6a9c2435` → B `f3b79c45…` (DAPF only, no routes).
  Same stage-1 package.
- Expected: m1n1 log `HV: camera ISP DAPF init 0`, then the CAM-E2 receipt
  values. Failure: same receipt as CAM-E2 means DAPF is excluded; stop and
  analyse offline. Recovery: bench m1n1.

## 3. CAM-E3 — interrupt routes are harmless (m1n1 A, stage 1)

- WHY THIS HYPOTHESIS: (1) `hv_vgic.c` unmasks an AIC line only for a
  registered route, so the stage-2 ISR cannot fire without one; (2) CAM-E2
  proved the firmware answers, so the ISP line will assert; (3) the m1n1
  host test proves the ADT check routes nothing on a mismatch.
- Single variable: m1n1 → A `a0d8df06…` (+B's DAPF only if E2a was
  required; then the variable is "routes on top of B", built as `A+DAPF`
  first). Stage-1 package, which connects no interrupt.
- Expected: m1n1 log `HV: camera ISP routes status=0 ISP AIC 246 -> vINTID
  246, DART AIC 251 -> vINTID 251`. Stage-1 receipt identical to CAM-E2. No
  interrupt storm (guest CPU idle as in E2), and GPU/ANS/input behave as on
  the bench.
- Failure: status≠0 (ADT mismatch: fix the config) or a guest
  regression. In that case boot the ctl image once to separate the
  route-slot change from the routes.
- Recovery: bench m1n1.

## 4. CAM-E4 — first frame (stage 2)

- WHY THIS HYPOTHESIS: (1) E2/E3 proved the boot, detection and routes;
  (2) the stream sequence and buffer exchange are those of the m1n1 frame
  viewer, and the host tests cover them; (3) the KS descriptors build
  against SDK 26100 without analyzer warnings.
- Single variable: package stage 1 → stage 2 (`68137e64…`) in the CAM-E3
  guest.
- Commands: `aisp-capture.exe --list`, then
  `aisp-capture.exe --match "Apple ISP" --width 1280 --height 720 --frames
  300 --out C:\CrashDumps\aisp-e4`.
- Expected: `AispStep=stage2-ready`. The JSON line shows `"ok":true`,
  `first_frame_bytes` = 1382400, and `timestamp_fps` ≥ 25. The `.pgm` shows
  a plausible picture. After the run: `AispStep=stream-stopped`,
  `AispIspIrqs` > 0, `AispFramesDelivered` ≥ 300, `AispFirmwareBoots` = 2.
  Stopping the stream returns cleanly: no bugcheck, and the next
  `aisp-capture` run streams again. This checks the quiesce before the DMA
  is freed.
  LED on only while streaming (operator photo during and after the run). A
  second run in the same boot also streams (U5).
- Failure: frames with the LED off means a privacy stop. `stream-start`
  with a status, or zero frames, means a buffer-exchange defect (U12).
  `AispIspIrqs=0` means the route or line is wrong. A bugcheck means: take
  the dump, then recover.
- Recovery: remove the package, then the bench pair.
