# J313 keyboard backlight under Windows — design

Policy (inputs, formula, keys, lid, energy saver, ambient light, verifier readiness): `POLICY.md`.

Status (2026-11-15): working on hardware and present in every standard boot
(EXP2452 lamp lit and set from Windows; EXP2454 every-boot PASS on Mu MUKBD003
2ef00a13, driver-power variant). Dynamic Lighting slider: gradual since F1 (4e01e43d,
accepted by the operator 2026-11-15). Open items: see "Done-list status" below.

User decisions (2026-11-12): brightness from both Windows Settings and keyboard
hotkeys; idle and maximum behaviour as macOS does it; HUTRR84 download approved.

## Inventory: what existed before this change

| Area | State before |
|---|---|
| Keyboard input | `drivers/apple-input` (APPL0001, SPI HID through VHF). The keys work; no backlight code anywhere. README "Next steps" lists keyboard backlight. |
| ACPI | Mu `J313AppleInput.asl.inc`, `J313AppleAgx*.asl.inc`; no FPWM device. |
| m1n1 | No FPWM/PWM code (`grep -ri pwm src/ proxyclient/` is empty). Both launch paths pass `/arm-io` through: python HV `map_hw` of every `/arm-io` range (only UART0/ATC PMGR registers are hooked), standalone `hv_autonomous_runtime.c:map_arm_io_ranges()`. |
| Ledger | No backlight experiment; EXP-248/EXP805 mention only the panel backlight. |
| Missing | The ACPI device, the driver, a Windows-visible control path, a power policy. |

## Sources inspected

- Live J313 ADT: raw ADT recovered from the m1n1 proxyclient core of EXP-20260825-090
  (`core` SHA-256 `9723e012…43ad`); extract in `tests/fixtures/j313-kbd-backlight-adt.json`.
- Asahi Linux (`.local/reference/asahi-linux-asahi`): `t8103.dtsi` (`fpwm1: pwm@235044000`,
  `apple,t8103-fpwm`/`apple,s5l-fpwm`, `clocks = <&clkref>` 24 MHz, `power-domains = <&ps_fpwm1>`),
  `t8103-pmgr.dtsi` (`ps_fpwm1` at PMGR+0x1e0, no parent), `t8103-j313.dts`
  (`pwm-leds`, `pwms = <&fpwm1 0 40000>`, `max-brightness = 255`, `default-state = "keep"`).
  The `pwm-apple.c` driver itself is not in the local tree.
- m1n1 `src/pmgr.c` (PS register fields, `pmgr_set_mode` = write TARGET, poll ACTUAL),
  `src/hv_apple_input.c`, `proxyclient/m1n1/hv/__init__.py` (MMIO pass-through and PMGR hooks).
- macOS 15.7.8 J313 kernelcache (behaviour reference, user-permitted RE; no code copied):
  `AppleS5L8920XFPWM::startPWM/stopPWM`, `_writeReg32`, `AppleARMPWMDevice::startPWMWithFrequency`,
  `_startPWMGated`, `AppleARMPWM::startPWM(yyyb)`, `AppleARMPWMBacklight::setBacklightLevelGated`.
- macOS live registry on this host Mac (M4 Pro, same driver family, *not* t8103):
  `kbd-backlight@0 <AppleARMPWMDevice>`: `pwm-frequency = 24000000`, `high-period = 248`,
  `low-period = 712`, `default-hz = 25000`.
- Windows SDK/WDK 10.0.26100 headers: `hidusage.h` (LampArray usages page 0x59; Consumer
  Keyboard Backlight usages 0x07, 0x79–0x7F), `acpiioct.h` (`IOCTL_ACPI_EVAL_METHOD`),
  `wdm.h` (`GUID_CONSOLE_DISPLAY_STATE`, `MONITOR_DISPLAY_STATE`, `PoRegisterPowerSettingCallback`),
  `vhf.h` (async feature callbacks at IRQL <= DISPATCH_LEVEL).
- USB-IF HUTRR84 *Lighting and Illumination Page* (usb.org PDF, 966 695 bytes, downloaded
  2026-11-12 with approval): report layouts, AutonomousMode semantics, FixedColor lamps,
  LampPurposes flags; our descriptor matches its example layout (one update slot).
