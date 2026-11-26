# PWR10: J313 SMC temperature keys and a read-only key path (GPU thermal step 0)

Written 2026-11-26, offline. Package AppleSmc 0.1.0.16 plus the `smcsensor.exe` tool. Nothing
has run on hardware.

Evidence marks:
- **R**: read in a primary source or measured on this machine;
- **I**: inferred;
- **U**: unknown.

## Sources inspected

- **Asahi Linux**, local tree 77cb8f24 (dts only; the driver sources are not in this checkout):
  - `arch/arm64/boot/dts/apple/t8103-j313.dts:196` includes `hwmon-laptop.dtsi`;
  - `t8103-jxxx.dtsi:240` includes `hwmon-common.dtsi`.
  - `macsmc-hwmon.c` accepts the key types `flt ` and `ioft`. This is from the architect's
    GPU-THERM-5 reading and PWR1 §5.6; not re-read today.
- **m1n1** `proxyclient/m1n1/fw/smc.py`:
  - `get_key_by_index` returns the name inline in the reply value;
  - `get_key_info` reads 6 bytes from the shared buffer;
  - `TYPE_MAP` decodes flt `<f`, ioft `<Q`, and little-endian ints. It has no sp78.
  - `src/smc.c`: the shared-buffer address is the first SMC message after INITIALIZE.
- **Our driver:**
  - EXP2793 telemetry (live, standing): KeyCount 1529; B0AT live-ok/2 (3040 = 30.9 °C);
    B0AP live-ok/4; AC-i and CHWA → result 0x84.
  - 24 reads per 5 s poll, 0 timeouts in 676 commands.
- **Architect notes:**
  - GPU-THERM-3: fast-die sensor mask `gpu-fast-die0-sensor-mask` = 18 (sensors 1 and 4);
    macOS hottest = GPU_MTR_Temp_Sensor4.
  - GPU-THERM-5: the zone spec and the sensor contract.
  - C1-PMP appendix: kext region `AnalogTempSensor` 0x23b2e8000.
- **Windows:** MS Learn thermal design guide, as summarized in GPU-THERM-5 (sensor IOCTL in
  tenths of a Kelvin). That is the next step, not this package.

## 1. Temperature and sensor keys on J313

### The key behind GPU_MTR_Temp_Sensor4: unknown (U)

No source maps it to an SMC key. There is evidence that it is not an SMC key at all:
- macOS's HID sensor names carry the block that owns the sensor (`GPU_MTR`, `PMGR_SOC_Die`,
  `PMU_tdie`) (I).
- The GPU firmware regulates on its own fast-die sensors 1 and 4 (ADT mask 18, R).
- The kext maps a PMGR `AnalogTempSensor` region at 0x23b2e8000 (R).

So the MTR sensors may be on-die thermal sensors read by PMGR and AGX directly, with SMC keys
(if any) as a second consumer (I). The census in section 3 answers the SMC half. The direct-MMIO
half is a separate design item (see the unknowns).

### Keys

| Key | Meaning (source label) | Type | Size | Live (no shared buffer)? | Mark |
|---|---|---|---|---|---|
| TH0x | NAND flash temperature (Asahi hwmon-common) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| TB0T | battery hotspot (hwmon-laptop) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| TCHP | charge regulator temperature (hwmon-laptop) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| TW0P | Wi-Fi/BT module temperature (hwmon-laptop) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| PSTR | total system power (hwmon-common) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| PHPC | heatpipe power (hwmon-laptop) | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| PMVR, PDTR | 3.8 V rail power, AC input power | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| VD0R, ID0R, SBAV | AC V, AC A, battery V | flt, or ioft | 4 / 8 | yes if flt | name R, type I |
| B0AT | battery temperature, 0.1 K | ui16 | 2 | **yes, read today** | R (EXP2793) |
| B0AP | battery power | si32 | 4 | **yes, read today** | R (EXP2793) |
| Tg0x | GPU die (community names, e.g. Tg05/Tg0D) | probably flt | 4 | yes if it exists | **U** |
| Tp0x / Te0x | CPU P / E clusters (community names) | probably flt | 4 | yes if it exists | **U** |
| SoC die | (no name in any source) | – | – | – | **U** |
| skin / palm rest | (Asahi lists none for J313) | – | – | – | **U** |
| #KEY | key count, big-endian | ui32 | 4 | yes | R (1529) |

