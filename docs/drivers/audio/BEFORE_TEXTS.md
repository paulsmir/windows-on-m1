# Audio — preregistered run sheets (built 2026-11-17 rev 10, NOT yet run)

Copy a sheet into `investigation/EXPERIMENTS.md` only when it is actually
scheduled: next free EXP id, `date -u`, real m1n1/Mu/package hashes from the
files (recorded below from tool output). Hardware audio work is gated on the
GPU result and on the bench owner. No sheet here can energize the speakers:
SDZ is driven low by m1n1 from M0 on, no speaker code exists in the driver.

Order and boots (one operator-free launcher boot each, recovery = bench pair):

| # | Sheet | Single variable vs previous | Boots |
|---|---|---|---|
| 1 | AUDIO-A0 | none (read-only proxy script) | 0 (at `Running proxy`, before the M0 launch) |
| 2 | AUDIO-M0 | m1n1 integration flags-off (INT-0) -> M0 audiosdz 9603622a | 1 |
| 3 | AUDIO-A1 | m1n1 M0 -> A1 audioplat 7acbf57f | 1 |
| 4 | AUDIO-H0 | Mu MUCPC001 -> MUAUD003 22e6854d (m1n1 A1) | 1 |
| 5 | AUDIO-H1 | install AppleAudio 0.1.10.0 (18619654) in the H0 boot, no playback; plug/unplug jack | 0 (live install) |
| 6 | AUDIO-H2 | play a 10 s 1 kHz -20 dBFS tone (tools/audio/audio_tone.ps1) | 0 (same boot) |
| 7 | AUDIO-M1 | plug a 4-pole headset instead of plain headphones (headset type detection) | 0 (same boot) |
| 8 | AUDIO-M2 | record 10 s from "Headset Microphone" (tools/audio/audio_record.ps1) | 0 (same boot) |
| 9 | AUDIO-M3 | record while the tone plays (full duplex on the shared link) | 0 (same boot) |

Artifacts (worktree `.local/handoff/night-20261117/`, rev 3 - GSIV move 2026-11-17: the audio
routes and AUDI interrupts are 963/964 from the architect registry; 889 was the AGX scanout vINTID):
- m1n1 `drv-audio-m1n1-gsiv963-28b6ab09/` (branch audio/int-gsiv963 28b6ab09 = integration/all-flags
  628318e7 [audio hooks behind the flags, audio route-table rows] + the vINTID move; integration
  build procedure and bench make flags):
  - flags-off untagged `m1n1-audio-28b6ab09-off-untagged.macho`
    55bc0f7123cb20ab5ac4838d362224259ad5a88f2fe5f8d1caabc69102506e82 = the integration flags-off
    build bit for bit (the move changes nothing without the flags)
  - M0 `m1n1-audio-28b6ab09-audiosdz.macho` 9603622a29f099e9d913b67ab14d626fb7220fd188f51577b67e302ad4d18d07
    (vs integration audiosdz 80279439: only the 16 version-tag bytes differ)
  - A1 `m1n1-audio-28b6ab09-audioplat.macho` 7acbf57fa5da850131bc43ab87d5104d62e74ada0755425bf82571dde5b0c4eb
    (vs integration audioplat cedae6c0: tag bytes + the two MOVZ immediates 889->963, 890->964)
- Mu `drv-audio-mu-muaud003/`: MUAUD003 `J313_EFI-muaud003.fd`
  22e6854d2f1bc66c9f1e027e3893069eaccdf270bb13a09f233798642dd27ce8 (= MUCPC001 + Device AUDI; DSDT vs
  MUAUD002: only the two Interrupt values 0x379->0x3C3, 0x37A->0x3C4; DSDT aml eef14438)
- NOT to be staged (889/890 collide with the AGX scanout vINTID 889 / AGX0 GSIV 889): MUAUD002
  5a4fffc1, MUAUD001; m1n1 audio/platform-init builds M0 bb538bf3 and A1 0f58acd4 (and the earlier
  3075a163/af98fc78 builds; that branch also called the audio object from always-linked code, so its
  flags-off image was not the bench image); integration audioplat cedae6c0 (889 routes); AppleAudio
  0.1.9.0 and earlier (machine table with 889/890).
- Package `drv-audio-pkg-18619654/` (AppleAudio 0.1.10.0, commit 18619654: 0.1.9.0 + machine table
  vINTIDs 963/964; /W4 /WX clean; signed 35F48BAE; Inf2Cat 0/0; git archive tar
  83e4e4f47c14a60e1480746e00d9229267ec2218117bd008ae76b9b6fb4a2f9f):
  AppleAudio.sys 3de1c9d2062222faa36dbdf4163f7576fec33415dedbf0e15572ddb98c1e06a3,
  AppleAudio.inf d31db60ba45e13a00e4bd24e9aad623569d56e49646f63badaea0957a16f12ee,
  appleaudio.cat 8969df4c1834f372d161cfe0f019dc22a9c3e583d05fef7b4b38ffd89dc44cdb
