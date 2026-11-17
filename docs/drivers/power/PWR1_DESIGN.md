# PWR1 — platform power management for Windows on J313 (design)

Status: design + offline implementation (2026-11-17 night). No hardware run. Nothing in
this line writes an SMC key, changes charging behaviour, or touches NVRAM / PMU NVMEM.

Scope: battery and charging, AC adapter, power button and lid, sleep and wake, shutdown /
restart / power-on, RTC and wake alarms, thermal sensors and fans, CPU idle.

## Sources inspected

| Layer | Source | What it established |
|---|---|---|
| Live state | none tonight (bench owned by the Wi-Fi line) | every machine value below is SOURCE, not LIVE; run sheet PWR-R1 records the live ADT `/arm-io/smc` node and the SMC key census first |
| Asahi DT | `.local/reference/asahi-linux-asahi` @ 77cb8f24 (GPL-2.0+ OR MIT dts): `t8103.dtsi:1231-1275` (smc, smc_mbox), `:1137-1190` (nub_spmi PMU NVMEM cells), `t8103-j313.dts:196`, `hwmon-common.dtsi`, `hwmon-laptop.dtsi`, `t8103-jxxx.dtsi:219` | SMC ASC `0x23e400000+0x4000`, mailbox `0x23e408000+0x4000`, SRAM `0x23fe00000+0x100000`; mailbox IRQs AIC 400..403 (send-empty, send-not-empty, recv-empty, recv-not-empty), level high; children gpio/hwmon/reboot/rtc; PMU NVMEM `boot_stage 0x9f01`, `shutdown_flag 0x9f0f bit 3`, `rtc_offset 0xd100 (6 bytes)`; J313 sensors PSTR, PDTR, PMVR, TH0x, VD0R, ID0R, PHPC, TB0T, TCHP, TW0P, SBAV; Wi-Fi `pwren` = SMC GPIO 13 |
| Asahi drivers (GPL-2.0-only OR MIT; usable with attribution) | `drivers/mfd/macsmc.c`, `include/linux/mfd/macsmc.h`, `drivers/power/supply/macsmc-power.c`, `drivers/input/misc/macsmc-input.c`, `drivers/power/reset/macsmc-reboot.c`, `drivers/rtc/rtc-macsmc.c`, `drivers/hwmon/macsmc-hwmon.c`, `drivers/cpuidle/cpuidle-apple.c`, `drivers/soc/apple/rtkit.c` + `rtkit-internal.h` | SMC = RTKit endpoint 0x20; message layout (§2); battery/AC key set and status derivation; event ids (button 0x7201xxxx, lid 0x7203xxxx, power 0x7101..., 0x7106..., 0x7113..., critical 0x71020000); power-off = `MBSE=off1` + PMU `shutdown_flag`; restart = `MBSE=phra`; RTC = `CLKM` 48-bit/2^15 s + PMU `rtc_offset`; deep idle = SYS_IMP_APL_CYC_OVRD bits 24/25 + WFI |
| m1n1 | `m1n1_windows` HEAD c6d10e04 and bench `54c329a4` (`src/smc.c/.h`, `dcp.c:767-786`, `hv_psci.c` reset/off/suspend tables, `hv_irq_routes.c/.h`, `hv_autonomous_runtime.c:181-200`, `wdt.c`, `utils.c`), proxyclient `m1n1/fw/smc.py`, `experiments/smc.py` (MIT) | m1n1 on J313 never touches the SMC (only desktops' DCP HDMI rail); `/arm-io` ranges are passed through to the guest wholesale (so SMC mailbox + SRAM are already guest-visible); unrouted AIC IRQ n arrives as vINTID n, a level route needs `hv_irq_route_register`; PSCI `SYSTEM_OFF` and `SYSTEM_RESET` both end in `reboot()` = watchdog reset; `SYSTEM_SUSPEND` is not advertised; `CPU_SUSPEND` supports standby states only (power-down states commented out) |
| Mu + ACPI | `.local/mu-wt-smbios` (feature/j313-gpu-ans-cppc bafd29b4): `Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl`, `Platform/MacBookAirFamilyPkg/AcpiTables/FADT.aslc`, `Silicon/Apple/AppleSiliconPkg/Library/VirtualRealTimeClockLib` | FADT: HW_REDUCED, LOW_POWER_S0_IDLE_CAPABLE, PWR_BUTTON flag (= control-method button), PSCI; no `_S3/_S4/_S5` objects needed in HW-reduced; `_LPI` packages exist (WFI, CorePwrDn, ClusterRetention) but every `_LPI` method is commented out; no SMC, battery, AC, lid, power-button, thermal-zone device; RTC is virtual (generic-timer uptime, SetTime/SetWakeupTime UNSUPPORTED) |
| Windows | WDK 10.0.26100 `shared/batclass.h`, `shared/poclass.h` (builder) | battery class miniport (`BatteryClassInitializeDevice`, `BATTERY_MINIPORT_INFO_V1_2`, `BatteryClassStatusNotify`), units (mWh, mW, mV, 1/10 K), `BATTERY_POWER_ON_LINE/DISCHARGING/CHARGING/CRITICAL`, `BatteryChargerStatus`; system-button interface `GUID_DEVICE_SYS_BUTTON` / `GUID_DEVICE_LID` with `IOCTL_GET_SYS_BUTTON_CAPS/EVENT`, `SYS_BUTTON_POWER/LID/WAKE`, `SYS_BUTTON_LID_OPEN/CLOSED/CHANGED` |
| Other lines | `IPA-GSIV-REGISTRY.md`, shared `acpi-hid-registry.md` (APPL0008 claimed here), `night-20261117/drv-kbd-backlight.md` (lid / S0ix notes), Wi-Fi `docs/drivers/wifi-bt/DESIGN.md` (m1n1 may drive SMC GPIO 13 `pwren`), AppleAns ANS-DIRECT (`investigation/ANS_DIRECT_PLAN.md`) as the pass-through template | |

Microsoft Learn pages (battery miniport, Modern Standby button/lid requirements, thermal
zones and `_TSN` sensors, ACPI000E) were not fetched: listed under DOWNLOADS WANTED. Where a
statement below depends on them it is labelled HYPOTHESIS.

## 1. Observed contracts

### 1.1 SMC transport (Asahi `macsmc.c`, m1n1 `smc.c`, proxyclient `smc.py` agree)

- RTKit coprocessor on ASC `/arm-io/smc`; application endpoint **0x20**.
- AP→SMC message (64 bit): `[7:0]` command, `[15:12]` id (4-bit rolling), `[23:16]` size,
  `[31:24]` write size (RW only), `[63:32]` argument (key FourCC big-endian as integer, or index).
- Commands: READ_KEY 0x10, WRITE_KEY 0x11, GET_KEY_BY_INDEX 0x12, GET_KEY_INFO 0x13,
  INITIALIZE 0x17, NOTIFICATION 0x18 (SMC→AP), RW_KEY 0x20.
- Reply: `[7:0]` result (0 = OK), `[15:12]` id, `[31:16]` size, `[63:32]` value. Reads of
  ≤ 4 bytes return the data in `[63:32]` (little-endian bytes); larger reads land in the shared
  buffer. GET_KEY_INFO puts 6 bytes in the buffer: size, type FourCC, flags (0x80 R, 0x40 W,
  0x10 FUNCTION). GET_KEY_BY_INDEX returns the key byte-swapped in `[63:32]`.
- The first message after INITIALIZE is the shared-buffer address (an SRAM PA inside
  `0x23fe00000+0x100000`); Asahi rejects one outside SRAM. Size not reported (Asahi assumes 4 KiB).
- Notifications: result field == 0x18, event id in `[63:32]`. They flow only after `NTAP=1`
  (a key WRITE). Asahi enables NTAP at probe and disables it at remove/shutdown.
- Timeouts: Asahi 500 ms per command.

### 1.2 RTKit management (endpoint 0)

Wake from the AP side: `SET_IOP_PWR_STATE(INIT=0x220)` → IOP `HELLO(min,max)` → AP
`HELLO_REPLY(v,v)` with v in 11..12 → IOP `EPMAP` bitmaps (AP replies per chunk) →
IOP `IOP_PWR_ACK` → AP `SET_AP_PWR_STATE(ON=0x20)` → ACK → `STARTEP(0x20)` →
SMC `INITIALIZE`. Teardown: `SET_AP_PWR_STATE(QUIESCED=0x10)` then
`SET_IOP_PWR_STATE(QUIESCED)`. A crashlog buffer request after boot = SMC crashed; Asahi
then expects a reboot of the machine within seconds (firmware-owned).

### 1.3 Battery / AC key set (Asahi `macsmc-power.c`; sizes/types to be confirmed by PWR-R1)

| Quantity | Key | Raw | Windows (batclass) |
|---|---|---|---|
| State of charge % | BUIC | u8 | used for relative fallback and checks |
| Remaining charge | B0RM | u16 mAh (big-endian on fw < 27, LE on ≥ 27; selected by BCF0 key size 4 vs 1) | `Capacity` mWh = mAh × V_nom |
| Full charge cap | B0FC | u16 mAh | `FullChargedCapacity` mWh |
| Design capacity | B0DC | u16 mAh | `DesignedCapacity` mWh |
| Voltage | B0AV | u16 mV | `Voltage` mV |
| Current | B0AC | s16 mA | (rate fallback) |
| Power | B0AP | s32 mW | `Rate` mW, sign set from charge state (§3.2) |
| Temperature | B0AT | u16 0.1 K | `BatteryTemperature` 0.1 K (same unit, no conversion) |
| Cycle count | B0CT | u16 | `CycleCount` |
| Time to empty / full | B0TE / B0TF | u16 min, 0xffff = n/a | `BatteryEstimatedTime` s / `BATTERY_UNKNOWN_TIME` |
| Cells | BNCB | u8 | V_nom = 3800 mV × cells (Asahi empirical) |
| Design min voltage | BITV | u16 mV | low/critical voltage cross-check |
| Bad battery | BBAD | flag | health |
| Model / serial / date | BMDN / BMSN / BMDT | ch8* | `BatteryDeviceName`, `BatterySerialNumber`, `BatteryManufactureDate` (YY+1992, MM, DD) |
| Charger present / capable | CHCE / CHCC | flag | `BATTERY_POWER_ON_LINE` |
| AC online | CHIS | u32 ≠ 0 | `BATTERY_POWER_ON_LINE` |
| AC current limit | AC-i | u16 mA (absent on macOS ≥ 15.4 firmware) | charger status |
| AC power limit | ACPW | u32 mW | charger status |
| Full | BSFC | flag | not charging |
| Inhibit flags | CHNC (u64), CH0R (u32) | bitfields | charging vs not-charging |
| Charge limit | CHWA (flag, newer fw) / CHLS (u16, older) | read only here | reported, never written |
| Critical | BCF0 | u8 (fw ≥ 27) / u32 | `BATTERY_CRITICAL` |
| Boot capability | ACSt | u32 bit1 iBoot, bit2 AP | low/critical level hint |

### 1.4 Events (Asahi `macsmc-input.c`, `macsmc-power.c`)

`0x7201BBSS` button BB state SS (0x01 power, 0x06 Touch ID/power; 0xfe held short; 0x00 held
long = "about 4 s before SMC forces power-off"); `0x7203LL..` lid (LL ≠ 0 closed);
`0x710101xx`, `0x7106xxxx`, `0x7113xxxx` charger/port/connector change; `0x71020000` critical
battery. Initial lid state key `MSLD` (u8), power button key `bHLD` (u32 bit0).

### 1.5 Power-off / restart / RTC

- Asahi power-off: reboot notifier writes `MBSE=offw`, PMU `boot_stage=0`, PMU
  `shutdown_flag=1`; final step (atomic) `MBSE=off1`. Restart: `MBSE=rest` then `MBSE=phra`.
  "Without [shutdown_flag] the device will just reboot."
- m1n1 today: PSCI `SYSTEM_OFF` and `SYSTEM_RESET` → watchdog reboot (comment: "TODO: replace
  this placeholder reboot with a poweroff"). **So "Shut down" in Windows today reboots the Mac
  to iBoot → m1n1 proxy and it stays on (battery drains).**
- RTC: `CLKM` (6 bytes, 2^15 Hz, 48-bit) + PMU `rtc_offset` (SPMI NVMEM `0xd100`, 6 bytes),
  seconds = sign_extend48(CLKM + offset) >> 15. Mu RTC today is virtual (uptime since boot).

### 1.6 Sleep / idle (m1n1 `hv_psci.c`, Mu DSDT/FADT, Asahi cpuidle)

- FADT claims LOW_POWER_S0_IDLE_CAPABLE, so Windows will try Modern Standby (S0 low-power
  idle) if every other requirement holds; no S3 in HW-reduced ACPI on ARM64 (and m1n1 has no
  `SYSTEM_SUSPEND`). Whether `powercfg /a` lists "Standby (S0 Low Power Idle)" is unverified.
- CPU idle: `_LPI` packages exist but are not returned; m1n1 traps guest WFI (`HCR_TWI`) and
  PSCI `CPU_SUSPEND` only implements standby (power-down states commented). Asahi's deep state
  = set `CYC_OVRD[25:24]=3` + WFI (cluster/core power-down by hardware), exit latency ~10 µs,
  target residency 10 ms.
- Asahi s2idle on M1: CPU idle + device runtime PM; the SoC never enters a firmware sleep state
  comparable to macOS "darkwake"/S2R; DCP/display off works; resume = ordinary IRQ.

## 2. Architecture decision

**Windows owns the SMC runtime (AppleSmc, ACPI `APPL0008`), like ANS-DIRECT.**
m1n1 only (a) leaves the SMC alone before the guest, (b) passes the mailbox page and SRAM
through (already true), (c) later keeps the ASC CPU-control page private and routes AIC 403
(recv-not-empty, level) to a reserved GSIV, and (d) owns the final power-off step after the
guest has stopped (§5.4).

Rejected alternative B — m1n1 owns the SMC and publishes a battery page that AML `_BST` reads
(inbox CmBatt, inbox ACPI lid/power button via GED). Reasons: puts an RTKit client and a
polling policy in EL2 runtime (contradicts the ANS-DIRECT direction "m1n1 can be wrong too");
every new feature (thermal, charge limit, RTC, GPIO rails) would need a new EL2 ABI and AML;
AML cannot express the SMC's request/response protocol; notifications would need a synthetic
GED interrupt per event class. B is smaller only for the first battery percentage.

Windows interfaces (end state):

| Function | Windows model | Source |
|---|---|---|
| Battery + AC | battery class miniport in an `APPLESMC\BATTERY` child (Class=Battery). AC is `BATTERY_POWER_ON_LINE` in `BATTERY_STATUS.PowerState`; no separate ACPI0003 device is needed | `batclass.h`, `poclass.h` |
| Power button, lid | `APPLESMC\BUTTONS` child registering `GUID_DEVICE_SYS_BUTTON` (caps `SYS_BUTTON_POWER|SYS_BUTTON_WAKE`) and `GUID_DEVICE_LID` (`SYS_BUTTON_LID` + `SYS_BUTTON_LID_OPEN/CLOSED/CHANGED`) via `IOCTL_GET_SYS_BUTTON_CAPS/EVENT` | `poclass.h`; HYPOTHESIS that Modern Standby accepts a non-ACPI button device (MS Learn page wanted); fallback = ACPI PNP0C0C/PNP0C0D with Notify from a GED driven by a vGIC SPI that AppleSmc raises (still Windows-owned) |
| Thermal | `APPLESMC\THERMAL` temperature-sensor child + ACPI thermal zone `_TSN` (passive cooling through the existing CPPC limit) | HYPOTHESIS (MS thermal docs wanted) |
| RTC / alarms | stays with UEFI runtime `GetTime`; Mu reads the true wall clock once pre-EBS via m1n1 (§5.5); wake alarms deferred | |
| Power-off | Windows → PSCI `SYSTEM_OFF` → m1n1 → SMC `MBSE=off1` after PMU `shutdown_flag` | needs user decision (§5.4) |

## 3. Battery read path (first deliverable)

### 3.1 Driver structure (v1, verification step)

`drivers/power/applesmc`:
- `common/` (no WDK, host-tested): `smc_proto` (FourCC, message encode/decode, result check,
  write-policy gate), `smc_rtkit` (management state machine for wake/quiesce, buffer-request
  validation against SRAM), `smc_value` (typed decode incl. IEEE-754 float → fixed point without
  FPU), `smc_battery` (snapshot → batclass units and status flags), `smc_events` (notification
  decode → button/lid/power events). Asahi-derived constants are attributed (MIT option).
- `windows/` KMDF glue (0.1.0.3): maps the two `_CRS` memory ranges; attaches **live** first (one
  `READ_KEY #KEY`, no RTKit management message; reads ≤ 4 bytes, no shared buffer); only with
  `AllowRtkitWake=1` it falls back to the RTKit wake state machine,
  polling (no interrupt in v1): a 100 ms tick services the mailbox (syslog/ioreport acks), the
  battery is refreshed every 5 s (and on query), `BatteryClassStatusNotify` on change and after
  D0 restart; battery IOCTLs reach battc through a WDM preprocess callback (battc owns the IRP);
  the battery tag is stable across D0 cycles.

v1 is a single device (`ACPI\APPL0008`, Class=Battery) that is SMC owner and battery
miniport at once. Missing vs end state: bus split (BUTTONS/THERMAL children), mailbox IRQ,
notifications (NTAP), lid/button, thermal, charger status IOCTLs, the ASC CPU-page privacy in
m1n1.

### 3.2 Conversions (invariants tested in `common/tests`)

- Energy: `mWh = mAh × V_nom / 1000`, `V_nom = 3800 mV × cells` (BNCB; cells 0 → fall back to
  `BATTERY_CAPACITY_RELATIVE` with `Capacity = BUIC`, full = 100).
- Key use requires GET_KEY_INFO: readable, not FUNCTION, expected size, integer-like type (uiNN,
  siNN for signed keys, flag, hex_); a `flt `/`ch8*` key of the same size is not used.
- `Rate`: magnitude from B0AP (mW) — or `|B0AC| × B0AV / 1000` when B0AP is absent — and the
  sign from the derived state: discharging → negative, charging → positive, else 0. This keeps
  the Windows sign right whatever sign convention the SMC uses (to be observed in PWR-R2).
  In relative mode a (dis)charging rate is `BATTERY_UNKNOWN_RATE` (mW against % is a unit
  mismatch); full / not charging → 0. Full translation table: PWR3_BATTERY_CONTRACT.md.
- `PowerState`: ON_LINE ⇔ CHIS ≠ 0 (fallback CHCE); CHARGING / DISCHARGING per the Asahi
  status order (CH0R inhibit → discharging; no charger → discharging; full → neither;
  CHNC flags → not charging; else charging); CRITICAL ⇔ BCF0 ≠ 0 (Asahi's only signal; a load
  sag below BITV must not trigger Windows' critical action).
- Temperature: B0AT already 0.1 K → `BatteryTemperature` unchanged; 0 → unknown.
- B0RM byte order selected by BCF0 key size (1 → LE, 4 → swap) — never guessed; unknown size
  → driver reports capacities unknown, not wrong numbers.
- Time: B0TE minutes × 60 when discharging, else `BATTERY_UNKNOWN_TIME`; 0xffff → unknown.
- Every reading is validated against GET_KEY_INFO (size, type, R flag) once at start; a key
  with a different size/type than the table is not used (logged in telemetry).

### 3.3 Write policy (safety)

`smc_proto` builds WRITE_KEY / RW_KEY only through `smc_policy_allow_write(key)`; the v1
allow-list is **empty**. Asahi's probe writes CHTE/CH0C/CH0I/CH0K/CH0B (reset optimised
charging) and NTAP — **we do not**. Host test: every command the Windows glue can emit with the
v1 policy is a read, key-info, key-by-index or INITIALIZE. RTKit management messages (power
states, HELLO) are not SMC key writes.

Firmware-owned protections that stay with Apple and are never touched by this line:
charge termination and CC/CV regulation, cell balancing (BMS), over-/under-voltage and
over-temperature cut-off, the hardware power-button force-off (~10 s, SMC), the SMC's own
emergency shutdown on critical cell voltage, charger input current negotiation with the
USB-PD controller, optimised-charging policy state (CHTE/CH0x/CHWA/CHLS as left by macOS).
Windows only reads and reports; Windows' critical-battery action (hibernate/shut down) is an
additional, earlier, OS-level action.

## 4. Layer ownership

| Item | Init | Runtime | Interrupts | DMA | Power | Recovery | Owner |
|---|---|---|---|---|---|---|---|
| SMC transport | iBoot boots the SMC; m1n1 must not leave an RTKit session open before the guest (quiesce if it used one, e.g. Wi-Fi `pwren`) | AppleSmc (Windows) | v1 polled; v2 AIC 403 → GSIV (registry) level route in m1n1 | none (SRAM shared buffer, no DART) | default live attach: no RTKit management message at all; quiesce only on removal of a session AppleSmc woke itself (`AllowRtkitWake=1`); no NTAP write (RUNSHEETS "What touches the SMC") | SMC crash → machine reboot (firmware); driver latches FAULTED, never reboots the IOP | Windows driver (+ m1n1 for routing) |
| Battery / AC | — | AppleSmc battery miniport | v2: NTAP events → `BatteryClassStatusNotify` | — | — | refresh on resume | Windows driver |
| Buttons / lid | — | AppleSmc BUTTONS child | needs NTAP (write) | — | wake: SMC event IRQ must stay enabled in standby | — | Windows driver |
| Shutdown / restart | — | — | — | — | PSCI SYSTEM_OFF/RESET | m1n1 BUGCHECK print kept | m1n1 (final SMC/PMU step), Windows only orders devices |
| RTC wall clock | m1n1/Mu pre-EBS (read CLKM + PMU offset) | UEFI runtime GetTime | — | — | — | — | Mu (+ m1n1 data) |
| CPU idle | Mu `_LPI` | m1n1 PSCI CPU_SUSPEND / WFI trap | — | — | — | — | m1n1 + Mu |
| Thermal | — | AppleSmc THERMAL child; CPPC limit as passive cooling | — | — | — | — | Windows driver + existing CPPC (m1n1) |
| Device D-states | each driver line | each driver line | — | — | each line's D0/D3 | — | GPU, SSD, Wi-Fi, BT, USB, audio, kbd lines |

## 5. Line items, staged end state, done-list

Priorities: P1 battery/charging + clean shutdown; P2 buttons/lid; P3 sleep; then thermal,
idle, RTC.

### 5.1 P1 Battery and charging (Windows driver; Mu ASL; m1n1 nothing for v1)
1. PWR-R1 read-only SMC census at `Running proxy` (no Windows change). HARDWARE-READY.
2. AppleSmc v1 (polled, read-only) + Mu `APPL0008` device. Code + tests tonight; package build
   if the builder allows; Mu FD build listed.
3. v2 mailbox IRQ (m1n1 route, Mu `Interrupt`), needs registry GSIV (ask architect).
4. v3 notifications: `NTAP=1` (SMC key write → USER DECISION) → AC plug/unplug and critical
   events without polling.
5. Charge limit (`CHWA` 80 % on this firmware family): write → USER DECISION, later; Windows
   UI = "Smart charging" is OEM-specific, so it would be a driver setting.

### 5.2 P1 Clean shutdown / restart / power-on (m1n1 + Windows)
Today: Windows shutdown → watchdog reboot → iBoot → m1n1 proxy → Mac stays on.
End state: Windows orders device D3 (each line's own callbacks; the AppleAns SHN ordering is
already fixed) → PSCI SYSTEM_OFF → m1n1 rendezvous (all guest CPUs out) → m1n1 SMC session
(guest AppleSmc sends nothing at S5; m1n1 opens its own session, see PWR2 §1.2) → PMU `shutdown_flag=1` + `boot_stage=0`
(SPMI NVMEM write) → `MBSE=off1`. Restart: `MBSE=rest/phra` vs watchdog — the watchdog reboot
is acceptable for restart (proven, prints BUGCHECK); only power-off needs SMC.
Needs: USER DECISION (PMU NVMEM + SMC write), m1n1 SPMI client (none in m1n1 src today),
a bench rule for "machine is off" (operator presses the power key to boot again → iBoot → its
default boot object, which must be our m1n1 stage for the bench to come back without the
operator choosing — needs confirmation of the boot policy; no boot-policy change here).

### 5.3 P2 Power button and lid (Windows driver; needs NTAP)
SMC events → BUTTONS child → power manager. Power-button press = `SYS_BUTTON_POWER`; held-long
event (0x00) → log + let firmware force-off (do not emulate Asahi's emergency poweroff in v1).
Lid close → `SYS_BUTTON_LID_CLOSED`. Initial state from MSLD/bHLD (reads). Wake: button/lid
events wake the CPU through the mailbox IRQ (v2 route) — the IRQ must be marked wake-capable.

### 5.4 P3 Sleep and wake — staged
| Stage | What | Owner | Achievable now? |
|---|---|---|---|
| S-a display-off idle | monitor off, devices idle, CPUs WFI | Windows + each line | yes (kbd-backlight line saw display off → dark, EXP2494) |
| S-b Modern Standby (S0 low-power idle) | needs: `powercfg /a` to list it, every device runtime-idle / D3 capable, a PEP or `_LPI` with real states, wake sources (power button, lid, AC) as wake-capable interrupts, and m1n1 to put idle CPUs into deep WFI | Mu `_LPI` + m1n1 PSCI `CPU_SUSPEND` power-down + all lines | partially: CPU deep idle is an m1n1 change; without a PEP Windows keeps devices at their own idle policy; the SoC does not reach a firmware sleep state |
| S-c hibernate (S4) | write memory to disk, power off, resume from disk on power-on | needs real power-off (§5.2) and the boot chain to resume Windows from `hiberfil.sys` (Mu + bootmgr, normal path) | after §5.2; S4 works without any SoC sleep support |
| S-d real suspend (S2R-like, DRAM self-refresh, SoC off) | needs Apple's sleep sequence (AOP, PMU, DCP, SEP …), not implemented by Asahi either | — | **not achievable**: no public sequence, Asahi also stops at s2idle |

### 5.5 RTC and wake alarms (Mu + m1n1)
Read-only path: before guest start m1n1 (or the proxy) reads `CLKM` and the PMU `rtc_offset`
and passes epoch seconds in the launch descriptor; Mu `GetTime` = that epoch + generic-timer
elapsed. Windows NTP corrections stay in Windows (SetTime UNSUPPORTED → Windows keeps its own
bias). Writing the offset (true SetTime) and alarms (ACPI000E, SMC wake) are PMU/SMC writes →
later, USER DECISION.

### 5.6 Thermal and fans
J313 is fanless: no fan control. Sensors (TB0T battery, TCHP charger, TW0P Wi-Fi, TH0x NAND,
CPU/GPU die sensors TOP-level keys from the census) through the THERMAL child; passive cooling
uses the existing CPPC max-performance limit (m1n1 `hv_cppc`), never SMC writes. On fan
machines (M1 Pro/Max, Mac mini) fan keys `F0Ac/F0Mn/F0Mx/F0Tg` are read-only first; manual fan
control would be a write (decision per machine). Firmware keeps its own thermal shutdown.

### 5.7 CPU idle and measured power
- m1n1: implement PSCI power-down `CPU_SUSPEND` (deep WFI with CYC_OVRD as Asahi cpuidle) —
  owned by m1n1, interacts with HCR_TWI and vGIC timer forwarding; Mu: return `PLPI` from
  `_LPI` with real latencies (10 µs / 10 ms as Asahi) and the PSCI state ids.
- Receipts: SMC `PSTR` (system W), `PDTR` (AC in), `PHPC` (heatpipe/SoC), `PMVR`, `B0AP`
  (battery) as flt/s32 — read by AppleSmc telemetry IOCTL, so every future perf/idle change gets
  a measured-power receipt (useful for the GPU line's perf gate too).

## 6. Differences: Asahi vs m1n1 vs Mu vs Windows

| Topic | Asahi | m1n1 | Mu | Windows (this design) |
|---|---|---|---|---|
| SMC owner | kernel `macsmc` | none on J313 | none | AppleSmc |
| NTAP | written at probe | — | — | not written in v1 (decision) |
| Optimised-charging reset at probe | writes CHTE/CH0C/CH0I/CH0K/CH0B | — | — | never |
| Battery units | µAh/µV/µW, energy via 3.8 V/cell | — | — | mWh/mV/mW, same 3.8 V/cell constant |
| Power-off | MBSE + PMU NVMEM | watchdog reboot | — | PSCI → m1n1 (decision) |
| Lid/button | input events | — | no PNP0C0C/0C0D | poclass sys-button interfaces |
| Idle | cpuidle deep WFI | standby only | `_LPI` disabled | needs m1n1 + Mu work |
| RTC | CLKM + PMU offset | — | virtual uptime | Mu via m1n1 data |

## 7. Interfaces to other driver lines

- **Wi-Fi/BT**: SMC GPIO 13 (`pwren`) for the Wi-Fi port. If m1n1 drives it before the guest,
  m1n1 should leave the session as it found it (or quiesce as `dcp.c` does on desktops; then
  AppleSmc needs `AllowRtkitWake=1` to wake it). At
  runtime only AppleSmc talks to the SMC; a future D3cold of the Wi-Fi port asks AppleSmc for
  the GPIO through a driver interface (`GUID_APPLESMC_GPIO`, v4).
- **USB / Type-C (CD321x)**: the PD controller negotiates the charger contract; the SMC reports
  the result (`ACPW`, `AC-i`, CHIS). AppleSmc does not touch CD321x; the USB line does not touch
  the SMC. Charger-change events from SMC (0x7106/0x7113) and Type-C attach events from the USB
  line describe the same physical event — telemetry only, no cross-driver dependency.
- **GPU, SSD, audio, keyboard backlight, webcam**: each owns its D0/D3 and runtime idle; for
  Modern Standby each must reach D3 or runtime-idle with display off. The SSD's SHN ordering is
  the shutdown-critical one (done). AppleSmc gives them `PSTR` receipts.
- **m1n1 owners**: GSIV and route for AIC 403; ASC CPU page privacy; PSCI power-off.
- **Mu owner**: APPL0008 device include, `_LPI` enable, RTC epoch from the launch descriptor.

## 8. Smallest falsifiable hardware checkpoints

1. **PWR-R1** (read-only, at `Running proxy`, before chainload): ADT `/arm-io/smc` + mbox node,
   RTKit wake + INITIALIZE, `#KEY`, key-info for the §1.3 table, reads of non-FUNCTION R keys
   only, stop with `QUIESCED`, then the normal launch. Pass: shmem inside SRAM, every §1.3 key
   present with expected size/type or recorded otherwise, launch completes as usual. Fail:
   SMC does not answer HELLO within 1 s (record, no retry), any SMC crashlog. Recovery: power-
   button reboot (SMC crash reboots by itself).
2. **PWR-R2** (read-only, Windows): Mu FD with APPL0008 + AppleSmc v1. Pass: battery icon with
   BUIC% ±1, AC state matches the charger. Fail: device Code 10 (driver telemetry says which
   step), SMC timeout → FAULTED, no bugcheck. Recovery: disable the device / previous FD.
3. **PWR-R3** (operator: unplug/replug charger) — polled detection within 5 s.

## 9. What is still unknown (hardware decides)

1. Whether the SMC answers a fresh AP wake after iBoot → m1n1 → Mu → Windows without a prior
   quiesce (Asahi evidence: yes after m1n1 → Linux).
2. BCF0 size on this firmware (decides B0RM byte order); whether AC-n/AC-i still exist.
3. Sign convention of B0AP/B0AC (design is independent of it).
4. Whether NTAP is already 1 when Windows starts (read in R1).
5. Shared-buffer size (Asahi assumes 4 KiB; we read ≤ 255 bytes).
6. Whether Windows offers S0 Low Power Idle on this guest.

## PORTABILITY

- **Machine data in a table.** `config/<machine>-smc.json` (J313: `config/j313-smc.json`)
  holds the SMC ASC/mailbox/SRAM ranges, mailbox IRQ, endpoint, RTKit version window, the
  battery nominal cell voltage, poll period, and the key table (key, expected size, type,
  quantity). `tools/generate_smc_contract.py` renders the Mu ASL include (`_CRS` + a `_DSD`
  integer package with the key-table version) and a C header for host tests. The driver gets
  addresses only from `_CRS`.
- **Versioned firmware layouts.** The key table is keyed by an SMC firmware layout id chosen
  from observed key properties (e.g. BCF0 size 1 vs 4 → `layout >= 27`; presence of AC-n/AC-i;
  CHWA vs CHLS) — never from the machine name. Unknown layout → read-only common subset.
- **No machine or SoC constants in logic.** A host test fails if a J/T model number, SoC name,
  or MMIO address appears in `drivers/power/applesmc/common` or `windows`.
- **Known Apple-silicon SMC instances** (Asahi DTs): T8103 (M1, J274/J293/J313/J456/J457),
  T8112 (M2), T600x (M1 Pro/Max/Ultra), T602x (M2 Pro/Max), T8122/T6030+ (M3) all use
  `apple,smc` on an ASC mailbox with endpoint 0x20; desktops have no battery (driver reports
  no battery when B0AV is absent, like Asahi), fan machines add F*keys; M3+ boards differ in
  key presence (AC-n/AC-i removed on macOS 15.4+ firmware) — handled by key-info probing.
- **Events** are decoded by class (`0x72xx` input, `0x71xx` power) with unknown ids counted,
  not acted upon.