### Types

- **sp78** (signed 8.8) is the Intel-era temperature type. m1n1's TYPE_MAP has no entry for it,
  so it is not expected on Apple silicon (I). The tool still decodes it, little-endian (I).
- **ioft** (48.16 fixed point, 8 bytes) is only readable with the shared buffer.
- The live type cannot be confirmed without key info. The census records raw bytes, so a
  wrong guess is visible.

## 2. AppleSmc 0.1.0.16: the read-only key path

### What 0.1.0.15 exposes

- The battery only.
- `IOCTL_APPLESMC_TELEMETRY` returns the cached blob (B0AT, B0AP and 25 more battery keys,
  every 5 s).
- There is no named-key read.

### What 0.1.0.16 adds: `IOCTL_APPLESMC_KEY`

`IOCTL_APPLESMC_KEY` (0x802, METHOD_BUFFERED, FILE_READ_ACCESS) on the battery interface has
four operations:
- COUNT: cached `#KEY`, no message;
- BY_INDEX: GET_KEY_BY_INDEX; the name comes back inline, so it works live;
- INFO: GET_KEY_INFO; needs the shared buffer, so in live mode it is refused with no message sent;
- READ: READ_KEY of 1–4 bytes live, 1–32 with a shared buffer.

**WINDOWS CONTRACT**
- The caller is an elevated administrator: `SeTokenIsAdmin` on the caller's token, checked in the
  WDM preprocess in caller context. Otherwise STATUS_ACCESS_DENIED.
- The device value `SmcKeyAccess` = 1. It is a DWORD under Device Parameters, admin-writable,
  and read at every request, so enabling it needs no restart.
  - Absent or 0: STATUS_NOT_SUPPORTED, and no SMC message.
  - The INF does not set it.
- A well-formed request completes STATUS_SUCCESS with a `Refusal` code.
- The IOCTL is never handed to battc.
- It runs under the device lock shared with the battery poll, at PASSIVE.

**SMC CONTRACT**
- Only READ_KEY, GET_KEY_INFO and GET_KEY_BY_INDEX can be built: the client's
  `command_allowed` list. No write exists on any path.
- Reads only of T, P, V, I and B keys, plus `#KEY`. Names and info are open to any key.
- At most **25 SMC commands/s** for the whole key path (token bucket, burst 25). Over the cap the
  request is refused and nothing is sent.
- **One timeout disables the key path until the next device start.** The client faults the session
  only after 3 consecutive timeouts, so the battery session survives.
- SMC error answers on this path (absent keys, size probes) are counted in `KeyErrors`, not in the
  client's `Errors`. So the B0 gate's `Errors 0` line keeps its meaning.

**TRANSLATION**
- Value × 1000, integer only (no FPU in the kernel), in the key's own unit (°C, W, V, A).
- flt goes through `smc_f32_scaled`, truncated toward zero and saturated.
- ioft is u64 48.16; sp78 is s16 / 256.
- ui/si/flag values are multiplied by 1000 with saturation.
- ch8*, hex_ and unknown types are not decoded (raw bytes only).
- Where the type comes from:
  - with a shared buffer: the key info;
  - otherwise: the caller's hint (the tool defaults to flt for T/P/V/I keys of size 4).
  - `TypeSource` says which.
- For the next step (GPU-THERM-5): tenths of a Kelvin = round(milli / 100) + 2732.

**Telemetry v10** adds: KeyAccess, KeyRequests, KeyCommands, KeyRefused, KeyTimeouts,
KeyDisabled, KeyErrors.
- The B0 gate adds two lines: `KeyDisabled 0` and `KeyTimeouts 0`.
- Key traffic alone does not fail the gate. SentSmc includes key commands.

**Start path:** unchanged. PrepareHardware only resets the key-path counters. D0Entry, D0Exit and
ReleaseHardware do not touch the key path (contract test).

## 3. The tool: `smcsensor.exe`

Source: `drivers/power/applesmc/tool/smcsensor.c`. It is user-mode ARM64, opens the APPL0008
battery interface, and uses only `IOCTL_APPLESMC_KEY`.

