# PWR12: closing the lid (2026-12-24)

Goal: closing the lid turns the panel and the keyboard light off and puts the machine into the deepest state that is
safe today. Opening it brings back picture, keyboard, trackpad and network.

Standing images this is written for: GPU 30.0.3113.0, m1n1 750619fa (c8caa0c4), Mu 170a91b4, Wi-Fi 0.1.72.0,
AppleSmc 0.1.0.23.

## 1. Where we stood

**On hardware.**
- AppleSmc is standing. It attaches to m1n1's live SMC session and reads the battery (EXP2787, EXP3000).
- `powercfg /a` lists exactly one sleep state, "S0 Low Power Idle (Network Connected)". S1-S3 are off and hibernate is
  not enabled (EXP2783). Windows' sleep on this machine is therefore Modern Standby.
- The keyboard light goes dark with the display and returns with it (EXP2494). It survived 20 D3 cycles (EXP2783).
- Idle P cores (CPU4-7) use Apple's deep WFI in the standing m1n1 (`HV_DEEP_WFI=1`: EXP3065, EXP3066).
- Display off with the basic display driver gave a black picture with the **panel backlight still on** (EXP2494).
  Display off with our GPU driver has not been tested.

**Never on hardware.**
- The lid. The SMC key `MSLD` exists on this machine (key census, EXP2937), but its value was never read.
- The lid code in AppleSmc was written on 2026-11-17 and sat behind `ButtonsEnabled`, which nothing ever set.
- No entry into Modern Standby was ever recorded.

## 2. What was wrong with the lid code (found offline)

The Windows side was a hypothesis until now ("whether the power manager accepts a non-ACPI lid", PWR4 section 3). I read
it from the binaries with Microsoft's public symbols: `pdc.sys` 10.0.26100.10248 (x64) and `ntoskrnl` 10.0.26100.9457
(ARM64). Listings: builder, `active\lidsleep\pdc1..3.txt`, `lid1..2.txt`.

| Fact | Source |
|---|---|
| Of the inbox `drivers\*.sys` and the power-related user binaries searched, `acpi.sys`, `hidclass.sys`, `i8042prt.sys` and `pdc.sys` contain `GUID_DEVICE_SYS_BUTTON`. **None contains `GUID_DEVICE_LID`** | byte search for both GUIDs |
| The kernel's own policy-device table has no system-button entry | `nt!PopPolicyDeviceParameters`, slot 0 empty |
| `pdc.sys` opens the interface, references the device object, then **drops the file object** | `pdc!PdcpConnectToPolicyDevice` |
| It sends `IOCTL_GET_SYS_BUTTON_CAPS` (0x294140) and masks the answer with 7 (power 1, sleep 2, lid 4). 0 means the device is forgotten | `pdc!PdcSystemButtonHandler` |
| It then keeps one `IOCTL_GET_SYS_BUTTON_EVENT` (0x294144) outstanding. Neither request carries a file object | same |
| Lid word: bit 16 open, bit 17 closed. Neither set = the lid part is rejected as invalid | `pdc!PdcpHandleSwitch` |
| A repeated state without an INITIAL word can mark the lid as unreliable | `pdc!PdcpHandleSwitch` → `PdcpLidReliabilityUpdate(0)` |
| A lid change calls the kernel's lid callback and the configured lid action | `PdcpHandleSwitch` → `PdcpTriggerActionByCaps` |

AppleSmc 0.1.0.23 and older could not have worked, for two independent reasons:
1. It published the lid on `GUID_DEVICE_LID`, which nothing found listens to.
2. It told its two interfaces apart by the request's file name. These requests have no file object, so both were refused.

**ACPI lid device (`PNP0C0D`) not needed.** `acpi.sys` publishes the same interface to the same consumer. Going through it
would need a new Mu image plus an AML method for AppleSmc to call, and would reach the same `pdc.sys`. It stays the
fallback if step A2 shows that Windows ignores AppleSmc.

## 3. AppleSmc 0.1.0.24

- One `GUID_DEVICE_SYS_BUTTON` interface, one wait queue, nothing looks at a file object.
- Events are given only to kernel callers, so a user program cannot take the lid event away.
- `ButtonsEnabled` (device key, default absent = off) is now a mask:
  - 1 = lid;
  - 2 = power key;
  - 3 = both;
  - 4 = observe: read and count, no Windows interface at all.
  - Any other value = off.
