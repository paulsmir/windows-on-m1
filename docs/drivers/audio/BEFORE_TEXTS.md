# Audio — preregistered run sheets (built 2026-11-17 rev 4, NOT yet run)

Copy a sheet into `investigation/EXPERIMENTS.md` only when it is actually
scheduled: next free EXP id, `date -u`, real m1n1/Mu/package hashes from the
files (recorded below from tool output). Hardware audio work is gated on the
GPU result and on the bench owner. No sheet here can energize the speakers:
SDZ is driven low by m1n1 from M0 on, no speaker code exists in the driver.

Order and boots (one operator-free launcher boot each, recovery = bench pair):

| # | Sheet | Single variable vs previous | Boots |
|---|---|---|---|
| 1 | AUDIO-A0 | none (read-only proxy script) | 0 (at `Running proxy`, before the M0 launch) |
| 2 | AUDIO-M0 | m1n1 bench 6a9c2435 -> M0 bb538bf3 | 1 |
| 3 | AUDIO-A1 | m1n1 M0 -> A1 0f58acd4 | 1 |
| 4 | AUDIO-H0 | Mu MUCPC001 -> MUAUD002 5a4fffc1 (m1n1 A1) | 1 |
| 5 | AUDIO-H1 | install AppleAudio 0.1.2.0 (231acc11) in the H0 boot, no playback; plug/unplug jack | 0 (live install) |
| 6 | AUDIO-H2 | play a 10 s 1 kHz -20 dBFS tone (tools/audio/audio_tone.ps1) | 0 (same boot) |