- **`smcsensor census <out.csv> [rate]`:** every key name; T/P/V/I/B keys are read once (sizes 4,
  then 2, then 1).
  - CSV columns: `index,key,size,raw_hex,type,value,status,shared_buffer`.
  - Default rate 20 commands/s, maximum 25. About 1529 names + ~3 × (sensor keys) reads, so a
    few minutes.
- **`smcsensor log <out.csv> <seconds> SPEC...`:** **fixed 1 Hz**, at most 16 keys, one row per
  key per second.
  - CSV columns: `utc,t_s,key,value,raw_hex,type,status`.
  - 0 seconds = until Ctrl+C. The schedule does not drift (QPC-based).
- **`smcsensor read SPEC...`:** one read per key.
- **SPEC** = `KEY[:size[:type]]`, for example `Tg05`, `TB0T:4:flt`, `B0AT:2:ui16`.

### Safe read rate

- **Asahi:** `macsmc` has no rate limiter, and `macsmc-hwmon` reads a key per sysfs access. A
  sensors daemon samples at about 1 Hz (I).
- **Measured on this machine:** 24 back-to-back battery reads every 5 s, and 52 at start; 0
  timeouts in 676 commands (EXP2793) (R).
- **The cap:** 25/s on the key path. With the 1 Hz logger at 16 keys, the SMC sees about
  4.8 + 16 ≈ 21 commands/s.
- **The SMC's real capacity:** U.

### Host tests

- `common/tests/test_smc.c`:
  - test_key_decode: flt, NaN, size mismatch, ioft, sp78 ±, ui16, si16, flag, ui64 saturation,
    ch8*/hex_ refused;
  - test_key_read_allowlist;
  - test_key_rate: bucket, refill, cap, clock step;
  - test_key_path_live: count cached; name by index; range; info refused without sending; read
    with hint; raw without hint; 0x85 wrong size; 0x84 absent; MBSE refused unsent; 8 bytes
    refused live; rate refusal unsent; one timeout disables and the battery still polls; only
    READ/BY_INDEX on the wire;
  - test_key_path_shmem: key info wins over the hint; 8-byte ioft decoded.
- `tool/smcsensor.c` with `-DSMCSENSOR_HOST_TEST`: spec parser, value formatting, CSV lines.
- `tests/test_applesmc_contract.py` class KeyPathPwr10:
  - no write reachable;
  - IOCTL shape and gates;
  - read classes and rate;
  - start path untouched;
  - tool rates.

## WHAT IS STILL UNKNOWN

1. Whether J313 has SMC keys for the GPU die, CPU clusters, SoC die or skin, and their names.
   The census answers it.
2. The live types of the sensor keys (flt or ioft). The census shows sizes and raw bytes. Key
   info needs the shared buffer: the m1n1 hand-over item (PWR9 §1a).
3. Whether any SMC key tracks GPU_MTR_Temp_Sensor4, or the AGX firmware's temp_c, and with what
   lag. That needs a logged GravityMark run next to the GP1c histogram.
4. Whether the MTR / PMGR on-die sensors (`AnalogTempSensor` 0x23b2e8000) can be read directly by
   MMIO from Windows without the SMC. That would be a new design (owner: Mu + a sensor driver),
   not this package.
5. The SMC's rate capacity beyond the measured burst.
6. Whether `SeTokenIsAdmin` returns TRUE only for an elevated token on this build. Expected
   (the filtered token has Administrators deny-only), not verified on the guest.

## Bench card (not scheduled; one variable: the AppleSmc version)

0. **BEFORE entry.** Standing profile. Package 0.1.0.16 hashes from SHA256SUMS. Recovery:
   `reg delete ...\Device Parameters /v SmcKeyAccess /f` turns the path off at once. Package
   recovery: `pnputil /delete-driver <oem of 0.1.0.16> /uninstall`, then `pnputil /add-driver`
   0.1.0.15 /install, and check the version.
1. **Install.** `pnputil /add-driver AppleSmc.inf /install`, check DriverVer 0.1.0.16, then run the
   B0 gate (`smc_receipt_decode.py --b0-gate --boot-id ... --start-count ... --device-status
   Started`). Expected PASS with KeyRequests 0.
2. **Enable.** Elevated: `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0008\0\Device
   Parameters" /v SmcKeyAccess /t REG_DWORD /d 1 /f`.
