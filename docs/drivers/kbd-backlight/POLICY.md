# J313 keyboard backlight — brightness policy, keys, persistence, verifier readiness (2026-11-17)

Companion to `DESIGN.md`. This note records which layer decides the lamp level and why, with the
Microsoft source for each Windows input. Evidence order follows AGENTS.md:
1. hardware result (EXP id);
2. current source;
3. Microsoft header or documentation;
4. labelled hypothesis.

## 1. Inputs and who owns them

| Input | Source of truth | Windows interface (primary source) | Owner | Status |
|---|---|---|---|---|
| User level (0–255) | the user: `kbdblctl`, Fn+F5/F6 | private IOCTL `IOCTL_KBDBL_SET_LEVEL`/`STEP_LEVEL`; persisted in `Services\AppleKbdBacklight\Parameters\UserLevel` | AppleKbdBacklight | built 9c930a8f; selection in core `kbdbl_user_level_select` |
| Windows slider / colour | Settings → Dynamic Lighting | HID LampArray (HUTRR84) through VHF; `LampMultiUpdate`/`LampRangeUpdate`, `AutonomousMode` | AppleKbdBacklight (VHF) | done (F1/F2, EXP2484/2492/2494) |
| Display on/dimmed/off | Windows power manager | `PoRegisterPowerSettingCallback(GUID_CONSOLE_DISPLAY_STATE)`, values `PowerMonitorOff/On/Dim` (wdm.h: "Specifies a change in the current monitor's display state") | AppleKbdBacklight | done (EXP2494 S4) |
| Keyboard activity | AppleInput (internal keyboard reports) | private `IOCTL_KBDBL_KEYBOARD_ACTIVITY`, at most once a second | AppleInput sends, backlight applies | built a857e6df; hardware run pending (sheet part C) |
| Lid | SMC (no ACPI lid device yet) | `GUID_LIDSWITCH_STATE_CHANGE` (wdm.h: "The callback won't be called at all until a lid device is found") | platform (Mu `_LID` + SMC) | not present; see §4 |
| Energy saver | Windows Energy Saver | `GUID_ENERGY_SAVER_STATUS` (wdm.h: Off, Standard or High Savings; replaces `GUID_POWER_SAVING_STATUS`) | design only | §5 |
| Ambient light | ALS (none exposed to Windows here) | Windows uses an ALS only for display adaptive brightness (`GUID_VIDEO_ADAPTIVE_DISPLAY_BRIGHTNESS`); there is no keyboard-backlight ALS policy | design only | §6 |
| Standby / shutdown | Windows | KMDF D0Exit with `WdfDeviceGetSystemPowerAction` | AppleKbdBacklight | done (EXP2493) |

Why the activity link and not a Windows idle notification:
- `GUID_SESSION_USER_PRESENCE` and `GUID_SESSION_DISPLAY_STATUS` are not delivered to kernel registrants. wdm.h:
  "Session 0 and kernel mode consumers do not receive this notification".
- `GUID_VIDEO_DIM_TIMEOUT` is a timeout setting, not an event.

So a kernel driver has no Windows "user input idle" event. The keyboard driver that sees the key reports is
the only in-kernel source. This matches macOS, where keyboard activity resets the backlight inactivity timer.

## 2. One formula (core `kbdbl_effective_level`, host-tested)

```
not in D0 or display off                → 0
base = user level, or 255 when Windows owns the lamp and the user never chose (F2)
Windows owns the lamp                   → base × host / 255   (host = round(max(R,G,B) × I / 255))
keyboard idle and IdleTimeoutSeconds≠0  → 0
display dimmed                          → × dim_percent / 100  (50 %)
wire: on-cycles = round(period × level/255 × cap/1000), ≥1 for level>0
```

