# PWR3 — battery: Windows battery class contract ↔ SMC keys (translation table)

Status: design + host-tested translation (2026-11-17). No hardware run. The values in the
table are what AppleSmc reports; sizes/types of the SMC keys are still to be confirmed by
PWR-R1 (census) and the values by PWR-R2/R3 (RUNSHEETS.md).

## Sources inspected

- Windows: WDK 10.0.26100 `poclass.h` (query/set levels, `BATTERY_INFORMATION`,
  `BATTERY_STATUS`, capability and power-state bits, unknown sentinels, sys-button bits),
  `batclass.h` (`BATTERY_MINIPORT_INFO_V1_1`, class versions, `BatteryClassIoctl`,
  `BatteryClassStatusNotify`, WMI structures). Header copies were read from the builder's WDK.
- Asahi Linux `drivers/power/supply/macsmc-power.c` (GPL-2.0-only OR MIT; MIT option used
  with attribution): key set, status order, `CHIS` "fundamental" for AC, `B0AV` fundamental
  for the battery, BCF0 read at probe "to enable critical shutdown notifications",
  "macOS 15.4+ firmware dropped legacy AC keys (AC-n, AC-i)".
- This tree: `drivers/power/applesmc/common/smc_battery.[ch]`, `windows/src/battery.c`,
  PWR1_DESIGN.md §1.3/§3.

Microsoft Learn pages read on 2026-11-17 (round 2; quoted facts are marked [ML-n]):
- [ML-1] https://learn.microsoft.com/en-us/windows/win32/power/battery-information-str
- [ML-2] https://learn.microsoft.com/en-us/windows/win32/power/battery-status-str
- [ML-3] https://learn.microsoft.com/en-us/windows/win32/power/battery-query-information-str
  and .../ioctl-battery-query-information
- [ML-4] https://learn.microsoft.com/en-us/windows-hardware/drivers/battery/dispatchsystemcontrol-routine-of-a-battery-miniclass-driver
- [ML-5] https://learn.microsoft.com/en-us/windows/win32/api/batclass/nf-batclass-batteryclasssystemcontrol
  and .../nf-batclass-batteryclassquerywmidatablock
- [ML-6] https://learn.microsoft.com/en-us/windows/desktop/api/WinNT/ns-winnt-battery_reporting_scale
- [ML-7] https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-system_power_status
- [ML-8] https://learn.microsoft.com/en-us/windows-hardware/drivers/battery/overview-of-system-battery-management

Still unreadable: the `simbatt` sample (every GitHub path returned 404) and the batclass DDI
pages under `windows-hardware/drivers/ddi/batclass/` (404). The win32 copies [ML-5] were used
instead.

## 1. CmBatt vs own miniport — decision: own battc miniport inside AppleSmc

| | CmBatt (Microsoft ACPI control-method battery) | Own miniport (AppleSmc + battc) |
|---|---|---|
| Binding | `PNP0C0A` battery + `ACPI0003` AC adapter in the DSDT | `ACPI\APPL0008` (SMC0), Class=Battery |
| Data path | AML `_BIX`/`_BST`/`_PSR`/`_STA` evaluated by ACPI.sys | C code reads SMC keys over the ASC mailbox |
| What the AML would have to do | the whole SMC mailbox protocol in AML: FourCC request, poll A2I FULL / I2A EMPTY, message-id match, time-out, little-endian decode — in a `SystemMemory` OperationRegion over the mailbox | nothing |
| Events | `Notify(BAT0, 0x80)` from AML needs an AML event source (GED + interrupt) whose `_EVT` would itself read the mailbox | SMC NOTIFICATION → `BatteryClassStatusNotify` (stage B2/B3) |
| Mailbox ownership | AML and any SMC driver (buttons, thermal) would both drive one mailbox → interleaved ids, a reply consumed by the wrong master | one owner (AppleSmc) — the RUNSHEETS message inventory stays exact |
| Testability | AML only on hardware | the whole translation is host-tested (`common/tests`) |

Rejected: CmBatt. The SMC is a message-based coprocessor, not a register file that AML can
read. Two masters on one mailbox is a correctness defect, not a style choice. The battc
miniport interface is the documented alternative for a non-ACPI battery. It is the same
interface CmBatt implements internally.

No `ACPI0003` AC-adapter device is exposed. The AC state reaches Windows as
`BATTERY_POWER_ON_LINE` in `BATTERY_STATUS.PowerState` (CHIS). [ML-2] defines that bit as
"the system has access to AC power", and the composite battery "tracks the status of all
batteries" [ML-8]. Whether `SYSTEM_POWER_STATUS.ACLineStatus` (0 offline / 1 online /
255 unknown, [ML-7]) is derived from it without an AC device is **still a HYPOTHESIS**: no
page read says so. PWR-R2b checks `PowerLineStatus` against CHIS, and PWR-R3 checks the flip
on unplug.

