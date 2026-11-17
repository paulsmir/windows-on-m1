# Camera — bench plan for the evening of 2026-11-17

Pavel named the camera among tonight's first tests. This file is the
complete hand-over: artifacts, run sheets re-pinned to today's bench base, an
honest expectation list and the operator card. The longer drafts are in
`RUNSHEETS.md` / `EXPERIMENTS_BEFORE.md`; where they differ, this file wins
for tonight.

## 1. Artifacts

### Driver packages (signed)

The packages are built from `64fbc53a`: the driver code of `b42e7f71` plus the
VERSIONINFO resource. Path: `.local/experiments/webcam-pkg-64fbc53a/`
(`SHA256SUMS`).

- **Signing.** Signer `35F48BAE3E8BDCD1AC0BA7CFF66DDB6E063AF20B` (the trusted
  AppleAns test certificate, the same as the keyboard and power lines),
  read back from both the `.sys` and the `.cat`. No certificate is imported by
  hand.
- **INF checks.** `infverif /v`: INF is VALID. DriverVer equals the `.sys`
  FileVersion for every stage.

| Stage | DriverVer | `AppleIsp.sys` | `appleisp.cat` | `AppleIsp.inf` |
|---|---|---|---|---|
| 0 | 0.1.0.0 | `49794f321be41d9150f9a7d06ec80b2417ca33ed127ac8b7882bb0de00cd5f66` | `625dc4199b1126e81e6ca504487093f78ffe8452ec469d329465cf28e812168a` | `87144d5719289e159520d65da4e66738b1ca6cea3d7eb46985bb40be772ce86e` |
| 1 | 0.1.1.0 | `f2e05b1e60ef2fe477ebaa63064d9491c52576e06a923bfd0e922fc1c035b509` | `5b936d9244b1229f17eb031b48fc6068e303cd2c08b398bffdb35ba3c35eb648` | `1091156662106f86bda1b2d0303440b0c48564bb05451cb74a3a22911e55c888` |
| 2 | 0.1.2.0 | `2a1c5e57cc79d397014d97fccc5c47f05db550f5744ed047277770c414054d6f` | `be044d5227ff1e9cd8f3f36278d941e55ceda6345e23eb595110754611df69ba` | `cb99d26b0b7cef4a9f31f8a65e4f2e531321baf25f7d3ff9129c75993d7254c6` |

Capture probe: `aisp-capture.exe` `8961f542c11a62242bd8d90ba510d298744b8d87ce9371c9a63b1f3ee55b1abb`
(same folder).

No other AppleIsp build may be staged: 37ad361a, 2a72392f, b143e08e,
fccc1c07 and b42e7f71-unsigned are all superseded.

### m1n1

From the m1n1 integration line's `tonight` matrix
(`.local/experiments/m1n1-integration/tonight/`, integration/all-flags-v2
0ee428cc, untagged builds). Bench flags `APCIE_BAR_FAULT_FIXUP IRQ_STAT
IRQ_PACE` plus the base flags, including `WIFI_PCIE_LINK`.