3. **Census, cold.** Elevated: `smcsensor census C:\...\smc-census.csv 20`. Pass: it exits 0, the
   key count equals telemetry KeyCount, KeyTimeouts 0, and the B0 gate still passes.
4. **Log.** `smcsensor log C:\...\smc-log.csv 0 <chosen T* keys> PSTR PHPC TB0T`, started next
   to the GravityMark run and stopped with it.
5. **After.** Delete SmcKeyAccess. Check telemetry: KeyTimeouts 0, Errors 0, SentMgmt 0, and
   SentSystem = SyslogAcks + IoreportAcks.

## KEEP / DROP criteria for the bench result (decided before the run)

- **KEEP the key path as standing**, all four required:
  - B0 gate PASS with the path used;
  - KeyTimeouts 0, Errors 0, SentMgmt 0;
  - no heat or performance cost: about 16 reads/s, under 0.1 % of one core by the PASSIVE poll
    estimate; measured as GM PERF within the gate;
  - the census finds at least one die-class key, or the battery and power keys alone are worth
    the step.
- **KEEP the logger as a bench instrument** whatever the census finds. It never ships enabled:
  SmcKeyAccess stays off by default.
- **DROP (roll back to 0.1.0.15)** on any of:
  - a key-path timeout;
  - any battery regression (gate line);
  - SMC traffic visible in the HV log as faults.
- **Portability:** the path holds no machine data, so KEEP costs nothing on M4 Pro.

## Guest RTC 21.7 minutes behind on one boot (plan row C4)

- **SMC and RTC hardware state cannot explain it (R).** Nothing on the guest's clock path reads
  the SMC or the PMU RTC:
  - Mu's `VirtualRealTimeClockLib` returns a fixed base date plus the generic timer since reset
    (`LibGetTime`: `GetPerformanceCounter() / Freq` on top of `BaseTime`);
  - `LibSetTime` is `EFI_UNSUPPORTED`;
  - m1n1 does not pass CLKM / rtc_offset (PWR2 §3: design only, decision R-INIT pending);
  - AppleSmc reads no clock key.
- **So Windows starts every boot from a firmware clock that carries no wall time**, and corrects
  it itself.
  - EXP2794 saw that correction land about 152 s after the AppleSmc start.
- **Labelled hypothesis (I):** the one-boot 21.7 min gap is the off interval before that boot,
  read before Windows' own correction ran (w32time / time seeding). Windows falls back to its
  last saved time when the firmware clock is implausible.
- **Distinguishing check (read-only, any boot):**
  1. compare `Get-Date` against the host at +1, +5 and +15 min after boot;
  2. read the time-service events: `Get-WinEvent -LogName System -ProviderName
     Microsoft-Windows-Time-Service, Microsoft-Windows-Kernel-General` (event 1 = time change,
     with old and new time).
  - If the gap closes at a Kernel-General time change, the hypothesis holds.
- **The fix is the real RTC** (PWR2 §3: m1n1 reads CLKM + rtc_offset before the guest and hands
  them to Mu), not anything in AppleSmc.
  - CLKM is 6 bytes, so it needs the shared buffer, the same m1n1 hand-over item as the key
    info (PWR9 §1a).

## PORTABILITY

- **The key path is SoC-independent.** It holds no machine data:
  - the read classes (T/P/V/I/B) are generic SMC naming;
  - the tool's only default is "4-byte T/P/V/I keys decode as flt" (a class rule, not a key);
  - a contract test forbids sensor key names in driver and tool logic.
- **The key set differs per machine** (Asahi's binding: even on one SoC), so the census is the
  first step on each machine, M4 Pro included.
- **Thermal zone step (next, GPU-THERM-5): the sensor binding is per-machine data in ACPI, not
  code.**
  - SMC0 `_DSD` carries the zone's sensor list: key FourCC, type FourCC, size, role (e.g. `gpu`,
    `soc`, `skin`), and a calibration offset in 0.1 K.
  - The driver serves IOCTL_THERMAL_READ_TEMPERATURE from that list.
  - A new machine adds a `_DSD` table (generated per machine like `tools/generate_smc_contract.py`
    does for _CRS) and no driver code.
- **The type decoder covers all known SMC numeric types** (flt, ioft, sp78, ints), including the
  8-byte ioft that later SoCs use for some sensors. ioft needs the shared buffer, which is the
  same m1n1 item on every SoC.
