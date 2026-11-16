# Audio — preregistered run sheets (built 2026-11-17, NOT yet run)

Copy a sheet into `investigation/EXPERIMENTS.md` only when it is actually
scheduled: next free EXP id, `date -u`, real m1n1/Mu/package hashes from the
files (recorded below from tool output). Hardware audio work is gated on the
GPU result and on the bench owner. No sheet here can energize the speakers:
SDZ is driven low by m1n1 from M0 on, no speaker code exists in the driver.

Order and boots (one operator-free launcher boot each, recovery = bench pair):

| # | Sheet | Single variable vs previous | Boots |
|---|---|---|---|
| 1 | AUDIO-A0 | none (read-only proxy script) | 0 (at `Running proxy`, before the M0 launch) |
| 2 | AUDIO-M0 | m1n1 bench 6a9c2435 -> M0 39eaef6d | 1 |
| 3 | AUDIO-A1 | m1n1 M0 -> A1 cb012359 | 1 |
| 4 | AUDIO-H0 | Mu MUCPC001 -> MUAUD001 e104c59c (m1n1 A1) | 1 |
| 5 | AUDIO-H1 | install AppleAudio 1caadb20 in the H0 boot | 0 (live install) |
| 6 | AUDIO-H2 | m1n1 + driver DART broker (not built yet) | 1 |

Artifacts (`/Volumes/pwdev/public_windows/.local/handoff/night-20261117/`):
- m1n1 (`drv-audio-m1n1/`, branch audio/platform-init af98fc78 on bench 54c329a4; build
  procedure reproduces bench 6a9c2435 bit for bit):
  - M0 `m1n1-audio-m0-af98fc78.macho` 39eaef6db7485a3b0e928d37ccf9ecd2ff513951a2883afc6dd9578af31ebd27
  - A1 `m1n1-audio-a1-af98fc78.macho` cb012359788c4af974ea4f2357bec32e21dc5679f8d2355d8ba5b6f62c40ffc5
- Mu (`drv-audio-mu/`): MUAUD001 `J313_EFI-muaud001.fd` e104c59c4cdccd25ce9082d98b63081bcaf9e42ca3e6421738d18a3869923a57
  (= MUCPC001 + Device AUDI only; DSDT diff verified)
- Package (`drv-audio-pkg-1caadb20/`, signed 35F48BAE):
  AppleAudio.sys ad6b2e466e20776c62ec4e177c19acdd3dcc7d463778eb17b3ced59cb618615b,
  AppleAudio.inf 50a9551d2a0bc38d1eb51318694b6a18d13d7ba69b89ae2e44851d36daca5124,
  appleaudio.cat 60a83313e81a1ee47e96525fb8654893648cb2c6ab7b55cbdff2273ce7fa14d6

Recovery for every sheet: bench pair m1n1 6a9c2435 + Mu MUCPC001 d9fe3a34
(BENCH-M1N1.json); with a package installed first
`pnputil /disable-device "ACPI\APPL0006\0"` then `pnputil /delete-driver <oemNN.inf> /uninstall`.
**Never boot MUAUD001 with the AppleAudio package installed on an m1n1 other than A1** (the
driver's first I2C access would hit unmapped/unpowered MMIO).

---

## AUDIO-A0 — read-only ADT/PMGR inventory
- WHY THIS HYPOTHESIS: (1) every audio address/IRQ in config/j313-audio.json comes from the
  Asahi DT, not this machine's ADT; (2) the power-gate list used by A1 (mca-switch, admac-sio,
  dart-sio, i2c3) is inferred, not observed; (3) the NCO reference (900 MHz) is the DT value.
- Hypothesis: live ADT equals the contract; gates and PS values are recorded.
- Variable: none. Command at `Running proxy`:
  `PYTHONPATH=<m1n1>/proxyclient python3 tools/audio_a0_inventory.py --machine j313 --out .local/experiments/EXP<n>-audio-a0/a0.json`
- Expected: `A0_MISMATCHES 0`, `A0_DONE`. Failure: any mismatch -> fix config, regenerate,
  rebuild A1/MUAUD001 before A1. The script reads only ADT + PMGR PS registers.

## AUDIO-M0 — m1n1 holds the speaker SDZ line low
- WHY: (1) both amps share SDZ = AP GPIO 181; (2) the protection design needs a guard below
  Windows (DESIGN.md 4.2); (3) M0 is inert for everything else (host test: one action).
- Variable: m1n1 6a9c2435 -> M0 39eaef6d; Mu MUCPC001; packages unchanged.
- Expected: log `HV: audio platform flags=1 actions=1 failed_mask=0x0 SDZ(pin 181)=0`; Windows,
  SSH, input, GPU as before; post-exp-gate PASS.
- Failure: missing/other log line, boot change or perf drop > 2 % -> recovery bench pair.

## AUDIO-A1 — m1n1 audio platform init
- WHY: (1) A0 confirmed the nodes; (2) audio blocks need ps_audio_p etc. before any access;
  (3) MCA muxes are set only on the Linux kboot path today (clk.c), not on our HV path.
- Variable: m1n1 M0 -> A1 cb012359.
- Expected: `HV: audio platform flags=3 actions=14 failed_mask=0x0 SDZ(pin 181)=0`; boot as M0;
  optional proxy read after A0-style session: PS registers of the gates read "on".
- Failure: failed_mask != 0 (bit = action index) -> recovery, record which domain; hang -> recovery.

## AUDIO-H0 — ACPI device only
- WHY: (1) MUAUD001 differs from MUCPC001 only by Device AUDI (iasl diff); (2) AUDI memory does not
  overlap APPL0001's ranges; (3) no driver binds APPL0006 yet.
- Variable: Mu MUCPC001 -> MUAUD001 (m1n1 A1).
- Expected: `ACPI\APPL0006\0` present, Code 28; `pnputil /enum-devices` otherwise identical.
- Failure: resource conflict / boot change -> MUCPC001.

## AUDIO-H1 — AppleAudio installed (DMA broker closed)
- WHY: (1) H0 passed; (2) driver fails closed on any `_CRS`/AMID deviation and cannot start DMA
  without the broker; (3) probe only reads DEVID and writes the codec init/mute plan.
- Variable: install package 1caadb20 (live, in the H0 boot).
- Expected: device started (no problem code), endpoint "Headphones" listed; playing a sound
  fails cleanly (no audio, no bugcheck); setupapi shows the signed package.
- Failure: Code 10/31 -> setupapi.dev.log + `Get-PnpDeviceProperty` problem status; bugcheck ->
  dump first, then recovery (disable devnode, delete driver).

## AUDIO-H2 — first sound on headphones (needs M5 broker, not built)
- Expected: 10 s 1 kHz tone at -20 dBFS on wired headphones at 20 % volume; ADMAC IRQ ~100/s;
  speakers silent (SDZ low). Sheet completed when the broker artifacts exist.
