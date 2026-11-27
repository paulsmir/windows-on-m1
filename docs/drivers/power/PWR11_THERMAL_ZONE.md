# PWR11: ACPI thermal zone with SMC sensors (plan A5 step 3, GPU-THERM-5)

**Status (rev 2):** design accepted by the architect 2026-11-26. Built offline: AppleSmc 0.1.0.19 (0.1.0.17 rejected by EXP2941; 0.1.0.18 superseded unrun)
and the T0/T1 ASL fragments. Mu images: recipe ready, not built yet. Nothing run.

**Read "Implementation (rev 2)" first:** where it differs from the design text below, rev 2 wins.

**Goal:** remove the sustained-load loss (EXP2937: GravityMark FULL 8452 → 7437 → 6968, −18 %) the
way macOS does it. The OS cools the P cluster before the SoC firmware's own clamp engages. The
mechanism is the supported Windows ACPI thermal-zone path, with no power-plan change.

**Evidence labels:** R = source or measurement; I = inference; U = unknown.

## Implementation (rev 2, 2026-11-26): what was built and how it differs from the design

**Architect ruling applied: no `_CRT` in T0 and T1.**
- `_CRT` 125 on TCMz would sit 5 °C above the plateau the SoC holds itself (120.3, EXP2937) and
  3 °C above the bench stop gate.
- A critical trip makes Windows shut the machine down. A control-value spike, or a wrong margin
  on another unit, would turn the fix into data loss.
- The SoC and SMC have their own protection, which kept the machine safe for weeks without any
  zone.
- **`_CRT` becomes its own later experiment**, with its own evidence for the number (U8).
- **Does Windows accept a zone with `_PSV` only?**
  - The design guide requires `_CRT` on at least one zone for **Modern Standby PCs** (an HCK
    rule). This guest is not a Modern Standby system (PWR5), so the rule does not bind it.
  - Whether Windows binds and polls a zone without `_CRT` is not documented for other systems:
    **U8**. T0 answers it, because the sensor receipt's WaitRequests > 0 means the thermal manager
    is reading the zone.
  - If a critical trip turns out to be required: `_CRT` 135 °C on TCMz (observed 120.3 plus about
    15) with the 3-valid-readings rule. The generator already refuses any `_CRT` closer than
    observed + 10 and any `_CRT` without its own evidence line (`crt_why`).

**Architect condition 1: the fail-safe never latches, and every event is counted.**
- After 5 polls without a valid reading, the sensor reports `_PSV` + 2 K. The next valid reading
  reports normally again. Host test: `test_smc_thermal.c` `test_startup_and_failsafe`.
- An SMC timeout on the thermal path holds that path off for 30 s and then retries, instead of
  disabling it until the next start (`smc_keypath_set_holdoff`; host test
  `test_key_path_holdoff`). The PWR10 tool path keeps its disable-until-restart rule.
- Every transition into fail-safe is counted and written to the sensor receipt at once
  (`SensorReceipt`, `FailsafeEntries`).

**Architect condition 2: atomic contract.**
- The Microsoft thermal design guide makes the sensor part of the zone: the zone's `_DSM`
  function 2 names its sensor, the zone must carry `_DEP` on it, and a zone has at most one
  sensor.
- The ASL fragment (zone + sensor devices) and the AppleSmc version that serves `APPL0009` are
  therefore **one variable**. They move together in every experiment.
- T0 runs first and also proves U2/U8. T1 runs only after T0 passes.

**Other differences from the design text:**

| Design text | Built (rev 2) | Why |
|---|---|---|
| HID APPL0010 | **APPL0009** | The shared HID registry is append-only and APPL0009 was the next free id. Claimed there. |
| Internal IOCTL + remote I/O target to the SMC role | **In-driver registry.** The SMC role registers at the end of PrepareHardware and unregisters first in ReleaseHardware. The sensor reads through `AppleSmcThermalRead` while holding the registry lock. | Same binary, so no I/O path is needed. **No new IOCTL surface at all**, and nothing new is reachable from user mode. Unregister waits out a read in progress. |
| Sensor `_DEP` on SMC0 | **No `_DEP` on SMC0.** The zone keeps `_DEP` on its sensor (required). | A `_DEP` whose provider never signals would keep the sensor from starting. The sensor reports the fail-safe value until the SMC role appears. |
| Class=System section | **The same INF (Class=Battery), second model `ACPI\APPL0009` with its own install section, no battery.inf, same service** | One package, one service, one rollback. The sensor devnode shows under Batteries; it registers no battery interface (contract test). |
| Telemetry v11 | **SMC telemetry unchanged (v10). A per-sensor receipt `SensorReceipt` (33 × u32) on each APPL0009 device key** | The B0 gate is untouched. The bench reads one receipt per zone (`smc_receipt_decode.py --sensor-gate`). |

**_DSD read.** `IOCTL_ACPI_EVAL_METHOD` for `_DSD` on the sensor's own PDO. The property lookup
(`common/smc_acpi_props.c`) bounds-checks every length and does not depend on how the evaluator
flattens the outer package (host tests).
- If evaluation fails, the device does not start, and the receipt says `ConfigStatus dsd-eval`.
  **U9:** that `_DSD` evaluates through this IOCTL on the guest. T0 shows it.

**Wait completion** follows the WDK `thermal/simsensor` sample:
- the request completes when the temperature is strictly below Low or strictly above High;
- a timeout completes with STATUS_SUCCESS and the current temperature;
- Timeout 0 completes at once; Timeout -1 never times out;
- the output is one ULONG in tenths of a kelvin.
- Expiry resolution is 250 ms; the SMC is read every `poll-ms` (1000).

**Built artifacts:**
- **AppleSmc 0.1.0.17**, build commit `c296ddf27c68c0c47ee84186b6c6a2bf5bece385`:
  - Code Analysis /W4 /WX: 0 warnings;
  - InfVerif: VALID;
  - signer: 35F48BAE.
- **Hashes** (in `.local/handoff/night-20261126/drv-power-pkg-PWR-SMC-0.1.0.17/SHA256SUMS`):

| File | sha256 |
|---|---|
| sys | `f9287038a4dae1a6f7ba9ddac0b8e434f63813f4555f672a3a96f2cb16ecf73c` |
| inf | `5f9b22982470a1ad68608bd8dbbf30830d5cc78010eb8a7fb152c081b6309b92` |
| cat | `9d14392b0c88a7a9a783aaf4ff1f77ebb48053f8521e554b49cbb94b228a1fde` |
| pdb | `2689e5f10926470817f2864215e55dffb829638268cfdd9e79d7e31e5fd1a14e` |
| smcsensor.exe | `cf623c22e885ec80014c174109f7dd75076fb86136a6990d6e4845f00bbc1dbf` (rebuilt from the same source as d555f181's tool; the hash differs from that build) |

- **ASL fragments:** `drivers/power/applesmc/acpi/J313AppleSmcThermalT0.asl.inc` and `…T1.asl.inc`,
  generated from `config/j313-thermal.json`.
- **Offline iasl check:** compiled inside the standing DSDT (DSDTAnsDirectKbd + all includes)
  with 0 errors and 0 warnings. Disassembled, the result is a pure addition: 345 lines added, 0
  removed, against the same source without the fragment.

**Correction after EXP2941: T0 runs with AppleSmc 0.1.0.19.** 0.1.0.17 was rejected by EXP2941.
0.1.0.18 is superseded unrun: it walked every ID but neither failed closed nor read the
compatible IDs.

**0.1.0.19, build commit `5612304ec5fcbfc68b4df104b027e07546effbe8`:**
- **Role selection:**
  - the role comes from every hardware ID, then the compatible IDs;
  - a devnode naming neither device, or both, fails AddDevice with STATUS_NOT_SUPPORTED;
  - the decision is written to the device key as `AppleSmcRole`.
- **Hashes:**

| File | sha256 |
|---|---|
| sys | `0462e69a93dabb7e6949e1c348a9afc3f8d7adc41f28940b131dfb5fdcaaef60` |
| inf | `e5e8dc8a454d04fd68bd4a499cb7371a07af8e540166b73b7eb643cbcff783e6` |
| cat | `84efa2e776de96238ab1c1d80f58d0ccac8aba8e13ff388e21f3eb0f21771cf1` |
| swdevgate.exe | `728eeb1b2076e233a0f6653d86714e9c8d8c9b528855322100e7cd49c13fb618` |

- **Why the earlier tests passed:**
  - they covered only the common code and the ASL;
  - role selection was Windows-only code that no test fed a real ID list;
  - the role never ran on Windows before the bench.
- **Add-path gate:**
  - the builder is AMD64 and cannot load the ARM64 driver, so the gate runs on the guest with
    `swdevgate.exe` (software devnodes with the exact ID order);
  - kit step 2b; details in the package BUILD-INFO;
  - it cannot cover the SMC, `_DSD` (U9) or zone binding (U2/U8).

The 0.1.0.18 notes that follow are history.
- **What failed:** all three APPL0009 devnodes showed Code 10 (`0xC0000182`) and no zone
  enumerated.
- **Cause, read from the guest:**
  - Windows lists the hardware IDs as `ACPI\VEN_APPL&DEV_0009`, `ACPI\APPL0009`, `*APPL0009`,
    with the VEN/DEV form first.
  - 0.1.0.17 compared only the first string, so the sensors ran the SMC role.
  - The SMC role's `_CRS` check then failed PrepareHardware.
  - No SMC access happened: it failed before mapping.
- **Fix:** every string is checked (`common/smc_hwid.c`). Regression test: `test_smc_hwid.c`,
  using the guest's order. It failed against the old first-string rule and passes now.
- **0.1.0.18 build commit:** `defa8c92b63ee0a98f77b49d7011f1e1906d1789`.
- **Hashes:**

| File | sha256 |
|---|---|
| sys | `ada5501c7b2361e201d1e3e68e4fbefc1788e3ac9de027e1114d429441a08649` |
| inf | `fae18ca45a35dc8385be90f3c745d71cd65b67a50fc8ba51a1799a7f43a28424` |
| cat | `70f098f6341e9e82f9a7cc196b8b4f70db8421f2a9b14bdd7e60f81c7fc79993` |

- **Build checks:** /W4 /WX + Code Analysis 0 warnings, InfVerif VALID, signer 35F48BAE.
- **Mu images unchanged:**
  - TZ0001 `457080c4d01262b6c63f5aa447d3b77700e1892e42236ddb3b430bb8aaf75d97`;
  - TZ1001 `9a55e95aeee43d2bba9489439c05f792402122c58c4b05466f66e011d9d0a7d7`.
  - Both reproduced bit for bit by the bench.

## Mu build inputs (Mu owns inclusion; the power line wrote the fragment and generator)

**Base:** the standing MUCPCWIFISMC001 tree (`/Users/pavel/pwdev-offload/MUCPCWIFISMC001/work`,
image `40a8d7fd…`). The same docker image `windows-on-m1-build:local`, `--network none`,
profile `gpu-direct`, `KBD_FLAG='BLD_*_J313_KBD_BACKLIGHT=TRUE BLD_*_J313_WIFI_PCIE=TRUE'`.

**Three inputs change in `Platform/MacBookAirMid2020Pkg/AcpiTables/`:**
1. `DSDT.asl`: one block at the end of `Scope(\_SB)`, after the processor containers so the
   `_PSL` paths are already defined:
   ```
   #ifdef J313_SMC_THERMAL_ACPI
           Include ("J313AppleSmcThermal.asl.inc")
   #endif
   ```
2. `DSDTAnsDirectKbd.asl`: `#define J313_SMC_THERMAL_ACPI 1`.
3. `J313AppleSmcThermal.asl.inc`: the T0 or the T1 fragment, copied verbatim.

**Nothing else changes.** No other table, no `_CRS`, no interrupt, no stage-2 map, no IRQ route.
So the launch budget stays 61/13.

**Files and recipe:** `.local/handoff/night-20261126/drv-power-mu-thermal/` in the power worktree.
- It holds `new-t0/` and `new-t1/` (the three files each), `repro-thermal.sh` and `SHA256SUMS`.
- The script clones the tree (APFS), rebuilds the base, and gates on it reproducing 40a8d7fd. It
  then builds T0 and T1 and prints each hash.
- **Run it only when no bench launcher is active** (heavy host load).

**Expected identifiers:**
- **MUCPCWIFISMCTZ0001** (T0) and **MUCPCWIFISMCTZ1001** (T1), output files
  `J313_EFI-mucpcwifismctz0001.fd` / `…tz1001.fd`.
- Hashes come from the script's shasum output when it is run. None is quoted before that.

**A new Mu is a new standing-pair member.** Pair = standing m1n1 (unchanged) + MUCPCWIFISMCTZ0001
+ AppleSmc 0.1.0.19. **Recovery stays the current pair:** m1n1 standing + MUCPCWIFISMC001
40a8d7fd + AppleSmc 0.1.0.16.

**Build window:** the power line runs `repro-thermal.sh` only after the bench says "bench free"
(J313 idle at the resident proxy, no launcher). The base must reproduce 40a8d7fd first.

**Mu-only gate before T0** (the same pattern as MUCPCWIFISMC001):
- G1: base = 40a8d7fd;
- G2: iasl -d DSDT diff = pure addition of TSN0–2 and TZCP/TZCE/TZBT;
- G3: every other generated table byte-identical.

## Sources inspected

**Microsoft, Windows thermal design guide**
(https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/design-guide):
- the "Implementing ACPI objects" table;
- the sensor, cooling-interface and processor-throttling sections;
- "Thermal throttling algorithm".

**Microsoft, thermal-extensions _DSM**
(https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/device-specific-method-for-microsoft-thermal-extensions):
- functions 1–3;
- the _DEP requirement.

**Not read: ACPI 6.5 chapter 11** (uefi.org returned 403). The passive equation below is
Microsoft's restatement of it. Its units are an open item (U4).

**Measurements:**
- EXP2937: the SMC sensor decode, recorded in the shared notes;
- EXP2853 / EXP2852: the 73 % P-core cap, recorded in GPU_CURRENT_STATE and EXPERIMENTS on the
  integration line;
- EXP2808: PARK-1.

**Mu:** `Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl` on `feature/j313-gpu-ans-cppc`
(CPPC, `_PSD`, `\_SB.SOC.CLU0/CLU1`). The checked-out Mu branch has no `_CPC`. **No thermal zone
exists in any J313 table.**

**m1n1:** `src/hv_cppc.c`, read from the m1n1 history (`int/gpu/dram-policy` 1d960754; the
standing integration 81c450e2 has the same core).

**This tree:**
- AppleSmc `windows/src/driver.c`, `keys.c` and `events.c`;
- `common/smc_keys.c`;
- `acpi/J313AppleSmc*.asl.inc`, generated by `tools/generate_smc_contract.py` from
  `config/j313-smc.json`.

**Asahi:** macsmc-hwmon and the t8103 hwmon dtsi files. They have no CPU-die keys and no thermal
policy; nothing was copied.

## WINDOWS CONTRACT (R, design guide unless noted)

**Objects Windows honours in a thermal zone:**
- `_TMP`, `_PSV`, `_TC1`, `_TC2`, `_TSP`, `_PSL`, `_TZD`, `_HOT`, `_CRT`;
- `_ACx`/`_ALx` (fans only, on/off);
- `_DSM` UUID `14d399cd-7a27-4b18-8fb4-7cb7b9f4e500`;
- `_DEP`;
- Notify 0x80 (temperature changed or trip crossed) and 0x81 (trip values changed).

**Required objects:**
- At least one zone must define `_CRT`.
- `_HOT` must be lower than `_CRT`.
- `_TSP` is in tenths of a second and must be greater than zero.

**Passive algorithm:**
- ΔP[%] = `_TC1`·(Tn − Tn−1) + `_TC2`·(Tn − `_PSV`), and Pn = max(Pn−1 − ΔP, MTL).
- The minimum throttle limit MTL comes from `_DSM` function 1.
- P is a performance *limit*: 100 means unthrottled.
- The thermal manager samples every `_TSP`.

**Temperature source.** Windows supports two:
1. ACPI `_TMP` with Notify 0x80;
2. **a temperature sensor driver.**

For the sensor driver:
- the zone's `_DSM` function 2 returns a reference to the sensor device;
- the zone carries `_DEP` on that device;
- the sensor completes `IOCTL_THERMAL_READ_TEMPERATURE`
  (`CTL_CODE(FILE_DEVICE_BATTERY, 0x24, METHOD_BUFFERED, FILE_READ_ACCESS)`);
- input is `THERMAL_WAIT_READ {Timeout ms (0 = now, -1 = none), LowTemperature,
  HighTemperature}`; output is the temperature in tenths of a kelvin;
- the request stays pending until the temperature leaves (Low, High) or Timeout expires;
- **at most one sensor per zone**; one sensor may serve several zones;
- the guide asks for the sensor driver to sit outside the thermal-zone stack.

**Cooling devices:**
- Processors are an **in-box** cooling device. "The thermal manager communicates the thermal
  throttling percentage to the processor power manager (PPM)."
- Under throttling, "the maximum performance level should equal the throttling performance".
- A device appearing in several zones gets the lowest percentage.
- A custom device would implement `GUID_THERMAL_COOLING_INTERFACE`
  (`ActiveCooling(Engaged)`, `PassiveCooling(Percentage)`). **We do not need one:** the P cores
  are the cooling device.

**Policy driver:** a custom thermal policy driver makes Windows ignore every trip point and
constant. **Not used:** we keep the in-box policy.

## SMC CONTRACT (R: EXP2937 and AppleSmc 0.1.0.16)

**Keys used** (all `flt`, 4 bytes, readable live):

| Zone sensor | Key | Measured behaviour |
|---|---|---|
| CPU-P | TCMz | Maximum over the z keys. Plateau at 118–120 under sustained GravityMark (firmware regulation). Responds within 1 s. |
| CPU-E / SoC-hot proxy | Te3z | Peak 111.3. Above 110 for 0 / 98 / 103 s in FULL 1/2/3, matching the GPU firmware throttle. |
| Battery | TB0T | 31 at idle, 39.5 peak. |

- **Margin:** z = x + a fixed whole-degree margin per key at idle (Tp4 +17, Te3 +20; TCMz follows
  Tp4z). Whether the margin holds under load is U. The bench now logs the a/b/x/z pairs in every
  measured run (U1).
- **Read rate:** one read per sensor per second. That is 3 messages/s, against the 25/s key-path
  cap and the 0-timeout record of 16+ reads/s for 909 s.
- **No SMC write anywhere.** Reads go through `smc_keypath_do` (the read allow-list) and
  `command_allowed` (read commands only).

## TRANSLATION

**Who serves the zone temperature.** Choice: **AppleSmc as a temperature-sensor driver**,
Windows source 2.
- **Accepted: sensor driver.** It is the documented Windows path. It keeps one owner of the SMC
  mailbox (AppleSmc already owns the RTKit endpoint and the key path). It needs no ACPI method to
  reach a driver. And the thermal manager's long-poll (`THERMAL_WAIT_READ`) is a direct fit for a
  1 Hz poller.
- **Rejected: an operation region served by the driver** (`_TMP` reads a region whose handler the
  driver registers through the ACPI interface). It works in principle, but `_TMP` then blocks
  inside the AML interpreter on an SMC round trip. It also needs a Notify path to signal changes,
  and it is not the path the guide documents for driver-sourced temperatures.
- **Rejected: a Mu/m1n1 shadow value.** m1n1 would have to poll the SMC behind AppleSmc's back,
  so two owners on one mailbox. Or it would need a new hand-over channel for a value only the
  guest driver reads. That breaks the ownership rule, and the hypervisor is absent in the
  standalone launch.

**Device layout.** Three ACPI sensor devices at `\_SB`, one per zone. A sensor device knows which
key it serves from its own data, so one zone has exactly one sensor:

```
Device (\_SB.TSN0) { Name (_HID, "APPL0009") Name (_UID, 0)       // CPU-P
    Name (_DEP, Package () { \_SB.SMC0 })
    Name (_DSD, Package () { ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"), Package () {
        Package () { "apple,sensor-key",  "TCMz" },
        Package () { "apple,sensor-type", "flt " },
        Package () { "apple,sensor-size", 4 },
        Package () { "apple,sensor-margin-mc", 0 },    // reported = value - margin (milli-degC)
        Package () { "apple,sensor-poll-ms", 1000 },
        Package () { "apple,sensor-failsafe-dk", 3852 }, // reported when no valid read (PSV + 2 K)
        Package () { "apple,sensor-crt-debounce", 3 },   // valid readings >= CRT before reporting it
        Package () { "apple,sensor-crt-dk", 3982 } } })
}
ThermalZone (\_TZ.TZCP) {
    Name (_DEP, Package () { \_SB.TSN0 })
    Method (_DSM, 4) { ... fn 0: 0x7, fn 1: MTL, fn 2: Return (\_SB.TSN0) }
    Name (_PSV, 3832)   // 110.0 degC on TCMz
    Name (_CRT, 3982)   // 125.0 degC
    Name (_TC1, ...) Name (_TC2, ...) Name (_TSP, 10)
    Name (_PSL, Package () { \_SB.SOC.CLU1.CPU4, \_SB.SOC.CLU1.CPU5,
                             \_SB.SOC.CLU1.CPU6, \_SB.SOC.CLU1.CPU7 })
}
```

- No `_TMP`: the sensor is the source. U2: whether Windows accepts a zone with no `_TMP`; the T0
  run checks it.
- **Every number and name above is generated per machine** (see PORTABILITY).

**Driver roles (one binary, `AppleSmc.sys`).** `EvtDeviceAdd` selects the role from the hardware
ID.

`ACPI\APPL0008` stays the **SMC role** (battery, buttons, key path). It adds:
- a private device interface `GUID_APPLESMC_SENSOR_INTERNAL`;
- `IOCTL_APPLESMC_SENSOR_READ`, internal device control and kernel-only: it refuses a user-mode
  requestor and is never reachable from the user IOCTL path. It carries key, size and type and
  returns milli-degC through `smc_keypath_do`.
- It is not gated by `SmcKeyAccess`: that gate covers the diagnostic user path only, and the
  thermal read is production. It gets its own rate bucket and counters (telemetry v11).

`ACPI\APPL0009` is the **sensor role**:
- a new INF model, Class=System, with no battery class and no preprocess;
- it reads its `_DSD` at PrepareHardware;
- it opens the SMC role through a remote I/O target found by interface arrival, closed on
  query-remove;
- it runs a 1 Hz passive timer;
- it keeps a manual queue of `IOCTL_THERMAL_READ_TEMPERATURE` requests.

Each tick the sensor role reads the key, converts it, and completes the pending requests:
- **Conversion:** tenths of a kelvin = (milli-degC − margin + 273150) / 100, rounded to nearest.
- **Completion:** a request completes when T ≤ Low, T ≥ High, or its Timeout has elapsed.
  Timeout 0 completes at once with the last value; -1 never times out.

Why two devices and not the SMC device itself:
- `IOCTL_THERMAL_READ_TEMPERATURE` carries no zone, so one device cannot serve three different
  keys;
- the guide asks for a sensor outside the thermal stack;
- battc owns `FILE_DEVICE_BATTERY` IOCTLs on the SMC device.

**Failure rules (fail toward cooling, never toward a shutdown):**
- **No valid reading for 5 s** (SMC timeout, key path disabled, SMC role absent, D3): report
  `sensor-failsafe-dk` (_PSV + 2 K).
  - The zone throttles the P cluster down to MTL, which is bounded performance loss.
  - The SoC firmware still regulates underneath.
- **A value at or above `_CRT`** is reported only after `sensor-crt-debounce` consecutive valid
  readings. One bad decode cannot trigger a critical shutdown.
- **A decode error, NaN or a value outside −40..150 °C** is not a valid reading.

**Hysteresis.** The in-box passive loop is an integrator.
- Above `_PSV` it lowers the limit by ΔP each `_TSP`; below `_PSV` it raises it back.
- Pn settles where T ≈ `_PSV`; it does not switch on and off.
- Damping comes from `_TC1` (the rate term); `_TSP` = 1 s matches the sensor rate.
- The driver adds no filter, because a filter would add lag to an integrator.
- Oscillation is measured on the bench (see verdict rules) and tuned through `_TC1`/`_TC2` only.

**MTL** (`_DSM` function 1): **50 %** to start.
- EXP2853 showed 73 % already removes the loss: P cluster capped at P-state 8, 2184 MHz.
- 50 % leaves room for the controller and keeps CPU-bound loads from collapsing.
- Below the floor, the SoC firmware's own clamp remains the backstop.

## POLICY AND THRESHOLDS (J313 row; every number is per-machine data)

| Zone | Sensor key | _PSV | _CRT | _PSL | Reasoning |
|---|---|---|---|---|---|
| TZCP (CPU-P) | TCMz | **110.0** | **125.0** | CPU4–7 | Firmware holds TCMz at ~120 (EXP2937). The OS must act ~10 °C earlier to keep the firmware out of its clamp, as CLPC does. 125 is above every value seen (max 120.3), so it trips only if firmware regulation fails. |
| TZCE (SoC-hot proxy) | Te3z | **108.0** | — | **CPU4–7** | Te3z above 110 matches the GPU throttle (I: gpu-sochot-temp 111 in the ADT). Its heat comes from the P cluster next to it (it rose 64 → 111 °C with the P load while the E cores were lightly loaded, I). So it cools the P cores, not the E cores. E-core throttling is not in v1. |
| TZBT (battery) | TB0T | **45.0** | — | CPU4–7 | Peak 39.5 under GravityMark at 96 % charge, and CPU heat raised it from 31 °C. 45 is a margin under common Li-ion charge limits (U: Apple's limit is unknown). Charging policy itself stays with the SMC. |

- `_HOT` is omitted everywhere. It requests S4 hibernation, which this platform does not support
  (PWR5/PWR8).
- `_CRT` is on TZCP only. It requests the orderly shutdown, which has worked since the AppleAns 0.4.2 shutdown fix.

**Starting constants:** `_TC1` = 1, `_TC2` = 1, `_TSP` = 10 (1 s), MTL 50.
- They are conservative because the equation's temperature units (tenths of a kelvin or whole
  kelvins) are not settled from a primary source (U4).
- If the units are tenths, TC2 = 1 gives 10 % per kelvin above _PSV per second. If they are
  kelvins, it gives 1 %.
- T1 measures which one applies (the slope of "% Passive Limit" against the temperature excess)
  before any tuning.
- **Settled by EXP2961 (R):** about 1 % per kelvin per unit constant. See "Measured law" in the T1
  reading aid.

**Bench targets** (from the architect):
1. no time with Te3z above 110 under sustained GravityMark FULL×3;
2. FULL 3 score at least 97 % of FULL 1;
3. cold Counter-Strike and a CPU-bound load not below today's (−2 % noise band);
4. no oscillation: across 60 s of steady load, the "% Passive Limit" swing is at most 15 points
   and TCMz stays within ±3 °C.

**Tuning order:** _PSV first (TZCE 108 → 106 if Te3z still crosses 110), then MTL, then TC1/TC2.
One variable per run.

## INTERACTION WITH WHAT EXISTS

**CPPC path (R, source; I for the PPM step):**
- `_CPC` gives each P core a Desired register in the hv_cppc page (0x300040000 + cpu·0x40). Max,
  Min and Guaranteed are null.
- hv_cppc takes the **maximum of the four P cores' Desired values** and selects the lowest
  P-state whose MHz covers it (`pstate_for`). It then calls `cpufreq_set_cluster_pstate`, so
  frequency is set per cluster. `_PSD` is HW_ALL per cluster.
- A thermal limit therefore lowers the P clock only if PPM folds it into the Desired values it
  writes. Max is null, so Desired is the only channel.
- PPM demonstrably does this for `PROCTHROTTLEMAX`: EXP2852 measured Desired 600..2181 and the
  cluster at P-state 8 at 73 %.
- The design guide says the thermal percentage becomes the PPM's maximum performance level, so
  the same fold is expected (I, strong).
- **T1 falsifies it directly:** the HV's P-cluster P-state histogram must drop below P-state 12
  while "% Passive Limit" < 100.
  - If it does not, the fix belongs in the CPPC contract: expose a Max register in `_CPC` and
    honour it in hv_cppc (m1n1 owns it).
  - It is not a driver workaround.
- The launch token (`WOM1_PCPU_PSTATE`) does not cap under CPPC and is not involved.

**PARK-1** (`CPMINCORES1` = 100, standing):
- Parking and thermal throttling are independent PPM inputs.
- The zone lowers the P limit; all P cores stay unparked.
- No `ACPI000C` processor aggregator goes in `_TZD`: parking as a cooling action is not wanted.

**EXP2853 reference effect.** A static 73 % P cap gave FULL 8330 / 8327 / 8273 (f2/f1 1.000)
for 1.6 % cold cost. The zone should reach the same sustained result with **no** cold cost,
because it engages only above _PSV.

**Guest power plan:** untouched. The zone is ACPI and driver only (standing rule).

## WHAT IS STILL UNKNOWN

- **U1:** whether the z − x margin is fixed under load. The bench now logs the pairs. If it is
  fixed, zone thresholds may move to x keys by data change only (`sensor-key`/margin rows).
- **U2:** whether Windows accepts a zone whose temperature comes only from the `_DSM` sensor,
  with no `_TMP`. The Modern Standby HCK text demands `_TMP`, but the guide documents the sensor
  path. T0 shows it (zone visible, temperature counter populated).
  - Fallback: a `_TMP` that returns the sensor value is not possible from AML.
  - So the fallback is the operation-region design above, as its own decision.
- **U3:** whether PPM's thermal limit reaches the CPPC Desired values (see above; T1 falsifies
  it).
