# Audio speakers: preregistered sheets S0-S4 (draft, 2026-11-17; NOT scheduled)

**Status:** none of these can run yet.
- **Prerequisites:** P1 (I2C1), P2 (SDZ guard page) and P3 (speaker circuit + sense DMA) from
  `SPEAKER_STAGE3.md` section 5 must exist and pass their own host tests.
- **Cross-review:** each sheet gets one before it is scheduled.
- **Order:** each sheet changes one variable against the previous one.
- **Base:** the audio sheets' end state (H-steps PASS, AppleAudio installed).

**Recovery for every S sheet:**
- set `SpeakerProtection` = 0 (or reinstall the default package; the INF writes 0);
- boot the m1n1 without `APPLE_AUDIO_SDZ_RELEASE` (SDZ held low by M0's guard);
- if the guest hangs, the m1n1 lease drops SDZ within LEASE_MS, then follow the A1 hang procedure
  on the operator card.

**Hearing and speaker safety:** no S sheet raises the user level above the one stated in it. The
model can only lower the level (SpAmpDvcReg = max attenuation of user and protection). Pavel stays at
the machine for S2 and later.

## S0: platform prerequisites, no amp access

- **WHY:** P1 and P2 are new m1n1 and Mu surface. Prove them read-only before anything can raise SDZ.
- **Variable:**
  - m1n1 A1 + P1 (I2C1 power + map) + P2 page, built without `APPLE_AUDIO_SDZ_RELEASE`;
  - Mu with I2C1 and the guard page in AUDI `_CRS`;
  - AppleAudio default build (no speaker code).
- **Expected:**
  - the A1 line lists the I2C1 power and map actions with failed_mask 0;
  - the guard page ID reads 'SDZG';
  - STATUS = LOW;
  - a CTRL = 1 write from a test tool returns DENIED(flag);
  - the SDZ pin word is unchanged (output, data 0);
  - H1/H2 still pass (headphones unaffected).
- **Failure:** any I2C1 action failed, a page fault, or SDZ data bit 1 -> recovery; no S1.

## S1: SDZ release, amps reset and held at the floor, no data

- **WHY:** S0 passed. The model's first hardware edges are SDZ_RELEASE, amp init, and AMP_DVC
  floor. Prove the amps answer on both buses, and that the volume register reads the floor before
  any ACTIVE.
- **Variable:**
  - m1n1 with `APPLE_AUDIO_SDZ_RELEASE`;
  - AppleAudio flag build, `SpeakerProtection` = 1;
  - the speaker stream is not opened.
- **Expected:**
  - with no stream the model issues nothing, so SDZ stays low;
  - a debug-only "prepare without run" trigger (P3 tooling) performs:
    - SDZ GRANTED;
    - both amps reset and configured;
    - PLAY_CFG2 read back = 0xc8 on both amps;
    - PWR_CTRL = shutdown;
  - on close, SDZ LOW;
  - no sound;
  - receipts: SpkLastStatus 0.
- **Failure:**
  - an amp NAK means the model faults and SDZ goes low (expected behaviour); record which bus;
  - SDZ high with an amp register not at the floor = invariant violation: stop the series.

## S2: sense mapping

- **WHY:** S1 passed. The model opens only on fresh V/I data, so the sense channel map (L I/V,
  R I/V = channels 0..3, slots imon 0/4, vmon 2/6) must be proven before the volume opens anywhere
  near audible.
- **Variable:** a 1 kHz tone on the left channel only, then on the right only, at user level -60 dB.
  The amp volume is max(user, protection limit), so it is at most -60 dB.
- **Expected:**
  - left tone: sense RMS on channels 0 and 1 is far above channels 2 and 3, and the reverse for the
    right tone;
  - computed power positive;
  - the protection stays PROTECTED;
  - the opening sequence is ACTIVE, then a fresh block (sequence > ACTIVE + 1), then AMP_DVC open;
  - the tone is barely audible.
- **Failure:**
  - channels swapped or V/I swapped: fix the machine table; no S3;
  - negative power: protection FAULT and SDZ low (expected fail-closed path); record it.

## S3: first sound at -30 dB or lower, with a live model trace

- **WHY:** S2 proved the sense map. The first audible output runs with the model trace recorded:
  per speaker coil and magnet temperature, gain limit, LOCKED / PROTECTED transitions.
- **Variable:** 10 s pink noise or a 1 kHz tone on both speakers at user level -30 dB.
- **Expected:**
  - audible;
  - the trace shows a modest temperature rise, a gain limit of 0 dB (far from the limits), and no
    LOCKED during playback;
  - after stop: floor, shutdown, SDZ low (by lease or close);
  - no amp latched fault.
- **Failure:**
  - any LOCKED during playback: sense gap, record the block sequence;
  - FAULT: record the reason; recovery.

## S4: sense-loss injection, lock within 250 ms

- **WHY:** S3 passed. The main protection path, sense loss while playing, is so far proven only
  offline.
- **Variable:** during an S3 playback, a debug-only injection stops the sense DMA (P3 tooling; flag
  build only).
- **Expected:**
  - AMP_DVC floor on both amps within 250 ms (lock_timeout 200 ms + the 50 ms timer period) after the last
    delivered block, measured from the glue's receipts (time of the last block, time of the floor
    write);
  - playback continues silently;
  - the volume reopens only after sense resumes and a block captured after the resume arrives.
- **Failure:** later than 250 ms, or any non-floor write while sense is stopped -> stop the series.
  The m1n1 lease is the last line of defence; record whether it fired.
