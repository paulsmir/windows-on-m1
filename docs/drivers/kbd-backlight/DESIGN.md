# J313 keyboard backlight under Windows — design

Status: offline implementation only (2026-11-12). Nothing here has run on the
J313. Hardware testing waits for the bench rule (GPU within 5 % of macOS).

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
| Brightness table | `nits-to-pwm-percentage-part1/2`, 25 entries each, Q16.16 %, part2 up to 70.0 % | live ADT; consumer is outside the kernel (see unknowns) |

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
                     ACPI KBDL (_PS0/_PS3/PSTA) ── PMGR PS 0x23B7001E0 (pass-through)
```

Layer ownership:

| Concern | m1n1 | Mu / ACPI | Windows driver |
|---|---|---|---|
| Initialization | none (pass-through of `/arm-io`, unchanged) | publishes `KBDL`: `_CRS` = FPWM window only, `_DSD` contract | maps MMIO, validates the window, writes CONTROL = 0 at D0 entry, programs the level |
| Runtime operation | none | none | ON/OFF/CONTROL, level policy, LampArray, IOCTLs |
| Interrupts / DMA | none | none (no `Interrupt`, no `_CCA`) | none |
| Power | none | `_PS0` (TARGET=0xF, poll ACTUAL ≤ 100 ms), `_PS3` (TARGET=0), `_PSC`, `PSTA`, `_S0W = 3` | D0 only while light is wanted (StopIdle/ResumeIdle), CONTROL = 0 before D3, display off/dim, keyboard idle |
| Recovery | known-good m1n1 unchanged | old Mu image without `KBDL` | `HardwareFault` latch: if `PSTA` ≠ 0xF the driver never touches MMIO and still starts; uninstall script |

Level model: one lamp, level 0–255. `on = round(960 · level/255 · cap/1000)`, at least
1 cycle for any non-zero level; cap `max_duty_permille` defaults to 1000 (Asahi-equivalent,
whose `pwm-leds` maps 255 to the full period). Effective level =
0 in Dx or display off; host level when Dynamic Lighting holds control (AutonomousMode = 0);
otherwise the persisted user level, 0 after keyboard idle (only once an activity source
has reported), scaled by `dim_percent` while the display is dimmed. LampArray colours
map to `max(R,G,B)·I/255`. User level persists in the device key (`UserLevel`).
Hotkey/tray ladder: 17 steps 0…255.

Differences between the layers:

- **Asahi** drives the channel through generic `pwm-leds` with `default-state = keep` and a
  linear 0–255 scale; it has no display/idle policy and does not use the ADT nits tables.
- **macOS** powers FPWM only while the PWM runs and leaves brightness policy (ambient
  light, idle dimming, nits tables) to user space through `AppleARMPWMDevice` properties.
- **m1n1** neither initializes nor hides FPWM; the guest sees the hardware directly. This
  design needs no m1n1 change.
- **Mu** must add the `KBDL` device (generated include below). The PMGR register for
  FPWM1 is written by ASL, not by the driver, so the driver stays free of PMGR knowledge
  (`test_driver_never_touches_pmgr`).
- **Windows** expects a HID LampArray for OS-level control; there is no keyboard
  backlight setting outside Dynamic Lighting, so the private IOCTL path covers hotkeys.

## 4. WHAT IS STILL UNKNOWN

1. **State at guest entry.** Whether iBoot/m1n1 leave FPWM1 powered and the PWM running
   (Asahi's `default-state = keep` suggests it can be). First checkpoint reads it.
2. **Per-bit meaning of CONTROL.** 0x4021 and 0x4000 are observed values; the names
   ENABLE(0)/UPDATE(5)/OUTPUT_ENABLE(14) are labels, not documented semantics.
3. **24 MHz on t8103.** Confirmed on an M4 Pro and in Asahi's DT, not read on the J313.
   A wrong clock only changes the frequency, not safety.
4. **Duty cap.** The ADT nits table tops out at 70 % duty; whether macOS ever exceeds it on
   J313 is unknown. Default stays Asahi's 100 %; `max_duty_permille` is one config edit.
5. **LampArray details from HUTRR84** (not read: usb.org PDF needs a download approval):
   whether Windows accepts R/G/B level counts of 1 with IntensityLevelCount 255 for a
   white lamp, the exact LampPurposes bit for a keyboard backlight (Control = 1 used),
   and whether Windows sets AutonomousMode = 0 before updates. Geometry
   (280 × 115 mm deck) is an estimate; it only affects effect placement.
6. **Hotkeys.** The J313 has no backlight keys. Which combination (if any) AppleInput
   should translate into `IOCTL_KBDBL_STEP_LEVEL` is a user decision; the same applies to
   wiring AppleInput keystrokes into `IOCTL_KBDBL_KEYBOARD_ACTIVITY` for idle-off.
7. **`WdfDeviceStopIdle(FALSE)` from VHF callbacks at DISPATCH_LEVEL** — allowed by the
   WDK contract as understood; to be confirmed by Static Driver Verifier on the builder.
8. **SError risk.** Any MMIO to a power-gated Apple block is fatal; the driver guards on
   `PSTA`, but the first hardware contact must be done from the m1n1 proxy, not Windows.

## Mu integration recipe (not done here: the `mu` gitlink is not touched)

1. `python3 tools/generate_kbd_backlight_contract.py --check` (exit 0).
2. Copy `drivers/apple-kbd-backlight/acpi/J313AppleKbdBacklight.asl.inc` to
   `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/` and `#include` it inside `Scope (\_SB)`
   of `DSDT.asl` next to `J313AppleInput.asl.inc`, in a Mu-repo commit.
3. Build the Mu image, run `tools/verify_apple_input_acpi_aml.py`-style AML check (iasl -d,
   `APPL0005`, one QWordMemory 0x235044000/0x4000, `_PS0/_PS3/PSTA` present).

## Build and install recipe (builder, not run)

```
cd drivers\apple-kbd-backlight\windows
powershell -File scripts\build-driver.ps1 -Configuration Release -CodeAnalysis
# sign with the project test signer used for AppleInput, record SHA-256 of .sys/.inf/.cat
```

Guest (only inside a preregistered experiment):

```
powershell -File install-driver.ps1 -InfPath <pkg>\AppleKbdBacklight.inf -ExpectedSysSha256 <sha>
powershell -File uninstall-driver.ps1   # rollback
```

The first experiment plan is `docs/drivers/kbd-backlight/HARDWARE_PLAN.md`.
