# PWR7 — after PWR-W0 (EXP2734): capacity units, the unusable keys, the non-disableable device

Written 2026-11-19, offline. Nothing in this note has run on hardware. Candidate: AppleSmc
**0.1.0.10** (`.local/handoff/night-20261119/drv-power-pkg-PWR-SMC-0.1.0.10/`).

## Sources inspected
- EXP2734 evidence: `.local/experiments/EXP2734-w0/evidence/` (`run.log`, `smc-t0p5m.txt`,
  `smc-after-disable.txt`). The `SmcTelemetry` v3 blob was decoded with the v3 layout of
  `windows/include/applesmc_ioctl.h`.
- Driver: `common/smc_client.c` (`smc_client_probe_battery`), `common/smc_value.c`
  (`smc_type_is_integer`), `common/smc_battery.c` (`smc_battery_derive`).
- Asahi `drivers/power/supply/macsmc-power.c` (local reference tree): key reads by size only
  (`apple_smc_read_u8/u16/u32/flag`, no type or flag check), `fw_ge_27` from
  `apple_smc_get_key_info(BCF0).size`, `ENERGY_* = mAh * nominal_voltage_mv`,
  `nominal_voltage_mv = 3800 * BNCB`, "macOS 15.4+ firmware dropped legacy AC keys (AC-n,
  AC-i)", CHWA vs CHLS detection, BCF0 read "Enable critical shutdown notifications by
  reading status once".
- Microsoft Learn:
  - [MS-BI] BATTERY_INFORMATION <https://learn.microsoft.com/en-us/windows/win32/power/battery-information-str>;
  - [MS-BS] BATTERY_STATUS <https://learn.microsoft.com/en-us/windows/win32/power/battery-status-str>;
  - [MS-BQ] BATTERY_QUERY_INFORMATION <https://learn.microsoft.com/en-us/windows/win32/power/battery-query-information-str>;
  - [MS-RS] BATTERY_REPORTING_SCALE <https://learn.microsoft.com/en-us/windows/desktop/api/WinNT/ns-winnt-battery_reporting_scale>;
  - [MS-PS] IRP_MN_QUERY_PNP_DEVICE_STATE / PNP_DEVICE_STATE
    <https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/irp-mn-query-pnp-device-state>;
  - [MS-WS] WDF_DEVICE_STATE <https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/ns-wdfdevice-_wdf_device_state>;
  - [MS-PU] PnPUtil command syntax <https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax>;
  - [MS-DM] ACPI device management namespace objects
    <https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/device-management-namespace-objects>.
- Bench ledger EXP2428 (keyboard backlight `ACPI\APPL0005\0`), the GPU pool experiments
  (`ACPI\APPL0002\0` disabled successfully), Mu ACPI sources of AGX0 / KBDL / SMC0.

## 1. What EXP2734 actually reported (T0+5 min)

| Field | Value | Meaning |
|---|---|---|
| KeysChecked / Usable / Mismatch | 27 / 17 / 8 | 2 keys answered GET_KEY_INFO with an error (absent); 8 were present but refused by our gate |
| Bcf0Size | 0 | BCF0 refused → B0RM byte order unknown → B0RM refused as well |
| Read (present) | B0AV 12586 mV, B0AC 0, B0AP 0, BUIC 100, B0FC 3551 mAh, B0DC 4382 mAh, B0AT 3018 (0.1 K), B0CT 385 cycles, B0TE/B0TF 0xffff, BITV 9000, BSFC 1, CHIS 1, CHNC 0x400001, CH0R 0, CHLS 0, CHSC 0 | everything needed for real units except BNCB (cell count) and B0RM |
| Not usable | B0RM, BNCB, BBAD, BCF0, CHCE, CHCC, ACSt, AC-i, ACPW, CHWA | 10 keys |
| Derived | capabilities RELATIVE, Designed = Full = Capacity = 100, Rate 0 (full), ChargeState FULL | relative because BNCB was unusable (no nominal voltage) |

Check against the published specification: B0DC 4382 mAh × 3 × 3.8 V = 49.95 Wh, and Apple
quotes 49.9 Wh for this model. B0AV 12586 mV ÷ 3 = 4.195 V per cell at 100 %. Both are
consistent with BNCB = 3, but BNCB was not read, so the driver must not assume it.

## 2. Answer 1 — capacity in real units

