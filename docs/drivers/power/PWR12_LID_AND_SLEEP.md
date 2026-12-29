# PWR12: closing the lid (2026-12-24)

Goal: closing the lid turns the panel and the keyboard light off and puts the machine into the deepest state that is
safe today. Opening it brings back picture, keyboard, trackpad and network.

Standing images this is written for: GPU 30.0.3119.0 (base of all driver tests; 3113 is only the emergency fallback), m1n1 750619fa (c8caa0c4), Mu 170a91b4, Wi-Fi 0.1.72.0,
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
- **0.1.0.25:** the INF creates `ButtonsEnabled` = 2 (power key; EXP3434) if the value is missing. An existing value stays.
  The lid stays off by default. To turn the key off set 0; a deleted value comes back with the next installation.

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

**First blocker: the panel backlight.** The standing m1n1 broker knows PRESENT, RELEASE and COMMIT_LAYERS only, and the
standing GPU driver does nothing on display off. Section 4a is the fix; it is built and tested on the host, not on hardware.

After that: Wi-Fi and USB idle power, then SSD, then the SMC interrupt instead of polling.

## 4a. Panel dark and back

**What the sources say.** Asahi, firmware interface 13.5, `iomfb_template.c`:

| Step | Asahi | Used now |
|---|---|---|
| Off 1 | one "clear" swap: all surfaces null, black background, backlight value 0 and power 0 (`:888-977`) | **yes** |
| Off 2 | `abort_swaps_dcp` (A467), `last_client_close` (A457), `setPowerState(0)` (A472) | no |
| On 1 | `setDisplayDevice` (A410), `setPowerState(1)` (`:808-853`) | not needed without off 2 |
| On 2 | the next swap carries the backlight value again | **yes**: every m1n1 swap already carries it |

- **Safe to turn off while presents may still arrive:** only what one swap can turn off, that is surfaces and backlight.
  The broker does one swap at a time, so a present is either before or after it.
- **Not safe yet:** off 2, DCP sleep, clocks, DART. Asahi does them only after its last client has stopped drawing. With
  them the panel controller itself would go off; that is the later, bigger saving.
- **Difference from the first idea "backlight to zero, old surface stays":** Asahi never sends that combination. The clear
  swap is the same size of step and has a source.

**m1n1** (`power/display-power-lease`, d35523b2, base = standing c8caa0c4, build flag `AGX_SCANOUT_DISPLAY_POWER`):
- One command, 6 DISPLAY_POWER, with BLANK, ON and RENEW. Offered through capability bit 11, registers 0x150 and 0x154.
  These numbers were given out in November (`gpu/b1-display-power`); RENEW and result 26 are new, in our own interface.
- Flag off: byte-identical to the standing image. Flag on: `ead88d67...`.
- While dark, presents are refused with a code of their own (25). ON does not light the panel; the next present does.

**GPU driver** (`power/display-power-kmd`, base 1640072b9 = package 3119). `REG_DWORD Wom1DisplayPower`, device key, read
when the scan-out starts:

| Value | Behaviour |
|---|---|
| absent, or anything else | as 3119: no broker access, no receipt, same answers to Windows |
| 1 on an m1n1 without the command | Windows' calls are recorded in `Wom1DisplayPowerReceipt`, nothing else |
| 1 on an m1n1 with it | monitor D1-D3 → BLANK, D0 → ON; flips in between wait as for a hidden source |
| 2 | as 1, but the lease is never renewed: a test of the fail-safe |

- Compiled with the pinned MSVC (`/W4 /WX`, code analysis) without a compiler warning. **There is no installable package
  yet**: it needs a build number and the shared build tree of the GPU line.

**Who brings the picture back:**

| Situation | Who | When |
|---|---|---|
| key, trackpad, lid opened | Windows sends D0 → ON, the next flip lights the panel | at once |
| ON, but no flip follows | m1n1 shows the last picture | 2 s |
| Windows refuses to work or hangs while dark | m1n1: the driver renews a 20 s lease every 5 s, and nobody renews it now | at most 20 s |
| the dark swap itself gets lost | m1n1 lights the panel; the driver frees its queue | about 2 s |
| ON is refused three times | the driver shows flips anyway, m1n1's lease ends | at most 20 s |
| bugcheck | m1n1's emergency surface, as today | as today |
| driver stopped or removed | RELEASE, as today | as today |
| m1n1 itself is dead | nobody: hold the power key 10 s | |

m1n1's clock runs from the hypervisor timer on CPU0, so it needs neither Windows nor our driver.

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

### U2, attended (one key press per step): display off and on with our GPU driver
**Corrected 2026-12-24 after EXP3273.** The first version ran unattended and was wrong. On this machine display off *is*
Modern Standby: event 506 came in the same second although the script held `ES_SYSTEM_REQUIRED`. Windows suspends desktop
programs there, so the script could not move the mouse and the guest stayed asleep.

