# Camera: from the stage-1 PASS (EXP2740) to the first CH_START

Status: plan, offline, 2026-11-18. Nothing here is built or run.

Labels: **OBS** = observed, in a receipt or in source; **HYP** = hypothesis.

## 0. Where we are (EXP2740, OBS)

- Configuration: m1n1 `f22f2186`, Mu MUCAMWIFI002-cam `abadb7e3`, driver 0.7.1.1 (`9d1db4a5`).
- DAPF: 16 slots programmed and accepted.
- Firmware boot: revision 0xb0090, 7 channels, sensor 0x248 answered `CH_INFO_GET`, suspend and removal clean.
- `AispIspIrqs` 0 is expected: stage 1 connects no interrupt, and u-bench routes neither AIC 246 (ISP) nor AIC 251 (DART-ISP).
- Detection worked by polling the command ring only.
- LED observed dark by Pavel.

## 1. What the first `CH_START` needs that stage 1 never exercised

| # | Need | Stage 1 | Source |
|---|---|---|---|
| N1 | **ISP interrupt live.** AIC 246 routed by m1n1 to vINTID 246; `IoConnectInterruptEx` (line based, `_CRS` already declares both lines, level); `AispIsr` acknowledges `mbox_irq_status` and queues the DPC. Frames arrive only as BUF_T2H doorbells, so streaming has no polling fallback. | not exercised | m1n1 `hv_irq_routes.c` (a guest sees an AIC line only through a registered route); `driver.c` stage ≥ 2; Asahi `apple_isp_isr` |
| N2 | **DART fault line (AIC 251).** If it is routed, it is shared into `AispIsr`. A latched DART ERROR is a level interrupt the ISR does not clear yet (U10), which would storm. | not exercised | E2-ANALYSIS §4 |
| N3 | **Kernel stack bound.** The stage-2 stream path had about 22 KB of locals; fixed only on the main line (F2, `e9963999`). The run line 0.7.x lacks it. | n/a | E2-DAPF §5 |
| N4 | **Session start** (`aisp_plan_session_start`): `PRINT_ENABLE`, `SET_ISP_PMU_BASE`, `SET_DSID_CLR_REQ_BASE`, the clock-scratch command, `START`. | not sent | Asahi `isp-cam.c` / `isp-cmd.c` order |
| N5 | **Capture configuration** (`aisp_plan_capture`, Asahi order). `FLICKER_SENSOR_SET`, an optional setfile load, `LPDP_HS_RECEIVER_TUNING_SET`, `SBS_ENABLE`, `CAMERA_CONFIG_SELECT`, buffer-recycle mode and start, crop, `OUTPUT_CONFIG` (NV12 1280×720), `PREVIEW_STREAM_SET`, CNR/MBNR, AE (metering, stability, frame-rate min/max), `SIF_PIXEL_FORMAT_SET`, the temporal-filter/motion-history commands, buffer-pool configuration. | not sent | `aisp_cmd.c` |
| N6 | **Buffers.** The SHAREDMALLOC service (work item) and buffer submission on BUF_H2T. | not exercised | `hw.c` service model |
| N7 | **`CH_START`.** Admitted only by `aisp_cmd_allowed` in CONFIGURED with an acquired KS pin (`pin.c` STOP→ACQUIRE). | refused by design | DESIGN §5 |
| N8 | **First frame path.** Firmware → BUF_T2H doorbell → AIC 246 → `AispIsr` → DPC `AispHwServiceRings` → rendered buffer copied to `Staging[]` → `AispCopyReadyFrame` (only in STREAMING) → KS stream pointer → `aisp-capture.exe` (`TONIGHT.md` §E4) writing one NV12 frame to a local path on the guest. Pixels never leave the guest. | n/a | `pin.c`, `hw.c` |

**Setfile (U11) stays absent.** The driver streams uncalibrated (`aisp_plan_capture` skips the load when `SetfileSize` = 0). The user's own macOS setfile is stage S4.

## 2. Launch-contract budget (OBS, `.local/experiments/STANDING.json`)

| Profile | Mappings | Routes |
|---|---|---|
| Standing | 61/64 | 13/16 |
| + camera AIC 246 | 61/64 | **14/16** |
| + 246 + 251 | 61/64 | **15/16** |
| Audio nomap + camera | 61/64 | 17/16 — **does not fit** |

The ISP and DART MMIO are already reachable (EXP2740), so the camera adds no stage-2 mapping. The camera and audio routes cannot share one image; that is a scheduling constraint, not a code change.

**Pre-bench test (required):** add the camera routes to the profile's real launch totals in the m1n1 contract test, and expect 14 (or 15) of 16.

## 3. Smallest falsifiable step that keeps the camera off: **S1b**

> **Correction, 2026-11-19.** S1b now routes **both** lines (246 and 251), not 246 alone.
> - The existing m1n1 `HV_CAMERA_ISP` code registers both or neither, so no m1n1 code change is needed. The request is in `CAMERA-S1B-M1N1-REQUEST.md`, in the architect's notes.
> - The driver handles the DART line now: U10 is in `5cd17f32`.
> - Route budget on contract v2: 13 + 2 = 15 of 32.
> - Run sheet: `S1B-RUNSHEET.md`.
>
> The text below is the 2026-11-18 version.

**Variable: "ISP interrupt path live".** The m1n1 route and the driver's connect are one observable: neither alone changes any receipt. A route without a connected ISR stays masked at the vGIC; a connect without a route never fires.