| Role | Build | SHA-256 |
|---|---|---|
| bench (today's Wi-Fi-profile m1n1) | `u-bench` | `f22f218674da259bdcb38649baf23e556732fbf2d6c13efe8ca316556f33783c` |
| camera = bench + `HV_CAMERA_ISP=1` | `u-cam` | `1f2dfaf2ec76b9438a4f51faeb122df3094b34a633a205b5c49b7f5283b697cf` |

The line also built tagged twins (`t-bench` 55d8bfee, `t-cam` 38abc991). Use
the untagged pair: `f22f2186` is the declared Wi-Fi-profile m1n1. If the line
declares other hashes, they replace these one for one.

There is no DAPF build on this base yet. CAM-E2a would need one from the m1n1
line, and it is not part of tonight.

### Mu

| Role | Image | SHA-256 |
|---|---|---|
| bench (today's Wi-Fi-profile Mu) | MUCPCWIFI001 | `fd94b781b9f674e4bb06c71b25560bb0d75a1f3f9aaa37a06bdf6c5807cd9fa8` |
| camera = MUCPCWIFI001 + camera | MUCAMWIFI001-cam | `428bab9cd340921754d72cd971110bf404cdf04353265062be381ecb58d5e128` |
| (older) camera on MUCPC001, no Wi-Fi | MUISP001-cam | `b9ad298e544790d50231d2b67ce2e5aa521a8fe2017b99ed3e32a76ae7de14f1` |

MUCAMWIFI001 is an APFS clone of the MUCPCWIFI001 tree with the camera patch
applied. The "camera" part is the `AispCameraAcpiDxe` driver and the
`J313_CAMERA_ISP` flag. The camera SSDT is added to a combined table INF,
`DeviceAcpiTablesAgxAbiAdmissionAnsDirectKbdWifiCam.inf` (the Wi-Fi tables plus
`J313AppleIspSsdt.asl`), selected only when both the Wi-Fi and the camera flags
are set. The same tree built with the camera flag off reproduces `fd94b781…` (checked, bit for bit); it
must equal fd94b781. Build-info: `.local/experiments/MUCAMWIFI001/`.

Use MUCAMWIFI001-cam tonight. Compared with today's Wi-Fi Mu `fd94b781` it
adds only the camera. The alternative b9ad298e is based on MUCPC001: it adds
the camera **and removes the Wi-Fi devnode** (no PCIe Wi-Fi in that boot),
so it changes two things at once and would need the Wi-Fi line's consent.
**Decided by the architect (2026-11-17): MUCAMWIFI001-cam 428bab9c. b9ad298e
is not used.**

**Recovery pair:** m1n1 `f22f2186` + Mu `fd94b781` (today's Wi-Fi profile).
Fallback: bench standard m1n1 `6a9c2435` + Mu `d9fe3a34`. Remove the camera
package with `pnputil /remove-device "ACPI\APPL0004\0"` and
`pnputil /delete-driver oemNN.inf /uninstall`.

## 2. Run sheets (one variable each)

Receipts are read with:
```
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0004\0\Device Parameters"
```

### CAM-E0 — ADT inventory (read-only; can run unattended this afternoon)

- **What.** At `Running proxy`, before any chainload:
  ```
  proxyenv/bin/python -I tools/aisp_e0_adt.py --live --out .local/experiments/<EXP>/isp-adt.json
  ```
  - It opens the proxy, reads the ADT and two PMGR words, and writes nothing.
    It does not import `m1n1.setup`.
  - It was run end to end on the EXP2417 and EXP2426 recorded ADTs through
    the real `adt.py` + `LazyADT`: 0 failures.
  - Recorded facts:
    - ISP at `0x22a000000`;
    - interrupts 246–249 (the driver uses 246);
    - DART regs `0x22c0e8000/0f4000/0fc000` (+3 more), interrupt 251, `filter-data-instance-0` present;
    - firmware iBoot-8422.141.2 → 13.5;
    - segments text `0x800b0c000+0xa24000`, data `0x801b50000+0x430000` (corrected 2026-11-17: the recorded and live ADT both say 0x801b50000; 0x801b54000 was a transcription error, never used by the driver, SSDT or Mu), both outside guest RAM;
    - `pre-loaded = 1`.
- **Variable.** None.
- **Expected.** Exit 0, the same values, and PMGR `ps_isp_sys` actual = 0
  (ISP off).
- **Stop.** Exit 2 (any failure line) stops the camera line; fix the config
  first.
- **LED.** Off (nothing is powered).

### CAM-E1 — the device appears (stage 0, no ISP access)

- **Boot.** m1n1 `f22f2186` + Mu **MUCAMWIFI001-cam**. Install the stage-0
  package before the boot, or right after it with
  `pnputil /add-driver AppleIsp.inf /install`.
- **Variable.** The Mu image (fd94b781 → camera).
- **Starting state** (E0/EXP2654 at the proxy): `ps_rmx` 15/15 (on: display)
  and `ps_isp_sys` 0/0 (off). This is the state E1 expects. The stage-0
  driver touches no power. In E2, `_PS0` raises `ps_isp_sys` under the
  active `ps_rmx` before StartDevice, and the driver's `PSTA` check confirms
  it before any ISP access.
- **Expected.**
  - The Mu log shows `AISP: ICFG fill rc=0 … fw 3` and `camera SSDT replaced: Success`.
  - `ACPI\APPL0004\0` is present with problem 0.
  - Receipt: `AispStep=stage0-ok`, `AispStage=0`, `AispOsFirmware=3`, `AispFwTextPhys=0x800b0c000`.
  - Wi-Fi, GPU, SSD, keyboard and trackpad behave as on the bench.
- **Stop.**
  - No APPL0004: the Mu DXE did not run; read the Mu log.
  - Code 10 with `AispStep=contract`: the ICFG was not filled.
  - Any other device regresses: boot the recovery pair.
- **LED.** Off.

### CAM-E2 — the firmware boots and the sensor is detected (stage 1, polling)

- **Same boot.** Replace the stage-0 package with stage 1, then run
  `pnputil /restart-device "ACPI\APPL0004\0"`.
- **Variable.** The package (stage 0 → 1).
- **Expected receipt.**
  - `AispStep=detect-ok`, `AispRevision=0xb0090`, `AispChanCount=7`, `AispSensorVersion=0x248`.
  - `AispFirmwareBoots=1`, `AispLastCmdOpcode=0`, `AispQuiesceTimeouts=0`.
- **LED.** The driver never powers the sensor, and CH_START cannot be reached
  at stage 1. The ISP firmware itself may still wake the sensor briefly over
  I2C during its init or CH_INFO_GET, so **one short blink is a possible,
  expected observation, not a failure.**
  - The operator watches during the restart. Record it: blink yes/no, how
    many times, roughly how long (under 1 s or longer), and when relative to
    `pnputil /restart-device`.
  - **Failure: the LED stays on**, i.e. still lit 3 s after the restart
    completes or after `AispStep` is written, or it keeps blinking
    repeatedly.
- **Register writes beyond Asahi (recorded, not a stop).** At the
  power-off after detect, the driver writes the two m1n1 DPE words
  (`0x22c508000 <- 0x103`, `0x22c504000 <- 0xc03`, from m1n1
  `proxyclient/m1n1/fw/isp/isp_base.py:284-285`). Both are inside the ISP's
  own `reg[0]` per the live ADT. The POWER_UNK writes (`isp_base.py:189-191`)
  are never issued: they have no caller.
- **Stop.**
  - **LED stays on (or repeated blinking): privacy finding, stop the line**
    and remove the package at once.
  - `AispStep=detect` with a boot phase or error: record it, then roll back.
    Do not retry with other settings tonight.
  - A guest hang or bugcheck: recovery.

### CAM-E3 — ISP interrupt routes (m1n1 camera flag)

- **Boot.** m1n1 **`1f2dfaf2`** (the integration line's u-cam) + Mu
  MUCAMWIFI001-cam, with the stage-1 package still installed.
  - Do **not** use the old a0d8df06 (from cec68a61). That one links
    `hv_camera_isp.o` and adds the two route slots even with the flag off,
    so its flag-off control is not the bench image.
  - For `1f2dfaf2`, the flag-off control is the bench image `f22f2186`
    itself. The difference is `+ hv_camera_isp.o`, `hv.o`, and the route
    capacity 12 → 14.
- **Variable.** m1n1 (f22f2186 → 1f2dfaf2).
- **Why routing only 246 of the ISP's 246–249 is enough.**
  - **Stage 1** connects no interrupt at all: the driver polls the mailbox,
    so no ISP line needs a route.
  - **Stage 2** needs only 246. This rests on the 2026-11-12 read, recorded
    in DESIGN §0/§2.1 and not re-read today: the Asahi t8103 DT lists
    exactly one ISP interrupt (AIC 246), and the Asahi driver streams on
    t8103 with that line alone (mailbox/doorbell).
  - The purpose of 247–249 is unknown. Hypothesis: further ISP sub-block or
    mailbox outputs; the live ADT lists them, E0/EXP2654.
  - Unrouted AIC lines stay masked: m1n1's vGIC unmasks only registered
    routes. So 247–249 can neither reach the guest nor storm.
  - If stage 2 shows missed doorbells with `AispIspIrqs` = 0 while frames
    stall, the next step is to read the ISP mailbox status against 247–249,
    not to route them blindly.
- **Routes carry no traffic tonight.** Stage 1 connects no interrupt, the
  ISP firmware is shut down after detect, and the ISP lines v246/v251 are
  **not paced** (no measured peak yet). Abnormal, i.e. stop and recovery:
  - any IRQSTAT count on v246 or v251;
  - a STORM line for them;
  - a PACED line anywhere.

  Put the IRQSTAT lines into the report (bench gate rule).
- **Expected.**
  - The m1n1 log shows `HV: camera ISP routes status=0 ISP AIC 246 -> vINTID 246, DART AIC 251 -> vINTID 251`.
  - The stage-1 receipt is the same as in E2.
  - No PACED or STORM line (today's gate rule). IRQSTAT shows 0 for
    v246/v251.
  - Wi-Fi and the rest behave as in E1.
- **Stop.**
  - `status≠0`: the ADT did not match.
  - Any PACED/STORM line, or any regression: recovery pair.
- **LED.** Off.

### CAM-E4 — first frame (stage 2) — **NOT ORDERED tonight**

Not run tonight: it needs the stage-2 fix for the TERMINAL ring ownership
(fourth review of b42e7f71: the ring was served both in the command wait
loop and in the DPC once the interrupt is connected) and that fix's review.
The fix exists as a candidate (`f7eac4d5`, unsigned, not reviewed). The
signed `64fbc53a` stage-2 package must not be installed. The sheet below
stays for a later evening.

- **Same boot as E3.** Replace the package with stage 2, then restart the
  device.
- **Command.**
  ```
  aisp-capture.exe --list
  aisp-capture.exe --match "Apple ISP" --width 1280 --height 720 --frames 300 --out C:\CrashDumps\aisp-e4
  ```
- **Variable.** The package (stage 1 → 2).
- **Expected.**
  - `AispStep=stage2-ready`.
  - JSON `"ok":true`, `first_frame_bytes` 1382400, `timestamp_fps` ≥ 25.
  - After the run: `AispStep=stream-stopped`, `AispIspIrqs>0`, `AispFramesDelivered≥300`, `AispFirmwareBoots=2`.
  - A second run also streams.
  - **LED on during the run, off after it.**
- **Stop.**
  - Frames with the LED off: **privacy stop**.
  - No frames: buffer exchange; record and roll back.
  - Bugcheck: dump, then recovery.

**Boots.** E0: 0. E1: 1. E2: 0. E3: 1 (E4 not ordered). Plus 1 back to the recovery
pair. About 3 boots, roughly 25–35 min of bench time in total.

## 3. What to expect tonight (honest)

Each estimate below is conditional on the step before it passing.

| Checkpoint | Step | Likely on a first run? | Why |
|---|---|---|---|
| ADT values as configured | E0 | **very likely** (~95 %) | The recorded ADTs already match. |
| Device appears (APPL0004) | E1 | **likely** (~70 %) | The SSDT and the ICFG fill pass every offline gate, but the Mu DXE has never run on hardware, and the table-replace path through `EFI_ACPI_SDT_PROTOCOL` is untested. |
| Driver loads (stage 0, Code 0) | E1 | **likely if the device appears** (~85 %) | Trusted signer, valid INF, matching versions. Stage 0 touches no hardware. |
| ISP firmware boots | E2 | **uncertain** (~35–45 %) | First run of the power sequence and the handshake under Windows. The 13.5 heap top is from m1n1 source, not measured. The DAPF need is unknown. `pre-loaded = 1` is a good sign (iBoot loaded the firmware). |
| Sensor detected (0x248) | E2 | **likely once the firmware answers** (~75 %) | Two plain commands. |
| Routes harmless | E3 | **likely** (~80 %) | The flag only adds two routes. Its first review is still pending. |
| (First frame) | E4 | **not tonight** | E4 is not ordered: it waits for the stage-2 TERMINAL-ring fix and its review. |

A good evening: E0–E3 give a detected sensor with the LED off, and harmless
routes.

## 4. Operator card (for Pavel)

You don't need to do anything at the machine except **look at the small green
light next to the camera when we ask**. Please don't cover the camera.

| Step | What you do | What you see | Stop and tell us if… |
|---|---|---|---|
| E0 (afternoon) | nothing | nothing | — |
| E1 (one restart) | nothing | the machine restarts into Windows as usual | Windows doesn't come back within ~5 min, or Wi-Fi/keyboard/trackpad stop working |
| E2 | **watch the green light during the ~10 s we name** | **mostly OFF. One short blink is possible and fine; tell us if it blinked, how often and roughly how long** | **the light stays on**, or keeps blinking again and again |
| E3 (one restart) | **watch the green light during the restart and the ~10 s we name** | **OFF**. One short blink during detect is possible and fine; tell us how often and how long | the light **stays on**, or keeps blinking; Windows does not come back; Wi-Fi/keyboard/trackpad stop working |

Tonight ends after E3. No picture is taken tonight.

If anything looks wrong, say "stop". We roll back with one restart into the
usual setup.