Tests, in `core/tests/kbdbl_core_test.c`:
- `test_level_properties` checks the whole 256 × 256 domain:
  - the result never exceeds the user level or the host level;
  - it is monotonic in the host level, and full host = user level;
  - dimmed ≤ on, and off = 0;
  - on-cycles are monotonic, stay at or below the cap, 0 means no light, and on + off = period;
  - level 255 at the 70 % cap gives 672 cycles (EXP2494);
  - for colour and intensity, the result is bounded and monotonic; accent (0,144,254)@213 gives 212 (EXP2494);
  - ladder: from any value, 255 is reached in ≤ 16 steps up and 0 in ≤ 16 steps down, and up then down
    round-trips.
- `test_state_sequences` runs this event sequence and checks the level after each event: start → Windows
  takeover → Fn+F6 → idle → key → dim → display off + idle → resume → autonomous → D0Exit → timeout 0.
- `test_user_level_select` checks persistence: the service key wins, a device-key value is migrated once,
  0 counts as a real choice, and when neither key is valid the result is the "never chose" sentinel.

**Ramp.**
- The driver changes level in one write. Each write updates ON/OFF and the self-clearing UPDATE strobe,
  EXP2433.
- macOS fades the keyboard backlight, but that is a CoreBrightness user-space policy, not the PWM kext.
- Windows Dynamic Lighting effects already animate by sending a stream of LampArray updates, and the
  driver follows each one.
- A driver-side fade on idle-off/on and display-off is optional polish. It would need:
  - a timer stepping `effective_level` over about 250 ms;
  - one rule: never fade while a D0Exit is pending.
- Not implemented. There is no hardware evidence that the step looks wrong, and the operator saw no
  complaint at EXP2484/2492.

## 3. Keys → level (HID usage → driver)

| Machine keyboard | What the keyboard reports | Mapping |
|---|---|---|
| J313 (EXP2494 descriptor) | F5/F6 as keyboard usages 0x3E/0x3F plus the Apple Fn field (page 0xFF usage 0x03, 7 bits); **no** Consumer keyboard-brightness usages (0x79 increment, 0x7A decrement, 0x7C toggle) | Fn+F5 → one ladder step down, Fn+F6 → one up; F5/F6 hidden from Windows while Fn is held |
| Future machine whose descriptor carries Consumer 0x79/0x7A | — | not implemented: no Apple-silicon laptop in the local Asahi tree has brightness keys. If one appears, map 0x79/0x7A to the same `STEP_LEVEL` in `apple_kbd_hotkeys.c` (descriptor-driven, one table entry), and keep 0x7C as a toggle 0 ↔ last level |

Every key step makes the level explicit and persists it. Under Dynamic Lighting the key level scales the
slider (`base × host / 255`), so the two controls do not fight: the key sets the ceiling and the slider
picks within it.

## 4. Lid

- Windows calls `GUID_LIDSWITCH_STATE_CHANGE` registrants only after a lid device exists, and Mu has no
  `_LID`/PNP0C0D.
- Plan: once a lid device exists (platform work: SMC lid state → ACPI), register the setting and treat
  "closed" like display off.
  - That is one more input to the formula and one new test row.
  - Until then, Windows turns the display off on its timeout, and the lamp follows.

## 5. Energy Saver (design, not built)

Windows Energy Saver reports Off, Standard or High Savings through `GUID_ENERGY_SAVER_STATUS` (wdm.h).

Proposed rule: High Savings → treat as display dimmed (50 %); Standard → no change.
- macOS has no direct equivalent. Its Low Power Mode dims the display, not the keyboard.
- The lamp is small next to the panel.
- So this is a product choice, not a correctness item. It is listed as a user decision.

## 6. Ambient light (design, not built)

- macOS turns the keyboard backlight on in the dark and off in bright light, using the ALS through
  CoreBrightness in user space. This is DESIGN.md unknown 9.
- Windows has an ALS sensor class, but it uses an ALS only for display adaptive brightness. It has no
  keyboard-backlight ALS policy.
- An ALS policy for the lamp needs two things:
  1. an ALS driver for this machine. None exists here. On Apple silicon the ALS sits behind SMC/AOP
     firmware (hypothesis, not checked);
  2. a user-mode component that reads the Sensor API and calls `IOCTL_KBDBL_SET_LEVEL`, or a new
     `IOCTL_KBDBL_SET_AMBIENT` input to the formula.