- **U4:** the units of the passive equation. T1 measures them.
- **U5:** the Apple battery temperature limit. 45 is conservative and is not a source value.
- **U6:** whether the SMC stays responsive enough at 3 reads/s plus the bench logger during
  SoC-hot events. Each read is bounded by the key-path timeout, and failure is fail-safe.

## OWNING LAYERS AND FILES

**Per-machine data, power worktree:** a new `config/j313-thermal.json` holding:
- the zones;
- the sensor rows: key, type, size, margin, fail-safe, CRT debounce;
- the thresholds and constants;
- the `_PSL` ACPI paths.

**Generator:**
- new `tools/generate_thermal_contract.py`, in the same style as `generate_smc_contract.py`;
- it emits `drivers/power/applesmc/acpi/J313AppleSmcThermal.asl.inc`;
- it refuses the output if `_HOT` ≥ `_CRT`, `_TSP` = 0, a `_PSL` path is missing from the DSDT,
  or a zone has more than one sensor.

**Mu:** owns inclusion of the fragment into
`Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl` on the CPPC branch, next to the SMC0
fragment. The Mu image is a new standing candidate image.

**AppleSmc:**

| File | Change |
|---|---|
| `windows/src/driver.c` | role selection; the SMC role adds the internal interface and the internal IOCTL dispatch |
| `windows/src/sensor.c` (new) | sensor role: `_DSD` read, remote target, timer, wait-read queue, fail-safe |
| `common/smc_thermal.[ch]` (new, host-tested) | dK conversion, wait-read completion predicate, fail-safe and CRT debounce state machine, validity range |
| `windows/include/applesmc_ioctl.h` | internal IOCTL and GUID; telemetry v11 sensor counters |
| `windows/AppleSmc.inf` | APPL0009 model, Class=System section, same service |
| `tools/smc_receipt_decode.py` | v11 decode; B0 gate unchanged plus "SensorTimeouts 0" |

**m1n1:** no change unless U3 fails. If it fails: `_CPC` Max register plus an hv_cppc clamp, as
the m1n1 line's own change.

## PORTABILITY

- **The driver holds no machine data.** Key, type, size, margin, poll period, fail-safe and CRT
  debounce come from each sensor device's `_DSD`.
- **Thresholds, constants and the `_PSL` cooled-device list are ASL generated from the
  per-machine JSON.**
- The contract test that bans sensor key names in driver and tool logic extends to `sensor.c` and
  `smc_thermal.c`.

**What M4 Pro must supply:**
1. a census of its SMC keys with this tool (SMC protocol assumed the same; the keys will differ);
2. one sensor row per zone: the hottest P-cluster key or keys, which on M4 Pro means several P
   clusters, so either several zones or one maximum key;
3. the SoC-hot proxy key and the battery key;
4. `_PSL` paths for its P cores;
5. thresholds from its own sustained-load run, using the method here: OS `_PSV` about 10 °C under
   the firmware plateau, `_CRT` above every observed value;
6. its CPPC path, which is the same chain if the hypervisor exposes the same `_CPC` shape.

**Multi-cluster machines** get one zone per P cluster, each with its own `_PSL`, or one zone with
a max key. This is a JSON choice, not code.

## TESTS (deterministic parts, host, before any hardware)

**`common/tests/test_smc_thermal.c`:**
- conversion of 0 °C, 110.0, 125.0 and −40, and rounding of .05;
- completion predicate: Low/High edges, Timeout 0, -1 and n ms;
- fail-safe after exactly 5 missed ticks and recovery on the next valid read;
- CRT debounce: 2 valid readings above CRT report CRT − 0.1, the 3rd reports the value, and an
  invalid reading resets the count;
- the validity range;
- the margin applied once.

**`tests/test_thermal_contract.py`:**
- the generator output matches the JSON;
- it refuses `_HOT` ≥ `_CRT`, `_TSP` 0, two sensors in one zone and a missing `_PSL` path;
- units are in tenths of a kelvin;
- the DSDT CPU paths exist on the Mu CPPC branch, using a fixture copy;
- a single `_CRT` zone.

**`tests/test_applesmc_contract.py`:**
- the internal IOCTL refuses a UserMode requestor (source assertion);
- it is not reachable through `IOCTL_APPLESMC_KEY`;
- no write is constructible;
- the sensor role creates no battery interface;
- no machine key names appear in the new files.

## BENCH PLAN AND KIT TEXT (rev 2; one variable per experiment = the atomic contract)

**T0 — zone present, thresholds unreachable** (`_PSV` 150 °C on all three zones, no `_CRT`).
- **Variable:** MUCPCWIFISMCTZ0001 + AppleSmc 0.1.0.19, together (0.1.0.17 rejected by EXP2941, 0.1.0.18 superseded).
- **m1n1:** standing, unchanged.

1. **BEFORE entry.**
   - Standing pair; the Mu G1–G3 gate PASS; package hashes checked against `SHA256SUMS`.
   - Recovery: the current pair (MUCPCWIFISMC001 40a8d7fd + 0.1.0.16).
   - Power source named; presence check.
2. **On the current standing boot** (old Mu: no APPL0009 devnodes exist, so this is 0.1.0.16 plus
   the dormant sensor code):
   - `pnputil /add-driver AppleSmc.inf /install`, then check DriverVer 0.1.0.19 and the sys hash;
   - B0 gate (`--b0-gate --boot-id --start-count`) PASS;
   - **2b. Add-path gate**, elevated, run on this boot (no real APPL0009 devnode exists here). All
     three must print GATE_PASS:
     - `swdevgate sensor 15 "ACPI\VEN_APPL&DEV_0009" "ACPI\APPL0009" "*APPL0009"` (role 2,
       SensorReceipt config 1);
     - `swdevgate smc 15 "ACPI\VEN_APPL&DEV_0008" "ACPI\APPL0008" "*APPL0008"` (role 1, Code 10
       0xc0000182, stops at `_CRS`);
     - `swdevgate none 15 "ACPI\APPL0008" "ACPI\APPL0009"` (role 0, Code 31).
     Then check that the real APPL0008 is still Started and the B0 gate still PASS;
   - shut down in order.
3. **Boot MUCPCWIFISMCTZ0001** with the standing m1n1 and launcher (FD pin = the T0 hash).
4. **Checks, read-only:**
   - `Get-PnpDevice -InstanceId 'ACPI\APPL0009\*'`: 3 devices, Status OK;
   - `Get-PnpDevice -InstanceId 'ACPI\THERMALZONE\*'`: 3 zones;
   - each sensor:
     `reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0009\<n>\Device Parameters"`, then
     `smc_receipt_decode.py <file> --sensor-gate --boot-id <id>`: **SENSOR_GATE PASS**. This
     needs ConfigStatus ok (U9), ReadOk > 0, Failsafe 0, FailsafeEntries 0, and **WaitRequests > 0**
     (the thermal manager reads the zone: U2/U8);
   - `typeperf "\Thermal Zone Information(*)\Temperature" "\Thermal Zone Information(*)\% Passive Limit" "\Thermal Zone Information(*)\Throttle Reasons" -si 1`
     logged for the whole run;
   - the standing 1 Hz SMC logger set (TCMz, Te3z, TB0T included) beside it;
   - the B0 gate PASS again.
5. **Load:** GravityMark FULL × 3 back to back without cool-down (the EXP2937 shape), then 300 s
   idle.
6. **T0 PASS (all required):**
   - the sensor gate PASS on all 3 sensors at the end;
   - zone Temperature (in K) equals the logger's TCMz / Te3z / TB0T within ±1 K at the nearest
     logger sample, at most one sensor poll period (`apple,sensor-poll-ms`, 1000 ms) apart.
     - Restated 2026-11-26 after EXP2952; the tolerance is unchanged.
     - "Same second" mixed two unsynchronised 1 Hz clocks. TCMz moves within a second, so idle
       same-second matches were only 39/55/60 of 60.
     - At the nearest sample, all three zones matched within 0.05 K.
     - ACCEPTED by the architect 2026-11-26 (on the EXP2952 numbers above); applies to T0 and T1.
   - "% Passive Limit" = 100 throughout;
   - GravityMark per FULL within ±2 % of EXP2937 (8452 / 7437 / 6968);
   - KeyTimeouts 0 and Errors 0 in the SMC telemetry; SentMgmt 0.
7. **T0 FAIL** = DROP to the recovery pair, then diagnose from the receipts.
   - WaitRequests 0 means the zone is not bound (U2/U8 negative).
   - ConfigStatus dsd-eval means U9 is negative.

**T1 — real thresholds.** Only after T0 PASS, and only on the architect's explicit order (FULL ×3
back to back).
- **Variable:** MUCPCWIFISMCTZ1001 + AppleSmc 0.1.0.19. The package is the same as T0, so only the
  ASL numbers move.
- **Steps 3–5 as T0, plus the HV CPPC lines** (P-cluster P-state per second from the hv_cppc
  trace) in the same run. The CPPC fold (U3) is confirmed or falsified there.
- **KEEP (all required):**
  - Te3z above 110 for 0 s;
  - FULL3 / FULL1 ≥ 0.97;
  - every second with "% Passive Limit" < 100 shows a P-cluster P-state below 12 (U3 confirmed);
  - no oscillation: over 60 s of steady load, "% Passive Limit" swings at most 15 points and
    TCMz stays within ±3 °C;
  - one cold FULL not below 8461.2 by more than 1.2 % (≥ 8359.7; architect rule);
  - cold Counter-Strike only with the owner's Steam word for the day; a CPU-bound load within
    −2 % of today (the zone idle while cold);
  - sensor gate PASS; KeyTimeouts 0; SentMgmt 0.
- **U3 falsified** ("% Passive Limit" < 100 while the P-state stays at 12): stop. A `_CPC` Max
  register plus an hv_cppc clamp goes to the m1n1 line as its own change.
- **Other failure:** DROP to the recovery pair, then one tuning variable per run (TZCE `_PSV`,
  MTL, `_TC1`/`_TC2`).

**Recovery (both runs):**
- Boot the current pair (MUCPCWIFISMC001 40a8d7fd): the zones and sensors disappear with the ASL.
- Package rollback, only if needed: delete the 0.1.0.19 OEM package with `/uninstall`, reinstall
  0.1.0.16, and check the version.
- **No critical shutdown is possible in T0 or T1:** there is no `_CRT`.

**KEEP/DROP** weighs:
- correctness: U2, U3, U8 and U9 proven, and no fail-safe entries;
- heat: Te3z and TCMz;
- performance: sustained gain with no cold loss;
- portability: no machine data in code (contract tests).

KEEP makes the T1 pair standing. DROP returns to the recovery pair.

## EXP2947 correction: zone `_DSM` function 2 returns a String (2026-11-26)

**EXP2947 (TZ0001 + 0.1.0.19): the sensor half passed and the zone half failed.**
- Sensors: APPL0009 0..2 started, `_DSD` evaluated (U9 positive), ReadOk 240, 0 fail-safe.
- Zones: all three `ACPI\ThermalZone` devnodes Code 10, ProblemStatus 0xC0140009
  STATUS_ACPI_INVALID_OBJTYPE. WaitRequests 0, so the thermal manager never opened a sensor.

**Cause (strongest, offline).** Function 2 was `Return (\_SB.TSN0)`, which evaluates to a Device
object. It is the only object in the zone whose type is not plain Integer/Buffer/Package.
- Microsoft's prose says "a reference to the device".
- Microsoft's only published sample (design guide, temperature sensors) returns the path as a
  String: `Case (2) { Return ("\_SB.TSEN") }`.

**Fix.** Commit 3017404d: function 2 returns `"\\_SB.TSN<n>"`.
- In AML: StringPrefix 0x0D followed by `\_SB.TSN<n>`. Checked with iasl: 0 errors, and the
  disassembly differs from the earlier fragment only in those three lines.
- `test_dsm_fn2_returns_path_string` fails on the old generator and passes on the new one.
- AppleSmc stays at 0.1.0.19.

**Mu inputs** (Mu ids MUCPCWIFISMCTZ0002 / TZ1002): `.local/handoff/night-20261126/drv-power-mu-thermal-v2/`.
- Same tree, flags and G1 gate as before.
- Not built yet: the build needs the bench free.

**Next suspects if the zones still fail:**
- `_TMP` absent. A design-guide sentence asks for it but was not verified verbatim, and the sensor
  sample has none.
- `_PSL` versus `_TZD` (both are documented).

### Zone objects against the primary source (EXP2947 order, 2026-11-26)

**Sources**, re-read on 2026-11-26:
- MS-BRINGUP: "Device-specific method for Microsoft thermal extensions" (bringup).
- MS-GUIDE: the thermal design guide (device-experiences/design-guide).
- MS-DEVTM: device-level thermal management.

The quotes are short excerpts, and the samples are named by what they return.