**m1n1.** `f22f2186` + route AIC 246 → vINTID 246, level. **AIC 251 is not routed** in S1b, so N2/U10 is excluded from this step.
- `_CRS` still declares 251. **Open, check in `hv_vgic.c` before building:** an enable of an unrouted vINTID must be inert, with no UNHANDLED or STORM line.

**Driver**, built from the main line (it carries F2, `e9963999`), as stage 1 plus one change: connect the interrupt **before** `AispHwDetect`.
- The ISR only acknowledges and counts; it runs the DPC only in READY.
- Detection then produces doorbell replies with `mbox_irq_enable` = ALL (`aisp_boot.c` end of boot).
- No filter factory, no pin, no `CH_START`.

**Other main-line changes ride along.** Each has its own offline RED→GREEN: deadline waits, DART ERROR read-then-clear (`AispDartErrorAtInit`), the END predicate. Attribution is by receipt fields, not isolation, because none of them changes firmware commands.

**Expected (pass):**
- the stage-1 receipts as in EXP2740;
- `AispIspIrqs` > 0 and at most the number of commands sent in detection plus boot doorbells. The exact count is preregistered from the command plan, an upper bound only;
- m1n1 logs the route registration with status 0;
- no IRQ PACED, STORM or UNHANDLED;
- device OK at T+30 s and T+70 s.

**Fail criteria:**
- `AispIspIrqs` 0 means the route or the connect is dead;
- a storm or PACED line means the level line is not cleared by the acknowledge;
- a bugcheck in `AispIsr`;
- any change in the detection receipts.

**Recovery:** the known-good pair `f22f2186` + package removal.

**LED.** Expected dark, because no `CH_START` is sent. The run is **attended**, because the firmware boots and the observer control has not passed.

## 4. Then: S1c (DART line), S2a (configure, no start), S2 (first frame)

**S1c (optional, before S2).**
- Route AIC 251 (15/16).
- Add U10 in `AispIsr`: read the three DART ERROR words; if FLAG is set, latch the value into a receipt, write W1C, mark the device faulted, queue no DPC.
- Host test for a latched error.
- Expect `AispDartFaults` 0 through detection. LED dark, attended.
- S2 can run without S1c (251 unrouted), but then a DART fault is visible only as a stalled stream.

**S2a (camera still off).**
- Stage-2 package with a build switch that stops after `aisp_plan_capture` + the buffer pool + SHAREDMALLOC service. No `CH_START`, so CONFIGURED is reached and torn down.
- It falsifies N4–N6 without the sensor streaming.
- Expect every command acknowledged with status 0, `LastCmd` = the last capture command, SHAREDMALLOC served, a clean suspend.
- LED expected dark (sensor configured but not started; U7 hypothesis). Attended.
- If the LED lights here, it is a privacy finding (the indicator follows sensor power-up, not `CH_START`). Stop and re-design §5 of DESIGN.

**S2 (first CH_START).**
- The same package without the switch.
- `aisp-capture.exe --match "Apple ISP" --width 1280 --height 720 --frames 300 --out <guest-local path>`.
- **Always attended, by rule** (the first run with the indicator expected lit). Pavel confirms "LED on iff frames" against the capture times, and LED off after stop.
- Pass: frames ≥ 25 fps for the capture, stop leaves the LED off and the ISP domains off.
- Any frame delivered with the LED off is a privacy stop.

## 5. Attended / unattended (the card's split, unchanged)

| Run | Firmware boots | LED expected | Until the observer control passes | After it passes |
|---|---|---|---|---|
| S1b, S1c, S2a | yes | dark | attended | unattended, observer series + `classify` |
| S2 (first `CH_START`) | yes | lit iff frames | attended | **attended** (first lit run under Windows; also checks the observer against his eyes) |
| Later stream runs | yes | lit iff frames | attended | unattended only after S2 showed the observer's lit verdict agreeing with Pavel |

## 6. What the bench must review before the phone series counts (before Pavel's next session)

1. **Code.** `tools/camera-led/led_read.py` and `tests/test_led_read.py` at `175b3783`: read them, run `python3 -m unittest tests.test_led_read` on the bench Mac (19 OK), and record the commit used.
2. **Camera state.** `status.sh` OK, the phone placed, and one calibration frame `--width 3968`. Set regions `lid-led` (around the lens) and `led-ambient` (wall), checked on that frame. Record the frame's `focus_diopters` for `--focus`.
3. **Cadence.** A dry series under Windows (dark), `--width 3968 --focus <d> --region lid-led --every 4 --count 20`. Measure the real interval between `taken_utc` stamps. The run rule needs every gap ≤ 6 s; if it is larger, lower `--width` and re-check that the LED area still covers enough pixels. Also measure the unsettled fraction: with about 14 % unsettled, an unattended window of 20 frames is invalid most of the time, so fixed focus must bring it down, or the rule must be revisited by the architect, not by the bench.
4. **Clock.** `taken_utc` comes from the bench Mac; the driver window comes from guest receipts or ETW. Record the guest-to-Mac offset at each run (one `Get-Date -AsUTC` over SSH next to `date -u`). The window passed to `classify` must be in Mac UTC.
5. **Storage.** About 3 MB per full-resolution frame; labelled frames are kept. Check the bench-cam store cap and the 6 GiB disk gate before a long series.
6. **Ledger form.** Only the `classify` JSON numbers (verdict, counts, first/last UTC, score maximum, threshold, reasons) go into EXPERIMENTS. No frame path and no image anywhere tracked.
7. **The control itself (macOS session):** LED-OBSERVER-CARD §5. Until it passes, a series may be taken but is only recorded as "not counted".