## 2. Miniport registration and callbacks

| battc contract | AppleSmc |
|---|---|
| `BATTERY_MINIPORT_INFO_V1_1`, `MajorVersion=BATTERY_CLASS_MAJOR_VERSION`, `MinorVersion=BATTERY_CLASS_MINOR_VERSION_1` | yes; registered in `EvtDeviceSelfManagedIoInit` (after the first D0Entry); the battery tag stays invalid until the first good poll |
| IOCTLs pass through `BatteryClassIoctl` | WDM preprocess callback for `IRP_MJ_DEVICE_CONTROL` (battc owns the IRP; KMDF never sees it) |
| `QueryTag` | stable tag across D0 cycles; `BATTERY_TAG_INVALID` while no `B0AV` (Asahi: no B0AV = no battery) |
| `QueryStatus` | fresh poll, then `BATTERY_STATUS` from the derived view (table §3.2) |
| `QueryInformation` | 9 levels, table §3.3 |
| `SetStatusNotify` / `DisableStatusNotify` | thresholds recorded; v1 has no SMC event source, so the 5 s poll calls `BatteryClassStatusNotify` on any change (`smc_battery_status_changed`) |
| `SetInformation` | every level refused with `STATUS_INVALID_DEVICE_REQUEST`; no `BATTERY_SET_*_SUPPORTED` capability bit is advertised. `BatteryCharge`/`BatteryDischarge`/`BatteryChargingSource`/`BatteryChargerId`/`BatteryChargerStatus` would be SMC writes (W3 class) and `BatteryCriticalBias` has no SMC meaning |
| WMI (`BatteryClassSystemControl`) | **required**: miniclass drivers "must support Windows Management Instrumentation (WMI)" [ML-4]; they "must call this routine instead of WmiSystemControl", and the QueryWmiDataBlock callback "must call the BatteryClassQueryWmiDataBlock routine" [ML-5]. 0.1.0.3 lacked it (a contract defect). **0.1.0.4**: `IRP_MJ_SYSTEM_CONTROL` WDM preprocess → `BatteryClassSystemControl` with `WMILIB_CONTEXT` {QueryWmiRegInfo: PDO instance + driver registry path; QueryWmiDataBlock → `BatteryClassQueryWmiDataBlock`; on `STATUS_WMI_GUID_NOT_FOUND`, `WmiCompleteRequest`}. Dispositions: `IrpProcessed` → return, `IrpNotCompleted` → `IoCompleteRequest`, `IrpForward`/`IrpNotWmi` → pass down. `IoWMIRegistrationControl` REGISTER after `BatteryClassInitializeDevice`, DEREGISTER before `BatteryClassUnload`. Pattern from the docs; not compared with simbatt (unreadable) |

## 3. Translation table

Units on the Windows side are from `poclass.h`: capacities in mWh, or % in relative mode;
Rate in mW, signed; Voltage in mV; temperature in 0.1 K; time in seconds. All conversions
are in `common/smc_battery.c`. Every row has a host test in `common/tests/test_smc.c`
(`test_battery`, `test_translation`, `test_client_battery`, `test_live_attach`).

### 3.1 Inputs (SMC keys read; nothing is written)

| Key | Expected size/type | Meaning (Asahi) | Live mode (≤ 4 B, no INITIALIZE) |
|---|---|---|---|
| B0AV | 2, ui16 | battery voltage, mV | yes |
| B0AC | 2, si16 | battery current, mA (sign: SMC convention, not used) | yes |
| B0AP | 4, si32 | battery power, mW (sign not used) | yes |
| BUIC | 1, ui8 | state of charge shown to the user, % | yes |
| B0RM | 2, ui16 | remaining capacity, mAh; byte order chosen by BCF0's size | yes |
| B0FC / B0DC | 2, ui16 | full-charge / design capacity, mAh | yes |
| B0AT | 2, ui16 | temperature, 0.1 K | yes |
| B0CT | 2, ui16 | cycle count | yes |
| B0TE / B0TF | 2, ui16 | minutes to empty / to full (0xffff = n/a) | yes |
| BNCB | 1, ui8 | cells in series | yes |
| BITV | 2, ui16 | design minimum voltage (reported only) | yes |
| BBAD | 1, flag | battery bad | yes |
| BSFC | 1, flag | system full charge | yes |
| BCF0 | 1 (fw ≥ 27) or 4 | critical flag; its size selects the B0RM layout | yes |
| CHCE / CHCC | 1, flag | charger present / charger connected and allowed | yes |
| CHIS | 4, ui32 | input present (AC online), "fundamental" | yes |
| CHNC | 8, hex | not-charging reasons (bit 0 full, bit 23 BMS busy) | **no** (8 B → shared buffer) |
| CH0R | 4, hex | input inhibit flags (low 16 bits, bit 8 BMS busy) | yes |
| ACSt | 4, hex | AC status (boot flags) — reported in telemetry only | yes |
| AC-i | 2, ui16 | input current limit, mA (absent on macOS 15.4+ firmware) | yes |
| ACPW | 4, ui32 | input power limit, mW — telemetry only | yes |
| CHWA / CHLS | 1 / 2 | charge-limit state (read only, never written) | yes |
| CHSC | 1, flag | "system charging" — Asahi's fallback when CHNC is absent | yes |