| Object | Requirement (source) | Our AML (decompiled) | Verdict |
|---|---|---|---|
| `_DSM` fn 0 | the query function, "always required" (MS-BRINGUP). Samples return a Buffer bitmask, e.g. `Buffer() {0x5}` (MS-GUIDE). | `Return (Buffer (One) {0x07})` | OK |
| `_DSM` fn 1 | "An integer value with the current minimum throttle limit, expressed as a percentage" (MS-BRINGUP). | `Return (0x32)` | OK |
| `_DSM` fn 2 | Prose: "A reference to the device that will return the temperature" (MS-BRINGUP, MS-GUIDE). The only sample is `Return ("\_SB.TSEN")`, a String (MS-GUIDE). | TZ0001: `Return (TSN0) /* \_SB_.TSN0 */`, a Device object. TZ0002: `Return ("\\_SB.TSN0")`. | **TZ0001 WRONG TYPE** (EXP2947 0xC0140009; ACPICA: AE_TYPE). TZ0002 OK. |
| `_DEP` | "required to include a _DEP object" when fn 2 reports a sensor (MS-BRINGUP). Sample: `Package() {\_SB.TSEN}`. | `Name (_DEP, Package (0x01) {TSN0})` | OK |
| `_PSV` | starts throttling; sample `Return (3530)`, an Integer in tenths of a kelvin (MS-GUIDE). | `Name (_PSV, 0x1088)` | OK |
| `_TC1` `_TC2` | samples `Name(_TC1, 1)`, `Name(_TC2, 1)` (MS-GUIDE). | `One`, `One` | OK |
| `_TSP` | "Must be greater than zero"; tenths of a second (MS-GUIDE). | `0x0A` | OK |
| `_PSL` | "(Optional) Lists the processors… may be included in _TZD instead—Windows supports both" (MS-GUIDE). No sample. | Package of 4 references to ACPI0007 devices CPU4-7 | OK by the text; acceptance by acpi.sys **unverified** |
| `_TMP` | For Modern Standby PCs (an HCK rule): "Each thermal zone must report actual temperature on the sensor (_TMP)". For ACPI-based temperature: "should support _TMP". The sensor-driver sample has none (MS-GUIDE). | absent | **unverified** (not a Modern Standby PC; no sentence requires it with a sensor driver) |
| `_CRT` | at least one zone "must have _CRT specified. If not, the system does not go through the shutdown path" (MS-GUIDE). | absent (T0/T1 ruling) | accepted gap; a later experiment of its own |
| `_HOT` `_TZP` | `_HOT` optional; `_TZP` appears only in a sample (`Name(_TZP, 0)`). | absent | OK |

**Pre-bench gate G4.** `tools/check_thermal_aml.py` (commit 0eb3086b) runs on the BUILT DSDT/SSDT.
- ACPICA `acpiexec` evaluates every zone object: `_DSM` fn 0/1/2, `_DEP`, `_PSV`, `_TC1`, `_TC2`,
  `_TSP`, `_PSL`, `_CRT`, `_HOT`, the sensor `_HID` and every `_PSL` processor's `_HID`.
- It asserts the type and value of each object against the table above and the config.
- It reports the presence of `_TMP`, `_TZP` and `_TZD`.
- `tests/test_thermal_aml_gate.py` compiles each fragment in a minimal DSDT. The EXP2947 fragment
  fails: ACPICA rejects `Return` of a Device object with AE_TYPE. So this gate would have stopped
  TZ0001 before the bench.

**What else can be checked without the J313:**
- Load the image's tables in a Windows ARM64 VM (QEMU virt + the same DSDT as an override) to see
  whether acpi.sys starts the zones. Not done. It needs a Windows ARM64 VM with an ACPI table
  override, and the APPL0009 sensor would have no SMC behind it, so the zone could start but would
  read only the fail-safe value.

**Unverified before hardware:**
- whether acpi.sys accepts a zone without `_TMP` when a sensor driver serves it;
- `_PSL` versus `_TZD`;
- any acpi.sys type rule beyond the published samples (acpiexec is ACPICA, not Windows).

**If T0 fails again, collect before rollback:**
1. Per ThermalZone devnode: problem code, DEVPKEY_Device_ProblemStatus, DriverInfPath, and
   `DEVPKEY_Device_PowerRelations` / dependency state.
2. The System log since boot from the providers Microsoft-Windows-Kernel-Acpi,
   Microsoft-Windows-Kernel-PnP and Microsoft-Windows-Kernel-Power (thermal events 86/125), as
   `wevtutil qe System /q:"*[System[Provider[@Name='<provider>']]]" /f:text`.
3. The Microsoft-Windows-Kernel-PnP/Configuration log for the three zone instance paths.
4. An ETW capture of the zone start, all levels. Providers: Microsoft-Windows-Kernel-Acpi
   {C514638F-7723-485B-BCFC-96565D735D4A} and Microsoft-Windows-Kernel-PnP
   {9C205A39-1250-487D-ABD7-E831C6290539}.
   - Run it around one `pnputil /restart-device "ACPI\ThermalZone\TZBT"`. That is a PnP step
     and needs its own BEFORE.
5. The SensorReceipt of each APPL0009, WaitRequests in particular.
6. typeperf "Thermal Zone Information" instances.

## T1 reading aid (2026-11-26): what the counters should show when _PSV 110 engages on TCMz

**Sources:**
- MS thermal design guide: https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/design-guide
- MS thermal-extensions _DSM: https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/device-specific-method-for-microsoft-thermal-extensions
- WDK simsensor sample, for the sensor IOCTL semantics.

**Not found in any Microsoft page:**
- the help text of the "Thermal Zone Information" counters (% Passive Limit, Throttle Reasons);
- the Processor Information "Performance Limit Flags" bits;
- the Kernel-Power thermal event ids.

For those the expectation below is labelled I, and the T1 verdict must rest on the documented
quantities.

### The algorithm (R, design guide "Thermal throttling algorithm")

- `DP [%] = _TC1 × (Tn – Tn-1) + _TC2 × (Tn – Tt)`
  - Tn and Tt are "in tenths of a degree Kelvin"; Tt is `_PSV`.
  - DP is "a linear value between 0 (fully throttled) and 100 percent (unthrottled)".
- `Pn = max(Pn-1 – DP, MTL)`. MTL is `_DSM` fn 1, read "at boot and any time the thermal zone
  receives ACPI Notify (0x81)".
- When it runs: "evaluated and applied when … (_PSV) is exceeded, and at every temperature sampling
  interval (_TSP) until the temperature is cooled below it and the thermal limit returns to 100
  percent".
- Processors: "the thermal manager communicates the thermal throttling percentage to the processor
  power manager (PPM)… the maximum performance level should equal the throttling performance
  requested by the thermal manager".
- Several zones: if a cooling device is in several zones, "the thermal limit that constrains the
  device the most (that is, the lowest percentage) is passed". TZCP, TZCE and TZBT all list
  CPU4-7, so the lowest of the three limits applies.
- A policy driver, if present, makes trip points and constants "completely ignored". The guest has
  none (I; check `Get-PnpDevice` for a thermal policy device if T1 shows no reaction).

### How engagement reaches us without Notify 0x80 (R + I)

- The guide says the hardware "must signal" a `_PSV` crossing with Notify 0x80. That is the ACPI
  `_TMP` path.
- With a temperature-sensor driver, the crossing arrives as the completion of a pending
  `IOCTL_THERMAL_READ_TEMPERATURE`:
  - THERMAL_WAIT_READ carries `{Timeout, LowTemperature, HighTemperature}`;
  - simsensor semantics: the request completes when temp > High or temp < Low, or on Timeout.
- EXP2952 idle saw 1479 wait requests in 300 s, so the thermal manager is polling with timeouts or
  thresholds (R).
- **T1 expectation (I):** the first TCMz sample above 110.0 °C completes a pending wait within one
  `apple,sensor-poll-ms` (1000 ms). Polling then continues at `_TSP` = 10 = 1 s.
  - The guide's own example writes `_TSP = 5000 milliseconds` against its tenths-of-a-second
    definition.
  - We follow the definition (10 = 1.0 s); the measured interval between limit changes settles it.

### Numbers for TZCP in T1 (_PSV 3832 dK = 110.0 °C, _TC1 = _TC2 = 1, _TSP 1 s, MTL 50)

**Measured law (R, EXP2961, on this Windows build; replaces the dK reading, which was 10× too fast):**
- `DP [%] ≈ 0.1 × (_TC1 × (Tn − Tn-1) + _TC2 × (Tn − _PSV))` per `_TSP` sample, Tn in dK. That is
  1 % per K per unit constant.
- **How it was fitted:**
  - least squares over the typeperf samples where the limit was unclamped (MTL < P < 100), with
    regressors ΔT and T − `_PSV`;
  - TZCP: 0.06 / 0.10 %/dK, n 276, R² 0.70;
  - TZCE: 0.09 / 0.08 %/dK, n 116, R² 0.74.
- **Validation:** replaying this law on the recorded temperatures reproduces the recorded limit
  within a mean of 0.6 / 2.6 / 1.9 points (f3 / f2 / f1). Tool:
  `.local/handoff/night-20261126/drv-power-mu-thermal-t1b/tzsim.py`.
- **Settles U4:** whole kelvins, equivalently constants in tenths. Which of the two Windows does
  internally is not separable and does not matter.

| TCMz (steady) | DP per sample | % Passive Limit |
|---|---|---|
| ≤ 110.0 °C | none | 100 |
| 111 °C | +1 % per second (plus the rate term) | 100 → 50 in ~50 s |
| 113 °C | +3 % per second | 50 (MTL) in ~17 s |
| 115 °C | +5 % per second | 50 in ~10 s |

- **Recovery:** below 110 the limit climbs by about (110 − T) % per second, plus the rate term. At
  a load end (T falls 5-10 K in a few seconds) that is 6-14 points per second (R, EXP2961 ends of
  f2/f3).
- **Observed shape (R):** a slow integral descent (100 → 79 in 40 s at 1-3 K over), then the floor
  of 50 during sustained load in f2/f3, and a fast return to 100 within about 15 s of the load end.
  There is no sawtooth.
- *Superseded prediction (kept for the record):* "+5 % per second at 110.5 °C, MTL within
  2 samples, sawtooth 50↔100" assumed 1 %/dK.
- **TZCE (Te3z, _PSV 108):** the same law. In EXP2961 it limited first in only 4 samples, because
  TZCP was already lower.
- **TZBT (TB0T, _PSV 45):** stayed at 100 (R, EXP2961).

### Counters, in order of how well they are documented

- **"% Passive Limit"** (Thermal Zone Information, per zone).
  - Expected to equal Pn above (I): the counter's help text is not in the docs.
  - Read the lowest zone at each second.
- **"Throttle Reasons"** (Thermal Zone Information).
  - Bits undocumented (U). Expected 0 at idle (EXP2952 R) and non-zero while passive throttling
    holds (I).
  - Record the raw value; no criterion rests on it.
- **Processor Information(0,4..0,7):** "% Performance Limit", "Performance Limit Flags",
  "% Processor Performance", "Processor Frequency".
  - Expected (I): "% Performance Limit" on CPU4-7 follows the lowest zone limit, and CPU0-3 stay at
    100 (not in `_PSL`).
  - Flags: a thermal bit, value undocumented (U). Record the raw value.
- **HV CPPC P-cluster P-state** (the U3 test, already a KEEP criterion).
  - Every second with a limit below 100 should show a P-state below 12.
  - If "% Performance Limit" drops but the P-state stays at 12, the PPM limit does not fold into
    CPPC Desired on this guest. `_CPC` exposes only Desired, and Max is null. That is U3 negative,
    and the fix is in the hypervisor CPPC model, not in the zone.
- **Kernel-Power events:** no documented thermal event ids were found. Collect the whole
  Kernel-Power provider for the run window; no criterion rests on ids.

## Standing-promotion delta (2026-11-26): AppleSmc 0.1.0.19 against 0.1.0.16

**Source diff:** 7d05ba6c (0.1.0.16) .. 5612304e (0.1.0.19), drivers/power/applesmc, without the
host tests. 15 files, +1072/−4.

**What runs on the standing Mu (MUCPCWIFISMC001, no APPL0009 devices):**

| Change | Effect on the standing machine |
|---|---|
| DriverEntry: `WdfDriverCreate` now keeps the handle, then `AppleSmcSensorDriverInit` = one `WdfWaitLockCreate` | New failure point only on WDF allocation failure, which would fail the driver load. R: 0.1.0.19 loads on the standing pair (EXP2946, EXP2951). |
| EvtDeviceAdd: `AppleSmcSelectRole` reads the HardwareID and CompatibleIDs properties and writes REG_DWORD `AppleSmcRole` on the device key | APPL0008 → role 1 → the unchanged SMC path. **New registry value on SMC0's device key.** Undecidable → STATUS_NOT_SUPPORTED (cannot happen for APPL0008). R: AppleSmcRole=1, B0 PASS (EXP2946, EXP2951, EXP2952). |
| PrepareHardware end: `AppleSmcRegisterSmc` (stores the context under the lock) | No reader without sensors. |
| ReleaseHardware start: `AppleSmcUnregisterSmc` | Takes the registry lock; only a sensor read can hold it, and there is none. |
| keys.c: a second key path `ThermalPath` (init + 30 s hold-off); `AppleSmcThermalRead` | Called only by the sensor role, so dead on the standing Mu. |
| smc_keys.c: hold-off fields, used only when `holdoff_us != 0` | The PWR10 tool path keeps `holdoff_us = 0`: behaviour unchanged (host test `test_key_path_holdoff`; KeyTimeouts 0 in the EXP2951 logger). |
| sensor.c, smc_thermal.c, smc_acpi_props.c, smc_hwid.c | Linked in; only `AppleSmcSelectRole` (via smc_hwid) runs on the standing Mu. |
| INF: second model `ACPI\APPL0009` with its own section (no battery.inf) | No devnode on the standing Mu matches it. The APPL0008 section is unchanged. |
| IOCTL surface | Unchanged. The sensor IOCTL exists only on APPL0009 devnodes. |

**Net on the standing Mu (R/I):** the battery and SMC behaviour is identical. The only observable
differences are:
- the `AppleSmcRole` value on the SMC0 device key;
- the binary's size and version.

**Hardware evidence on the standing pair (R):**
- EXP2946 and EXP2951 (9bddd9aa + 40a8d7fd, 0.1.0.19): APPL0008 Started, B0 PASS, logger 960/960,
  KeyTimeouts 0, Errors 0, SentMgmt 0.
- EXP2952 (TZ0002): the same SMC gates PASS with the sensors live.

**For the ruling after T1:**
- Promoting 0.1.0.19 alone (standing Mu unchanged) changes nothing observable but AppleSmcRole.
- Promoting TZ0002/TZ1002 is the Mu decision, separate from the driver.
- Rollback target stays 0.1.0.16.


## U3 from source: how the thermal limit reaches the P-cluster (2026-11-26)

**Path (R, source):**
- **P-core `_CPC`** (Mu DSDT, MUCPCWIFISMC001):
  - Highest = Nominal = 2988 and Lowest = 600, in MHz units.
  - The **Desired** register is the only writable control (SystemMemory 0x300040100 + n·0x40).
  - Minimum, Maximum and Guaranteed are null registers.
  - The Performance Limited register (+0x18) goes HV → OS only and is never set.
- **m1n1 `hv_cppc.c`:**
  - A Desired write updates `desired[cpu]`.
  - `cluster_update` takes the max over CPU4-7 and picks the lowest P-state whose MHz covers it
    (table 600 … 2988, ps 1-12).
  - It then calls `cpufreq_set_cluster_pstate`.
  - Nothing reads a Maximum or Highest change.
- **Microsoft:** "the thermal manager communicates the thermal throttling percentage to the PPM…
  the maximum performance level should equal the throttling performance requested".
- **Therefore:** the limit can reach the hardware only if FxPPM, having no Max register, clamps
  Desired to the limit.
  - It does so for PROCTHROTTLEMAX (EXP2852, R).
  - Whether it does so for the thermal limit is not in any source we have: **U3 stays open until
    T1**.

**Expected if positive:** Desired ≤ L % × 2988, so the P-state = first P-state ≥ that. L 73 →
2184 MHz (ps 8); L 50 → 1500 MHz (ps 5).

**T1 capture and decision rule:** sent to the bench 2026-11-26.
- Per 10-s "HV: CPPC" window with the lowest zone limit L < 100:
  - P want-hi ≤ L % × 2988 → POSITIVE;
  - "% Performance Limit" on CPU4-7 follows L but want-hi stays 2988 → NEGATIVE (HV/CPPC fix);
  - "% Performance Limit" stays 100 → the thermal-to-PPM link is broken (zone or `_PSL`).
- **If NEGATIVE, the owning layer is the HV CPPC model.** Options: expose a Maximum Performance
  register in `_CPC` and honour it in `hv_cppc.c` as min(desired, max) per CPU. That is an
  m1n1 + Mu change and its own experiment.

## T2 design: the gentlest documented passive response (2026-11-26)

**Microsoft limits on each field:**

| Field | Documented range | Effect |
|---|---|---|
| `_PSV` | tenths of a kelvin; "The temperature at which to start throttling" | where the integral term starts |
| `_TC1` | no range given (integer) | rate term, 10 % per K of change per sample |
| `_TC2` | no range given (integer) | integral term, 10 % per K above `_PSV` per sample |
| `_TSP` | "tenths of a second … Must be greater than zero" | sample period, which sets the integral rate per second |
| MTL (`_DSM` fn 1) | "a percentage"; "Windows will not set the throttle limit below this value" | the floor |

**Consequence (from the formula, R):**
- With integer constants and dK temperatures, the smallest non-zero gain is 10 % per K per sample.
- The die responds within seconds: TCMz moves inside one second (EXP2952). So any `_PSV` that the
  die crosses under load gives a limit cycle between MTL and 100. `_TSP` only sets its period.
- The only smooth outcome is for the limit to **rest at MTL**. That needs the die temperature at
  the MTL cap to stay at or above `_PSV`.

**Options considered** (simulated on a first-order die model, an assumption (I);
script `.local/handoff/night-20261126/drv-power-mu-thermal-t2/tzsim.py`; the T_ss(L) line through 122 °C at 100 % and 102 °C at 73 % is assumed, not measured):

| Option | Expected |
|---|---|
| T1 as built: 110/1/1/1 s/50 | 50↔100 sawtooth, about 80 changes per 160 s |
| longer `_TSP` only (5 s, 10 s) | same amplitude, fewer changes |
| `_TC1` 0 | removes the rate kick when the cap drops; little effect alone |
| higher MTL (80, 85) | amplitude bounded at 20 or 15 points; may not cool enough |
| `_PSV` lower with MTL 73 | the limit pins at 73 during load: smooth |

**Pick, T2:**
- **TZCP:** `_PSV` 100.0 °C, `_TC1` 0, `_TC2` 1, `_TSP` 50 (5 s), MTL 73.
- **TZCE:** same constants at the T1 `_PSV` 108 (backstop).
- **TZBT:** = T1.
- **Why MTL 73:** EXP2853 showed a 73 % P-core cap (2184 MHz) removes the GPU firmware ceiling, at
  −1.6 % cold.
- All values are per-machine `_DSD`/zone data in `config/j313-thermal.json` profile `t2`; there is
  no driver change.

**Predicted trajectory for the EXP2944 load shape (I)** (Tp4z above 110 for about 70 s per FULL,
TCMz ≥ Tp4z):
- First sample after TCMz > 100: DP = 10 × (T − 100) % (e.g. 40 % at 104), so the limit hits the
  floor of 73 within one or two samples (≤ 10 s).
- It holds 73 while TCMz ≥ 100.
- When TCMz dips d K below 100, the limit rises 10·d % per 5 s, and the cap returns as the die
  reheats.
- Time with TCMz above 110: about 0 s, against about 70 s per FULL.
- FULL3/FULL1 near 1.0.
- Cost bounded by the 73 % static-cap cold cost (−1.6 %, EXP2853).
- **Risks:**
  - CPU-bound loads that heat TCMz above 100 are capped at 73 % too (the CS check covers it).
  - If the die at 73 % sits well below 100, the result is a 73↔~85 cycle every 10-20 s instead of
    a flat 73.

## T1 reading, EXP2961 (2026-11-26, offline from the bench's typeperf.csv; no hardware run here)

**Source:** EXP2961 `evidence/lev/typeperf.csv`: 1791 samples at 1 s. Columns: zone temperatures
(High Precision, dK), % Passive Limit, Throttle Reasons, Processor Information. The U3WIN lines in
`run.log`. EXP2960 (T0) typeperf for the like-for-like noise comparison.

**U3 (R):**
- 0 NEGATIVE, 18 POSITIVE, 13 UNCLEAR.
- Each of the 13 UNCLEAR windows has its P-state between the cap from the window's lowest limit and
  the P-state for the window's highest limit. The limit changed inside the 10 s window; this is not
  a gap in the path.
- The mechanism `% Passive Limit → PPM → CPPC Desired → P-state` holds on 9bddd9aa. The `_CPC` Max
  register fix is not needed.

**Engagement (R):**
- 487 limited samples. TZCP was the limiting zone in 440, TZCE in 9, and the two were tied in 38.
- Performance Limit Flags = 4 in every limited sample, and 0 otherwise.
- Throttle Reasons on the limiting zone was 1.
- Processor Information(0,4) % Performance Limit = (zone limit − 1) in most samples.
- MTL 50 was reached 13 times, for 198 samples in total.

**Effective gain: about one tenth of the dK formula (R, least squares on unclamped samples).**

| Zone | n | Fitted `_TC1` | Fitted `_TC2` | Fit (R²) |
|---|---|---|---|---|
| TZCP | 276 | 0.06 % per dK | 0.10 % per dK | 0.70 |
| TZCE | 116 | 0.09 % per dK | 0.08 % per dK | 0.74 |

- The constants in the AML are 1 and 1. With the T1 aid's reading (temperatures in dK, 1 %/dK),
  the gain would be 1 % per dK. The observed gain is about 1 % per **K** per sample.
  - Example: TCMz at 111-113 °C lowered the limit by 2-4 points per second, not 10-30.
- So Windows applies the formula about 10× more gently than the design guide's wording implies:
  either temperatures in K or the constants in tenths. Which of the two is unknown (U); the fit
  cannot separate them.
  - The fit uses typeperf samples, which are not aligned with Windows' own `_TSP` samples. That
    explains R² of about 0.7, not a different law.
