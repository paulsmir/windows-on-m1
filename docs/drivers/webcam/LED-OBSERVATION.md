# Camera indicator: observing it without someone looking at the right second

Status: proposal only (2026-11-17). Nothing here changes driver behaviour, and nothing has been built or run.

Labels: **OBS** = observed or in source; **HYP** = hypothesis.

## What is known about the wiring

- **OBS, Asahi t8103 DT (`t8103.dtsi`, `t8103-j313.dts`, read for behaviour only).**
  - The ISP node lists only `ps_isp_sys` and the ISP-local domains `isp_set0..12`.
  - There is no regulator, LED, reset GPIO or I2C node for the sensor or the indicator.
  - `t8103-pmgr.dtsi` declares four sensor power states, `ispsens0..3`, at main PMGR +0x180/+0x188/+0x190/+0x198. On t8103 no Linux node references them; t6030's ISP lists `ps_ispsens0`.
- **OBS, m1n1 `isp_base.py`.** It comments `CH_START` with "green light" and `CH_STOP` with "no more green light". This is a comment, not a measurement.
- **Not known (U7).** Which supply or pin drives the LED, and whether the ISP firmware switches it through PMGR `ispsens*`, its own GPIO block, or the PMU. No primary source answers this. The Apple security statement read on 2026-11-12 concerns another product.

## Option 1 — the bench phone camera (direct, optical)

**State.**
- The bench-cam project is usable: 1252 frames, 360/360 in the soak, regions file present.
- The 2026-11-15 frame (2048×1536) shows the top bezel and the camera lens, as a dot of about 5 px.
- The LED sits next to the lens, so it is about 1–3 px at that size; a full 3968×2976 still about doubles that.
- A frame takes about 4 s. `snap.sh --every N --count M --sheet` gives a series.

**Proposal.**
- Add a `lid-led` region (a crop around the lens) to `regions.json`. That is the bench-cam owner's change, not ours.
- For each camera run, start the series before the driver starts: `--every 4`, covering the whole boot window and 10 s after the shutdown.
- Record the frame path, sha256 and UTC time of every frame next to the receipt times.

**What it can prove.**
- LED **on** at a frame instant: a green point at the LED position, absent in a pre-run frame taken with the same options.

**What it cannot prove.**
- **Off.** It only shows "not lit at the sampled instants", and only after a positive control, because the LED may be too small or too dim for the exposure.
- Anything shorter than the frame interval.
- Anything after the phone or the lid has moved.

**Positive control, needed once.** A frame with the LED known to be on, in the same framing. It needs one of:
- macOS with any camera app (operator boot); or
- the m1n1 proxy ISP experiment that sends `CH_START` (a hardware run; architect's call).

Without the control, "not seen" stays "not determinable".

## Option 2 — a receipt-level proxy read by the driver (diag only, read-only)

**Proposal.**
- In the existing diag build, sample the main PMGR `ispsens0..3` words with read-only reads. The page at 0x23b700000 is already mapped `PAGE_READONLY` by `DiagExtra`, so no new mapping is needed.
- Also sample `SENSOR_CLOCK_0_EN` and the eight ISP GPIO words at fixed points:
  - before power-on;
  - after `aisp_power_on`;
  - after the coprocessor start;
  - every 1 s while waiting for GPIO7;
  - at the failure snapshot;
  - after shutdown.
- Store each sample with its interrupt time. That is one new receipt (`AispDiagSensorTimeline`).
- No write is added. In the non-diag build it is compiled out.

**What it can prove.**
- Whether any sensor power state changed during the run, and when.
- That the sensor clock went off at shutdown.

**What it cannot prove.**
- The LED state, while the wiring is unknown.
- It is also blind to a supply switched by the firmware outside PMGR (its own GPIO, PMU or I2C).

It becomes an LED proxy only after one correlated run, in which the phone frames show the LED on and the proxy flips at the same time, and both return together.

## Option 3 — a hypervisor timeline (independent of the driver)

**Proposal.** A read-only m1n1 HV poller. At about 1 kHz from the HV tick, it reads `ispsens0..3`, `ps_isp_sys` and the ISP `CONTROL`/GPIO7 words, and logs only transitions with timestamps to the vUART log.

**What it adds over option 2.**
- It does not depend on the driver's sampling points.
- It survives a driver hang or bugcheck.
- It covers the time before the driver loads and after it unloads.

**Limits.**
- The same blindness to non-PMGR supplies.
- The coprocessor's own MMIO accesses are not trapped by stage 2, so the HV sees only state, not firmware actions.
- It changes the m1n1 variable, so it would be its own experiment, not bundled with a driver change.

## Recommendation

1. Use option 1 now, with a positive control at the next session where macOS or the m1n1 ISP experiment is available. Until then, record every phone frame and write "not determinable" for "off".
2. Use option 2 as the next diag-only addition, after the 0.7.1.1 run, so that run keeps its single variable.
3. Use option 3 only if option 2 shows a sensor state change that the driver's sampling points cannot place in time.

The LED rule is unchanged: no capture without the indicator. The stage-2 checkpoint, with the LED on if and only if frames arrive, stays mandatory, and the phone series is its evidence.