Every key is admitted only when its observed size matches the table (`smc_battery_store`).
When `KEY_INFO` is available (woken session), the type is checked too (`smc_type_is_integer`).
A mismatch makes the key absent, never reinterpreted.

### 3.2 `BATTERY_STATUS`

| Field | Rule | Unknown | Tests (case names in `xlat_cases`) |
|---|---|---|---|
| `PowerState & POWER_ON_LINE` | `CHIS ≠ 0`; if CHIS absent, `CHCE ≠ 0` | neither key → bit clear and the state UNKNOWN | "online from CHCE when CHIS absent", "no CHIS/CHCE: unknown" |
| `& DISCHARGING` | state = DISCHARGING, in the Asahi order: CH0R low flags except BMS-busy → CHCE=0 → (no CHCE and no AC) → CHCC=0 → AC-i < 100 | — | "battery", "ac input inhibited (CH0R)", "ac charging disabled (CHCE=0)", "ac charger not connected (CHCC=0)", "ac weak input (AC-i<100)" |
| `& CHARGING` | state = CHARGING: CHNC = 0, or CHNC = BMS-busy only and not at the charge limit; without CHNC (live mode) CHSC ≠ 0 | — | "ac charging", "ac BMS busy", "ac CH0R BMS busy only", "ac CH0R high bits ignored", "ac input AC-i=100" |
| neither bit | FULL (BSFC or CHNC bit 0) or NOT_CHARGING (other CHNC flags, CHSC = 0) | — | "ac full (BSFC)", "ac full (CHNC bit0)", "ac inhibited (CHNC)" |
| `& CRITICAL` | `BCF0 ≠ 0` only (independent of the other bits). A sag below BITV is **not** critical | — | "critical while discharging", "critical while charging"; `test_battery` BITV case |
| `Capacity` | absolute: `B0RM[mAh] × 3800 × BNCB / 1000` mWh; relative: BUIC % | `BATTERY_UNKNOWN_CAPACITY` (BUIC > 100 in relative mode) | energy loop over 1–4 cells; relative block |
| `Voltage` | `B0AV` mV, 16 bit | absent → `BATTERY_UNKNOWN_VOLTAGE` | voltage block |
| `Rate` | magnitude `|B0AP|` mW, else `|B0AC| × B0AV / 1000`; sign from the state (DISCHARGING −, CHARGING +); FULL / NOT_CHARGING → 0; magnitude clamped to 0x7fffffff | `BATTERY_UNKNOWN_RATE` when no source, state UNKNOWN, **or relative mode while (dis)charging** | "rate from B0AC*B0AV", "no rate source", "relative mode discharging: rate unknown", "relative mode full: rate 0", clamp case |

Invariants asserted for every case: `SYSTEM_BATTERY` is always set; CHARGING and
DISCHARGING are never both set; no bit outside 0xf.

Correction (RED → GREEN, packaged in 0.1.0.4): in relative mode the driver reported `Rate`
in mW against a `Capacity` in %. [ML-2]: Rate is in mW "unless BATTERY_CAPACITY_RELATIVE is
set", in which case it is in "arbitrary units per hour", the same units as Capacity. Without
the absolute capacity the SMC's mW cannot be converted into %/h, so the rate is
`BATTERY_UNKNOWN_RATE`, the documented "unavailable" value [ML-2]. The new test fails on the
0.1.0.3 core and passes now. This affects only the fallback mode (BNCB, B0FC, B0DC or B0RM
missing, or the BCF0 layout unknown). Sign convention confirmed: "A nonzero, positive rate
indicates charging" [ML-2].

### 3.3 `QueryInformation` levels (poclass.h order)