- **Corrections:**
  - T1 aid table: "+5 % per second at 110.5 °C, MTL within 2 samples at 112.5" was 10× too fast.
  - T2 design premise: "the smallest non-zero gain is 10 % per K per sample, so any crossed `_PSV`
    gives a limit cycle" is **rejected**. T1 shows a slow integral descent (100 → 79 over 40 s at
    1-3 K above `_PSV`), not an MTL↔100 cycle on single samples.

**Sensor noise (R):**

| Run | TCMz 1 s step above 100 °C, median | p90 | Te3z p90 |
|---|---|---|---|
| T0, EXP2960 (no throttling) | 0.4 K | 1.7 K | 0.8 K |
| T1, EXP2961 | 0.5 K | 1.8 K | 0.9 K |

- Throttling did not add temperature jitter.
- Most of the ±3 °C TCMz swing therefore comes from the hot-spot sensor and the load itself, and is
  present unthrottled.
- The T1 KEEP bound "±3 °C" can be failed by an ideal controller. This bears on the criterion
  (architect), not on the zone.

**Te3z above 110 for 11 s (R + I):**
- TZCE (`_PSV` 108) was the limiting zone in only 9 samples.
- At 1 %/K, Te3z 2 K above `_PSV` lowers the limit by 2 points per second. Too slow to hold Te3z
  under 110 when TZCP is not already limiting.
- T0 had 158 s above 110, so T1 cut that by 93 %.

**What this changes for T2 / T1b (I, for the architect's ruling):**
- **The controller is gentle, not bang-bang.**
  - Larger integer constants are usable: `_TC2` 10 ≈ the 10 %/K the aid assumed. `_TC2` 3-5 gives
    3-5 %/K.
  - The `_TC1` rate term acts on a sensor with a 1.7 K p90 step. At 1 %/K it adds about ±2 points
    of noise per second. `_TC1` 0 removes that noise without slowing the response.
- **TZ2001 as built** (`_PSV` 100, `_TC1` 0, `_TC2` 1, `_TSP` 5 s, MTL 73):
  - Under the measured law it descends at about 1 % per K **per 5 s**: 100 → 73 needs about 27 K·samples
    (about 27 s at 5 K over `_PSV`).
  - It is smooth, but its "pin at 73 within 10 s" prediction is wrong by the same 10×.
  - It still caps the die well before 110, because `_PSV` is 100.
- **Candidate T1b** (one variable class: zone constants only; not built, awaiting the ruling):
  - TZCP and TZCE `_TC1` 0, `_TC2` 3, `_TSP` 10 (1 s), `_PSV` and MTL as T1. That is 3 %/K per
    second with no noise term.
  - Or TZ2001 with `_TSP` 10, which restores the 5× rate.
- The gate in `tools/check_thermal_aml.py` takes either from the profile row unchanged.

## T1 analysis for the architect's order (2026-11-26, offline from EXP2961 and EXP2960 evidence)

**Sources:**
- EXP2961 and EXP2960 `evidence/lev/`: `typeperf.csv` at 1 s, `cppc-ts.log`, `run.log` (MARK,
  GM_RESULT, SMCFULL, U3WIN).
- Phase windows from the run.log MARKs (UTC). typeperf stamps are local time (UTC+1) and were
  converted.

### Limit trajectory per FULL (R)

| FULL | Score (T0 EXP2960) | Limited s / n | Limiting zone (CP / CE / tie) | Mean limit | s at MTL 50 | P-cluster ps in 10 s windows | TCMz max | Te3z max | Te3z > 110 s |
|---|---|---|---|---|---|---|---|---|---|
| f1 | 8843 (8861) | 92 / 187 | 92 / 0 / 0 | 89.1 | 0 | 1-12, median 9 | 114.8 | 106.2 | 0 |
| f2 | 8850 (7646) | 181 / 184 | 181 / 0 / 0 | 62.1 | 75 | 5-12, median 6 | 114.2 | 108.8 | 0 |
| f3 | 8719 (7061) | 185 / 185 | 144 / 4 / 37 | 57.3 | 124 | 5-11, median 7 | 114.4 | 110.8 | 14 (typeperf); 11 (SMC logger) |

- **Against the corrected model** (`tzsim.py` rev 2, measured law): replaying the T1 constants on
  the recorded temperatures reproduces the recorded limit within a mean of 1.9 / 2.6 / 0.6 points.
  The controller behaves as the measured law says.
- **Against the old aid's model** (1 %/dK): wrong by 10×. It predicted a 50↔100 sawtooth; the
  observed shape is a slow descent, a floor at 50 under sustained load, and a fast recovery at each
  load end.

### Which zone did the work in f2/f3 (R)

- **TZCP (TCMz) did essentially all of it.** It was the lowest zone in 181/181 limited s of f2,
  and in 144 + 37 tied of the 185 in f3.
- TZCE engaged only in f2/f3 (Te3z > 108: 36 s in f2, 105 s in f3). It reached 95 in f2. In f3 it
  went to 50, but only after TZCP was already there.
- **The failed point (Te3z > 110) happened at the floor.** All 14 typeperf seconds with
  Te3z > 110 in f3 had **both** zones at MTL 50 (13:37:20-13:37:49Z). The mean at the floor was
  TCMz 112.0 and Te3z 109.0.
- **So the overshoot is not late engagement but an insufficient floor.** At a 50 % P-cluster cap,
  the GPU-dominated heat still carries Te3z to 110-111 by the third back-to-back FULL (heat soak:
  Te3z max 106.2 → 108.8 → 110.8).

### Why 487 s at limits down to 50 % cost almost nothing in GravityMark (R + I)

- **R:**
  - f1 8843 against T0 8861 (−0.2 %) at a mean limit of 89.
  - f3 8719 at a mean of 57: −1.4 % against f1 for 32 more points of cap.
  - In f2/f3 the P cluster ran at ps 5-7 (1500-1956 MHz) most of the time; in T0 the HV windows
    showed ps 12.
  - EXP2853 independently: a static 73 % cap cost −1.6 % cold.
- **I:** GravityMark's CPU work (submission and driver threads) fits in about 1.5-2.0 GHz on the
  P cluster. The score is GPU-bound, so the cap removes CPU heat, not frames.
- **The gain against T0** (f2 +15.7 %, f3 +23.5 %) is the GPU firmware ceiling not engaging:
  Tp4z > 110 for 25/84 s against 177/183 s.
- **U:** per-core CPU utilisation was not recorded. The bench CPU-bound check (built-in load) is
  what prices the cap on CPU work. Expect it to scale with the cap on a CPU-bound load.

### The 13 UNCLEAR U3 windows (R)

- Every UNCLEAR window's P-state lies between the cap from the window's lowest limit and the
  P-state for its highest limit. The limit moved within the 10 s HV window, and the HV line reports
  one P-state for the window.
- 0 NEGATIVE. The path `% Passive Limit → PPM → CPPC Desired → P-state` is confirmed on 9bddd9aa,
  so no `_CPC` Max work is needed.

### Criteria amended (architect, accepted 2026-11-26; for future runs, T1's recorded verdict unchanged)

- **The ±3 °C temperature bound is withdrawn.**
  - The TCMz 1 s step jitter above 100 °C is p90 1.7 K unthrottled (T0) and 1.8 K throttled (T1).
  - The bound cannot separate a good controller from a bad one.
  - (An intermediate wording, the ±3 °C bound applied only while the zone's limit is below 100,
    was superseded the same day by the rule below.)
- **Replacement: limit stability is judged on the controller output.** While a zone's
  % Passive Limit is below 100:
  - it may not swing more than 15 points within any 10 s window;
  - it may not touch MTL and 100 within the same 30 s.

**T1 against the replacement rule (information; R, EXP2961 typeperf):**
- TZCP: 32 ten-second windows above 15 points (max swing 37) and 13 thirty-second MTL&100 windows.
- TZCE: 13 and 14.
- **Every one is at a load transition:** the last seconds of a FULL or the gap after it, where the
  die falls 5-10 K in a few seconds and the limit climbs 6-14 points per second back to 100.
- **None is in steady load:** 0 windows lie wholly inside a FULL from start + 20 s to end − 5 s.
- As written, the rule fails T1 on the recovery at each load end. The architect should decide
  whether the rule covers the release after the load stops. A controller that releases fast when
  the load is gone is the desired behaviour.

### T1b and T1c (built, gated; T1b queued by the architect, T1c not queued)

| Image | Path | sha256 (shasum) | Change against TZ1002 (iasl -d) |
|---|---|---|---|
| MUCPCWIFISMCTZ1B01 (T1b) | `/Users/pavel/pwdev-offload/MUCPCWIFISMCTZ1B01/J313_EFI-mucpcwifismctz1b01.fd` | `87e926724eccac86a8bc279cec27b9f0e29ef2c7594fc3d6ed22bae45fb3fca5` | TZCE `_PSV` 0x0EE4 → 0x0ED0 (108 → 106 °C); TSN1 `apple,sensor-failsafe-dk` 0x0EF8 → 0x0EE4 (derived: `_PSV` + 2 K, by contract) |
| MUCPCWIFISMCTZ1C01 (T1c) | `/Users/pavel/pwdev-offload/MUCPCWIFISMCTZ1B01/J313_EFI-mucpcwifismctz1c01.fd` | `a17ebe39a6d2381ed249ba2fe1c24a2e4006091e9f2a6c46afecb15246d03fba` | TZCP and TZCE `_TC1` 1 → 0, `_TC2` 1 → 3 (`_TSP` already 1 s; `_PSV`/MTL as T1) |

**Gates:**
- G1: the base rebuilds 40a8d7fd bit for bit.
- G2: the `iasl -d` diff against TZ1002 is only the rows above.
- G3: the 8 other tables are byte-identical.
- G4: `check_thermal_aml --profile t1b` and `--profile t1c` both report THERMAL_AML PASS with
  0 failures.
- Inputs: `.local/handoff/night-20261126/drv-power-mu-thermal-t1b/` (SHA256SUMS, repro-thermal.sh,
  gate-t1b.txt, gate-t1c.txt, dis/, tzsim.py).

**Predicted f3 for T1b, before the run (I: corrected model = measured law + counterfactual die
response on the EXP2961 f3 record; `tzsim.py`):**
- Same as T1: mean limit 57.0, 132 s at MTL, Te3z max ≈ 110.7, **Te3z > 110 ≈ 14 s**, and the
  stability rule clean in steady load.
- **Reason:** TZCE engages about 25 s earlier, but the overshoot happens with the limit already at
  the floor of 50. A lower `_PSV` cannot go below MTL.
- **So T1b is expected to fail the same KEEP point.**

**Other variants, on the same model (I):**
- **T1c:** the same Te3z, and noisier. TC2 3 on the 1.7 K p90 sensor step gives 29-47 ten-second
  swings above 15 points per FULL in the replay.
- **T2 (100/0/1/5 s/73):** worse for Te3z (≈ 97 s > 110 in f3), because its floor of 73 is higher.
  The T2 premise was already rejected.
- **An illustrative, not-built variant:** TZCE MTL 40 with `_PSV` 106. It gives Te3z max ≈ 109.9,
  0 s above 110, and a mean limit of 50.9.
- MTL is per zone (`_DSM` fn 1), so the Te3z backstop can have a lower floor than TZCP without
  touching TZCP.
- **Model risk:** k_Te3z 0.09 K per point and the 20 s soak are inferred from T0 against T1 f3, not
  measured. T1b's result calibrates them.

### T1b or T2 as the end state (I, with reasons)

- **T1-family (TZCP 110/1/1/1 s/50) is the better end state.** T2 is not.
  - TZCP under T1 did the measured job: FULL3/FULL1 0.986, and Tp4z > 110 cut from 183 to 84 s
    in f3.
  - The steady-load limit is stable under the replacement rule.
  - The GPU-bound cost is −0.2 % to −1.4 %.
  - T2's floor of 73 cannot hold Te3z: the model gives 97 s above 110 in f3. Its premise (a
    bang-bang controller) is rejected.
- **The open point is the Te3z floor, not the engagement.** If T1b fails as predicted, the next
  single variable is TZCE MTL (`_DSM` fn 1) 50 → 40, with T1b's `_PSV` 106 kept. Not built; on
  order.
- **The CPU-bound check prices both:** a P-cluster cap of 50 % (or 40 % from TZCE) is a large cost
  on a CPU-bound load that heats Te3z. The built-in load the bench proposes is the right gate.

### Promotion path (prepared; one step when ordered)

**What the standing change touches:**
1. **The Mu image** in the standing launcher (`run_uefi.py` first argument) and
   `--ans-production-fd-sha256`.
   - Today: `MUCPCWIFISMC001/J313_EFI.fd` 40a8d7fd…
   - New: the passing TZ image, for example TZ1B01 `87e92672…` at the path above.
   - The two sha256 lines in the launcher header change with it (the EXP2961 launcher form: one
     `shasum -c` line per artifact).
2. **The AppleSmc driver package** on the guest: 0.1.0.19 (already installed since EXP2946;
   0462e69a).
   - It binds `ACPI\APPL0009` only when the TZ Mu exposes the sensors.
   - On the standing Mu it changes nothing but the AppleSmcRole value (see the promotion delta
     above).
3. **Per-machine data:** `config/j313-thermal.json`, profile row `t1b` (or the passing one).
   - Rendered into `drivers/power/applesmc/acpi/J313AppleSmcThermal<profile>.asl.inc`.
   - Included by DSDT.asl / DSDTAnsDirectKbd.asl (the Include block and define, in the handoff
     new-* dirs).
   - The driver carries no J313 constants.
   - Standing Mu source: the MUCPCWIFISMC001 tree's `patch-src/new/` takes the three files from
     `new-t1b/`. Its build is then the TZ1B01 bytes: same inputs, G1-reproducible.
4. **The recovery pair:** MUCPCWIFISMC001 40a8d7fd + AppleSmc 0.1.0.16 (unchanged; the bench
   already uses it for DROP).
   - Rollback = launcher back to 40a8d7fd. An older driver needs `pnputil /delete-driver` of the
     newer oem first (rollback rule).
5. **The ledger:** a CHANGES row with status=validated referencing the passing run and its repeat,
   plus the CPU-bound check.

**Not touched:** m1n1 (9bddd9aa), the guest power plan, SMC keys (never written).

## T1R KEEP rule (architect, accepted 2026-11-26)

**Decision:**
- T1b is withdrawn unrun: the Te3z overshoot happens at the MTL floor, so earlier engagement cannot
  fix it.
- No TZCE MTL 40 build: a deeper cap for 0.7 K over a proxy bound is the wrong trade.
- Next thermal run: **T1R**, a repeat of TZ1002 under the amended rule. EXP2961's DROP stays
  recorded.

**KEEP (all; final wording as the bench received it from the architect, about 14:20Z):**
1. FULL3/FULL1 ≥ 0.97, and the cold FULL 1 ≥ 8622.
2. GPU firmware low P-states: the delta of the states 4+5 target counts per FULL is ≤ 365 in every
   FULL.
   - 365 = 1 % of T0 EXP2960 f3 (36477).
   - One absolute bound, not a per-FULL ratio.
3. Te3z above 110 °C for at most 30 s per FULL, and max ≤ 112. Tp4z seconds above 110 are
   reported, with no bound.
4. U3: no NEGATIVE window.
5. Limit stability on the controller output, in steady load only (load start + 20 s to load
   end − 5 s):
   - the % Passive Limit swing is ≤ 15.0 points (inclusive) within any 10 s window;
   - no MTL and 100 within the same 30 s.
   - The release ramp after a load is exempt.
6. Sensor gates, B0 and telemetry clean, as before.

**From the run after T1R** (architect, accepted 2026-11-26), the E bound reads:
- "Te3z ≤ 111 (raw Te3x 91; ADT `gpu-sochot-temp`)";
- TCMz is reported;
- the P cluster is gated by the firmware low-P-state counts.

**Dry run of rules 2, 3 and 5 on EXP2961 (bench): all pass.**
- Rule 2 per FULL: 10 / 39 / 36.
- Rule 3: Te3z above 110 for 0 / 0 / 11 s, max 110.73.
- Rule 5, maximum 10 s swing TZCP / TZCE: f1 13 / 0, f2 15 / 2, f3 14 / 11. 0 MTL-and-100
  windows.
- Bench's new lines: both CPU zones at MTL 50 for 37 s in f3. TZCE first engaged at f2 +99 s and
  f3 +66 s.

**Reasons:**
- Te3z 110 is a proxy bound on a margin-biased key (`z` = raw + 20 K on Te3; see the raw-bound
  section below). The GPU firmware ceiling, which is what costs score, is gated by the low-P-state
  counts directly.
- The release ramp is the controller working: the limit climbs back to 100 within ~15 s of the
  load end. It is not instability (EXP2961: every rule violation sat there, 0 in steady load).

**Promotion candidate:** TZ1002 + AppleSmc 0.1.0.19, if T1R is KEEP and the CPU check passes.
- **The CPU check:** B (TZ1002) against A (TZ0002, inert). A is void unless it shows
  % Passive Limit 100 and Throttle Reasons 0 throughout.
- **Bounds:** sustained loss over minutes 3-10 ≤ 10 % and first-60-s loss ≤ 3 %, in both shapes
  (8 threads on all cores; 4 threads on CPU4-7).

**Unchanged:** T1C01 and TZ2001 stay built and unqueued.

## Which cluster each CPU zone throttles, and what drives Te3z (2026-11-26)

**`_PSL` (R, from the built AML, `iasl -d` of TZ1002, and from `config/j313-thermal.json`
`cooled_p_cluster`):**
- TZCP, TZCE and TZBT all list `^SOC.CLU1.CPU4..CPU7`, the P cluster only.
- No zone lists `CLU0.CPU0..CPU3` (the E cluster).

**Te3z is an E-cluster sensor (R + I):**
- ADT `/arm-io/smctempsensor0` `sensor` lists the keys the SMC temperature service reads for the
  GPU firmware: `Te3z Ts5z Ta1z Tp2z Tp3z Tp4z Tp5z Tp7z Tp8z Tp9z` (R).
- The ADT MTR sensors are named per block:
  - `eACC MTR Temp Sensor0/3`;
  - `pACC … 2/3/4/5/7/8/9`;
  - `ANE … 1`;
  - `SOC … 0-2`.
- The key indices match the block sensor indices one to one: Tp2-Tp9 ↔ pACC 2-9, Te3 ↔ eACC 3,
  Ta1 ↔ ANE 1 (I, from the naming).

**What EXP2961 and EXP2960 show about Te3z's heat source (R):**
- **The E cluster ran at its top state in every HV window of every FULL**, in T0 and T1 alike:
  ps 5, 2064 MHz.
  - E `_CPC` Highest = Nominal = 0x59F = 1439. That is 2064 × 714/1024 on the m1n1 capacity scale,
    `cluster_capacity` {714, 1024}, m1n1 8e3f2749 `src/hv_cppc.c`.
  - Windows asked for E Desired 1439 = full scale.
  - The E cluster is busy and never limited: it is in no `_PSL`.
- **The P-cluster cap moves Te3z only weakly:**
  - Te3z max: T0 113.5 → T1 110.8 (−2.7 K), against TCMz 120.1 → 114.4 (−5.7 K).
  - Te3z still climbed 106.2 → 108.8 → 110.8 over f1-f3 while the mean P limit fell
    89 → 62 → 57.
- **Inference (I):** Te3z is driven by heat the P zone does not control. That heat is the E cluster
  at full speed and the GPU next to it, plus soak.
- **Unknown (U):** the split between E and GPU heat. There is no live GPU-die SMC key (PWR10), and
  E was never varied.

**Answer to "TZCE: E, P or both":**
- **TZCE should throttle the E cluster** (`_PSL` = `CLU0.CPU0..CPU3`), not the P cluster.
  - Its sensor is an eACC sensor.
  - The P cluster is already capped by TZCP, and Windows applies the lowest zone limit per
    processor.
  - A TZCE limit on P adds nothing once TZCP is at its floor, which is exactly where the EXP2961
    overshoot happened.
- **Not "both":** a zone has one limit for every processor in its `_PSL`. Putting P in TZCE's
  `_PSL` again would re-couple P to an E sensor.
- **Prerequisite (U3-E, unproven):** the E P-state must follow the limited Desired.
  - The HV path is the same code as P: max Desired of CPU0-3 → capacity scale → first E P-state
    ≥ it.
  - The E table {600, 972, 1332, 1704, 2064} has 5 states, so a 50 % E limit = 1032 MHz → ps 3.
  - `u3.py` needs an E column for that run.
- **Cost unknown for GravityMark (U):** the E cluster carries part of the submission work. This
  would be its own single-variable experiment (`_PSL` of TZCE only). Not built; on the architect's
  order.

## Raw hard bounds for the E and P keys (2026-11-26)

**The z margin is fixed under load (R, EXP2961 `smc-log.csv`, 1816 samples per key):**
- Te3z − Te3x = 20.00 in every sample, from 62 to 111 °C.
- Tp4z − Tp4x = 17.00 in every sample, from 64 to 114 °C.
- **U1 is settled:** z = raw x + a fixed per-key margin.
- So the zone thresholds could move to x keys by a data change only.

**Source for the bound (R, ADT /arm-io):**
- **`sgx` `gpu-sochot-temp` = 0x6f = 111.** This is the GPU firmware's SOCHOT temperature.
- **`mtrtempsensor3..16` `invokes-sochot` = 1.** This covers SOC0-2, ANE1, ISP5, eACC0, eACC3 and
  pACC2/3/4/5/7/8/9; the GPU MTR sensors 1 and 4 do not invoke it.