- (superseded) `drv-audio-pkg-3ecf15a1/` AppleAudio 0.1.9.0 and every earlier package.

Recovery for every sheet: bench pair m1n1 6a9c2435 + Mu MUCPC001 d9fe3a34
(BENCH-M1N1.json); with a package installed first
`pnputil /disable-device "ACPI\APPL0006\0"` then `pnputil /delete-driver <oemNN.inf> /uninstall`.
**Never boot MUAUD003 with AppleAudio installed on an m1n1 other than A1 7acbf57f** (the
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
- Variable: m1n1 integration flags-off (INT-0) -> M0 audiosdz 9603622a; Mu MUCPC001; packages unchanged.
- Expected: log `HV: audio platform flags=1 actions=1 failed_mask=0x0 SDZ(pin 181)=0`; Windows,
  SSH, input, GPU as before; post-exp-gate PASS.
- Failure: missing/other log line, boot change or perf drop > 2 % -> recovery bench pair.

## AUDIO-A1 — m1n1 audio platform init
- WHY: (1) A0 confirmed the nodes; (2) audio blocks need ps_audio_p etc. before any access;
  (3) MCA muxes are set only on the Linux kboot path today (clk.c), not on our HV path.
- Variable: m1n1 M0 -> A1 audioplat 7acbf57f (routes 626->963, 630->964).
- Expected: `HV: audio platform flags=3 actions=16 failed_mask=0x0 SDZ(pin 181)=0`; boot as M0;
  failed_mask bit 6 = audio DART locked at entry -> stop here (H2 impossible with this DMA model);
  optional proxy read after A0-style session: PS registers of the gates read "on".
- Failure: failed_mask != 0 (bit = action index) -> recovery, record which domain; hang -> recovery.

## AUDIO-H0 — ACPI device only
- WHY: (1) MUAUD003 differs from MUCPC001 only by Device AUDI (iasl diff), whose interrupts are the
  registry GSIVs 963/964 (no other line's GSIV, contract test); (2) AUDI memory does not
  overlap APPL0001's ranges; (3) no driver binds APPL0006 yet.
- Variable: Mu MUCPC001 -> MUAUD003 (m1n1 A1).
- Expected: `ACPI\APPL0006\0` present, Code 28, its resources show IRQs 963/964; AGX0 keeps 889;
  `pnputil /enum-devices` otherwise identical.
- Failure: resource conflict / boot change -> MUCPC001.

## AUDIO-H1 — AppleAudio 0.1.10.0 installed, no playback, jack detection
- WHY: (1) H0 passed; (2) the driver fails closed on any `_CRS`/AMID deviation, a locked DART or a
  buffer outside identity RAM; (3) start only reads the codec DEVID and writes the init/mute plan; no
  DMA happens before a stream runs.
- Variable: `pnputil /add-driver AppleAudio.inf /install` (package 18619654), live in the H0 boot.
- Expected: `ACPI\APPL0006\0` started (no problem code), endpoint "Headphones" listed (Get-PnpDevice
  -Class AudioEndpoint); m1n1 log silent (no DART/SError lines). Jack: nothing plugged -> endpoint
  "unplugged"; operator plugs wired headphones -> "active" within ~1 s (500 ms poll); unplug ->
  "unplugged" (Get-PnpDevice -Class AudioEndpoint status before/after). A second endpoint
  "Headset Microphone" exists and stays "unplugged" with plain 3-pole headphones.
- Failure (jack): state never changes -> TSRS_PLUG_STATUS / ts-inv wrong; record, and run H2 only
  with headphones plugged and the endpoint "active".
- Failure: Code 10 -> setupapi.dev.log + problem status (codec DEVID mismatch / I2C timeout / AMID);
  bugcheck -> dump first, then recovery.

## AUDIO-H2 — first sound on wired headphones
- WHY: (1) H1 passed (device + endpoint up); (2) DART stream 2 encodings and enable plan match m1n1
  dart.c (host oracle); (3) MCA/NCO/ADMAC/CS42L83 plans match the Asahi sequences (host tests).
- Variable: run `tools/audio/audio_tone.ps1` in the interactive user session (arm-task wrapper);
  wired headphones plugged in by the operator BEFORE the run, Windows endpoint volume 50 %,
  headphones held a few cm off the ear for the first second. Level by construction
  (AUDIT_0.1.x.md section 2): mixer at mute until data flows, then a 3 dB / 2 ms ramp to the
  machine ceiling -20 dB; tone -20 dBFS -> -40 dBFS at the DAC before the Windows volume.
- Expected: `AUDIO_H2_PLAYED ~10`, tone audible (moderate, not loud) in the headphones, no click at
  start/stop; device still Started; speakers silent (SDZ low, no speaker path).
- Failure classes: silence + PLAYED -> read `AdmacErrTx` under Device Parameters (non-zero = ADMAC
  channel error: DART/ring fault, stream stopped muted) and `RestoreFailTx` (a failed restore), then
  dump MCA/NCO/ADMAC registers (debug follow-up); DART fault or
  SError in the m1n1 log -> DART not ownable (locked or other stream state) -> recovery, record;
  PLAY_FAILED -> stream creation status from the ACX trace.
- Operator action: plug wired headphones, report audibility (one sentence).

## AUDIO-M1 — headset type detection (4-pole headset)
- WHY: (1) H1/H2 passed: tip sense, codec I2C, link and render DMA work; (2) the detection sequence
  is cs42l42_init/process_hs_type_detect with the field layout of the local cirrus header, host-tested;
  (3) the only new inputs are the HSBIAS 2.7 V ramp and the polled sticky HSDET_AUTO_DONE.
- Variable: operator unplugs the plain headphones and plugs a 4-pole CTIA headset (e.g. wired
  phone earbuds with a mic), same boot, 0.1.10.0 installed.
- Expected: within ~2 s endpoint "Headset Microphone" -> active, "Headphones" stays active;
  `Device Parameters` of `ACPI\APPL0006\0`: HsDetResult 0, HsMic 1, HsDetStatus & 3 = 0 (CTIA) or 1
  (OMTP). Re-plug plain headphones -> mic endpoint unplugged, HsMic 0, HsDetStatus & 3 = 2.
- Failure split: HsDetResult 0xC00000B5 (STATUS_IO_TIMEOUT) -> H-J2a rejected (the sticky bit does
  not latch while masked): next build unmasks HSDET_AUTO_DONE in CODEC_INT_MASK and polls the same
  sticky, nothing else; HsDetResult 0 with type 2/3 on a known headset -> manual fallback needed
  (U-J2b); device problem code or bugcheck -> dump first, then recovery. Headphone playback must
  keep working in every case (fail closed to "no mic").
- Note: hsbias_ramp_ms 250 / hsdet_timeout_ms 500 are NOT FROM SOURCE conservative bounds
  (config/j313-audio.json `hsbias_timing_source`); a longer ramp only delays detection.
- Operator action: swap headphones for a headset once, then back; say which headset (brand/type).

## AUDIO-M2 — headset microphone capture
- WHY: (1) M1 passed (mic detected, bias on); (2) MCA RX conf/port values match m1n1 audio_capture.py
  (RX port 4 for port 2) and the RX path differs from render only by the SERDES block, RX SRAM and
  the odd ADMAC channel 3 (host tests); (3) capture packets live in IOVA slots 2..3, never shared
  with render.
- Variable: run `tools/audio/audio_record.ps1` (arm-task wrapper, interactive session) with
  "Headset Microphone" as the default capture endpoint; the operator is silent for the first 5 s and
  speaks into the headset mic for the last 5 s (counts aloud).
- Expected: `AUDIO_M_DONE`, samples = 960000 (10 s x 48 kHz x 2), SECOND_HALF rms_dbfs at least
  10 dB above FIRST_HALF and below -1 dBFS peak; device still Started; m1n1 log silent.
- Failure classes: RECORD_FAILED (MCI open/record) -> stream creation status (ACX trace);
  all-zero samples (rms -200) -> RX SERDES/ADMAC RX not moving data -> dump MCA RX status + ADMAC
  ch3 registers; both halves equal noise -> ADC/ASP TX slot mapping; DART fault in m1n1 log ->
  capture slots mapping -> recovery, record.
- Operator action: stay silent 5 s, then count aloud for 5 s (prompted by the script start time).

## AUDIO-M3 — full duplex on the shared link
- WHY: (1) M2 passed; (2) the link is refcounted: the second user only joins at the same rate,
  render joining unmutes the HP output, the last user tears the link down (host-checked source
  rules); (3) both ADMAC channels share one IRQ line, the ISR acknowledges both.
- Variable: `tools/audio/audio_record.ps1 -PlayTone` (the H2 tone WAV plays on "Headphones" while
  recording from "Headset Microphone"), headset on the desk (not on the ears), Windows volume 50 %.
- Expected: tone audible for ~10 s, `AUDIO_M_DONE`, both halves non-silent (rms > -70 dBFS:
  acoustic/electrical crosstalk of the tone), device Started; after the run both endpoints idle
  and a second H2 tone still plays (link torn down and rebuilt cleanly).
- Failure classes: tone glitches only during capture -> shared-IRQ drain or link refcount;
  STATUS_DEVICE_BUSY in the ACX trace -> rate mismatch between endpoints (set both to 48 kHz);
  second H2 silent -> link teardown order -> recovery, record.
- Operator action: report whether the tone was continuous.
