# Keyboard backlight — hardware plan (not run)

Preconditions: the architect session opens the bench (GPU within 5 % of macOS);
GPU work keeps priority; each run gets an `investigation/EXPERIMENTS.md` BEFORE
and AFTER entry with a fresh EXP id (`date -u` stamps). No new m1n1 is needed;
KB1 uses the current known-good m1n1 at `Running proxy`.

## KB1 — FPWM1 from the m1n1 proxy (first experiment)

**BEFORE (draft for EXPERIMENTS.md)**

- ID: EXPnnnn-KB1, UTC: <date -u at preregistration>.
- WHY THIS HYPOTHESIS:
  1. Live J313 ADT (`tests/fixtures/j313-kbd-backlight-adt.json`): `/arm-io/fpwm` at
     0x235044000, child `kbd-backlight` channel 0 at 25 kHz, PMGR FPWM1 id 0x25 with PS
     register 0x23B7001E0 and no parent domain.
  2. macOS 15.7.8 J313 `AppleS5L8920XFPWM::startPWM` writes ON to +0x1C, OFF to +0x18,
     then 0x4021 to +0x00; Asahi's J313 DT drives the same channel as `kbd_backlight`.
  3. The macOS live registry of the same driver family reports a 24 MHz input and
     high+low = 960 cycles at 25 kHz, matching period = 24 MHz / 25 kHz.
- Hypothesis: with FPWM1 PMGR-active, writing ON=337, OFF=623, CONTROL=0x4021 (level 128 of
  255 under the 70 % cap) lights the J313 keyboard backlight at about a third of full duty, and CONTROL=0 turns it off.
- Single variable: FPWM1 programming from the proxy (no guest, no Mu/m1n1/driver change).
- Repository: branch `claude/driver-kbd-backlight-833fd4`, root commit <hash>,
  m1n1 = current known-good recovery m1n1 (hash from its manifest), Mu: none loaded.
- Commands (proxyclient dir, `M1N1DEVICE` set):
  1. `python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313 --plan --light 128` (record output)
  2. `python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313 > kb1-read.json` (read-only)
  3. `python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313 --light 128 --hold 10 > kb1-light.json`
  4. Optional same run, if 3 passed: `--light 1`, `--light 255` (one each, 10 s hold).
- Expected checkpoint: step 2 prints the PS register and, if FPWM1 is active, CONTROL/OFF/ON;
  step 3 reads back CONTROL with bit 0 set and ON=0x151/OFF=0x26F, operator sees the backlight
  lit during the hold and dark after the stop.
- Failure criteria: PMGR does not reach ACTUAL=0xF within 100 ms (probe exits, nothing
  written to FPWM); read-back differs from the written values; no light within the hold;
  proxy stops responding (SError).
- Evidence paths: `kb1-read.json`, `kb1-light.json`, operator observation, UART log.
- Recovery: CONTROL=0 is part of the run; the probe restores the original PMGR target.
  If the proxy hangs: power-cycle the J313 (hold power), boot the normal recovery profile;
  nothing persistent was changed. Known-good artifacts are untouched (no image installed).
- Verdict rule: lit+dark as described = CONFIRMED (contract usable); otherwise
  REJECTED with the failing step, and Windows work (KB2) does not start.

Step 2 also answers unknown #1 (state at guest entry) as a separate read-only datum.

## KB2 — Windows driver (only after KB1 CONFIRMED)

- Single variable: Mu image with the generated `KBDL` device plus the AppleKbdBacklight
  package (the device alone is inert without a driver; the package alone has no devnode,
  so both are one experiment variable: "keyboard backlight stack present").
  If a stricter split is wanted: KB2a = Mu with `KBDL` only (expect `ACPI\APPL0005`
  enumerated, Code 28, `_PS0/_PS3` harmless), KB2b = package install.
- Expected: `ACPI\APPL0005\0` Status OK; `IOCTL_KBDBL_GET_STATUS` shows PowerState 0xF,
  HardwareFault 0, EffectiveLevel 90, ON 237/OFF 723; backlight lit; display off → dark;
  Settings → Dynamic Lighting lists the keyboard and its brightness slider changes it.
- Failure: SError/bugcheck at D0 (dump first), HardwareFault 1 (PSTA ≠ 0xF), no light.
- Recovery: `uninstall-driver.ps1`, previous Mu image (hash recorded), GPU-visible
  ordinary profile per AGENTS.md.

## KB3 — keyboard hotkeys and idle (only after KB2 CONFIRMED)

- Single variable: AppleInput package with `backlight_link.c` (SHA-256 of AppleInput.sys
  recorded at preregistration), AppleKbdBacklight unchanged from KB2.
- First, read-only: AppleInputDiag descriptor dump; confirm the Fn usage the parser
  expects (0x00FF/0xFF00:0x0003). If absent, hotkeys stay off by design and the run
  checks only that typing is unchanged.
- Expected: typing unchanged; Fn+F6 brightens and Fn+F5 dims in 16 steps; plain F5 still
  reaches Windows; `IdleTimeoutSeconds = 10` then 10 s without typing turns the backlight
  off and the next key turns it back on.
- Failure: any lost/stuck key, keyboard VHF state ≠ 3, bugcheck.
- Recovery: external USB keyboard; `Parameters\BacklightHotkeys = 0` and restart the
  device, or reinstall the previous AppleInput package (hash in the ledger).