- The per-sensor `alarm0-temp` and `alarm1-temp` are 0 in the ADT: they are set at runtime and are
  not a source.
- **`smctempsensor0`:**
  - `readGPUDieTemp` = 1, `timerInterval` = 1000 ms;
  - `gpu-maxTemperature-offset-value` = 0x460 = 1120 (I: 112.0 °C in tenths);
  - `gpu-temperature-offset-value` = 740, 730 (U: meaning not resolved).

**Reading (I):**
- The firmware reads the z keys against one common limit.
- The per-key margins (+20 on Te3, +17 on Tp4) put every sensor on that common scale. The z keys
  exist for the firmware's single threshold.
- The source-backed hard bound is therefore one **z** value: SOCHOT **111** (and the GPU max
  **112.0**).

**In raw degrees:**

| Bound | Te3x (E, eACC3) | Tp4x (P, pACC4) |
|---|---|---|
| z 111 (SOCHOT) | **91** | **94** |
| z 112 (GPU max) | 92 | 95 |
| The "110" proxy | 90 | 93 |

**EXP2961 against these (R):**
- Te3x max 90.73: below the z-111 point.
- Tp4x max 96.56 (Tp4z 113.56): above it.
- TCMz is the maximum of the z keys: 1325/1816 samples equal the maximum over the five logged z
  keys; the rest come from z keys not logged.

**macOS evidence:** none in the repository logs SMC keys under load (searched
`.local/macos-session-20261118`). It stays U whether macOS holds Te3z or TCMz below 111.

**Proposed next-rule wording (for the architect):**
- "Te3z ≤ 111 (= Te3x 91 raw, ADT `gpu-sochot-temp` 111 on the z scale)";
- "TCMz is reported, not bounded: the P key is regulated by the GPU firmware ceiling, whose counts
  are already a KEEP item."

## T1E: TZCE throttles the E cluster (architect order 2026-11-26; built, not queued until T1R's verdict)

**Change (one variable):** TZ1002 with TZCE `_PSL` = `\_SB.SOC.CLU0.CPU0..CPU3` instead of
`CLU1.CPU4..CPU7`. `_PSV`, the constants and MTL 50 are as T1.

**Per-machine data (portability):**
- `_PSL` membership is now a per-machine table: `config/j313-thermal.json`
  `processor_groups` {`p_cluster`, `e_cluster`}.
- Each zone row names its group (`psl`), and a profile may move a zone to another group.
- The generator holds no cluster paths. It validates:
  - every group is non-empty;
  - a processor belongs to one group only;
  - device names are unique;
  - every zone (in every profile) names a defined group.
- An M4 Pro row lists its own clusters; the code does not change.
- G4 (`check_thermal_aml.py`) now asserts each zone's `_PSL` against the group its effective row
  names. Tests: T1E against the t1 row fails, and T1 against the t1e row fails.

### U3-E: what an E limit maps to (R, m1n1 8e3f2749 `src/hv_cppc.c` and `src/cppc_scale.h`; E `_CPC` from TZ1002 `iasl -d`)

**Inputs:**
- E `_CPC`: Highest = Nominal = 0x59F = 1439, Lowest = 0x1A2 = 418.
- `cluster_capacity` = {714, 1024}.
  - Desired → MHz = ceil(Desired × 1024 / 714) (`cppc_scale_mhz_from_perf`).
  - Then the first `t8103_e_mhz` {600, 972, 1332, 1704, 2064} at or above it, using the max
    Desired over CPU0-3.
- That capacity scaling is in effect on the standing image (R by observation): Desired 1439
  gives ps 5 in every EXP2961 window, while unscaled 1439 MHz would give ps 4.

**Expected E P-state under a TZCE limit L** (Desired cap = floor(L × 1439 / 100), the same
reading as the P rule in u3.py):

| TZCE limit L | Desired cap | MHz needed | Expected E ps (MHz) |
|---|---|---|---|
| 100 … 83 | 1439 … 1194 | 2064 … 1713 | 5 (2064): no change |
| 82 … 65 | 1180 … 935 | 1693 … 1341 | ≤ 4 (1704) |
| 64 … 50 (MTL) | 920 … 719 | 1320 … 1032 | ≤ 3 (1332) |

- **Threshold (R, arithmetic):** E ps 5 needs Desired > 1188 (L > 82.6 %), and ps 4 needs
  Desired > 928 (L > 64.5 %).
- With only 5 states, TZCE changes nothing on E until its limit falls below about 83.
- **The E floor at MTL 50 is ps 3 = 1332 MHz.**

**u3.py E column (for the bench):**
- Parse `E wr=… want=lo..hi tr=… ps=N` from the same `HV: CPPC` line.
- Per 10 s window with the TZCE limit below 100: lowest TZCE limit L in the window → Desired cap
  above → expected ps.
- Verdicts:
  - POSITIVE: E ps ≤ expected;
  - UNCLEAR: ps lies between the expectation at the window's lowest and highest limit (a limit
    change inside the window, as for P), or within +1 step;
  - NEGATIVE: E ps = 5 in a window whose highest TZCE limit is ≤ 80.
- `want=0..0 wr=0` windows (no E write in the window; 80 of 151 in EXP2961) keep the previous
  ps. Judge them only by ps.
- **This is the first time the E path is limited on hardware.** The first T1E run is also its
  discriminator: a NEGATIVE means the PPM limit does not fold into E Desired. Then stop, and the E
  path becomes an HV/CPPC item.

### Risk: CPU0 carries the HV tick (R from source and EL2-time runs; I for the scaling)

**What runs on CPU0:**
- The interruptible CPU is `boot_cpu_idx` = CPU0, an E core.
- `HV: tick rates boot=5000Hz secondary=100Hz` (EXP2961 boot log; `hv_tick_policy.c`): a
  200 µs period.
- Each `hv_tick` does:
  - pet the 1 s HV watchdog (`hv_wdt.c`, WDT_TIMEOUT 1);
  - the uartproxy event and read poll;
  - `hv_vuart_poll`, `hv_ans_tick`, `hv_fb_stream_tick` and `hv_cppc_tick`;
  - one bounded AGX scanout service step;
  - IRQ pacing.

**Measured EL2 load at the E top state (R, el2_us builds EXP2913, EXP2914 and EXP2917; 512
ten-second windows):**

| Metric | Value |
|---|---|
| CPU0 EL2 busy, median | 2.8-3.4 % |
| CPU0 EL2 busy, p90 | 4.4-5.1 % |
| CPU0 EL2 busy, max | 15-24 % |
| FIQ class (tick and timers) | about 3.5 % of one CPU, which is about 7 µs per 200 µs tick |

**At the MTL floor, 1332 MHz (I: worst case, all EL2 work core-bound, × 2064/1332 = 1.55):**

| Metric | Estimate |
|---|---|
| Tick service | about 11 µs per 200 µs |
| CPU0 EL2 busy, median | about 5 % |
| CPU0 EL2 busy, p90 | about 8 % |
| CPU0 EL2 busy, spikes | up to about 37 % |

- Watchdog margin: 1 s against a 200 µs tick, so it is not at risk.

**MTL 50 is not unsafe from source and evidence (R):**
- The E cluster already drops to ps 1 (600 MHz) whenever Windows writes its Lowest Desired 418.
- EXP2961 has 71 windows with E transitions and EXP2960 two windows ending at ps 1, with the HV
  serving normally.
- The T1E floor of 1332 MHz is above that. MTL stays 50, as ordered.

**What a slower CPU0 can cost (I):**
- Latency, not safety: the scanout step and the broker service run once per tick on CPU0, and
  the proxy/vUART polls with them.
- A GravityMark present path through the broker could lose a little.
- MMIO emulation (`dabt`) on the E cores is 1.55× slower.

**HV lines that show trouble, for the bench to diff against EXP2961:**
- `HV: BROKERLOCK` service/scanout hold totals and maxima (`h<total>,<max>`): a growth beyond
  the T1 level means broker service is slowed.
- `HV: EXITS` fiq per 10 s: a drop at equal load means missed ticks.
- `HV: IRQSTAT` v857 per 10 s: the proxy link floor, about 65-70 per 10 s; per the memory note, a
  flat floor with an unreachable guest is the link path.
- Any `HV_WDT_BARK`, "pre-rendezvous watchdog snapshot" or `HV: User interrupt` line: should be
  0, as in EXP2961.
- `HV: CPPC` E ps against the table above.
- Guest side: SSH reachability and the session stay as in T1.

**P-cluster effect:**
- In EXP2961, TZCE was the limiting zone for P in only 4 + 37 tied seconds of f3, so P under T1E
  is expected to match T1 (TZCP alone).
- Compare the P limit trajectory and the GM scores with EXP2961 and T1R.

## AppleSmc 0.1.0.20: late SMC reply and key-path hold-off (EXP2967; architect order 2026-11-26)

Labels: R = read from source or the EXP2967 evidence, I = inference, U = unknown.

### Defect (R)

- The client polls the I2A mailbox in the calling thread at PASSIVE_LEVEL, holding the device wait
  lock. It waits 500 ms per command (`SMC_DEFAULT_TIMEOUT_US`, from Asahi `SMC_TIMEOUT_MS`), measured
  on `KeQueryInterruptTime`, with `KeStallExecutionProcessor(20 µs)` between polls. No interrupt is
  used: `IsrCalls=0`.
- `command()` checked `now >= deadline` before pumping the FIFO. A thread descheduled past the
  deadline therefore reported a timeout even when the reply was already queued.
- EXP2967 evidence:
  - one live read (`Shmem=0`, so one command) took 782 ms, from row 16:36:52.990 to 53.772;
  - `IdMismatch=1` shows that the late reply did arrive;
  - client `Timeouts=1` = `KeyTimeouts=1`, so the thermal path saw no timeout, no hold-off and no
    fail-safe.
- I: the logger ran as a schtasks task at the default priority 7 against 8 Normal hashing threads.
- **Standing 0.1.0.16 carries the same client defect and the same key-path latch** (7d05ba6c
  `smc_client.c:303`, `smc_keys.c:251`). This is a standing-profile defect: its battery reads use the
  same `command()`.

### Fix in 0.1.0.20 (build commit 1626cb9d)

- **(a)** Past the deadline, `command()` examines up to 32 queued messages (`SMC_LATE_DRAIN_MAX`) before
  declaring a timeout. An empty FIFO after the deadline is still a timeout. All paths share this
  change: battery, key and thermal.
- **(b)** The diagnostic `KeyPath` holds off for 30 s (`APPLESMC_KEY_HOLDOFF_US`) and then retries, like
  `ThermalPath`. The smcsensor log keeps its 1 Hz cadence through a hold-off and exits 3 at the end.
- **Tests:**
  - host test `test_reply_after_preemption` (reply visible at the deadline after a simulated 600 ms
    deschedule): 3 failures before (a), GREEN after;
  - KeyPath retry: the contract test requires the KeyPath hold-off (RED on a873ab32^) and
    `test_key_path_holdoff` covers resume after the hold-off.

### The three-consecutive-timeouts rule (unchanged in 0.1.0.20)

- The rule: three consecutive timeouts on any path fault the session (`rtk_timeout`), battery included.
- Why it stays (I):
  - After (a), a timeout means the SMC endpoint left the FIFO empty for 500 ms after the send. That
    is a property of the one shared mailbox and endpoint, not of a path. A stuck SMC is stuck for the
    battery, the key path and the zones alike, so per-path isolation at the transport is not possible.
  - The counter resets on any successful exchange. The battery poll sends 24 reads every 5 s.
  - After a timeout, the key path and the thermal path each hold off for 30 s. Each can contribute at
    most one timeout per 30 s, so neither alone can reach three consecutive while the battery poll
    succeeds.
- A key-path fault therefore cannot take the battery or the zones down unless the SMC itself has
  stopped answering. No design change is proposed.
- Possible later change, not in 0.1.0.20: per-path attribution of the consecutive counter in
  telemetry.

### Priority of each path (R from source, quotes from Microsoft Learn)

| Path | Where the SMC exchange runs |
|---|---|
| Battery poll (`APPLESMC_TICK_MS` 100 ms timer; refresh every 5 s) | KMDF passive-level timer |
| Thermal sensor (`SENSOR_TICK_MS` 250 ms timer) | KMDF passive-level timer |
| Battery class `QueryStatus` | the caller's thread |
| `IOCTL_APPLESMC_KEY` (smcsensor) | the caller's thread |

- The two passive timers run, per Microsoft, as "work items that run at PASSIVE_LEVEL" (Using
  Timers), and work items run "in the context of a system worker thread" (Using Framework Work
  Items).
- `_WORK_QUEUE_TYPE`: DelayedWorkQueue "priority level is 12", CriticalWorkQueue 13. Which queue KMDF
  uses is not stated (U). Either way it is above Normal (8) and AboveNormal (10) user threads.
- After (a), correctness no longer depends on priority on any path: a preempted poll returns the
  reply late instead of failing.
- Remaining effect, latency only (I): a user thread starved while it holds the device lock
  (`QueryStatus`, the key IOCTL) delays the system-thread paths waiting for that lock. Wait locks give
  no priority inheritance.
  - The thermal tick is late, not missed. Fail-safe needs 5 failed reads; a lock wait is not a failed
    read.
  - Bounded by the scheduler's starvation boost (I).
- Proposed for a later package, not in 0.1.0.20: raise the calling thread's priority while it holds
  the lock for an SMC exchange.

### Bench acceptance gate (architect, required before any AppleSmc promotion)

- Runs: cpuload 8 threads (affinity 0xFF) and P-cluster only (CPU4-7), 600 s each.
- Conditions: all three zones active; the logger at its normal priority (no `/abovenormal`).
- Pass: client `Timeouts 0` and `IdMismatch 0`, and `KeyTimeouts 0`.
- A recovered hold-off (`KeyTimeouts > 0` with the logger continuing) is reported, but it fails the
  gate, because after (a) it means a real non-answer.

## Trip values after the AGX mailbox IRQ (architect question 2026-11-26; note only, no build)

**Context (R, EXP2969, ACTUAL 0bbd1bd01):**
- With MUCPCWIFISMCIRQ01 (line 887), the KMD completion spin is gone.
- FULL ×3 = 8776 / 8777 / 8774 with no zone. Tp4z above 110 for 0 / 0 / 6 / 15 s. The P cluster runs at 1305 MHz instead of 2962.
- The zones are now judged on CPU-bound load and as protection.
- TZ0003 / TZ1003 / TZ1E02 carry the zone deltas of TZ0002 / TZ1002 / TZ1E01 unchanged on that base.

**Where each number came from:**

| Zone | _PSV | Derived from | Depends on the GPU-load data? |
|---|---|---|---|
| TZCE (Te3z) | 108 | 3 K under the source-backed bound: ADT `gpu-sochot-temp` 111 on the z scale; eACC3 `invokes-sochot` = 1 (R, "Raw hard bounds") | No. It is a hardware bound. |
| TZCP (TCMz) | 110 | Rev 1: "about 10 °C under the firmware plateau 118–120 seen under GravityMark" (EXP2937) | The reasoning does, the value does not. TCMz is the maximum of the z keys, pACC2–9 invoke SOCHOT (R), so 110 sits 1 K under the same bound 111. |

**Answer (I, with the reason):**
1. **Keep both values as protection.** Both are anchored to one source-backed bound, SOCHOT 111 on the z scale. That bound is a firmware limit read from the ADT, not a workload measurement, so it does not change because the GPU heat went away.
2. **The 118–120 plateau argument is retired.** It described the GPU firmware's own ceiling under GPU load, a regime IRQ01 largely removes. TZCP's justification becomes "1 K under SOCHOT 111", the same rule as TZCE. On M4 Pro this is derivable from the ADT, unlike a plateau that needs a sustained run.
3. **Do not re-derive from performance data in general.** Re-derive only on one of three predeclared outcomes of the CPU check's arm A (IRQ01, no zone, cpuload 8-thread and P-only, 600 s):
   - **(a) Zones inert under CPU load:** max TCMz < 110 and max Te3z < 108. Keep. The zones are pure protection and cost nothing; T1/T1E judged only on "never worse".
   - **(b) The firmware clamps first:** a z key crosses 111, and CPU frequency falls in steps that %Passive Limit does not explain. Lower that zone's _PSV so the OS acts first and gently: 2 K per step, one zone per run, never below the arm-A steady value minus 5 K.
   - **(c) The zone costs CPU score with no firmware clamp in arm A:** the zone engages in the T1 arm, the score falls outside the −2 % band, and arm A shows no clamp at the same load. Raise that _PSV toward 111, never above it.
4. **TZCE's cooled cluster is a data question under CPU load (I).** The P-cluster choice (rev 1) rested on GPU-load runs where Te3z followed the P load. In an 8-thread run the E cores are loaded too. Arm A's Te3x slope against E and P utilisation decides between T1 and T1E without new theory.
5. **Instruments:** z maxima and time above 108/110/111 per key from `smc-log.csv`; %Passive Limit and P/E frequency from typeperf. The GPUCOL ring temperatures are idle means and are not used (they are not load temperatures).

**Portability (per-SoC table; the rule is "_PSV = ADT SOCHOT bound − margin, on the z scale", with margins as JSON data):**

| SoC (machine) | Bound source | P key | SoC-hot / E key | _PSV rule | Status |
|---|---|---|---|---|---|
| t8103 (J313) | ADT `sgx` `gpu-sochot-temp` 111; `mtrtempsensor*` `invokes-sochot` | TCMz (max of z) | Te3z (eACC3, +20 margin) | 111 − 1 (TCMz), 111 − 3 (Te3z) | R: bound and margins; I: margins chosen |
| M4 Pro (next) | Same ADT properties, if present (U) | One zone per P cluster or a max key (census) | Census | Same rule; margins re-checked by its own arm A | U: needs the SMC key census + ADT read |
| M2..M5 others | Same | Census | Census | Same | U |

Nothing in this rule needs code. The generator reads the bound and margins from the per-machine JSON.
If an SoC's ADT lacks `gpu-sochot-temp`, the fallback is the rev-1 method (a sustained-load plateau minus 10 K), recorded as I in that row.

## EXP2981 key timeout: an absent reply, not a late one (offline analysis, 2026-11-27)

**Observation (R, `.local/experiments/EXP2981-lev-cpua/evidence/lev/`, run.log + smcmid):**
- 8-thread block 00:23:45Z–00:33:49Z.
- One key READ (Tc7z): the IOCTL returned after 2.36 s with `smc-error:0x00`. The logger had stalled 4.4 s just before.
- Client counters, preload → after the block (read 00:33:53Z, about 114 s after the event):
  - Commands 9734 → 37627;
  - Timeouts 0 → 1, = KeyTimeouts 1; the thermal and battery paths had none;
  - **IdMismatch 0 → 0**;
  - MboxFull 0;
  - Notifications, SyslogAcks, IoreportAcks, UnknownMsgs, SentSystem, SweepDiscarded, RingDropped all 0;
  - IsrCalls 0 (polled).
- Telemetry is written at least every 6 battery polls (30 s), so the readout covers at least 80 s of commands after the event.

**Reading (R from source + counters):**
1. **No interrupt or DPC is involved.** The key READ polls the I2A FIFO in the caller's thread at PASSIVE, holding `Ctx->Lock`. A starved thread can only be descheduled past its 500 ms deadline. 0.1.0.20 then drains the FIFO before declaring a timeout, and at 2.36 s it found the FIFO **empty**.
2. **The reply never came.** A late reply is counted as IdMismatch wherever it arrives: `pump_one` frees a timed-out id and increments `id_mismatch`. It would have arrived during the thousands of later thermal and battery commands, and none did. Compare EXP2967: IdMismatch 1, a late reply, the case (a) fixed.
3. **Nothing else could fill or steal from the mailbox.** The SMC sent no other traffic at all (every non-reply counter is 0), and every client user serialises on `Ctx->Lock`. So I2A overflow from notifications or syslog is excluded, and so is a reply consumed by another path.
4. **So neither a longer timeout nor a thread priority boost would have helped.** The command was either lost on delivery or dropped by the SMC firmware; with MboxFull 0, the A2I write found room. Which of the two is U. Either way, it is one absent reply in 28 000 commands during the block.
5. The 4.4 s user-mode stall explains only the wall-clock length of the IOCTL (the poller was descheduled). It does not explain the missing reply.