**What Windows must be told** [MS-BI], [MS-BS], [MS-RS]:
- Without `BATTERY_CAPACITY_RELATIVE`: DesignedCapacity, FullChargedCapacity, Capacity and
  DefaultAlert1/2 in **mWh**; Rate in **mW**, positive charging, negative discharging,
  `BATTERY_UNKNOWN_RATE` when unavailable; Voltage in mV.
- With it, "capacity and rate information are relative, and not in any specific units". Then
  "All rate information is reported in units per hour" (in [MS-BS]: "arbitrary units per
  hour").
- Granularity is in mWh [MS-RS].
- No page read mentions a percentage-only battery. Relative mode is the documented fallback,
  with Capacity in the same units as FullChargedCapacity.

**Derivation, 0.1.0.10** (`smc_battery_derive`):

| Quantity | Source | EXP2734 values → Windows |
|---|---|---|
| nominal voltage | 3800 mV × BNCB (Asahi) | 11400 mV if BNCB = 3 |
| DesignedCapacity | B0DC mAh × V_nom | 49954 mWh (the firmware's own design key **B0DC = 4382 mAh**, read in EXP2734; 4382 × 3 × 3.8 V) |
| FullChargedCapacity | B0FC mAh × V_nom | 40481 mWh (firmware key **B0FC = 3551 mAh**, EXP2734; drifts with cycles) |
| Capacity | B0RM mAh × V_nom (B0RM byte order from BCF0's **declared size**); **new:** if B0RM is unreadable, BUIC % × FullChargedCapacity | 40481 mWh at 100 % |
| Rate | B0AP mW, sign from the charge state; 0 when full or not charging | 0 |
| Alerts | 4 % / 7 % of full | 1619 / 2833 mWh |
| Granularity | ⌈V_nom / 1000⌉ mWh (1 mAh step) | 12 mWh |

- **Relative mode** (only when BNCB, B0FC or B0DC is unusable): Capacity = BUIC %. **New:**
  Rate = |B0AC| mA × 100 / B0FC mAh in %/hour, signed from the charge state, instead of
  `BATTERY_UNKNOWN_RATE`. That is the documented "units per hour" of the same units, so
  Windows' time estimate is valid.
- `BatteryEstimatedTime` with an explicit rate now works in both modes.

**What was wrong (read defect, not hardware):**
1. The key gate was stricter than Asahi in two ways. It refused keys declared signed (`si*`)
   when our table reads them as unsigned. It also refused any key with the FUNCTION flag.
   Asahi reads all these keys by size alone.
2. The B0RM byte order depended on BCF0 being *readable*. Asahi needs only BCF0's declared
   size.
3. Absolute mode required B0RM, although BUIC × FullChargedCapacity is an exact, unit-correct
   remaining capacity at 1 % granularity.

**RED → GREEN** (`common/tests/test_smc.c`):
- `test_w0_key_gate` and `test_capacity_units`: 26 checks failed before the fix and pass
  after.
- The EXP2734 values are a regression case of `test_capacity_units`.
- Three older expectations encoded the old policy and were changed:
  - si16 for an unsigned key is now accepted;
  - unknown B0RM layout now gives absolute mode from BUIC;
  - the relative-mode rate is now %/h.

Safety kept: a signed-declared unsigned key that reads negative is not stored (counted in
`KeysNegative`). Writes stay refused by the write policy whatever the key flags say.

## 3. Answer 2 — the "three missing keys" are ten, and which are a hardware fact

- **Where 20 came from.** The W0 sheet's "KeysUsable ≥ 20" was my estimate, not a measured
  reference. The measured state is 17 usable, 10 not usable.
- **Absent (2), a firmware fact.** GET_KEY_INFO returned an error for two of the ten. The
  telemetry v3 does not say which. The likely pair is **AC-i** and **CHWA**:
  - Asahi: "macOS 15.4+ firmware dropped legacy AC keys (AC-n, AC-i)";
  - Asahi reads CHLS only when CHWA fails, and CHLS is present here.

  This is a HYPOTHESIS until v4.
- **Present but refused (8), a read defect in our driver.** Which reason applies to which key
  is not in v3. The candidates are:
  - a signed declared type (BNCB, B0RM, ACSt, ACPW are integers Asahi reads unsigned);
  - the FUNCTION flag (BCF0: Asahi says its read *enables* critical notifications, which is
    function-key behaviour);
  - a missing READ flag.

  The first two are fixed in 0.1.0.10. The third would still be refused, and v4 would show
  it.
- **Telemetry v4 settles it on the next wake.** `KeyInfo[27]` records, per key:
  - the declared type FourCC;
  - size;
  - flags;
  - the verdict: 1 absent, 2 not readable, 3 size, 4 type, 5 usable, 6/7 live.

  Also new: `BatteryDeclSigned` and `KeysNegative`.

## 4. Answer 3 — "Cannot disable critical system device"

**Evidence:**
- `pnputil /disable-device` refused AppleSmc (`ACPI\APPL0008\0`, class Battery, EXP2734) and
  the keyboard backlight (`ACPI\APPL0005\0`, HIDClass, EXP2428).
- It **disabled** the GPU (`ACPI\APPL0002\0`, CM_PROB_DISABLED, the pool-reserve
  experiments).
- AGX0's ACPI node has the same object set as SMC0 (`_HID _UID _STA _CRS _DSD`, plus `_CCA`).
  None of the three has `_DIS`/`_SRS`/`_PRS`.
- AppleSmc never calls `WdfDeviceSetDeviceState`. Its INF has no filter and no special flags.

**Conclusion (probable cause, a HYPOTHESIS for the mechanism):**
- The ACPI node is not the cause: the identical GPU node disables.
- The INF and the driver are not the cause: no NotDisableable anywhere.
- The documented candidate is PnPUtil's own "critical system functionality" check [MS-PU].
  `/disable-device` and `/remove-device` both take `/force` on Windows 11 22H2+ ("disable even
  if device provides critical system functionality"). The two refused devices are the system
  battery and a keyboard-class device. The accepted one is a display adapter.
- [MS-DM] does not say that a device without `_DIS` cannot be disabled.
- Falsifier: `pnputil /disable-device "ACPI\APPL0008\0" /force` succeeding with
  `CM_PROB_DISABLED` shows that PnP itself has no NOT_DISABLEABLE state set. A refusal *with*
  `/force` would point at a PnP device-state flag [MS-PS], and then at the battery class.

**Supported route for development, production package unchanged:**
- Use `pnputil /disable-device "ACPI\APPL0008\0" /force` (documented) for the quiesce test. The
  guest is 26100 (24H2), at or above 22H2.
- Or use `pnputil /remove-device "ACPI\APPL0008\0"` followed by `pnputil /scan-devices`. This
  is proven on the bench for APPL0005 in EXP2428 and runs the same `ReleaseHardware` →
  quiesce path.
- Not proposed:
  - Adding `WdfDeviceSetDeviceState(NotDisableable = WdfFalse)`. [MS-WS] documents only that
    `WdfUseDefault` inherits a lower driver's value, not that `WdfFalse` overrides it. The
    driver sets nothing today, so the call would change nothing provable.
  - A production INF change. The INF is not the cause.

**Consequence for W0.** The W0 T0+15 step (`/disable-device` without `/force`) did not run the
quiesce. Quiesce on hardware (`RtkPhase 7`) is therefore **still unproven**. It belongs in the
next wake run as `/disable-device /force`, or `/remove-device` + `/scan-devices`.

**Correction (EXP2788, 2026-11-19).** The recommendation above was wrong for this machine.
`pnputil /disable-device … /force` was accepted as a *pending* disable. `/enable-device` was
refused ("not supported on this OS product"), and the next boot came up Disabled (problem 22).
The development route is `pnputil /restart-device "ACPI\APPL0008\0"` only. It runs
ReleaseHardware and a fresh start. Never disable or enable APPL0008.

## 5. What a re-wake with 0.1.0.10 would show (not prepared to run: needs the owner's yes per wake)

Receipts:
- `RtkitWakeReceipt` Version 4. `KeyInfo[]` lists exactly the two absent keys and the reason
  for each refused key.
- If BNCB becomes usable: capabilities without RELATIVE, Designed 49954, Full 40481 (± the
  live B0FC), `Win32_Battery` DesignCapacity/FullChargeCapacity in mWh (the WMI static block
  shows 49954).
- If BNCB stays unusable: RELATIVE, with a %/h rate when discharging.
- Quiesce via `/disable-device /force` → `RtkPhase 7`, `RtkFault 0`.

## PORTABILITY

The gate, the derivation and the v4 key report are SoC-independent; they depend only on the
SMC key protocol. Newer SMC firmware drops or retypes keys: AC-i is gone on macOS 15.4+, and
CHWA is replaced by CHLS. v4's per-key report is the first thing to read on a new machine.
Nominal voltage comes from BNCB on every model, never from a per-model constant. The disable
procedure (`/force` or remove + scan) is Windows-generic.