| Level | Value | Source / conversion | Unknown / refusal |
|---|---|---|---|
| `BatteryInformation` | `Capabilities` = `SYSTEM_BATTERY` (+ `CAPACITY_RELATIVE` without BNCB, B0FC, B0DC, B0RM or a known BCF0 layout); `Technology` = 1 (rechargeable); `Chemistry` = "LION"; `DesignedCapacity` = B0DC→mWh; `FullChargedCapacity` = B0FC→mWh; `DefaultAlert1` = 4 % of full; `DefaultAlert2` = 7 % of full (0.1.0.4; was 7/4); `CriticalBias` = 0; `CycleCount` = B0CT (16 bit) | relative: 100 / 100 / 4 / 7 | — |
| `BatteryGranularityInformation` | one `BATTERY_REPORTING_SCALE`: `Granularity` = mWh per 1 mAh of B0RM, rounded up (`⌈3800 × BNCB / 1000⌉`, J313: 12 mWh); `Capacity` = DesignedCapacity. [ML-6]: an array of up to four scales, granularity "in milliwatt-hours (mWh)", each valid up to its `Capacity`; one entry covering the whole range is valid | relative: granularity 1 (%) | — |
| `BatteryTemperature` | B0AT, already 0.1 K | B0AT absent or 0 → `STATUS_INVALID_DEVICE_REQUEST` | — |
| `BatteryEstimatedTime` | [ML-3]: AtRate "must be a negative value to represent a battery discharge rate" (mW); UNKNOWN_TIME when not discharging and AtRate is 0. `AtRate = 0`: B0TE × 60 s while discharging. `AtRate < 0`: Capacity × 3600 / −AtRate, absolute mode only, clamped below UNKNOWN_TIME (`smc_battery_time_at`) | `BATTERY_UNKNOWN_TIME`: charging/full, B0TE 0 or 0xffff, AtRate > 0, AtRate = `BATTERY_UNKNOWN_RATE`, relative mode, unknown capacity | — |
| `BatteryDeviceName` | `BMDN` (ch8*, printable ASCII → UTF-16) | "Apple Internal Battery" | needs a read > 4 B: woken session only (R-INIT) |
| `BatteryManufactureDate` | `BMDT` "YYMMDD", YY = years since 1992 (`smc_battery_parse_date`) | refused | > 4 B: R-INIT |
| `BatteryManufactureName` | constant "Apple" | — | — |
| `BatteryUniqueID`, `BatterySerialNumber` | `BMSN` | refused | > 4 B: R-INIT |

Alert order, resolved by [ML-1] (correction in 0.1.0.4, RED → GREEN). The field definitions
say Alert1 is the "low battery alert" and Alert2 the "warning battery alert"; the usage text
on the same page says Alert1 is the critical alarm default and Alert2 the low alarm default.
The page is inconsistent, but under both readings Alert2 is the higher threshold. 0.1.0.3
had 7 %/4 %; 0.1.0.4 reports 4 %/7 % and a test asserts Alert2 ≥ Alert1.
`BATTERY_SEALED` is not advertised: [ML-1] does not list it among the documented
Capabilities (only SYSTEM_BATTERY, CAPACITY_RELATIVE, IS_SHORT_TERM and the SET_* bits).

### 3.4 Notify triggers (`smc_battery_status_changed`)

`BatteryClassStatusNotify` is called on a change in: PowerState, BUIC %, charge state,
FullChargedCapacity or Capabilities, and on a capacity move of at least 1 % of full.
Voltage or rate alone does not trigger it; Windows re-reads both on every `QueryStatus`.

### 3.5 Constants pinned against the WDK

The core mirrors the poclass values so that it builds and tests without the WDK.
`windows/src/battery.c` pins every mirror with `C_ASSERT`: the four PowerState bits, two
capability bits, four unknown sentinels and seven sys-button bits. A drift fails the driver
build. Compile-checked on the builder (WDK 10.0.26100, /W4 /WX, 0 warnings).

## 4. What is still unknown (hardware or documentation decides)

- Real key sizes and types (R1), the B0AP/B0AC sign convention (R2; it is not used for the
  sign), and whether CHIS or CHCE both exist on J313 firmware.
- Whether Windows derives AC/DC without an `ACPI0003` device (R2b `PowerLineStatus`, R3 unplug).
- Whether the WMI wiring is complete without comparing it with simbatt (R2b: the `root\wmi`
  BatteryStatus/BatteryStaticData classes must be populated).

## PORTABILITY

- The key set is a table (`smc_bkey_table`). Every key is optional except B0AV (the battery
  exists) and CHIS or CHCE (AC). A machine with a different key set, for example a desktop
  with no battery keys, yields "no battery" (tag invalid), not a wrong value.
- Cell count (BNCB), capacity layout (BCF0 size) and nominal cell voltage are runtime facts
  or named constants, never per-model literals. M2–M5 laptops use the same macsmc-power
  key set in Asahi; firmware-layout differences are selected by key size, as BCF0 is today.
- Desktops (Mac mini/Studio): SMC0 is still exposed for buttons and thermal; the battery
  path finds no B0AV and registers no battery.
- Nothing in the translation is specific to the J313 mailbox address: addresses come from
  `_CRS`, the endpoint from `_DSD`.
