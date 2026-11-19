# Camera: what hardware must measure before the driver can be finished

Status: 2026-11-19. Items A can be read in any bench gap, without booting the ISP firmware, so no indicator watch is needed. Items B need a camera run: attended until the observer control has passed, and S2 attended by rule.

## A. Readable in a gap (no ISP firmware boot)

| # | Measurement | How | Why |
|---|---|---|---|
| A1 | Live ADT `interrupts` of `/arm-io/isp` and `/arm-io/dart-isp` | at `Running proxy`, read-only ADT dump; no `m1n1.setup` import | m1n1 `hv_camera_isp_check_irqs` refuses on a mismatch with 246/251. Confirms the routes before the S1b image runs |
| A2 | Windows' view of the APPL0004 interrupt resources | in the guest: `pnputil /enum-devices /resources /class Camera`, or `Get-PnpDeviceProperty` on the device | the two `Interrupt` descriptors from `_CRS` must show as two line-based level resources; the GSIV numbers are recorded |
| A3 | PMGR `ispsens0..3` (main PMGR +0x180..+0x198) and `ps_isp_sys` idle values | read-only at the proxy, or the diag receipt of any camera run | baseline for the LED proxy (LED-OBSERVATION.md option B) |
| A4 | Checkpoint-2 budget of the camera image once built | the contract-v2 gate command (`BENCH-HANDOVER-CONTRACT-V2.md` §4) with 61/15 | the image adds 2 routes and 0 stage-2 operations; anything else is undeclared |
| A5 | Observer preparation | LED-OBSERVER-CARD §5 / STAGE2-PLAN §6: reader tests on the bench Mac, regions on a fresh frame, a dry Windows series (frame gap and unsettled fraction), the guest↔Mac clock offset | without these the phone series cannot be counted |

## B. Needs a camera run (firmware boots)

| # | Measurement | Run | Receipt / source | Why |
|---|---|---|---|---|
| B1 | ISP interrupt delivery: `AispIspIrqs` against the commands sent, HV route-enable lines, no PACED/STORM | S1b | receipts + HV log | interrupt path before any stream |
| B2 | DART fault line quiet: `AispDartFaults` 0, `AispDartErrorAtInit` values | S1b | receipts | U10 baseline |
| B3 | Firmware heap requests during boot and detection: `AispSmMallocs`, `AispSmFrees` | S1b | receipts | first measurement; sizes the IOVA allocator |
| B4 | CONFIGURED behaviour: every capture command acked, `AispSmMallocs` during the 2 s hold, `AispFramesDropped` 0, clean teardown, **indicator dark** | S2a | receipts + operator/observer | bounds when the sensor powers; PRIVACY §2 row 3 |
| B5 | First frames: cadence (target ≥ 25 fps at 720p), the `rendered` flag pattern, the stride and plane offsets the firmware writes (NV12 with stride = width) | S2 (attended) | `aisp-capture` statistics on the guest; receipts | the frame path; any stride difference changes `OUTPUT_CONFIG` |
| B6 | **Indicator lit if and only if frames arrive, dark after stop** (pin close, D3) | S2 (attended) | operator; the phone series once its control has passed | PRIVACY §5; the release gate |
| B7 | Time from `CH_STOP` ack to indicator dark | S2 | operator/observer + receipt time | PRIVACY §6 |
| B8 | Setfile absent: the image is usable uncalibrated (exposure converges) | S2 | the captured file, viewed on the guest only | S4 (calibration) can wait |
| B9 | D3 while streaming, surprise removal, second and tenth stream in one session | S3 | receipts | after S2 has passed |