- Not in this driver's scope until an ALS exists. The formula leaves room for it as one more scale factor.

## 7. Idle timeout default (user decision)

- Contract default: `IdleTimeoutSeconds = 0` (never). Reasons:
  - Windows has no keyboard-backlight inactivity setting to bind it to;
  - the activity link has not yet run on hardware.
- The value is a device-key override. `kbdblctl` or a later Settings-equivalent tool sets it.
- After part C passes, a non-zero default could ship. Note: macOS has a user setting for "turn keyboard
  backlight off after inactivity", and its default is not verified here.

## 8. Driver Verifier readiness checklist

Facts from the source (device.c, acpi.c, vhf_lamparray.c):

| Check | Source fact | Status |
|---|---|---|
| Paged code only at PASSIVE | `#pragma alloc_text(PAGE, …)` + `PAGED_CODE()` for DeviceAdd, PrepareHardware, ReleaseHardware, ACPI evaluation; D0Exit and display callback are non-paged | ok |
| Spin lock never held across calls that may block or change power | `KbdblUpdatePowerReference` releases `Context->Lock` before `WdfDeviceStopIdle`/`ResumeIdle`; display callback applies under lock, power reference outside | ok |
| Pool: tagged, freed | `ExAllocatePool2(POOL_FLAG_PAGED, …, KBDBL_POOL_TAG)` freed with `ExFreePoolWithTag` in `KbdblEvaluatePackage` | ok |
| MMIO mapped/unmapped in pairs | `MmMapIoSpaceEx` in PrepareHardware, `MmUnmapIoSpace` in ReleaseHardware | ok |
| Callbacks unregistered before context goes away | registered in `EvtDeviceSelfManagedIoInit`; `WdfTimerStop(IdleTimer, TRUE)` and `PoUnregisterPowerSettingCallback` in `EvtDeviceSelfManagedIoCleanup` | ok |
| Registry writes at PASSIVE | persistence in a `WdfWorkItem`; final-exit receipt in D0Exit (PASSIVE) with `ZwFlushKey` | ok |
| VHF callbacks at ≤ DISPATCH | `vhf_lamparray.c` uses only the spin lock and `WdfDeviceStopIdle(FALSE)` (non-blocking form) | ok by WDK contract (IRQL-AUDIT.md finding 5) |
| Code Analysis | `RunCodeAnalysis=true`, /W4 /WX; builder 0 warnings on every package | ok |
| SDV / CodeQL | SDV is not in WDK 26100 ("no longer included … not compatible with VS2022"); CodeQL is not installed on the builder | replaced by the manual audit `IRQL-AUDIT.md` (2026-11-17): fixes d34245a9 (power-reference race), 09949850 (AppleInput F2/F10/Code Analysis); open: AppleInput F8/F11, decided by parts D/E |
| KMDF verifier keys | `Services\AppleKbdBacklight\Parameters\Wdf`: VerifierOn=1, VerboseOn=1, VerifyDownLevel=1, **DbgBreakOnError=0** (no debugger attached) | in run sheet part E |
| Crash evidence | a 0xC4/0x10D needs the m1n1 bugcheck print for the guest kernel (`m1n1-bugcheck-rva-pinned`); without it only "bugchecked" | precondition |
| Flags | `/standard` (0x209BB) first pass; `/faults` low-resources simulation as a separate later pass | sheet part E |

Readiness:
- Ready for a verifier boot once the user says yes.
- The offline gap is closed by the manual audit (IRQL-AUDIT.md). For the verifier boot, use the race-fixed
  packages: backlight PREF-d34245a9-signed and AppleInput B3-release-09949850.

## PORTABILITY

- Nothing in this policy is machine-specific:
  - the formula and its constants (dim percent, idle default) come from `KCFG`;
  - the key mapping comes from each keyboard's descriptor;
  - lid, energy saver and ALS are Windows or platform inputs, not register values.
- A new machine only needs:
  - its descriptor fixture (keys);
  - its KCFG table (dim, idle defaults);
  - a lid device, if the platform provides one.