- macOS CoreBrightness on this host (read-only `KeyboardBrightnessClient` queries and
  dyld-cache strings): keys `KeyboardBacklightIdleDimTime`, `KeyboardBacklightMaxUser`,
  `KeyboardBacklightSuspendDimming`; current values brightness 0.653, idle-dim 0 (never),
  auto-brightness on; FPWM then reads high 237 / low 723 of 960.
- Microsoft Learn: *Dynamic Lighting devices* ("native control of lighting devices
  implementing the open HID LampArray standard"; "compatible via a native FW
  implementation, or through a VHF driver"), `Windows.Devices.Lights.LampArray`,
  `LampArrayKind` (Keyboard = 1), `LampArray.BrightnessLevel`, `LampInfo`, VHF overview.

## 1. WINDOWS CONTRACT

- Windows 11 has one documented, OS-owned path for keyboard lighting: **Dynamic Lighting**,
  which drives devices exposing a **HID LampArray** collection (usage page 0x59). A KMDF
  driver may publish it through **VHF** (Microsoft names this route explicitly). Windows
  then offers on/off, brightness and effects in Settings, and apps use
  `Windows.Devices.Lights.LampArray` (applied only while the app is in focus).
- No Microsoft Learn page found describes Windows consuming the HID Consumer
  "Keyboard Backlight" usages (0x0C:0x07, 0x79–0x7F); they exist in `hidusage.h`, but
  publishing them would light nothing unless our own driver consumes them. Not used.
- Power: `GUID_CONSOLE_DISPLAY_STATE` callbacks report display Off/On/Dim
  (`MONITOR_DISPLAY_STATE`); KMDF S0-idle (`WdfDeviceAssignS0IdleSettings`,
  `IdleCannotWakeFromS0`) moves the device to D3 when no reference is held; system sleep
  goes through D0Exit → ACPI `_PS3`.
- Device power is owned by ACPI: `_PS0/_PS3/_PSC` on the device, `_S0W = 3` so runtime
  D3 is allowed. The driver reads the actual power state through a device method (`PSTA`)
  with `IOCTL_ACPI_EVAL_METHOD` before touching MMIO.

## 2. HARDWARE CONTRACT (live ADT + Asahi + macOS)

| Item | Value | Evidence |
|---|---|---|
| Controller | `/arm-io/fpwm`, compatible `fpwm,t8101`,`fpwm,s5l8920x` | live ADT |
| MMIO | 0x2_3504_4000, 0x4000 bytes (`arm-io` range 0x0→0x2_0000_0000) | live ADT, Asahi `fpwm1` |
| Channel | `kbd-backlight` child, `reg = 0` (one channel) | live ADT; macOS rejects index ≠ 0 ("invalid non-zero fpwm index") |
| PWM frequency | 25 000 Hz (`default-hz = 0x61a8`), period 40 000 ns | live ADT, Asahi `pwms = <&fpwm1 0 40000>` |
| Input clock | 24 MHz → period 960 cycles | Asahi `clkref`; macOS M4 Pro `pwm-frequency = 24000000`, `high+low = 960` |
| Registers | CONTROL 0x00, OFF_CYCLES 0x18, ON_CYCLES 0x1C | macOS `startPWM`: `_writeReg32(0x1C, on)`, `(0x18, off)`, `(0x00, 0x4021)` |
| Start | write ON, OFF, then CONTROL = 0x4021 (bits 0, 5, 14) on every update | macOS; it rewrites 0x4021 also while running |
| Stop | CONTROL = 0 (or 0x4000 to keep the output driven) | macOS `stopPWM(bool)` |
| ON/OFF meaning | on = round(period·duty), off = period − on | macOS `startPWMWithFrequency` arithmetic, `_startPWMGated` argument order |
| Inverted polarity | unsupported (returns 0xE00002C7) | macOS `startPWM` |
| Power domain | PMGR device FPWM1, id 0x25 (`clock-gates = 0x25`), PS register 0x2_3B70_01E0, no parent | live ADT `pmgr.devices[36]` (`psreg 11 → +0x100`, `addr_offset 0x1c<<3`), Asahi `ps_fpwm1` @0x1e0 |
| PS register | TARGET [3:0], ACTUAL [7:4]; 0xF active, 0x0 power-gated | m1n1 `pmgr.c` |
| macOS power | clock/power enabled on the first start, released by stop | macOS `startPWM`/`stopPWM` provider calls |
| Interrupt | AIC 633 (pulse capture); not needed for output | live ADT; Asahi does not use it |
| Brightness table | `nits-to-pwm-percentage-part1/2`, 25 entries each, Q16.16 %, maximum 70.0 % | live ADT; consumed by CoreBrightness in user space |
| macOS maximum | the table maximum: on the M4 Pro host the table ends at 35.0 % and the live duty (24.7 %) stays inside it | host ADT/ioreg; J313 cap therefore 70 % (`max_duty_permille = 700`) |

There are no keyboard backlight keys on the J313 (the M1 Air top row has Dictation and
Do Not Disturb at F5/F6; macOS controls the backlight from Control Center).

## 3. TRANSLATION

```
            Windows 11                          firmware / hypervisor
 Settings ─ Dynamic Lighting ─┐
 apps (LampArray API) ────────┤ HID LampArray (VHF, feature reports)
 tray/AppleInput hotkeys ─ IOCTL_KBDBL_* ┐
                                         ▼
                     AppleKbdBacklight.sys (KMDF, ACPI\APPL0005)
                     ├ level state machine (kbdbl_core.c)
                     ├ FPWM ON/OFF/CONTROL writes  ── MMIO 0x235044000 (pass-through)
                     ├ display-state + idle policy
                     └ S0-idle: D3 when nothing to show
                                         │ D0/D3 IRPs
                     PMGR PS word (driver-power variant: 4-byte _CRS resource,
                     TARGET merged into a trusted read) ── 0x23B7001E0 (pass-through)
```

Layer ownership:

| Concern | m1n1 | Mu / ACPI | Windows driver |
|---|---|---|---|
| Initialization | none (pass-through of `/arm-io`, unchanged) | publishes `KBDL`: `_CRS` = PWM window only, `KCFG` machine contract | reads `KCFG`, maps MMIO, checks the window size against the PWM IP, writes CONTROL = 0 at D0 entry, programs the level |
| Runtime operation | none | none | ON/OFF/CONTROL, level policy, LampArray, IOCTLs |
| Interrupts / DMA | none | none (no `Interrupt`, no `_CCA`) | none |
| Power | none | driver-power variant (shipping): PS word as a 4-byte `_CRS` resource, `KCFG` power_owner = 1; acpi-power variant (kept, generated): `_PS0/_PS3/_PSC/PSTA/PSTH` | D0Entry: TARGET=0xF merged into a trusted read, poll ACTUAL ≤ ps_poll_ms; D0Exit: CONTROL stop, then TARGET=0; D0 only while light is wanted (StopIdle/ResumeIdle), display off/dim, keyboard idle |
| Shutdown / restart / disable | none | none | same D0Exit with `WdfPowerDeviceD3Final`; writes `FinalExitReceipt/FinalExitPs/FinalExitCount` (device key, flushed) |
| Crash / reset (no guest code runs) | PSCI reset/off → SoC watchdog reset (`wdt_reboot`); no device access by design (RST-2A). Optional stop+gate spec only if a lamp is ever seen lit after the reset (`box4-off/ITEM3.md`) | none | none |
| Recovery | known-good m1n1 unchanged | recovery Mu G2 7c283fb1 has no `KBDL` (driver simply absent) until rebuilt with the same patch | `HardwareFault` latch: an untrusted PS read or failed power-up leaves the driver inert (no MMIO) and still started; uninstall script |

Level model: one lamp, level 0–255. `on = round(960 · level/255 · cap/1000)`, at least
1 cycle for any non-zero level; cap `max_duty_permille = 700` (macOS table maximum;
Asahi's `pwm-leds` would allow 100 %). Effective level =
0 in Dx or display off; host level when Dynamic Lighting holds control (AutonomousMode = 0);
otherwise the persisted user level, 0 after keyboard idle, scaled by `dim_percent` while
the display is dimmed. Keyboard idle-off mirrors the macOS setting "turn keyboard
backlight off after inactivity": device-key `IdleTimeoutSeconds`, default 0 = never
(the macOS value read on the host), 5/10/30/60/300 like macOS. The lamp is a HUTRR84
programmable lamp with 255 levels on R, G, B and Intensity (F1, 4e01e43d): the host
level is max(R, G, B) × Intensity / 255, because Windows sends the slider as colour ×
intensity (EXP2454 receipts: FixedColor 1/1/1 gave only Intensity 0/255; programmable
gave colour (0,144,254) with Intensity 25…213). While Windows owns the lamp and the
user never chose a level, the base level is 255 (F2, 77408fec), so the slider spans the
whole range; a chosen level (kbdblctl/hotkeys) scales it. Updates are ignored while
AutonomousMode is on. User level
persists in the service key `Services\AppleKbdBacklight\Parameters\UserLevel`
(9c930a8f; copied once from the old device-key value), so it survives a driver update and
`remove-device`. Hotkey ladder: 17 steps 0…255.

Hotkeys (AppleInput, `drivers/apple-input/windows/src/backlight_link.c`): the J313 has
no backlight keys (F5 = Dictation, F6 = Do Not Disturb; macOS uses Control Centre), so
Fn+F5 dims and Fn+F6 brightens (the classic MacBook positions; user decision 2026-11-12).
AppleInput parses the keyboard HID descriptor it already receives from the device to
locate the Fn field (Apple top-case usage 0x0003 on page 0x00FF or 0xFF00, 1 to 8 bits
wide; "down" = non-zero) and F5/F6 (array or bitmap); while Fn is held those keys are
removed from the report so Windows does not see F5 (refresh). Without a recognisable Fn
field nothing changes. It opens the backlight's device interface when it appears and
sends `IOCTL_KBDBL_STEP_LEVEL` and, at most once a second,
`IOCTL_KBDBL_KEYBOARD_ACTIVITY`. Two independent switches in
`Services\AppleInput\Parameters` (absent = on): `BacklightActivity` (the activity link
that idle dimming needs) and `BacklightHotkeys` (the Fn filter and steps); the link
stays closed only when both are 0 (a857e6df).

**Where the keys come from on J313 (EXP2494 descriptor, 182 bytes, fixture
`tests/fixtures/j313-keyboard-hid-descriptor.bin`).** Report 1 = modifiers, reserved byte,
LED output, six key slots (keyboard page 0x00–0xFF), Consumer Eject (1 bit, bit 64), and the
Apple Fn usage (page 0xFF usage 0x03) as one 7-bit field at bits 65–71. Report 0x52
(Consumer) carries only Play/Pause, Fast Forward, Rewind, Next and Previous track. The
descriptor has **no** Consumer keyboard-brightness usages (0x79/0x7A/0x7C), no Voice
Command and no Do-Not-Disturb usage. So the keyboard reports F5 and F6 as plain keyboard
usages plus the Fn state, and the Dictation/Do-Not-Disturb meaning is host software
(macOS). Nothing on J313 produces a brightness key; Fn+F5/F6 is our own mapping and the
Windows Dynamic Lighting slider is the platform control that matches macOS Control
Centre. End state: the slider is the primary control (done, F1/F2); the hotkeys are an
optional convenience (switch `BacklightHotkeys`); idle and display-off policy work in
both cases. The old parser accepted Fn only as 1 bit, so EXP2494 reported no Fn
(8870dc6d accepts the 7-bit field). Not provable offline: that the keyboard sets the
field while Fn is held; KB3 v2 shows it on the first Fn+F6.

**Lid.** No `_LID`/PNP0C0D device exists in the Mu ACPI tables, and the lid state lives
in the SMC (Asahi DT `smc@23e400000`; the SMC lid key is an unverified hypothesis here),
so Windows does not see the lid close. The driver already darkens the lamp on display
off; a closed lid only darkens it after the display timeout. A lid device is a platform
item (SMC + ACPI), not a backlight-driver change.

Differences between the layers:

- **Asahi** drives the channel through generic `pwm-leds` with `default-state = keep` and a
  linear 0–255 scale; it has no display/idle policy and does not use the ADT nits tables.
- **macOS** powers FPWM only while the PWM runs and leaves brightness policy (ambient
  light, idle dimming, nits tables) to user space through `AppleARMPWMDevice` properties.
- **m1n1** neither initializes nor hides FPWM; the guest sees the hardware directly. This
  design needs no m1n1 change.
- **Mu** must add the `KBDL` device (generated include below). The PMGR register for
  FPWM1 is written by ASL, not by the driver, so the driver stays free of PMGR knowledge
  (`test_driver_never_touches_pmgr`). Superseded for the shipping driver-power variant
  (EXP2433): the PS word is a `_CRS` resource and the driver merges TARGET into a trusted
  read; the address still comes only from firmware, never from driver code.
- **Windows** expects a HID LampArray for OS-level control; there is no keyboard
  backlight setting outside Dynamic Lighting, so the private IOCTL path covers hotkeys.

## Hardware status and done-list (2026-11-17)

| Item | State | Evidence / run sheet |
|---|---|---|
| Lamp lit, level set from Windows | done | EXP2452 |
| Every standard boot | done | EXP2454 (MUKBD003 2ef00a13 + package 6648f764) |
| Slider gradual (F1) | done | operator 2026-11-15, EXP2484/EXP2492 |
| Full slider range (F2) | done | operator 2026-11-15; white @100 % = 255,255,255,255 (EXP2494 S1) |
| Off at disable/remove/restart | done | EXP2493 (receipt 0x0005000F; KBD-PS trace W 0x2f0 before PSCI reset) |
| Display off → dark | done | EXP2494 S4 (no dim stage on the bench power scheme) |
| User level survives update/remove | built, run sheet | 9c930a8f, signed package `box4-std/STD-9c930a8f-signed` |
| Fn+F5/F6 hotkeys | built (8870dc6d), KB3 v2 pending | `box4-keys2/KB3v2.md`, package B-release-b9f76183 |
| Idle timeout (activity link) | built (a857e6df), run sheet | combined sheet `box4-night/OPERATOR-SITTING.md` |
| D3 cycling, sleep, verifier | run sheets | `box4-runsheets/ITEMS5-7.md`; verifier needs the user's yes |
| Recovery profile | done | RECANS001 carries the KBDL device (FOCUS 2026-11-15) |
| Lid close | platform item | no ACPI lid device; see "Lid" above |

**Standard package.** One INF/sys from the newest accepted commit, with the every-boot
line `HKR,,OutputEnable,0x00010001,1` (overwrites). Today: OFF2-e98288c9 installed; the
next standard package is 9c930a8f (= OFF2 + user level in the service key), signed
with the bench test signer: `.local/handoff/kbd-backlight/box4-std/STD-9c930a8f-signed/`
(sys cb15f78d…, same build as the unsigned LVL-9c930a8f 2b1e3706…). It becomes
standard after its run sheet (LVL steps in the combined sitting).

**Recovery / idle profile.** recover.sh boots m1n1 882985fb + Mu G2 7c283fb1
(`J313_EFI-gpu-ans-direct-G2.fd`, snapshot `gpu-G2`, profile `AGX_G2=FALSE
ABI_ADMISSION=TRUE RESERVE_V2=TRUE J313_ANS_NATIVE_PROFILE=TRUE J313_ANS_INSTALLED_BOOT=TRUE
J313_ANS_DIRECT=TRUE`). The every-boot driver-power patch (41a3156b, the one in MUKBD003)
dry-runs cleanly on that snapshot: G2's `DeviceAcpiTablesAgxAbiAdmissionAnsDirect.inf`
and DSC are identical to MUANSCPPC002's, and the patch only wraps G2's own `DSDT.asl`
(which differs from MUANSCPPC002's) with the `KBDL` include. Rebuild = G2 snapshot +
41a3156b with the same profile flags (J313_KBD_BACKLIGHT defaults to TRUE). Gate as for
MUKBD001: `iasl -d` DSDT vs 7c283fb1 differs only by Device KBDL (+ header length and
checksum), SSDT identical, a flag-FALSE build reproduces 7c283fb1 byte for byte. Switch
the recovery launcher only after one validation boot. The guest needs no change (the
driver package is already in the shared driver store). The Wi-Fi Mu tree needs a merged
patch (its DSC/FDF hunks do not apply).

**Signing and DriverVer.** Packages are built unsigned and then signed on the builder
with the bench test signer 35F48BAE… (signtool the .sys → `Inf2Cat /os:10_NI_ARM64` →
signtool the .cat; the builder's own `signtool verify` stops at the untrusted test root,
which is expected). The signer stays in Root/TrustedPublisher (persistent trust, told
to the user). The WDK stamps `DriverVer` with the build time (e.g. `11/15/2026,18.31.35.158`), so a newer
build always outranks an older one: a rollback must `pnputil /delete-driver <new oem>.inf
/uninstall /force` before re-adding the old INF. A driver loading without test trust
needs Microsoft attestation signing (Partner Center, EV certificate); not available
here.

## 4. WHAT IS STILL UNKNOWN

1. **State at guest entry** — resolved: EL2 pre-guest PS 0x244 (ACTUAL 4, not active)
   on every traced boot, also after a boot that left 0x2ff (EXP2399/2432/2433); the
   driver powers the domain itself.
2. **Per-bit meaning of CONTROL** — partly resolved on hardware (EXP2433, rev 3cfc5261
   recheck): after writing 0x4021 the block reads back 0x4001 with the written ON/OFF
   cycles, so bit 5 (UPDATE) is a self-clearing latch strobe and 0x4001 is the running
   steady state; the driver writes 0x4021 on every level change. Bits 0/14 remain
   labels (ENABLE/OUTPUT_ENABLE) from the macOS sequence.
3. **24 MHz on t8103.** Confirmed on an M4 Pro and in Asahi's DT, not read on the J313.
   A wrong clock only changes the frequency, not safety.
4. **Duty cap on J313 itself.** 70 % follows from the J313 table and the M4 Pro
   observation (duty stays inside its 35 % table); not measured on J313 macOS.
5. **Windows Dynamic Lighting with a FixedColor lamp** — resolved (EXP2454): Settings
   shows a slider, but with a FixedColor lamp it sends only Intensity 0/255; the
   programmable lamp (F1) gives a gradual slider. Geometry (280 × 115 mm deck) is an
   estimate.
6. **Fn usage on the J313 keyboard** — resolved offline from the EXP2494 dump: a 7-bit
   Apple Fn field (page 0xFF usage 0x03) at bits 65–71 of report 1; parsed by 8870dc6d
   and pinned by the descriptor fixture test. Open on hardware: that the field is set
   while Fn is held (KB3 v2).
7. **`WdfDeviceStopIdle(FALSE)` from VHF callbacks at DISPATCH_LEVEL** — allowed by the
   WDK contract as understood; to be confirmed by Static Driver Verifier on the builder.
8. **SError risk.** Any MMIO to a power-gated Apple block is fatal; the driver guards on
   `PSTA`, but the first hardware contact must be done from the m1n1 proxy, not Windows.
9. **Ambient-light auto-brightness** (macOS default on) needs the ALS, which Windows does
   not have here yet; not implemented.

## PORTABILITY

Requirement (operator, 2026-11-13): porting to M2, M3, M4 and M5 machines must add a
table, not change driver logic.

**Where machine data lives.** Everything that differs between Macs is in one table per
machine, `config/<machine>-kbd-backlight.json`, and is checked against that machine's
ADT extract `tests/fixtures/<machine>-kbd-backlight-adt.json`. The values are: the PWM
block address and size, PWM IP kind, channel, input clock, PWM frequency, PMGR device
and PS register, the duty cap (= maximum of the machine's ADT nits-to-pwm table),
default level, dim percentage, idle default and LampArray geometry.
`tools/generate_kbd_backlight_contract.py` renders the machine's ACPI device
(`_CRS`, `_PS0/_PS3/PSTA` on its PMGR register, and `KCFG`, a flat integer package).
At PrepareHardware the driver reads `KCFG`, so the same `AppleKbdBacklight.sys`
runs on every machine whose firmware publishes `ACPI\APPL0005`.

**Small hardware interface.** The core describes a PWM block by an IP descriptor
(`struct kbdbl_pwm_ip`: window size, channels, register offsets, run/stop values).
`kbdbl_plan_transition` returns a list of register writes, and the driver writes them
without knowing the layout. A different PWM block is one new table entry plus its
`KBDBL_PWM_IP_*` id. PMGR handling stays in ASL. The driver asks only for `PSTA == 0xF`,
the PMGR "active" state that m1n1 `pmgr.c` uses on every SoC.

**No machine names in logic.** `test_driver_logic_has_no_machine_or_soc_constants`
fails if a J/T model number, a SoC name or an MMIO address appears in the core, the
driver, its INF/project, or the AppleInput hotkey code. The ACPI `_HID` (`APPL0005`)
and the device-interface GUID are the same on every machine.

**Known Apple silicon keyboard-backlight blocks** (Asahi device trees in the local
reference tree; same `apple,s5l-fpwm` IP, `clocks = <&clkref>`, `pwms = <&fpwm 0 40000>`,
i.e. channel 0 at 25 kHz, everywhere):

| SoC | Machines (Asahi DT) | PWM node | PWM base | PMGR PS offset |
|---|---|---|---|---|
| t8103 (M1) | j293, j313 | fpwm1 | 0x2_3504_4000 | 0x1e0 |
| t8112 (M2) | j413, j415, j493 | fpwm1 | 0x2_3504_4000 | 0x1d0 |
| t6000/t6001 (M1 Pro/Max) | j314, j316 | fpwm0 | 0x3_9b03_0000 | see DT |
| t6020/t6021 (M2 Pro/Max) | j414, j416: fpwm0 node exists, no kbd_backlight LED in the local DT | fpwm0 | 0x3_9b03_0000 | see DT |
| t8122 (M3) | j504, j613, j615 | fpwm1 | 0x2_a104_4000 | 0x220 |
| t6030/t6031 (M3 Pro/Max) | j514, j516 | fpwm0 | 0x2_8904_0000 / 0x3_9104_0000 | 0x1d8 (t6030) |
| t8132 (M4) | j604, j713, j715 | fpwm1 | 0x3_ad04_4000 | 0x278 |
| M5 | not in the local Asahi tree | — | — | — |

The PS offset is relative to the SoC's PMGR block, whose base must come from that
machine's ADT. The macOS kext name (`AppleS5L8920XFPWM`) and ADT compatible
`fpwm,s5l8920x` are the same family, so the register layout is expected to hold. Each
port still needs that machine's live ADT, read with the same core-dump or proxy method
as the J313. Multi-die SoCs (t6001/t6021/t6031) also need the die of the PWM block;
this design assumes die 0, which the DT nodes above show.

**Reviewed 2026-11-15 (contract v3).** Added since the first table: `power_owner` and
`ps_poll_ms` in `KCFG` (driver-power variant: the PS word is a firmware `_CRS` resource, so
a port only renders its own PMGR address); the LampArray mapping (programmable lamp,
max(R,G,B) × Intensity) and the final-exit receipt are machine-independent core code;
the optional m1n1 reset-path stop (spec in `box4-off/ITEM3.md`) takes the PWM node and
its PMGR device from the ADT (`clock-gates`), not from constants. Nothing machine-specific
entered driver logic (`test_driver_logic_has_no_machine_or_soc_constants` still passes).

**Port checklist for a new machine.**
1. Capture its ADT and save `tests/fixtures/<machine>-kbd-backlight-adt.json` (fpwm, kbd-backlight,
   pmgr devices/ps-regs, arm-io ranges).
2. Write `config/<machine>-kbd-backlight.json`; `check_against_adt` must pass (base,
   frequency, channel, clock gate, PMGR register, duty cap = table maximum).
3. Run the generator, include the new `.asl.inc` in that machine's Mu DSDT.
4. Run KB1 (`kbd_backlight_proxy_probe.py --machine <id>`), then KB2/KB3 on that machine.
   No driver rebuild is needed unless the PWM IP is new.

**AppleInput hotkeys.** Fn+F5/F6 depends only on the keyboard's HID descriptor, which
AppleInput parses at runtime. No current Apple silicon laptop has dedicated backlight keys,
so the same choice applies to all of them. The Fn usage is confirmed per machine at its first run.
Reviewed 2026-11-17: the Fn field width is read from the descriptor (1 to 8 bits; J313 =
7 bits), not assumed, and each machine's real descriptor becomes a fixture
(`tests/fixtures/<machine>-keyboard-hid-descriptor.bin`) checked with
`protocol/tools/apple_kbd_hotkeys_map.c` (exit 0 = valid map). The publication switches
(`TransportOnly`/`PublishKeyboard`/`PublishTrackpad`) are INF NOCLOBBER defaults and
the backlight switches are not written by the INF (absent = on), so an update never
changes a machine's chosen values. The lid
needs a per-machine SMC/ACPI source and is a platform item.

## Mu integration recipe (not done here: the `mu` gitlink is not touched)

1. `python3 tools/generate_kbd_backlight_contract.py --check` (exit 0; all machine tables).
2. Copy the machine's include (`drivers/apple-kbd-backlight/acpi/<asl_include>`, for the J313
   `J313AppleKbdBacklight.asl.inc`) to
   `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/` and `#include` it inside `Scope (\_SB)`
   of `DSDT.asl` next to `J313AppleInput.asl.inc`, in a Mu-repo commit.
3. Build the Mu image, run `tools/verify_apple_input_acpi_aml.py`-style AML check (iasl -d,
   `APPL0005`, one QWordMemory 0x235044000/0x4000, `_PS0/_PS3/PSTA` present).

## Build (done on the builder, 2026-11-12, unsigned, revision e2980121/ae9de816)

The portability rework (KCFG, PWM IP table) is not rebuilt yet: it was checked only by
host tests and a syntax pass against stub WDK headers, pending the architect's answer
on builder use. Builder `C:\Users\pauls\kbdbl-build\kbdbl-20261112T133936Z`, VS 2022 (MSVC 14.44),
WDK 10.0.26100.0, `/p:RunCodeAnalysis=true /p:SignMode=Off`, Directory.Build.* off.

```
cd drivers\apple-kbd-backlight\windows
powershell -File scripts\build-driver.ps1        # 0 warnings, 0 errors
```

| Artifact | SHA-256 |
|---|---|
| AppleKbdBacklight.sys (34 304 B) | 741f912bb6dd067ceb11464f5f6e58c16a2b70b4fa274b7a5c89e065180daaea |
| AppleKbdBacklight.inf (stamped) | fd893a990e5cc868e0f92e45f0f355ab25adcc90a1fa005e94f8f249e3dc95de |
| applekbdbacklight.cat | d2fa58df30055ca1e3743965b90b3f55cef1bf19382de127560f853e74e21b73 |
| AppleInput.sys with hotkeys (59 904 B) | ca74c018c4ce62825d5c0f5a3f1a93721f8dcfc47ca01a07212c7ac95a39da6e |

AppleInput needs `"/p:WDKContentRoot=C:/Program Files (x86)/Windows Kits/10/"
/p:WindowsTargetPlatformVersion=10.0.26100.0` on this builder (its project says `10.0`);
it builds with 6 Code Analysis warnings that predate this change (diagnostics.c,
vhf_trackpad.c, vhf_frontend.c). AppleInputCapture (Debug) also builds. Signing with the
project test signer happens when a package is preregistered for a run.

Guest (only inside a preregistered experiment):

```
powershell -File install-driver.ps1 -InfPath <pkg>\AppleKbdBacklight.inf -ExpectedSysSha256 <sha>
powershell -File uninstall-driver.ps1   # rollback
```

The first experiment plan is `docs/drivers/kbd-backlight/HARDWARE_PLAN.md`.