- `MSLD` is read every 0.5 s, `bHLD` every 0.1 s, each only when asked for. Read-only: **no SMC key is written**.
- A lid change needs two equal reads in a row, so one odd read cannot put the machine to sleep. Latency <= about 1 s.
- A state Windows already has is not repeated.
- With `ButtonsEnabled` absent, 0.1.0.24 sends the same SMC messages as 0.1.0.23.

**Known limits.**
- If the lid is already closed when the driver starts with mask 1, Windows is told so and applies the lid action. Do not
  enable it on a machine that boots with its lid closed.
- If the one read of `MSLD` at driver start fails, there is no lid until the next start (`LidPresent 0`).
- Opening the lid is seen by polling, so AppleSmc must stay in D0 while the machine sleeps. It does today (section 4).

## 4. What each driver does at low power (sources)

In Modern Standby the system stays in S0. A driver changes power state only if it asked for idle power management.

| Driver | Today | On "sleep" now |
|---|---|---|
| GPU / panel | `DxgkDdiSetPowerState` returns success and does nothing (`render-admission/src/lifecycle.c:1236`). Hiding the source sends the panel owner nothing (`scanout_windows.c:1522`) | stays on. **The panel backlight stays lit** |
| SSD (AppleAns) | StorPort stop / restart exist (`driver.c:298-326`); no idle power setting in code or INF | stays in D0 |
| Wi-Fi | no S0 idle settings; leaving D0 resets the chip and the next D0 starts it again (`BcmBus.c:4958`, `:5118`) | expected to stay in D0. **Unmeasured:** what NetAdapterCx asks for in standby |
| Keyboard, trackpad (AppleInput) | transport stops at D0 exit, starts at D0 entry (`device.c:240-262`); no S0 idle settings | stays in D0, so a key press can wake the machine |
| Keyboard light | follows the display state, powers itself off after 2 s dark (`device.c:225-340`) | off. Works on hardware |
| SMC (AppleSmc) | no S0 idle settings; leaving D0 sends nothing to the SMC and stops the poll | stays in D0 and polls the lid |
| USB (inbox xHCI, `PNP0D15`) | no `_S0W`, `_PS3` or `_PRW` in the Mu tables | expected to stay in D0. **Unmeasured** |

So nothing has to survive a real D3 for the first version. The state reached is: display off, keyboard light off, P cores
in deep WFI, devices on.

**First blocker: the panel backlight.**
- The standing m1n1 panel broker knows PRESENT, RELEASE and COMMIT_LAYERS only (`hv_agx_scanout_broker.h:175-181`).
- The brightness branch (`gpu/c1-brightness`, 7fe680d7) is not in the standing image, and it never goes below 4 nits.
- Asahi turns the panel dark with a swap that carries backlight value 0 and power 0, and resends the value after power-on
  (`iomfb_template.c:852-853`, `:915-931`, as recorded in COMPLETENESS-C1-brightness.md).
- Needed: a "display power" command in the m1n1 broker, and the GPU driver calling it when Windows powers the panel down
  and up. Owner: GPU line plus m1n1 line. This is not an AppleSmc change.

After that: Wi-Fi and USB idle power, then SSD, then the SMC interrupt instead of polling.

## 5. Test sheet

Package: `.local/handoff/night-20261224/drv-power-pkg-PWR-SMC-0.1.0.24` (sums in `SHA256SUMS`).
m1n1, Mu, GPU and Wi-Fi: standing. One variable per step.
Telemetry reaches the registry about once a minute: **wait 70 s before every `SmcTelemetry` read.**

Setting the mask (N = 1 or 4), then a restart of the device:
```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0008\0\Device Parameters" /v ButtonsEnabled /t REG_DWORD /d N /f
pnputil /restart-device "ACPI\APPL0008\0"
```
Off again: `reg delete ... /v ButtonsEnabled /f`, then the same restart. `restart-device` also restarts the battery device.

### U1, unattended: the driver, and the lid key read for the first time
1. Install 0.1.0.24, mask absent. PASS: `B0_GATE PASS`, and `powercfg /a` as before.
2. Mask 4 (observe). Wait 70 s, read; wait 10 min, read again.
   - PASS: `smc_receipt_decode.py AFTER --lid-gate BEFORE --mode observe --changes 0` prints `LID_GATE PASS`, and
     `B0_GATE PASS` again.
   - This proves: the key answers, "open" reads as open, no phantom moves.