**EXP3273 result: "on" fails with the standing driver (3119).** The last picture stayed on the panel while the display was
off. On the first mouse move artifacts showed, then the lock screen. Cause, from the driver's ring and the live dump:
- Hide: Windows made the source invisible, and the driver told the display controller nothing. It kept scanning the old
  picture. Windows may move or free that memory.
- Wake: 12 ms after the commit Windows flipped, still without making the source visible. The driver accepted the flip and
  never reported it done (PresentId 6135, 127 vertical syncs without it). 1.9 s later Windows reset the GPU: event 117,
  **flip queue** timeout. The GPU itself was idle.
- The artifacts most likely are one new picture buffer that Windows showed for 3.6 ms right after the reset. Not proven.

The fix alone is KMD commit 9dcc3ed4 (branch `power/hidden-source-kmd`), three commits on 3119: 361b190c, the review
corrections 929ade932 and the destroyed-picture race. It needs no new m1n1. The panel power branch
`power/display-power-kmd` contains all three since 49ab5285. **Do not build an earlier one alone.**

**Who switches the picture on again?** In EXP3273 Windows committed the mode, programmed the picture and flipped, but sent
no "source visible" call in the 2.1 s before the reset. In the three later mode sets of that boot the call came within
0.1 ms of the programming. So at a wake it may never come, and a driver that waits for it stays black for ever.
- The driver therefore shows the source by itself when a mode was committed since the last visibility call, a flip came
  after that commit, and no visibility call came for 500 ms. A picture that Windows only programs does not count, nor
  does the recorded "off" order.
- **This is a deliberate departure.** Microsoft's text says that a hidden source is not scanned, and does not say whether
  a driver may end that by itself. We choose it because a black panel that needs a restart is worse.
- Limits: a picture already on the panel is not taken back when Windows destroys or moves it without hiding it first, as
  before the fix. If that show's swap fails while Windows has vertical syncs off, the retry waits until they are on again.
- `Wom1ShowAfterFlipMs` (REG_DWORD, same key as below, read at start) is the delay: absent = 500, 0 = off, at most 5000.
  If the run shows that Windows never sends the call at a wake, every wake costs these 500 ms, and a smaller value is the
  next thing to try.
**Do not switch the display off on 3119 again**; U2 starts with the new package.