**Proposals for the architect (none built; one variable each):**
- **P1, driver, key and thermal READ:** on a timeout, retry the read once at once with a new id. The old id stays outstanding, as now. Hold off only if the retry also times out. A READ is idempotent; writes are never sent. Counters: Timeouts still counts the absent reply; a new RetryOk counts the recoveries.
- **P2, telemetry:** count `TimeoutsAbsent` (FIFO empty at the drain and the id never answered) separately from late replies. A verdict then needs no hand analysis.
- **P3, gate wording (architect's decision):** the gate "Timeouts 0" assumes the SMC never drops a command. With P1, the read-visible gate is "KeyErrors 0, no hold-off rows, IdMismatch 0". Absent replies are then reported with a bound, for example at most 1 per 10 000 commands, instead of failing the run.
- The caller-thread priority boost stays a latency item, unrelated to this event.

## AppleSmc 0.1.0.21: missing-reply source review, READ retry, timeout records (architect order 2026-11-27)

### 1. How the references handle a missing reply (R)

| Source | Timeout | Retry | Outstanding id after a timeout | A2I send |
|---|---|---|---|---|
| Linux `drivers/mfd/macsmc.c` (mainline, the Asahi driver; the old `drivers/platform/apple/smc_rtkit.c` path is gone) | `SMC_TIMEOUT_MS 500`, `wait_for_completion_timeout` in `apple_smc_cmd_locked` | none: `dev_err "Command timed out"`, `-ETIMEDOUT` | not marked. The next command advances `msg_id = (msg_id + 1) & 0xf`. The reply handler stores any reply and completes; only the id check after the wait rejects a stale one ("Command sequence mismatch", `-EIO`) | one command at a time under `smc->mutex` |
| Linux `drivers/soc/apple/mailbox.c` `apple_mbox_send` | TX wait `APPLE_MBOX_TX_TIMEOUT 500` ms | — | — | checks A2I `control_full` under `tx_lock` and waits for send-empty; relaxed `writeq` of SEND0 then SEND1; `dma_wmb()` in `rtkit.c apple_rtkit_send_message` before it |
| m1n1 `src/smc.c` (8e3f2749) | none: `smc_cmd` spins `while (smc->outstanding[id]) smc_work(smc)` | none | `outstanding[id]` cleared only by its reply; `assert(!smc->outstanding[id])` on reuse | `asc.c asc_send`: waits up to 200 ms for !FULL, `dma_wmb()`, SEND0, SEND1 |

Neither reference retries. Asahi, like us, waits 500 ms, so a longer timeout has no reference behind it.
Our id quarantine (a timed-out id stays outstanding until its reply comes) is stricter than Asahi's sequence check: a late reply can never match.

### 2. Can our send path lose a message? (R, source at build 51038f7d)

- **TX full:** `mbox_send` (smc_client.c) polls A2I `SMC_MBOX_FULL` until the command's deadline. It writes only when there is room; otherwise it returns 0 and the command is a timeout. In 0.1.0.21 that case is recorded as `TxWritten 0`. EXP2981: MboxFull 0.
- **Barrier and order:** `MboxWrite64` (platform.c) issues `KeMemoryBarrier` before each `WRITE_REGISTER_ULONG64`. SEND0 is written, then SEND1. Same order and barrier as m1n1 `asc_send_unchecked` and Linux.
- **Send racing the ISR:** the ISR (`AppleSmcEvtInterruptIsr`) only reads I2A into the ring, and never writes A2I. On J313 there is no interrupt (InterruptPresent 0, IsrCalls 0).
- **A second sender in Windows:** every SMC user — key IOCTL, zone sensor reads (`AppleSmcThermalRead`), battery poll, events and buttons — holds `Ctx->Lock` (WDF wait lock) around the client, so one command is in flight at a time.
- **A second sender outside Windows:**
  - m1n1 opens the SMC once in `pcie_wlan_rail_on`, called from `pcie_init` during kboot (and on a proxy command), to write the Wi-Fi rail key.
  - No `hv_*` file calls `rtkit_send`/`rtkit_recv`, and no `hv_map_hook` covers the SMC mailbox (m1n1 8e3f2749, the source of the standing line). So m1n1 does not touch the mailbox while Windows runs. `hv_smc_irq.h` routes the interrupt only, and "never sends to or reads from the SMC mailbox".
  - Mu has no SMC runtime driver.
- **The 25/s cap path:** `smc_keypath_take` refuses before anything is sent (refusal `SMC_KR_RATE`), so it cannot drop a sent message.
- **Zone sensor path:** same client and same lock as the logger; it cannot interleave a send with another command or steal its reply.

**Conclusion (R from source, I for the hardware):** no software path in Windows, m1n1 or Mu can drop our A2I write or consume our reply.
The remaining question — whether the SMC took our message (A2I empty after it) and then did not answer — is a hardware observation. 0.1.0.21 records it per timeout.

### 3. P1: one READ retry (implemented)

- **Scope:** only `smc_client_read` (SMC READ_KEY) is retried.
  - Key info, key-by-index and the live probe are never retried.
  - The client has no write path, and SMC writes stay forbidden.
- **The retry gets a new id.** The timed-out id stays in `ids.timed_out`, so its late reply is dropped in `pump_one` (IdMismatch +1, id freed), and `command()` rejects any reply id other than its own. Either guard alone suffices.
- **Key and zone paths:** a request counts as failed (disable, hold-off, KeyErrors) only when the retry failed too: `timeouts - to0 > retries_ok - rok0`. KeyTimeouts counts every absent reply.
- **Three consecutive absent replies still fault the session.** A failed read uses two, so the next read's first timeout faults it. That is the same 1.5 s of silence as before.

### 4. P2: the record per timeout (implemented)

Fields (smc_client.h `struct smc_timeout_record`, telemetry v11 `TimeoutRecords[8]`):
- seq, elapsed µs, command byte;
- key class (first character only: no key names, portable);
- TxWritten;
- A2I CONTROL before and after the send and at the timeout; I2A CONTROL at the timeout;
- TX/RX totals before the send, RX and IRQ counts since the send, messages drained after the deadline;
- outcome.

Totals: RxMessages, TimeoutsAbsent (written and A2I EMPTY at the timeout: the SMC took it), TimeoutsTx (anything else), RetriesOk, RetriesFailed, KeyRetriesOk, ThermalTimeouts, ThermalRetriesOk.

`tools/smc_receipt_decode.py` prints one `TIMEOUT` line per record and `RETRY_GATE PASS|FAIL`.

### 5. Gate for runs from 0.1.0.21 on (architect, fixed 2026-11-27)

- **Pass requires all of:**
  - KeyErrors 0, no hold-off rows, IdMismatch 0, RetriesFailed 0, KeyRefused 0;
  - absent replies ≤ 1 per 10 000 commands;
  - every absent reply explained by its record as "TX accepted, no RX": TxWritten 1, A2iAtTimeout EMPTY, RxSinceSend 0.
- **FAIL, as our defect:** a record that shows our TX was not accepted (TimeoutsTx > 0).
- **Zone sensors, unchanged:** ReadRefused 0, Failsafe 0.
- `retry_gate()` checks the telemetry part. The bench checks the hold-off rows (smc-log.csv) and the sensor receipts.

### 6. Still open (proposal only, not in 0.1.0.21)

**P4, id quarantine.** An absent reply keeps its id outstanding forever; with 16 ids, 16 absent replies in one start fault the session (`alloc_id` → `rtk_timeout`).
At the EXP2981 rate (1 per ~28 000 commands, about 1 per 10 min of that load) that would take hours of sustained load.
A bounded quarantine (e.g. free a timed-out id after N later successful commands) would trade that for a tiny risk of matching a very late reply. On EXP2967 and EXP2981 evidence, the only late reply seen came within 1 s. Architect's decision; measure the record data first.

### PORTABILITY

- Nothing in 0.1.0.21 is J313-specific. The mailbox CONTROL bits are the ASC layout used by the SMC on M1 and later SoCs (m1n1 `asc.c`, Linux `mailbox.c` ASC variant); the separate "m3" mailbox variant in Linux uses other offsets and would be mapped by the platform layer if an SoC used it for the SMC (U, M4 Pro: check its ADT `compatible`).
- The retry and the records live in `common/`.
- The record keeps no key names: class only.

## Arm A (EXP2981, TZ0003 inert zones, IRQ01): outcome against rules (a)/(b)/(c) (offline, 2026-11-27)

**Data (R; `.local/experiments/EXP2981-lev-cpua/evidence/lev/`: smc-log.csv, typeperf.csv, cppc-ts.log, run.log):**

| Block (600 s) | Throughput | CPU4 MHz (typeperf) | TCMz max / steady* | time TCMz > 108 / 110 / 111 | Te3z max / steady | Te3x steady | Tp4x steady | any z ≥ 111 |
|---|---|---|---|---|---|---|---|---|
| all8 (8 threads, 0xFF) | 4993 MB/s | **600** (344 of 393 samples) | 75.7 / 70.4 | 0 / 0 / 0 s | 71.0 / 69.1 | 49.1 | 53.2 | 0 s |
| P-only (4 threads, 0xF0) | 7766 MB/s | 2988 (every sample) | **113.2 / 109.8** | 237 / 154 / 86 s | 102.0 / 99.1 | 79.1 | 92.7 | 87 s |

\*steady = mean of the last 300 s. %Passive Limit was 100 throughout, %Performance Limit 100 and Performance Limit Flags 0 in both blocks. TB0T max 36.2.

**all8 is not a thermal case (R; cause U):**
- The P cluster sat at 600 MHz for the whole 8-thread block.
- The hypervisor CPPC log shows `P ... ps=1` and no E-cluster writes (`E wr=0 want=0..0`), against `ps=12` in the P-only block.
- So all8 delivered less throughput than P-only and stayed cool. This is a CPPC/scheduling observation, not a thermal one. It belongs to the CPPC owner and is reported, not analysed here.

**Rules applied to the P-only block:**
- **(a) zones inert** (TCMz < 110 and Te3z < 108): **not met for TZCP.** TCMz settles at 109.8 and is above 110 for 154 s of 600. **Met for TZCE:** Te3z max 102.0, 6 K under 108.
- **(b) the firmware clamps first** (a z key over 111 and an unexplained frequency fall): **not met.** z keys exceed 111 for 87 s while CPU4 stays at 2988 MHz in every sample. No CPU clamp is visible at 113 °C. So SOCHOT 111 does not act on the CPU frequency here (I: it is the GPU's SOCHOT, `sgx gpu-sochot-temp`).
- **(c) the zone costs CPU score with no firmware clamp:** decided by the T1 arm. Arm A now supplies the "no clamp" half.

**What that means (I):**
- **TZCP 110 will engage on sustained P-only load.** Its trip sits at the steady state of an unthrottled P cluster at this ambient (109.8). The T1 arm is the deciding run.
  - If it costs more than 2 % of the P-only score: rule (c) raises TZCP toward 111. Given no clamp at 113, the next rule decision would be whether 111 is still a protection bound for the CPU at all.
  - If it costs ≤ 2 %: TZCP stays at 110.
- **TZCE (Te3z 108) never engaged:** 6 K of margin on P-only, 37 K on all8 (where the P cluster was at 600 MHz).
- **Te3x against E/P load:**
  - With the E cores idle and the P cores loaded, Te3x reached 79.1.
  - With the E cores fully loaded and the P cores at 600 MHz, it reached 49.1.
  - So the Te3 heat comes from the P cluster. That supports T1's `_PSL` (TZCE → P cluster) and does not support T1E (TZCE → E cluster).
  - Caveat: all8 did not load the P cluster, so a mixed-load slope is still unmeasured.

## Outcome (d) follow-up: what the hardware does at which temperature, and the 8-thread loss (offline, 2026-11-27)

The architect's ruling recorded outcome (d): above 110, no clamp, no cost.
Trips stay 110/108 for T1R and CPU-check B. Promotion bound: sustained loss ≤ 10 %, first 60 s ≤ 3 %.

### 1. Is there a CPU protection threshold in the sources? (R)

**What the ADT says** (`adt-WBT000d-L.bin`, J313, read with adtgrep):

- **SOCHOT sources:** `mtrtempsensor3..16` have `invokes-sochot` = 1, and their `alarm0-temp` / `alarm1-temp` = **0**. Every `tempsensor0..2` also has alarm temps 0.
  - The ADT gives each alarm a register offset (`sensor-offset-alarm0..3`) but no temperature.
  - The thresholds are therefore set at run time by whoever owns the sensors; on macOS that is the OS.
- **GPU (`sgx`):**
  - `gpu-sochot-temp` = 111;
  - `gpu-fast-die0-target` = 0x5e = **94** and `gpu-fast-die0-alarm-threshold` = 94;
  - `gpu-fast-die0-sensor-mask` = 0x12, i.e. GPU MTR sensors 1 and 4.
  - These are GPU firmware regulation parameters on GPU sensors in raw degrees. Asahi passes them to the GPU firmware (m1n1 `initdata.py` `fast_die0_*`; Asahi `hw/t8103.rs` `fast_sensor_mask: [0x12, 0]`).
- **CLPC (`pmgr/clpc`):** power limiters only (`pkg-avg-limiter-*`, `cpu-avg-limiter-*`, `pkg-peak-power-target-tc`, `thermal-interval-ms` 12). No temperature target.
- **`pmgr`:** `soc-tvm`, `gfx-tvm`, `dcs-tvm`, `disp-tvm` = 1 (thermal voltage management enabled), no threshold.

**What the other sources say:**

- **m1n1 (8e3f2749):** no code reads or arms `tempsensor`, `mtrtempsensor` or `invokes-sochot` (grep). The only SOCHOT-named file routes the SMC mailbox interrupt.
- **Linux mainline `t8103.dtsi`:** no `thermal-zones` and no temperature-sensor node; only the SMC hwmon child.
- **`macsmc-hwmon.c`:** read-only temperatures (`HWMON_T_INPUT`), with no max/crit limit.
- **Asahi GPU driver:** uses `fast-die0-*` for the GPU only. It does not use `gpu-sochot-temp`.

**Conclusion:**

1. No primary source gives a CPU temperature threshold or a CPU action. (R)
2. The SOCHOT path exists in hardware: MTR alarm → PMGR. But its thresholds are programmed at run time, and in our stack nobody programs them — not m1n1, not Mu, not Windows. Whether the SMC firmware arms them is U. (I)
3. "SOCHOT 111 on the z scale" was my inference, and EXP2981 refutes it as a CPU bound: TCMz reached 113.2 and z keys stayed above 111 for 87 s with the P cluster at 2988 MHz throughout. 111 is the GPU firmware's SOCHOT parameter, as the property name says.
4. The z margins themselves (Te3 +20, Tp4 +17) are measured (R, EXP2961). What is refuted is the claim that a firmware limit sits at z 111 for the CPU. (R)
5. **What the hardware does at which z value: unknown from the sources.**
   - The only measured firmware temperature regulation is the GPU's: under GPU load TCMz plateaued at 118–120 (EXP2937), consistent with the GPU firmware holding its own die sensors near the 94 raw target.
   - Under CPU-only load the P cluster settles at 109.8 (EXP2981) with no reaction. A last-resort SMC/PMU thermal shutdown surely exists, but its value is not in any source. (U)
6. **Consequence for the trips:** 110/108 are OS policy values, not "1 K under a hardware bound". The basis written on 2026-11-26 ("both anchored to SOCHOT 111") is superseded by this section. Policy should follow Apple's own behaviour (item 3), which only a macOS twin run can show.

### 2. 8-thread own_decay 0.936 at 75.7 °C: not thermal (R)

- **The loss is one window.** `cpu2981all8-load.csv`: the first 10 s window totals 6720 MB/s; every later window 4911–4979 MB/s. own_decay compares the first 60 s with minutes 3–10, so it measures that first window.
- **Cause: the P cluster runs at its lowest performance state.**
  - typeperf CPU4 "Processor Frequency": 600 MHz in 344 of 393 one-second samples, `% Processor Performance` ≈ 20 (= 600/2988). P-only: 2988 MHz in every sample.
  - Hypervisor CPPC log, 10 s snapshots: `P ... ps=1` in every snapshot but two (`ps=12`, `ps=4`), `E wr=0 want=0..0`, `dram_fast=0`. P-only: `ps=12`, `dram_fast=1`.
- **Why the P cluster stays at ps=1 while eight threads are busy is U.**
  - The guest writes requests in the full range (`want=600..2988`).
  - Not thermal: TCMz 75.7, Performance Limit Flags 0, %Passive 100.
  - **This is a CPPC/scheduling defect for the CPPC owner (m1n1 `hv_cppc.c` + Windows PPM),** not a zone question.
- **Thread shares:** under 0xFF all eight threads get equal shares (about 670 MB/s each; one at about 320). So they migrate across both clusters rather than being pinned.

### 4. Why 8 threads are 36 % slower than 4 P threads (R, one line)

The P cluster runs at 600 MHz instead of 2988 MHz (item 2). DRAM sits in its slow state too (`dram_fast=0`), but SHA256 on an 8 MiB buffer per thread is compute-bound, so the frequency is the cause. E-core DRAM contention is not supported by the logs.

### 3. macOS twin of cpuload (for the next owner macOS session; nothing downloaded)

**Workload: equal to Windows cpuload.ps1** (.NET `SHA256.ComputeHash` → BCrypt with ARMv8 SHA, 8 MiB random buffer per thread, 10 s windows, CSV).

- **Preferred, if Xcode Command Line Tools exist** (`xcode-select -p` prints a path): a 60-line C file built with `clang -O2`.
  - Each of N pthreads hashes its own 8 MiB buffer with CommonCrypto `CC_SHA256` (hardware SHA on Apple silicon) in a loop and adds bytes to a per-thread counter.
  - The main thread prints `utc,window_s,t0..tN-1,total_mb_s` every 10 s for 600 s.
  - Threads get QoS `QOS_CLASS_USER_INITIATED` (P cores first). macOS has no user affinity, so placement is checked in powermetrics.
  - Run: `./cpuload_mac 4 600 > cpuload-mac-p4.csv`, and `./cpuload_mac 8 600` for the all-core twin.
- **Fallback without the tools:** `/usr/bin/openssl speed -seconds 600 -multi 4 sha256` (LibreSSL, on every macOS). It reports throughput per block size; use the 8192-byte column.
  - Calibrate it once against cpuload_mac if both exist, because LibreSSL's SHA path may not use the SHA instructions.
- **Calibration check:** compare one-thread MB/s with the Windows P-only per-thread value (about 1965 MB/s). A large gap means a different kernel, not a different machine.

**Samplers during the run** (built-in, sudo):

- `sudo powermetrics --samplers cpu_power,thermal -i 1000 -n 620 -o powermetrics-p4.txt`
  - **cpu_power:** per-cluster HW active frequency and residency histogram (E and P), per-CPU active residency, CPU power (mW).
  - **thermal:** "Current pressure level" (Nominal / Moderate / Heavy / Trapping / Sleeping) every second.
- `pmset -g thermlog > thermlog-p4.txt &`: thermal warning and CPU speed limit notifications with timestamps.
- `pmset -g therm` before and after the run.
- **Die temperatures:** powermetrics on Apple silicon has no temperature sampler (the `smc` sampler is Intel-only).
  - With the Command Line Tools, a small Objective-C reader of the IOHIDEventSystem temperature services (`IOHIDEventSystemClientCreate`, usage page 0xff00 / usage 5; I, from public sample code, verify on the machine) prints the SoC sensors every second. Its names differ from our SMC keys, so match them by trend, not by name.
  - Without the tools: no temperatures. Frequency residency and thermal pressure answer the question by themselves: does macOS reduce the P-cluster frequency during 600 s of 4-thread SHA, when, and how far.

**Conditions to match EXP2981:**

- AC power, lid open, same room.
- Machine idle 15 min before the run (EXP2981 waited for TCMz < 80).
- No other load: check `top -l 1` beforehand.
- Record start and end times with `date -u`.

**What it decides:**

- **macOS keeps the P cluster at full frequency for 600 s with thermal pressure Nominal:** our TZCP at 110 is stricter than Apple. The T1R/CPU-check-B cost then decides whether to raise it.
- **macOS reduces frequency or reports pressure:** the time and level at which it does so is the Apple-way trip to copy.

## Critical trip and the macOS twin kit (architect order 2026-11-27)

**Critical trip (answer).** A `_CRT` is needed for safety regardless of the passive policy. `_HOT` is not usable: it requests S4, which this platform does not support.

- **Why it is needed:** once the macOS twin may make the P zone inert, `_CRT` is Windows' only response if the firmware's own regulation fails or a runaway outruns it. No source gives a hardware CPU limit (section "Outcome (d) follow-up"), so the OS must not assume one exists below any given value.
- **Value: TCMz 130 on the z scale.** No source gives the value, so it is chosen from observation:
  - it must clear every legitimate reading by the generator's 10 K rule (`CRT_CLEARANCE_C`, `tools/generate_thermal_contract.py`);
  - the highest TCMz ever seen with the firmware still regulating is 120.3 (EXP2937, sustained GravityMark);
  - 130 z ≈ 113 raw on pACC with its fixed +17 margin.
- **How it trips:** the driver reports a reading at or above `_CRT` only after 3 consecutive valid readings (`CRT_DEBOUNCE`). A dead sensor reports the fail-safe value instead (`_PSV` + 2 K, below `_CRT`), so a sensor loss cannot shut the machine down.
- **If the hardware's own emergency point is lower,** the hardware acts first, which costs nothing. **If it is higher,** 130 gives an orderly shutdown before a hard power cut.
- **Placement:** TZCP only. TCMz is the maximum of the z keys, so it covers Te3z too. The battery stays with the SMC's charge control.
- **Status:** a JSON data change (`crt_c: 130`, `crt_why`) plus a Mu rebuild. Its own atomic run checks that a `_CRT` that never fires changes nothing. Not built; for the architect's queue.

**Kit:** `tools/macos_cpuload/` (`cpuload_mac.c`, `run-twin.sh`).

- **Run:** the owner types `sudo …/run-twin.sh` once. sudo asks for the password itself, and nothing stores one. No network, no download.
- **Sequence:** 15 min idle → 600 s 4-thread → 15 min idle → 600 s 8-thread, with `powermetrics --samplers cpu_power,thermal -i 1000` and `pmset -g thermlog` alongside, and `date -u` stamps.
- **Load:** CommonCrypto SHA256 when Xcode tools exist. Otherwise the LibreSSL `speed -evp sha256` loop: per-child 8192-byte rate every ~15 s.
- **Verdict:** `SUMMARY.txt`, computed with awk only, by the rule written in the script header.
- **Local check on a host Mac** (fake `id`/`powermetrics`, 20 s blocks):
  - both load paths produce CSV;
  - the verdict reads MACOS_NO_THROTTLE on a flat stub and MACOS_THROTTLES on a stub that drops frequency and pressure at sample 41.

## EXP2995 TX-class timeout and AppleSmc 0.1.0.22 (retry discriminator, architect order 2026-11-27)

### 1. The record, decoded (R: m1n1 proxyclient `hw/asc.py` R_MBOX_CTRL)
CONTROL fields: FIFOCNT 23:20, OVERFLOW 18, EMPTY 17, FULL 16, RPTR 15:12, WPTR 11:8, ENABLE 0. Both directions are FIFOs with a count and 4-bit read/write pointers, not a one-entry register pair. Asahi `apple-mailbox.c` likewise describes "two FIFOs" and only checks FULL before a send. A write while FULL sets OVERFLOW (the m1n1 field name, inferred). A second write into a non-full FIFO queues behind the first; it does not replace it.

| word | value | decoded |
|---|---|---|
| A2I before the write | 0x26601 | cnt0 r6 w6 EMPTY |
| A2I after the write | 0x100101 | cnt1 r0 w1 |
| A2I at the timeout | 0x100101 | cnt1 r0 w1 |
| I2A at the timeout | 0x20001 | cnt0 r0 w0 EMPTY |

- Across our one write, A2I went from r6 w6 to r0 w1. One write should give r6 w7. Either the A2I pointers were reset between the "before" read and the write, or this jump is normal hardware behaviour. The single record cannot tell which (labelled hypothesis). v12 `A2iPrevOk` gives the after-write word of a normal answered command, which settles it.
- **Correction to my first reading:** I wrote that "the SMC had 2.4 s to take the message". That is not established. The 500 ms deadline is computed before the send, and the record has no time for the write. The ~1.9 s preemption could lie:
  - **(V1) between reading A2I and the write.** The write then lands after the deadline: one empty drain attempt, then a timeout. The SMC had microseconds. That matches the identical after/at-timeout words and `late_drained_msgs=0`.
  - **(V2) after the write.** The SMC had about 2 s and did not take the message.

  A pointer reset fits a long gap before the write (V1) better than a microsecond window (V2). If V1 holds, thread starvation did cause this timeout. v12 `WriteUs` decides it.
- Commands 66781, RxMessages 66780, IdMismatch 0: the original was never answered, while the retry was.

### 2. What 0.1.0.22 records (telemetry v12, appended `TimeoutDetail[8]`, joined by Seq)
- `WriteUs`, `FullWaitUs`: send start → both words written, and the A2I FULL wait inside it.
- `A2iPrevOk`, `I2aPrevOk`, `PrevOkAgeUs`: the last answered command's A2I word after its write and I2A word after its reply. This is the baseline pointer pattern.
- `ProbeA2i`, `ProbeI2a`, `ProbeDelayUs`: both CONTROL words read ~10 ms (`SMC_RETRY_PROBE_US`) after the timeout, before the retry. Nothing is drained.
- `RetryA2iBefore/After`, `RetryI2aAfter`, `RetryWriteUs`, `RetryFullWaitUs`: around the retry's write.
- `RetryA2iReply`, `RetryI2aReply`, `RetryReplyUs`: when the retry's reply is read (0 = no reply).

The only behaviour change is the 10 ms busy wait before a retry, once per timeout, under the client lock. The gate, retry policy and classification are unchanged (TimeoutsTx still FAILs RETRY_GATE). The decoder prints TIMEOUT_CTRL and TIMEOUT_DETAIL lines and a `DISCRIMINATOR` class, and the TIMEOUT line gets an `a2i_ptr=ok|JUMP(...)` note. The note also works on v11 records.

### 3. What each hypothesis would show
| hypothesis | at timeout | probe (+10 ms) | retry after write | retry reply | class |
|---|---|---|---|---|---|
| SMC took the original before the deadline and never answered | cnt0 E | cnt0 E | cnt1 (or cnt0 if already taken) | cnt0 | TAKEN_NO_REPLY |
| still queued at the deadline, taken in the probe window, never answered | cnt1 | cnt0 E | cnt0/1 | cnt0 | TAKEN_LATE_NO_REPLY |
| original still queued when the retry was written; SMC drains both, answers only the retry | cnt1 | cnt1 | cnt2 | cnt0 E | QUEUED_AT_RETRY (both drained…) |
| "overwritten by the retry" | — | — | OVERFLOW bit (only possible while FULL; FullWaitUs > 0) | — | OVERWRITE |

"Overwritten" is ruled out by the hardware description unless A2I was FULL; MboxFull 0 in EXP2995 says it never was. Pairing V1/V2 with `WriteUs` says whether the SMC had microseconds or seconds.

### 4. Is the wait interrupt-driven? (R, source at c3f7746d)
- Polled. `command()` spins at PASSIVE_LEVEL under `Ctx->Lock` (a WDFWAITLOCK). It uses `KeStallExecutionProcessor(20)` between I2A reads, on the caller's thread: the key-path IOCTL thread, the zone-sensor IOCTL thread, or the 100 ms passive tick.
- The interrupt path exists: `AppleSmcEvtInterruptIsr` → ring → DPC → work item, with `recv` taken from the ring. On J313 it is inactive: APPL0008 `_CRS` has no Interrupt (InterruptPresent 0). The route exists (AIC 403 → GSIV 962, m1n1 `hv_smc_irq.h`, PWR2 B3).
- A starved thread cannot turn an already-served reply into a timeout, provided the reply is in I2A. After the deadline the client drains I2A (bounded at 32) before declaring a timeout (EXP2967, `late_drained`). One command is outstanding, so I2A cannot overflow while the thread sleeps.
- What a starved thread *can* do:
  - **(a)** Lose the SMC's whole window. The deadline starts before the write, so preemption between deadline and write (V1) leaves the SMC microseconds.
  - **(b)** Stall every other SMC user for the preemption time: zone `_TMP` reads queue on `Ctx->Lock`.
  - **(c)** Burn a core spinning for up to 500 ms per command.
- Proposal, not in 0.1.0.22, to be decided with the v12 evidence:
  - **(1) 0.1.0.23, correctness:** start the reply deadline when the write completes, not before the send. `mbox_send` keeps its own FULL deadline. That closes (a) in polled mode, with no ACPI change.
  - **(2) Latency and CPU:** an interrupt-driven wait. Mu `_CRS` Interrupt GSIV 962 on APPL0008; the ISR fills the ring as today; the DPC sets a KEVENT with a priority increment; `command()` waits with `KeWaitForSingleObject` and a timeout instead of spinning. The event boost addresses (b), the wait removes (c), and the timeout decision stays "reply in the ring?".
  - Completing the IOCTL from the DPC would need the key and zone paths to become asynchronous: a larger change, not needed once (1) and (2) are in.
  - Layer ownership: (1) driver; (2) Mu ACPI and driver. m1n1 already routes the interrupt.

### PORTABILITY
The CONTROL field layout comes from m1n1's generic ASC register map, not J313. GSIV 962 is a J313 value and belongs in the Mu generator's per-SoC data, not in the driver.

### 5. 0.1.0.23 (built, architect decision 2026-11-27)
- 0.1.0.23 = 0.1.0.22 + the reply deadline taken when the write lands. Before, the deadline was computed before the send.
- RED/GREEN tests:
  - preemption between the control read and the write timed out before the fix and is answered after it;
  - preemption after the write is still answered through the late drain;
  - an absent reply gets ≥ 500 ms after the write.
- New receipts:
  - send time (interrupt time; same base as SinceBootMs, UTC via BootTimeUnix);
  - retry offset;
  - READ key;
  - caller tag, set by the glue under the lock (key path, thermal, battery, events, start).
- 0.1.0.22 was never run and is superseded.
- Decoder: GATE_0123 implements the architect's classes:
  - SMC window `ElapsedUs − WriteUs` below 500 ms is a FAIL;
  - TAKEN_* with the retry OK is allowed;
  - QUEUED_AT_RETRY with a window of at least 500 ms is allowed and reported as SMC_STALL;
  - everything else is a FAIL;
  - allowed timeouts are capped at 1 per 10 000 commands.

## Interrupt-driven SMC client: design (architect order 2026-11-27; no build, queued behind the zone decision)

### Sources
- m1n1 8e3f2749: `src/hv_smc_irq.h/.c`, Makefile lines 308-312, `src/hv.c` lines 31/271, `tests/hv_smc_irq_test.c`.
- Driver at b8664076: `windows/src/driver.c` (interrupt create), `platform.c` (ISR, DPC, `IrqRecv`), `events.c`, `smc_client.c`.
- PWR2 B3 and PWR5 (962 is reserved as a wake source).
- Asahi `apple-mailbox.c` (the four ASC interrupts; recv-not-empty drives the receive path).
- Microsoft Learn: WdfInterruptCreate, WdfInterruptQueueDpcForIsr, KeSetEvent (priority increment), KeWaitForSingleObject.

### What exists today
- **m1n1.**
  - `HV_SMC_IRQ_ROUTE=1` is a compile-time opt-in; the default is off.
  - With it, m1n1 reads `/arm-io/smc` "interrupts" index 3 (recv-not-empty, ASC order send-empty, send-not-empty, recv-empty, recv-not-empty). It requires the reviewed value AIC 403 and registers a level route to guest vINTID 962. Any other value refuses the route.
  - The line stays masked until the guest enables 962 in its vGIC distributor. It is masked on inject and unmasked on the guest's EOI.
  - m1n1 never reads or writes the mailbox. Status today is "routed and reserved".
  - Whether the standing image was built with the flag is not verified here; that is the first item of the checkpoint below.
- **Mu.** APPL0008 `_CRS` has the mailbox MMIO and the SRAM, but no Interrupt descriptor, so InterruptPresent stays 0.
- **Driver.**
  - On the first CmResourceTypeInterrupt, PrepareHardware creates a WDFINTERRUPT.
  - The ISR reads I2A into a ring (`IrqRecv`) and queues a DPC. The DPC queues the events work item.
  - `smc_client` reads the ring through `p.recv` instead of the I2A FIFO.
  - `command()` still spins on `pump_one` + `KeStallExecutionProcessor(20)`. Only the source of messages changes, not the wait.

### Layer split (target)
| layer | owns | change |
|---|---|---|
| m1n1 | AIC 403 → vINTID 962 level route, mask/unmask at inject/EOI | build the standing image with `HV_SMC_IRQ_ROUTE=1` (no code change) |
| Mu | advertising the interrupt | APPL0008 `_CRS`: `Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) {962}`. Value from the generator's per-SoC table. Level, because m1n1 routes it level and unmasks at EOI. Wake capability stays out until PWR2 B3. |
| driver | ISR/DPC, waiting, arbitration | below |

### ISR/DPC contract
- **ISR** (DIRQL, under the interrupt spin lock, as today):
  - drain I2A into the ring until EMPTY (bounded by the ring size);
  - count drops;
  - never write A2I;
  - return TRUE only if something was read;
  - queue the DPC.
  - Reading I2A acknowledges the level source; the EOI then unmasks the line in m1n1.
- **DPC** (DISPATCH):
  - `KeSetEvent(&ReplyEvent, IO_NO_INCREMENT + 1, FALSE)`, so the waiter wakes with a one-step priority boost;
  - queue the events work item only if the ring holds a notification;
  - no SMC command from the DPC.
- **Waiter** (`command()`, PASSIVE, under the transaction lock):
  - write A2I, take the deadline as in 0.1.0.23, then loop:
    - pump the ring;
    - if no matching reply, `KeWaitForSingleObject(&ReplyEvent, Executive, KernelMode, FALSE, &remaining)`.
  - On wake the decision is still "is the reply in the ring?", never "did the event fire in time?". A late-woken thread therefore still takes a served reply, the same contract as the polled late drain.
  - No spin and no `KeStallExecutionProcessor`.
- **Event type.** Synchronization (auto-reset), cleared before the write, so a stale signal cannot satisfy a new command.
- **Not done: completing requests from the DPC.**
  - It would make the key and zone IOCTLs asynchronous: send in dispatch, complete in DPC.
  - It would move id matching and the retry policy to DISPATCH.
  - It gains little once the waiter no longer spins and gets a boost.

### Zone reads behind a logger client
- Today every caller serializes on one `WDFWAITLOCK` for the whole transaction. A zone `_TMP` read queues behind a 500 ms key-path command or a starved thread holding the lock. The SMC itself takes one command at a time.
- Target: two-class arbitration in the driver.
  - A small dispatcher owns the mailbox.
  - Requests enter one of two FIFO queues: thermal (zone sensors and battery critical reads) and bulk (logger key path, battery class queries).
  - When the mailbox is free, thermal is served first.
  - A bulk request is never preempted mid-command; one command is outstanding, as the protocol requires.
  - The lock is held only to pick the next request and for the command itself, which is now a blocking wait, not a spin. A waiting thermal caller's priority does not depend on the logger thread.
- Bound: a thermal read waits at most one in-flight bulk command plus its own, ≤ 2 × (window + retry) in the worst case, instead of an unbounded queue.
- The logger's 25/s token bucket stays in front of the bulk queue.

### Fallback when the interrupt is absent (older Mu, or m1n1 without the flag)
- No Interrupt resource means `p.recv = NULL`, and the client polls exactly as 0.1.0.23: deadline after the write, late drain. The arbitration above still applies.
- A resource present but the line never firing (route refused by m1n1, ADT mismatch) is detected at start:
  - the live `#KEY` probe is answered in polled mode while the ISR count stays 0;
  - the driver then logs `IrqDead=1` in telemetry and runs polled for that start.
  - Never a hang: every wait has the deadline and a ring re-check.

### Smallest falsifiable checkpoint (when scheduled)
1. A standing m1n1 built with `HV_SMC_IRQ_ROUTE=1`: its log line shows "routed 403→962".
2. A Mu image with the APPL0008 Interrupt.
3. A driver with the event wait.
4. Expect:
   - IsrCalls ≈ RxMessages;
   - IsrSpurious ≈ 0;
   - RingDropped 0;
   - no CPU spin (the polling thread's CPU time drops);
   - zone read latency p99 under the 8-thread load below the 0.1.0.23 polled baseline;
   - GATE_0123 PASS.
5. Recovery: the 0.1.0.23 polled package on the old Mu; both are already in use.

### PORTABILITY
- The ASC mailbox interrupt order (index 3 = recv-not-empty) is generic to Apple ASC mailboxes.
- AIC 403 and GSIV 962 are J313 values. They live in m1n1's reviewed table and in the Mu generator's per-SoC data. The driver takes whatever Interrupt resource it is given.

## EXP2995 zone controller: the FULL3 step, steady state, cost/benefit (offline, architect questions 2026-11-27)

Source: `.local/experiments/EXP2995-lev-cpub/evidence/lev/typeperf.csv`.
- 1 s samples, local time = UTC+1 (`utcoffset.txt` 60; PDH header -60).
- Columns: TZCP High Precision Temperature (tenths of K) and TZCP % Passive Limit.
- TZCP in TZ1003 (J313AppleSmcThermal.asl.inc): `_PSV` 3832 (110.05 °C), `_TC1` 1, `_TC2` 1, `_TSP` 10 (1 s), `_DSM` minimum throttle 50.
- Microsoft (design guide, "Thermal throttling algorithm"): `DP[%] = _TC1 × (Tn − Tn−1) + _TC2 × (Tn − Tt)`, `Pn = max(Pn−1 − DP, MTL)`. It is evaluated from `_PSV` on, every `_TSP`, until the limit is back at 100 %.

### 1. The 18-point FULL3 step is the control law, not a sampling artefact
Model: the passive limit logged at second n uses the temperature logged at n−1, i.e. one sample of lag between the counter's temperature and the limit computation. Temperatures are taken in whole kelvin.

| UTC | T logged (K) | evaluated T (n−1) | slope term TC1·ΔT | error term TC2·(T−Tt) | predicted limit | logged limit |
|---|---|---|---|---|---|---|
| 06:10:10 | 385.7 | 377.9 | — | below the trip | 100 | 100 |
| 06:10:11 | 388.3 | 385.7 | +7.8 | +2.5 | 100 − 10.3 = 89.7 | 90 |
| 06:10:12 | 378.2 | 388.3 | +2.6 | +5.1 | 89.7 − 7.7 = 82.0 | 82 |
| 06:10:13 | 378.0 | 378.2 | −10.1 | −5.0 | 82 + 15.1 = 97.1 | 97 |
| 06:10:14 | … | 378.0 | −0.2 | −5.2 | 100 (clamp) | 100 |

- Every engaged sample in the run (610): mean |error| 1.5 points; 469 of 610 within 2 points. Without the lag (lag 0) the mean is 2.1, so the lag is real.
- The larger residuals (max 12.6) are where the 1 s logger and the zone's own 1 s poll fall out of phase. The FULL3 event itself fits within 0.3 points.
- So the law gave 10.3 + 7.7 = 18 points in two evaluations. The 15-point / 2 s bound is tighter than the law whenever (ΔT + T − Tt) summed over two consecutive evaluations exceeds 15 K. At 06:10:11/12 it was 10.3 + 7.7.
- Units: the guide says temperatures are in tenths of a kelvin. The measured behaviour is whole kelvin: a 7.7 K drive gave 7.7 points; tenths would have given 77. The guide's own worked example also uses whole kelvin ("325 K").
- The guide gives no recommended `_TC1`/`_TC2`/`_TSP` values, no tuning procedure and no stability statement. Only the qualitative effect of each constant is given. Everything below is our own analysis.

**Controller terms.** The law is a velocity-form PI controller on the zone temperature:
- `_TC1` is the proportional gain on temperature change (% per K);
- `_TC2` is the integral gain per sample (% per K per `_TSP`);
- one sample of lag;
- clamped at [MTL, 100].

**Plant gain (hypothesis: closed-loop regression, confounded by the controller itself).** dT(n) on dP(n−1) over consecutive engaged samples:
- all8: 0.27 K/%;
- P-only: 0.25 K/%;
- GM FULL3: 0.28 K/%.

With a ≈ TC2·G ≈ 0.25 per sample, the discrete loop `x(n) = x(n−1) − a·x(n−2)` is stable for a < 1 and non-oscillatory for a ≤ 0.25. TC1·G ≈ 0.25 < 1. The data agree:
- CPU blocks: one return to 100 followed by re-engagement within 3 s per block (all8: 263 engaged samples; P-only: 251).
- GM FULL3: 9 such re-entries in 58 engaged samples. That is not loop instability. TZCP `_PSL` holds only the P cores, while the FULL3 heat comes from the GPU in sub-second bursts (10 K within 1 s) that a 1 s, CPU-only actuator cannot follow.

**Proposal for future runs (no build).**
- Keep `_TC1` 1, `_TC2` 1, `_TSP` 10 for TZCP. They are integers, so 1 is the smallest non-zero gain, and the CPU loop already sits at the damped boundary.
- Replace the fixed-slope predicate 6 with predicates in the controller's own terms:
  - **(a) law conformance:** |PL(n) − clamp(PL(n−1) − TC1·(T(n−1) − T(n−2)) − TC2·(T(n−1) − Tt), MTL, 100)| ≤ 3 points, for at least 95 % of engaged samples (the residual budget covers logger/poll phase);
  - **(b) per-step bound:** derived per run as TC1·max|ΔT| + TC2·max(T − Tt) over the evaluated samples, instead of a constant;
  - **(c) stability under steady CPU load:**
    - re-entries ≤ 1 per 100 engaged samples;
    - mean evaluated T over the last 300 s within ±0.5 K of `_PSV` while the limit is below 100;
    - a = TC2·Ĝ ≤ 0.5, with Ĝ from the regression above.
- GM peaks are not a TZCP controller property. Bounding GPU heat needs a zone whose `_PSL` includes the GPU (AGX), or the firmware GPU limit (`gpu-sochot-temp` 111 / `gpu-fast-die0` 94, from the outcome (d) follow-up). Not a constant change.

### 2. Steady state: the zone holds 110, not 113
Per block (typeperf; engaged = TZCP limit < 100):

| block | TCMz mean | p95 | max | s engaged | T while engaged (mean) | last 300 s: T mean / limit mean |
|---|---|---|---|---|---|---|
| GM FULL2 | 102.1 | 110.2 | 112.9 | 17 | 107.9 | — |
| GM FULL3 | 106.0 | 114.1 | 118.2 | 58 | 109.4 | — |
| CPU all8 | 105.8 | 111.5 | 112.5 | 263 | **110.0** | 109.8 / 93.0 |
| CPU P-only | 104.8 | 111.0 | 113.1 | 251 | **110.1** | 109.9 / 94.9 |

- The integral term removes any steady-state offset: under sustained CPU load the mean sits at `_PSV` (110.0/110.1).
- 112.9 is the peak of a ±1.5 K ripple (p95 111.5), not an offset. In GM the zone does not hold, for the actuator reason above.
- all8 logged 449 samples in 607 s: typeperf was starved too.

**Cost/benefit line for the owner:**
- **8-thread CPU load:** zones on cost 1.5 % throughput. In return the peak drops by 4.4 K (117.3 → 112.9 °C), Tp4z time above 110 drops by about half (85 → 48 s), and the mean is regulated to 110.0 °C.
- **P-only load:** 1.5 % with no measurable peak benefit against EXP2981 (max 113.1 vs 113.2; time above 110: 173 vs 154 s). This compares two boots, so it is a weak comparison.
- **GPU (GravityMark):** no cost (score 1.003×) and no control. The third FULL still peaks at 118.2 °C, because TZCP does not throttle the GPU.

### 3. Decision rule
Unchanged: the macOS twin rule as written in `tools/macos_cpuload/run-twin.sh`.

### 4. Predicate 6 replaced for runs after EXP2995 (architect ruling 2026-11-27): evaluator
`tools/smc_receipt_decode.py --zone-gate TYPEPERF.csv --zone TZCP --psv 3832 --tc1 1 --tc2 1 --mtl 50 --utc-offset-min 60 --block NAME cpu|gm HH:MM:SS HH:MM:SS ...` (block times in UTC). It prints ZONE_BLOCK, ZONE_NOTE and ZONE_GATE lines per block and exits 1 if any block FAILs.
- **(a) Law conformance:** within 3 points on ≥ 95 % of the judged engaged samples. Two measurement tolerances were added after replaying EXP2995. Without them, (a) as first written fails every engaged block, the CPU blocks included: all8 at 77.3 % with lag 1 only.
  - **Phase:** the zone's 1 s poll and the 1 s logger drift against each other. A sample conforms when the law applied to either adjacent logged pair (lag 1 or lag 0) predicts it.
  - **Observability:** a sample is judged only when T moved ≤ 3 K between logger rows. Otherwise the zone may have read a value the logger never saw. With fewer than 20 judged samples, (a) is reported, not gated.
- **(b) Per-run step bound:** max |ΔPL| ≤ TC1·max|ΔT| + TC2·max e (+3 points).
- **(c) Stability, CPU blocks only:**
  - re-entries ≤ 1 per 100 engaged samples;
  - last-300 s engaged mean within ±0.5 K of `_PSV`;
  - TC2·G ≤ 0.5.
- **GM blocks:** re-entries are reported with the statement that TZCP cannot control GPU-origin heat.

Replay of EXP2995 (fixture `tests/fixtures/exp2995_tzcp_typeperf.csv`, test `tests/test_zone_gate.py`). This does not relabel EXP2995's recorded predicate 6 FAIL.

| block | engaged | judged | conform | max step / bound | re-entries | G (K/%) | last-300 mean | new criterion |
|---|---|---|---|---|---|---|---|---|
| GM FULL1 | 0 | — | — | — | 0 | — | — | PASS (never engaged) |
| GM FULL2 | 28 | 1 | (not observable) | 8 / 13.3 | 1 (reported) | — | — | PASS |
| GM FULL3 | 80 | 9 | (not observable) | 16 / 20.0 | 9 (reported) | 0.28 | — | PASS |
| CPU all8 | 194 | 188 | 100 % | 5 / 5.8 | 1 | 0.277 | 109.94 °C | PASS |
| CPU P-only | 259 | 247 | 100 % | 6 / 6.3 | 1 | 0.246 | 110.06 °C | PASS |

### 5. Negative controls and the frozen tolerances (architect ruling 2026-11-27)
The phase and observability tolerances are accepted on two conditions: negative controls must FAIL, and CPU blocks with less than 80 % of engaged samples judgeable are INCONCLUSIVE (instrument). The tolerances are frozen from here; the next zone run is their independent check.
- **Controls** (`tests/test_zone_gate.py`, class NegativeControls, five seeds each). Closed-loop synthetic CPU block: first-order plant, 0.7 K noise (the EXP2995 CPU ripple), logger phase slips with probability 0.25.

  | Control | Per-sample rules (a)/(b)/(c) | With the model check |
  |---|---|---|
  | (i) no proportional term | **passed** | FAIL |
  | (ii) lag 3 | FAIL | FAIL |
  | (iii) limit frozen while T rises 5 K over the trip (closed loop, plus an explicit ramp) | FAIL | FAIL |
  | (iv) correct law with gains 2/2 | FAIL | FAIL |
  | correct law (positive control) | PASS | PASS |

- **Why (i) slipped through:** with |ΔT| ≤ 3 K judged, the per-sample error from a missing TC1·ΔT term is ≤ 3 points. The 3-point tolerance could never see it. The cause is the 3-point rule combined with the observability cap, not the phase tolerance.
- **Tightening (part of (a)): model check.**
  - On the judged samples (four consecutive rows), the mean residual of the declared law, using the best phase, must be ≤ 0.8 × that of the best wrong model.
  - Wrong models: no proportional term (0, TC2), no integral term (TC1, 0), gains ×2, and the law at lag 3/2.
  - A wrong model is compared only if its predictions differ from the declared law's by ≥ 0.5 points on average. Otherwise the block cannot identify it, and that is reported as a ZONE_NOTE, not a FAIL.
  - EXP2995 CPU blocks:
    - all8: declared 0.36 vs best wrong 0.82 (no integral);
    - P-only: declared 0.30 vs 0.66.
    - All separations are ≥ 0.71.
- **INCONCLUSIVE:** a CPU block with judged/engaged < 80 % prints `ZONE_GATE <block> INCONCLUSIVE (instrument)`, and the tool exits 2 when no block FAILs. ZONE_BLOCK prints `judged_share`, `conform` (share of judged samples), `lag1_only_all` and the model residuals.
- **EXP2995 replay unchanged:** all8 and P-only PASS (judged 96.9 % / 95.4 %). GM blocks PASS with (a) not observable.

## EXP3005 macOS twin: result, coverage ruling, B17/B18 (architect rulings 2026-11-27, plan commit f36d2b70 on gpu/memory-latency)

Sources: EXP3005 `evidence/pathb5/twin-SUMMARY.txt` and `run.log`; ACTUAL 2830cb0f9. Deployed kit: `run-twin.sh` cdc28356 and `cpuload_mac.c` 0d25842b, which match the tree at 63915edd. The raw twin folder (`twin-20261127T104855Z/`) has not reached the host.

### What the script printed (record, unedited)
```
p4: samples=599 pfreq_median_first60=2988MHz pfreq_median_last300=2988MHz non_nominal_samples=0 first_non_nominal=none
VERDICT p4: MACOS_THROTTLES or INCOMPLETE (see first_non_nominal and pfreq-p4.txt) => copy the onset as the TZCP trip
all8: samples=601 pfreq_median_first60=2988MHz pfreq_median_last300=2831MHz non_nominal_samples=0 first_non_nominal=none
```

The script printed INCOMPLETE only because of its stand-in check `samples >= SECONDS_BLOCK`. That check assumed exactly 1.000 s per sample. powermetrics ran from 5 s before LOAD_START to 5 s after LOAD_END, about 610 s, so 599 samples works out to about 1.018 s per sample.

### Architect ruling (p4)
- The verdict follows the frozen rule text and coverage, checked from the raw `powermetrics-p4.txt`.
- Coverage holds when all three are true:
  - the first sample is at or before LOAD_START;
  - the last sample is at or after LOAD_END;
  - no gap between samples is longer than 3 s.
- Coverage holds → NO_THROTTLE, and the frozen consequence applies:
  - TZCP: no passive trip for sustained CPU load, critical trip only;
  - TZCE 108 and TZBT unchanged;
  - _CRT 130 stays a proposal that needs the owner.
- Coverage fails → INCOMPLETE, no decision.
- **Status now: NO_THROTTLE pending coverage.** No image is built on it.
- Check: `tools/macos_cpuload/twin_check.py <twin-folder>`.
  - It applies the coverage ruling and keeps the script's frozen median and Nominal definitions.
  - Exit codes: 0 NO_THROTTLE, 2 INCOMPLETE, 3 THROTTLES.
  - Tests: `tests/test_twin_check.py`, including the EXP3005 shape of 599 samples at 1.018 s.
- For future runs only, `run-twin.sh` now records LOAD_START and LOAD_END epochs and judges coverage the same way.

### all8 (not gated)
- No zone is derived from all8.
- H1 (power budget on the weak bench cable; the battery went 100 → 80 % on "AC attached; not charging") vs H2 (a die-temperature loop below the pressure notifier) is decided from the raw cpu_power trace. `twin_check.py` prints the onset second and CPU power before and after it.
- If H1: bench artefact. The architect asks the owner about a rerun on the hub charging input.

### B17: Windows about 11 % below macOS per P thread (plan row, corrected)
- macOS: 8695.8 / 4 = 2174 MB/s per thread. To be re-checked from the raw `load-p4.csv`.
- Windows full-rate threads: 1925–1957 MB/s in EXP2981/2990/2995/2999 p4.
- The discriminating tool is `tools/b17_cpubench/` (next section).

### B18: one thread at half rate (own plan row)
- Seen in EXP2990 and EXP2999 p4 (one thread at 0.545×) and in every full-speed all8 run (0.50–0.52×).
- No visible process accounts for the lost time.
- "DPC/ISR or HV steal on one vCPU" is a **hypothesis**. The B17 tool's per-thread GetThreadTimes and processor histogram test it.

### B17/B18 tool: `tools/b17_cpubench` (e638ef7e; kit `.local/handoff/night-20261126/b17bench-1`)
- Blocks on P (process affinity 0xF0, 4 threads, 60 s each):
  - F: a dependent add/xor chain, 2 single-cycle ops per step. The MSVC ARM64 listing shows 32 dependent add/eor per loop.
  - C8 and C64: BCrypt SHA256.
  - I8 and I64: the portable ARMv8 `sha256_i`. The listing shows 16 sha256h, 16 sha256h2, 12 su0, 12 su1.
  - Every hash message is 128 x 64 KiB updates plus a finish. The 8 MiB blocks stream a per-thread buffer; the 64 KiB blocks reuse one cache-resident chunk. So the call pattern is identical and only the memory footprint differs.
- E (0x0F): C8 and I8, reported only.
- Per thread: the mask actually obtained, user and kernel time, QueryThreadCycleTime, a GetCurrentProcessorNumber histogram, and a 3 s pre-block clock (fpre) for the drift check.
- Rule (`b17_verdict.py`, preregistered), applied in order: MODEL → DRIFT → R1 CLOCK_STEAL (F < 0.95 x 2988) → R2 MEMORY_PATH (C64 ≥ 1.07 x C8) → R3 LIBRARY (I64 ≥ 1.07 x C64) → R4 LIBRARY_OR_CORE_PENDING_IMAC. B18 classes are printed per half-rate thread.
- **Amendment before any data:** the draft R3 compared I64 with the macOS rate Rm. On the host Mac (M4 Pro), `sha256_i` measures about 16 % below CommonCrypto (2645 vs 3155 MB/s; an ordering variant made no difference). So that comparison could not attribute the gap to the library. R3 is now Windows-internal. Rm only enters the printed gap, which is why the missing raw `load-p4.csv` does not block the run. The library-vs-corecrypto split needs `cpuload_mac -DWITH_SHA256_I … i` in the next macOS session.
- Per-SoC constants: the `SOC` table in `b17_verdict.py` (t8103: P 2988 nominal, 3204 single). The M4 Pro row is added after a measurement.

### Results (EXP3008 Windows, EXP3010 macOS, raw twin folder fetched in EXP3010)
- **B17 → LIBRARY.**
  - EXP3008 b17bench gave R4 LIBRARY_OR_CORE_PENDING_IMAC: F 2916 MHz, C8 1928.4, C64 1937.8, I64 1918.7 MB/s; no half-rate thread.
  - EXP3010 b17mac (my rerun of `b17mac_verdict.py`): F 2975 MHz, CC64 2188.8, I64 1951.3; r_same_code = 0.997; CommonCrypto vs BCrypt per clock 1.107.
  - The same code runs at the same speed per clock on both OSes. Memory is flat on Windows (C64/C8 = 1.005), and the clock is 2.4 % below 2988.
  - The per-thread gap is the hash library: SymCrypt vs corecrypto, about 10 % per clock. **B17 closes as a measurement artefact.** There is no platform defect behind the 11 %.
- **Rm from the raw `load-p4.csv`:** 2173.9–2174.0 MB/s on every thread (60 rows), as assumed.
  - macOS shows no half-rate thread in p4 or all8; all eight all8 threads run at 1759–1761 MB/s.
  - The B18 half thread is therefore Windows-side. It did not appear in EXP3008.
- **Twin coverage (p4):** `twin_check.py` on the raw folder gives coverage PASS: first sample 4 s before LOAD_START, last 4 s after LOAD_END, max gap 2 s, 599 samples. The P frequency held 2988/2988 with 0/599 non-Nominal samples.
  - **VERDICT p4: MACOS_NO_THROTTLE.** Per the ruling, the frozen consequence applies: TZCP gets no passive trip for sustained CPU load, critical trip only.
- **Twin folder incomplete after p4 (fact; cause is a hypothesis):** `run.log` ends at `LOAD_START all8`, and SUMMARY.txt, pfreq-*, top-after and SHA256SUMS are absent. `powermetrics-all8.txt` holds 580 samples against the 601 the printed summary counted. A likely cause is that the macOS writes of the last minutes were not on disk when the session was stopped, 6 s after "twin done". p4 is complete.
- **all8, H1 vs H2:** evidence favours H2 (a temperature loop); this remains a hypothesis because macOS exposes no die temperature here. Per 60 s window after LOAD_START:

  | window (s) | P freq median (MHz) | CPU power mean (W) |
  |---|---|---|
  | 0–60 | 2988 | 7.31 |
  | 180–240 | 2988 | 8.08 |
  | 240–300 | 2952 | 7.94 |
  | 540–600 | 2791 | 6.95 |

  - At constant frequency, power rises 7.3 → 8.1 W over 4 min, consistent with leakage rising with temperature.
  - The frequency then keeps sliding while power falls below its earlier level. A fixed power ceiling (H1) would hold power flat at the cap.
  - No zone is derived from all8; it is ungated.

### Correction (appended 2026-11-27): the "macOS +12 % / +16 %" twin comparison
- The EXP3005 ACTUAL and the plan row B17 compared run totals: macOS 8695.8 vs Windows 7652.9–7766.3 MB/s (P-only), and 14065.0 vs 11922–12101.8 (8 threads). Read as "macOS +12 % / +16 %", those numbers mixed three things:
  1. **The hash library.** cpuload.ps1 hashes through .NET → BCrypt/SymCrypt; cpuload_mac uses CommonCrypto/corecrypto. With the same code (sha256_i) the per-clock ratio is 0.997 (EXP3008 vs EXP3010). The library alone accounts for about 10 % per clock (CC/BCrypt 1.107).
  2. **The B18 half-rate thread.** It lowered several Windows totals: about 6.9 % of an 8-thread total, and 1/8 of a P-only total in EXP2990/EXP2999.
  3. **Scheduling class.** The Windows runs used process priority class Normal (cpuload.ps1 and b17bench), with affinity 0xF0 for P-only. The macOS runs used QoS user-initiated with no affinity. Placement only moves the 8-thread number, because macOS spreads threads over P and E. The P-only comparison is like for like, and the same-code result shows that the class costs nothing per clock.
- **Corrected statement:** with the same code, Windows and macOS run at the same speed per clock on the P cores. The earlier 12 % / 16 % is not a platform gap. The original numbers above are left unedited.

## Zones after EXP3005/EXP3010 (architect rulings 2026-11-27)

### Truncated twin raw: what rests on it
- The fetched `twin-20261127T104855Z/` holds **580 of 601** all8 powermetrics samples. `run.log` ends at `LOAD_START all8`, and `load-all8.csv` has 57 of 60 rows. SUMMARY.txt, pfreq-*, top-after and SHA256SUMS are absent.
- The p4 block is complete: 599 samples, coverage PASS, and `load-p4.csv` has 60 rows.
- **Rests on the truncated file** (all8 only):
  - the all8 last-300 median of 2837 MHz (the full-file SUMMARY printed 2831);
  - the onset at +298 s;
  - the per-minute power/frequency table and the H2 reading;
  - the all8 per-thread rates (1759–1761 MB/s);
  - the all8 coverage FAIL (no LOAD_END).
- **Does not rest on it:**
  - the p4 verdict MACOS_NO_THROTTLE;
  - Rm 2174;
  - the B17 result (b17mac files, complete).
- The full-file all8 figures from SUMMARY.txt (601 samples, last-300 2831 MHz, 14065.0 MB/s) exist only in the bench's EXP3005 copy of SUMMARY.txt.
- The bench now runs `sync` before every macOS stop, and `run-twin.sh` syncs after TWIN_DONE.

### TZ1P01 (built, offline; queued behind the GPU items)
- TZ1P01 is IRQ01 + T1P. One variable against TZ1003: TZCP has no passive objects.
- Kit: `.local/handoff/night-20261126/drv-power-mu-thermal-t1p/`.
  - Image `J313_EFI-mucpcwifismctz1p01.fd` 13f051e3fbb5cb5ffe282f29d75ad34cd354067e0b3410f6461a38bb55126f3d.
  - BEFORE `bef-tz1p01.txt`.
  - Guard `thermal-guard.ps1`.
- Gates G1–G4 PASS (`repro.out`):
  - the base rebuilds 170a91b4 bit for bit;
  - only `DSDTAnsDirectKbd.aml` differs from TZ1003;
  - the t1p DSDT fails the t1 profile with 5 failures, as it must.
- Source 410a1b3c (generator, gate, tests); guard and parity tools 0d68205d.
- T1R passive (TZ1003) is **not promoted**: "not Apple behaviour for this load". Its images stay as reference.

### Critical-only image definition: TZCR01 (prepared; built only on the owner's word)
- **Name:** MUCPCWIFISMCTZCR01, base IRQ01 170a91b4.
- **Profile "c1"** in `config/j313-thermal.json`:
  - all three zones `passive: false` (temperature reporting only);
  - TZCP `crt_c` with its own `crt_why`.
  - Against standing, the one behavioural change is a TZCP `_CRT` on TCMz. The zones and sensors are the reporting surface.
- **Clearance conflict:** the generator requires `_CRT` ≥ observed maximum + 10 K. TCMz's observed maximum is 120.3 (EXP2937), so 130 is refused by 0.3 K and **131 is the rule-compliant value**. If the owner says 130, the clearance rule changes by an explicit ruling, not silently.
- **Code needed when ordered:**
  - `crt_c`/`crt_why` become profile-overridable;
  - the `_CRT > _PSV` check applies only to passive zones;
  - the gate already checks `_CRT` as Integer and absence when unset.
- **What Windows does at `_CRT`** (Microsoft design guide, ACPI object table):
  - "The temperature at which the operating system initiates critical shutdown", with "no user-mode notification".
  - Without `_CRT`, the firmware fail-safe trips and "the power is likely pulled from under the operating system".
  - The design guide also requires "at least one thermal zone that implements a critical shutdown temperature". Standing IRQ01 does not meet this today.
  - **Not documented:** whether the shutdown is orderly, immediate or a bugcheck, and which event is logged. It is measured only by the optional fire test.
  - AppleSmc's sensor already debounces readings at `_CRT`: `apple,sensor-crt-dk` with `apple,sensor-crt-debounce` 3.
- **Test plan:**
  1. Offline: profiles `c1-inert` (`_CRT` 149, unreachable) and `c1` (131). Gate: TZCP `_CRT` Integer, no passive objects on any zone. Negative: the c1 DSDT against t1p fails.
  2. Hardware A, the inert guard (TZCR01-inert, `_CRT` 149):
     - acpi.sys accepts zones with `_CRT` and no `_PSV` (unverified offline);
     - the zones enumerate with no Code 10, typeperf temperatures read, and there is no shutdown through GM FULL ×3 and the CPU blocks;
     - read `MSAcpi_ThermalZoneTemperature.CriticalTripPoint` if the class exists (the doc page was not found, so this is informative only).
     - Recovery: IRQ01.
  3. Hardware B, the real image (TZCR01, `_CRT` 131): the same acceptance, with no shutdown expected (maximum seen 120.3). The critical path itself is not exercised.
  4. Optional, owner present: a fire test with a debug profile, `_CRT` a few K above idle, to observe the shutdown type and the event log. Recovery: power button, then boot IRQ01. Risk: one unclean stop.

### All-core parity: macOS onset temperature → all-core passive law (tools ready; no bench until queued)
- **Logger:** `tools/macos_smclog/smclog.c`.
  - It reads the AppleSMC user client through IOKit (selector 2, 80-byte SMCKeyData; commands 9 key info, 5 read).
  - Keys TCMz, Te3z, TB0T at 1 Hz, written as smc-log.csv-style rows.
  - **No sudo:** tested as uid 502 on the host Mac (M4 Pro; Darwin 27). TCMz and TB0T read; Te3z is absent on the M4 Pro, as expected for an M1 key.
  - Not yet run on the bench's macOS 15.7.8. If reads fail there, the owner's one-line fallback is `sudo ./smclog smc-all8.csv 620 TCMz Te3z TB0T`.
  - `run-twin.sh` now builds smclog and runs it, as the invoking user, beside each block (`smc-p4.csv`, `smc-all8.csv`).
- **Rule:** `tools/macos_smclog/allcore_law.py`, preregistered in its docstring.
  - Onset = start of the slide: first sample below 99 % of the first-60 P median, after which every later 30-sample median stays below.
  - T_on(key) = median over the 10 s before onset.
  - The key must clear the P-only maximum by ≥ 1 K: Windows P-only maxima TCMz 113.2 and Te3z 102.0 (EXP2981/2990/2995/2999), and the macOS p4 block of the same session.
  - Of the qualifying keys, choose the larger margin.
  - Law: `_PSV` = T_on, `_TC1` 0, `_TSP` 1 s, `_TC2` = max(1, round(g)), where g = (P slide % over 120 s / 120) / mean(T − T_on). The machine row's MTL stays as a floor.
  - Outcomes: NO_SLIDE and NO_TEMPERATURE_SEPARATION stop the rule (exit 3).
  - Windows all-core maxima for orientation: TCMz 112.9–117.3, Te3z 102.8–107.5. Te3z separates the loads better, as an eACC-side sensor that P-only load leaves cool.
- **Per-SoC:** the `SOC` table in `allcore_law.py` (t8103). The M4 Pro row comes from `smclog --list T` and its own twin.