- **Stop line:** any FAIL. In particular `LidClosed 1` with the lid open (the key means something else), or any
  `LidChanges`. Do not go on to mask 1.
- **Recovery:** delete the mask; reinstall 0.1.0.23 (remove the newer oem first).

### U2, unattended, optional: display off and on with our GPU driver
- Run `tools/lid_sleep/display-cycle.ps1` in the interactive session. It turns the display off for 60 s, moves the mouse,
  and logs each display state.
- PASS: exit 0, no display reset (event 4101), SSH up, and the desktop draws afterwards.
- **Stop line:** exit 2 or 3, or a bugcheck.
- Written tonight; **not run anywhere yet**.
- Why: it separates "the GPU driver does not come back" from "the lid does not work".

### A1, attended, about 3 min: Pavel moves the lid, Windows is not told
- Mask 4 is still set. Pavel closes the lid for 5 s and opens it, twice, 10 s apart.
- PASS: `--mode observe --changes 4`. Windows must not react.
- Ask him: does the panel go dark by itself when the lid closes?

### A2, attended, about 10 min: the real thing
1. Prepare:
   - on charger, all programs closed, no install or update running;
   - record `powercfg /qh SCHEME_CURRENT SUB_BUTTONS` (read only);
   - run `Write-VolumeCache C`;
   - **the guest watchdog and every automatic recovery on the host are off**, because SSH may drop on purpose.
2. Mask 1, restart the device, wait 70 s, read BEFORE.
3. Pavel closes the lid for 30 s, then opens it.
4. Expected within about 5 s of opening: picture (lock screen or desktop), keyboard light, keys, trackpad. Network within
   30 s.
5. Wait 70 s, read AFTER.
   - PASS: `--mode lid --changes 2` prints `LID_GATE PASS`, the System log has Kernel-Power 506 (enter) and 507 (exit),
     and step 4 was seen.
6. If PASS, repeat once with the lid closed for 5 min, and run `powercfg /sleepstudy`.
7. End: delete the mask, unless Pavel wants it to stay (section 6).
- Expected and **not** a failure: the panel backlight may stay lit behind the closed lid (section 4).

**Stop line for A2:** 60 s after opening, no picture and no reaction to keys or trackpad.

**Recovery ladder:**
1. Press a key, click the trackpad, wait 30 s. Input is a separate way out of standby.
2. Try SSH over the wire, then over Wi-Fi, for 3 min.
   - If it answers, Windows is alive: save the System log and `SmcTelemetry`, then restart in order (`shutdown /r /t 0`).
3. No SSH: record the host log (is the guest still running?), then hold the power key for 10 s. The SMC cuts the power
   itself.
4. Next boot: standing images. The mask is still in the registry: **delete it first**, with the lid open.

**Data:** nothing is open and the disk cache was just written. A forced power-off costs at most the last seconds of
Windows' own logs, and NTFS repairs its journal at the next boot. The SSD stays powered and running during all of this.

**Reading a failure of A2:**

| Seen | Meaning | Next |
|---|---|---|
| `LidChanges +2`, `LidReported` unchanged | Windows did not take our device | the ACPI lid device (section 2) |
| `LidReported +2`, no event 506 | Windows knows the lid; its lid action is not sleep | read the recorded lid setting |
| 506 but no 507, SSH alive | entered standby, the lid opening was not seen | AppleSmc polling in standby |
| 506 and 507, no picture | the GPU driver does not come back | U2 with a GPU trace |

## 6. For Pavel
1. After A2 passes: should the lid stay on for good, with Windows' normal action (sleep)?
2. Later, not now: one SMC key write, `NTAP` = 1 at start and 0 at stop. It makes the SMC announce lid and power key by
   interrupt instead of being asked twice a second. Needed only when AppleSmc itself should sleep. Asahi does this at
   every start. No other SMC write is planned.

## PORTABILITY
- `MSLD` and `bHLD` are read by name, and a machine without a lid simply has no lid (Asahi does the same).
- The Windows side has no Apple constant. Nothing here depends on the M1: an M4 Pro needs only the SMC base address from
  its own table.