Artifacts (worktree `.local/handoff/night-20261117/`, rev 2; the rev-1 builds af98fc78 /
MUAUD001 / 1caadb20 in the base checkout's `.local/handoff/night-20261117/` are superseded):
- m1n1 `drv-audio-m1n1-50c0afe7/` (branch audio/platform-init 50c0afe7 on bench 54c329a4; build
  procedure reproduces bench 6a9c2435 bit for bit):
  - M0 `m1n1-audio-m0-50c0afe7.macho` bb538bf3e56abfb948b88ce5db73a727f3ee205eff3d9e0005fd01eee29cfcd1
  - A1 `m1n1-audio-a1-50c0afe7.macho` 0f58acd4f06a01fd21f6122dcf829c684ade5ec4b225016acdb222e4384b8485 (A1 also turns DART stream 2 off at entry)
- Mu `drv-audio-mu-muaud002/`: MUAUD002 `J313_EFI-muaud002.fd`
  5a4fffc114fd152384eee402f1ff2ebacb63bf9392b02b93b573e10c6d469a67 (= MUCPC001 + Device AUDI only)
- Package `drv-audio-pkg-231acc11/` (AppleAudio 0.1.2.0: driver-owned DART stream 2 + tip-sense jack
  detection, signed 35F48BAE, Inf2Cat 10_NI_ARM64 0 errors/0 warnings; git archive tar
  cf94b469218fb0eff3b247b0cfef3b8e2b9d55ca6286f0c70cd681b68ede74ff):
  AppleAudio.sys 5ed49f42eec96df8daeff58e760d8cd95f049e5e10945a54ace93afc266ac395,
  AppleAudio.inf 777438154fe20e913669a64133f597d4d11788f294dbccc4c52127da51e13261,
  appleaudio.cat 690b449b6c9782e2768a25f21dadd2b449689baeb3f032b1a83809e2003e3336
  (0.1.1.0 / 90f38450 superseded)

Recovery for every sheet: bench pair m1n1 6a9c2435 + Mu MUCPC001 d9fe3a34
(BENCH-M1N1.json); with a package installed first
`pnputil /disable-device "ACPI\APPL0006\0"` then `pnputil /delete-driver <oemNN.inf> /uninstall`.
**Never boot MUAUD002 with AppleAudio installed on an m1n1 other than A1 50c0afe7** (the
driver's first I2C/DART access would hit unmapped/unpowered MMIO).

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
- Variable: m1n1 6a9c2435 -> M0 bb538bf3; Mu MUCPC001; packages unchanged.
- Expected: log `HV: audio platform flags=1 actions=1 failed_mask=0x0 SDZ(pin 181)=0`; Windows,
  SSH, input, GPU as before; post-exp-gate PASS.
- Failure: missing/other log line, boot change or perf drop > 2 % -> recovery bench pair.

## AUDIO-A1 — m1n1 audio platform init
- WHY: (1) A0 confirmed the nodes; (2) audio blocks need ps_audio_p etc. before any access;
  (3) MCA muxes are set only on the Linux kboot path today (clk.c), not on our HV path.
- Variable: m1n1 M0 -> A1 0f58acd4.
- Expected: `HV: audio platform flags=3 actions=16 failed_mask=0x0 SDZ(pin 181)=0`; boot as M0;
  failed_mask bit 6 = audio DART locked at entry -> stop here (H2 impossible with this DMA model);
  optional proxy read after A0-style session: PS registers of the gates read "on".
- Failure: failed_mask != 0 (bit = action index) -> recovery, record which domain; hang -> recovery.

## AUDIO-H0 — ACPI device only
- WHY: (1) MUAUD002 differs from MUCPC001 only by Device AUDI (iasl diff); (2) AUDI memory does not
  overlap APPL0001's ranges; (3) no driver binds APPL0006 yet.
- Variable: Mu MUCPC001 -> MUAUD002 (m1n1 A1).
- Expected: `ACPI\APPL0006\0` present, Code 28; `pnputil /enum-devices` otherwise identical.
- Failure: resource conflict / boot change -> MUCPC001.

## AUDIO-H1 — AppleAudio 0.1.2.0 installed, no playback, jack detection
- WHY: (1) H0 passed; (2) the driver fails closed on any `_CRS`/AMID deviation, a locked DART or a
  buffer outside identity RAM; (3) start only reads the codec DEVID and writes the init/mute plan; no
  DMA happens before a stream runs.
- Variable: `pnputil /add-driver AppleAudio.inf /install` (package 231acc11), live in the H0 boot.
- Expected: `ACPI\APPL0006\0` started (no problem code), endpoint "Headphones" listed (Get-PnpDevice
  -Class AudioEndpoint); m1n1 log silent (no DART/SError lines). Jack: nothing plugged -> endpoint
  "unplugged"; operator plugs wired headphones -> "active" within ~1 s (500 ms poll); unplug ->
  "unplugged" (Get-PnpDevice -Class AudioEndpoint status before/after).
- Failure (jack): state never changes -> TSRS_PLUG_STATUS / ts-inv wrong; record, and run H2 only
  with headphones plugged and the endpoint "active".
- Failure: Code 10 -> setupapi.dev.log + problem status (codec DEVID mismatch / I2C timeout / AMID);
  bugcheck -> dump first, then recovery.

## AUDIO-H2 — first sound on wired headphones
- WHY: (1) H1 passed (device + endpoint up); (2) DART stream 2 encodings and enable plan match m1n1
  dart.c (host oracle); (3) MCA/NCO/ADMAC/CS42L83 plans match the Asahi sequences (host tests).
- Variable: run `tools/audio/audio_tone.ps1` in the interactive user session (arm-task wrapper);
  wired headphones plugged in by the operator BEFORE the run, Windows volume <= 20 %.
- Expected: `AUDIO_H2_PLAYED ~10`, tone audible in the headphones; device still Started; speakers
  silent (SDZ low, no speaker path).
- Failure classes: silence + PLAYED -> dump MCA/NCO/ADMAC registers (debug follow-up); DART fault or
  SError in the m1n1 log -> DART not ownable (locked or other stream state) -> recovery, record;
  PLAY_FAILED -> stream creation status from the ACX trace.
- Operator action: plug wired headphones, report audibility (one sentence).