`tools/lid_sleep/display-cycle.ps1` in the interactive session turns the display off. **After 60 s somebody presses a key.**
The script then runs on and logs each display state plus the driver's receipt. The user's lock screen may appear.
`tools/lid_sleep/display_power_gate.py LOG --step ...` gives the verdict.
- Nobody at the machine: do not start U2. The way out over SSH is `shutdown /r /t 0`, which leaves "on" untested.
- Hands-free wake: none. A wake timer, and so a task with WakeToRun, wakes the processor but
  [cannot turn on the display](https://learn.microsoft.com/windows-hardware/design/device-experiences/modern-standby-wake-sources).
  Tried in EXP3273 without effect: a display request from SSH, and a bare connection to the Remote Desktop port. Connecting the charger should light the display (Microsoft's wake list) but needs a hand too.

Set the value, then restart Windows (it is read when the scan-out starts):
```
reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters" /v Wom1DisplayPower /t REG_DWORD /d 1 /f
```

| Step | m1n1 | GPU package | Value | Question | PASS |
|---|---|---|---|---|---|
| U2a | standing | standing | - | does the standing driver survive display off / on at all? | **done, FAILED** (EXP3273) |
| U2b-1 | standing | new | absent, `Wom1BlackOnHide` 0 | is there a picture on wake, and who switched it on? | GPU line's own package gate, `--step off --black off`, then the checks below |
| U2b-2 | standing | new | absent, `Wom1BlackOnHide` deleted | black while off, a clean picture on wake? | `--step off`, then the checks below |
| U2c | standing | new | 1 | does Windows send the monitor off and on, and in which order? | `--step observe` |
| U2d | **dp-on** | new | 1 | dark for 60 s and back | `--step cycle`; host log has "CAP_DISPLAY_POWER advertised" and **no** "display-power fail-safe" line |
| U2e | dp-on | new | 2 | does the panel come back without Windows? | `--step lease`; host log: "display-power fail-safe lit the panel ... after" 20000 to 21000 ms |

- **Order of U2b**, two key presses in each of the two cycles:
  1. Before the first restart with the new package: `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters" /v Wom1BlackOnHide /t REG_DWORD /d 0 /f`.
     Leave `Wom1ShowAfterFlipMs` absent (fallback on). Check after the restart that the receipt has Enabled 0 and
     ShowDelayMs 500.
  2. U2b-1. The old picture stays on the panel while off; that is expected here. The gate prints who showed the source:
     "shown by Windows' visibility call" or "shown by the driver, N ms after the flip". Write that line into the report.
  3. If it passed: `reg delete "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters" /v Wom1BlackOnHide /f`, then
     **restart Windows once**. The value is read only when the scan-out starts; without the restart U2b-2 repeats U2b-1.
     Check Enabled 1 and Ready 1.
  4. U2b-2.
- **Each cycle is off, wake, desktop, off, wake:** run `display-cycle.ps1`, press the key, use the desktop for some seconds
  (open a window, move it), then run the script a second time. The second "off" starts from a picture that the driver may
  have shown by itself, a state that the first one does not have. Run the gate after **each** of the two.
  - Before each run and about 30 s after the display went off, read over SSH (read only):
    `reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters" /v Wom1HiddenSourceReceipt`.
    ForcedShows is DWORD 15 counted from 0, hex digits 121 to 128, low byte first.
  - **Stop if ForcedShows rises while the display is off:** the driver then lights a panel that Windows switched off.
    Set `Wom1ShowAfterFlipMs` 0, save the receipts and restart.
  - After each wake write down ForcedShows, LateShowCalls, LastShowWaitMs, BlackTimeouts, BlackFailures, HeldFailures and
    HeldDropped (the gate prints them), and save `Wom1MpoTiming`.
- **U2b checks**, for the hidden-source fix:
  1. Eye: in U2b-2 the panel is black while off, and in both the first picture after the key press is clean.
  2. The gate judges every step on this: `Wom1GpuReset` unchanged, the same dwm.exe process, display off and on seen by the
     callback. No event 4101 proves nothing: EXP3273 had a reset without one. Event 117 is logged but not judged, because
     Windows announces reports of earlier days again at a wake.
  3. `Wom1HiddenSourceReceipt` in the device's key, 18 DWORDs: Version 2, Bytes 72, Enabled, Ready, BlackSwaps,
     BlackLatches, BlackFailures 0, BlackTimeouts 0, HiddenFlips, HiddenBusy, HeldShown, HeldFailures 0, HeldDropped,
     ShowDelayMs, ShowCalls (Windows' call came), ForcedShows (the driver showed it), LateShowCalls (the call came after
     that), LastShowWaitMs. The counters run since the driver's start, so `display-cycle.ps1` logs them before and after,
     and the gate judges the difference: HiddenFlips and one of the two kinds of show must have grown.
     HiddenFlips 0 means that the failing order did not occur, so the run proves nothing.
     Proof by number, in `Wom1MpoTiming`: the wake's flip (kinds 1 and 4) is followed within a frame by kind 9 with the same
     PresentId. On 3119 there was only kind 7, 2.1 s later, after the reset.
  4. The panel does not stay black after the wake. If it does for 5 s and SSH works, save the receipts, then restart.
- First use of a 64x64 square as the only layer (U2b-2). If m1n1 or the display refuses it, BlackFailures counts up to 3
  and the old picture stays, but without the top plane.
- Order matters: U2c decides whether U2d can work. If Windows never sends the monitor off (`ChildCalls 0`), stop; the
  driver then has to listen to the source visibility instead. This "off" half needs no key: the receipt can be read over
  SSH while the display is off, and an ordered restart ends the step.
- **Open question for U2d:** the driver renews the lease from a 5 s kernel timer. If Windows delays that timer in standby
  by more than 15 s, m1n1 lights the panel behind the closed lid. It shows as `LeasesLost` or a fail-safe line in U2d.
  Leave the display off for 5 min at least once.
- U2e needs no hang: value 2 leaves the lease alone. Do not go on to A2 with the panel change before U2e passed.
- **Stop line:** display-cycle exit 2 or 3, a bugcheck, a GPU reset or a new dwm.exe, event 4101, `ForcedOns`, `SwapTimeouts` or `Unexpected` above 0,
  or the word FAILED in the fail-safe line.
- **Recovery:** delete the value and restart. If there is no picture and no SSH after 3 min: guest reset, then the
  standing m1n1 750619fa. The value does nothing there, so one boot of the standing image is always a way back.
- Registers show that the swap was shown, not that the light is out. **Only an eye can confirm the light:** Pavel looks
  once during U2d (1 minute, can be combined with A1).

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
- Panel light behind the closed lid: off if U2d and U2e passed and value 1 is set, otherwise it stays lit, which is not a
  failure of A2.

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
| 506 and 507, no picture | the GPU driver does not come back | the U2 step that covers it |

## 6. For Pavel
1. After A2 passes: should the lid stay on for good, with Windows' normal action (sleep)?
2. Later, not now: one SMC key write, `NTAP` = 1 at start and 0 at stop. It makes the SMC announce lid and power key by
   interrupt instead of being asked twice a second. Needed only when AppleSmc itself should sleep. Asahi does this at
   every start. No other SMC write is planned.

## PORTABILITY
- `MSLD` and `bHLD` are read by name, and a machine without a lid simply has no lid (Asahi does the same).
- The Windows side has no Apple constant. Nothing here depends on the M1: an M4 Pro needs only the SMC base address from
  its own table.
- Panel dark: the GPU driver knows only our broker's command, no Apple number. The clear swap in m1n1 is written for the
  firmware interface 13.5 that J313 uses; another machine or firmware needs its own record layout, as for presents.
