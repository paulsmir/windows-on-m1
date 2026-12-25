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
  - m1n1 with `APPLE_AUDIO_SDZ_RELEASE` (and P1: the grant's amp-bus condition, D6);
  - AppleAudio flag build with `SpeakerProtection` = 0 (the speaker model off: the driver arms B3 only then,
    `SpkB3Armed = (b3 == 1 && on != 1)`, so nothing else drives SDZ or the amps) and `SpeakerB3Prepare` = 1, both in
    the device key (`HKLM:\SYSTEM\CurrentControlSet\Enum\<AUDI instance>\Device Parameters`), set before the boot;
  - the speaker stream is not opened.
- **Expected:**
  - B3 runs once at the first D0 entry after PrepareHardware (one shot, consumed before any amp access), with
    SpkLock held: RELEASE (250 ms) -> per amp the init plan -> the floor -> read back -> SDZ pulse (mute written,
    DROP, 10 ms low, re-grant, 2 ms) -> SHUTDOWN -> DROP;
  - the amp buses are touched only after the grant (I2C1 brought up inside the adapter, F-A2);
  - expected read-back per amp (SpkB3Rcpt, judged by `d0-receipt-decode.ps1`, PASS/FAIL per register):

    | Register | Expected | Why |
    |---|---|---|
    | PAGE = 0x00 | 0x00 | the init plan's last page select |
    | PLAY_CFG2 = 0xc8 | 0xc8 | the lock floor (-100 dB), written in every build (the S ceiling 0x3c is louder, so the floor wins) |
    | PWR_CTRL = 0x02 | 0x02 | shutdown, V/I sense powered (the init plan's whole byte) |
    | pulse: PLAY_CFG2 written | 0xc9 | the mute value, one harmless listed write |
    | pulse: PLAY_CFG2 read after the re-grant | 0xc9 or 0x00 | 0xc9 = registers kept across a 10 ms SDZ low; 0x00 = the part reset (both are answers; record which) |

  - the receipt: step DONE, result OK, grants = drops (2 with the pulse), drops failed 0, gate refused plans 0,
    I/O failures 0; the decoder prints `B3 verdict: PASS`;
  - SDZ LOW at the end; no sound; never ACTIVE;
  - the flag build's other receipts (see "L7 and B3: what the flag build adds" in the B2 chain): AddStep 301 /
    AddStatus 0x0, no 302, `AdmacErrSpk` absent or 0.
- **Valid non-hardware outcomes (first-sound review B3 condition 3):** a RELEASE answered REFUSED with reason L_LATE
  (the 2 ms late-landing check on the fixed 250 ms grant) or any RETRY-class page answer is a safe outcome, not a
  hardware verdict: record it and run B3 once more.
- **After the run (before any other boot):** delete the one-shot switch, or B3 runs again at the next PrepareHardware:
  `Remove-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Enum\$((Get-PnpDevice -InstanceId 'ACPI\APPL0006*').InstanceId)\Device Parameters" -Name SpeakerB3Prepare`,
  then confirm it is absent (`Get-ItemProperty` shows no `SpeakerB3Prepare`).
- **Failure:**
  - any FAIL line or `B3 verdict: FAIL` -> stop the series, keep the receipt;
  - an amp NAK: the step and the bus are in the receipt; SDZ was dropped (expected behaviour);
  - SDZ high with an amp register not at the floor = invariant violation: stop the series.

## S-FS: first sound at S without sense (ceiling-only; first-sound review C2)

- **WHY:** B3 passed: the amps answer on both buses, the floor and the pulse read back as expected.  D11 allows the
  volume up to S (-30 dB below full scale) without sense data.  S3 cannot run yet (it needs S2's sense map); this
  sheet is the first sound actually planned.  The loudest the code can do: PLAY_CFG2 >= 0x3c (-30 dB) at PLAY_CFG0 <=
  0x0a (16 dBV), any signal, any duration: 8.1 mW sine / 16.25 mW square or DC into 4.9 ohm (SPEAKER_STAGE3 4.9).
- **Preconditions (all, before the run):**
  - C1: B3 = S1 passed on the same m1n1 and Mu images (`B3 verdict: PASS`, pulse answer recorded);
  - L7 passed; the recovery artifacts of the B3 run preserved;
  - C4 met by EXP2758: cluster-1 clock mux 1 = NCO 1 (H3) and TX_START bit 2 (channel 4) = 0 at "Running proxy"
    (H7); the firmware-left routing and NCO state are covered by `TestFromFirmwareState` (TRACK_B_HW_FACTS H4/H6);
  - the owner (Pavel) is at the machine with the stop word **"Stop"** agreed; the operator has the rollback below
    open.
- **Variable (one, against B3):** the speaker stream at the ceiling S.
  - m1n1: the RELEASE-level image of B3 (guard 4517081d or later, `APPLE_AUDIO_AMP_BUS`, A1 amp-bus action failure
    0); Mu: the SpeakerPrereq tables of B3.
  - AppleAudio built from this branch's head with `/p:AaSpeakerProtection=true /p:AaSpkStage=S` (`AaSdzL7Probe`
    absent or false; the builder's object check shows no probe symbol); version as the package build sets it.
  - Device key (`HKLM:\SYSTEM\CurrentControlSet\Enum\<AUDI instance>\Device Parameters`): `SpeakerProtection` = 1
    (the INF writes 0 at every install: set it after the install, then restart the device), `SpeakerB3Prepare`
    absent.
- **Receipts before any sound** (d0-receipt-decode.ps1):
  - `SpkCircuitRcpt step=522 status=0x00000000 (created)`; `AddStep` = 302, `AddStatus` = 0 (the circuit added
    with the switch on);
  - `SpkVolRcpt` StageId 1, CeilingCdb -3000;
  - `SdzGuardRcpt` v7: attached, FACTS level RELEASE, hard false, grants 0 (no SDZ before a stream runs: F2).
- **Order:**
  1. Before pressing play: set the Windows "Speakers" endpoint volume to its lowest non-muted step, then read
     `SpkVolRcpt`: AppliedCdb at or below -9000 (the element's Minimum is -96 dB = PLAY_CFG2 0xc0).  If the receipt
     shows no request yet, move the slider one step up and back down, and read again.  The default user level
     before any request is S itself, so nothing plays before this check passes.
  2. First pass at the lowest level: play a full-scale 1 kHz sine for 10 s.  The owner says "heard" or "not
     heard" and names any pop, click or buzz (at SDZ release, at ACTIVE, at stop: M13).  Stop playback.
  3. Read: `SpkAmpRcpt` - both amps PLAY_CFG2 0xc0 (or more attenuation), PLAY_CFG0 0x0a, PWR_CTRL 0x00 at the
     PERIODIC read and at the STOP read, LAT_INT0/1 equal to the baseline before ACTIVE (0x00 expected), faults 0,
     readFail 0, last result OK; `SdzGuardRcpt`: grants = drops, by_reason without REVOKE-class reasons, hard false,
     gate clamped 0 and refused 0; `PosRcptSpk` completions moving, StaleFullChunks 0; `AdmacErrSpk` 0.
  4. One step to S: endpoint volume 100 % (`SpkVolRcpt` AppliedCdb -3000).  Play the sine for 10 s, then music for
     30 s.  The owner reports what is heard.
  5. Read again: both amps PLAY_CFG2 **0x3c**, PLAY_CFG0 **0x0a**, PWR_CTRL **0x00** while playing, LAT_INT0/1 =
     baseline; the rest as in 3.
  6. Pause and resume five times (player pause/play, about 1 s apart): each pause gives the grant back (our DROP
     before the link stops, F2), each resume asks for a fresh grant; expected: no FAULT, `short_grants` 0, `hard`
     false, by_reason LINK_OFF 0, the model word in `SpkAmpRcpt` sdz=1 amp=ACTIVE after each resume.
  7. Headphones after the run (M12): the H1 tone with ForceJackPlugged.
- **Stop (any one ends the run: stop playback at once, then the rollback):**
  - the owner's stop word, or anything the owner calls loud;
  - any FAULT, REVOKE-class or HARD outcome in a receipt: `SdzGuardRcpt` hard, faults, revokes or a REVOKE-class
    by_reason; `SpkAmpRcpt` faults > 0 or last result FAULT / IO;
  - an unexpected read-back: PLAY_CFG2 below the expected code (louder), PLAY_CFG0 not 0x0a, PWR_CTRL not 0x00
    while playing, a latched bit that was not in the baseline;
  - gate clamped or refused > 0 (the model asked for more than the ceiling);
  - `StaleFullChunks` growing while nothing plays (a hung engine loops the last packets at <= S: F10).
- **Evidence for the level (C5, replaced):** the laptop stays closed, so there is no true-RMS reading at the
  terminals.  The evidence is (a) the amp read-back receipt proving the volume code and the gain step actually in
  both amps' registers while playing, (b) the first pass at the lowest level above mute before the one step to S,
  (c) the owner present with the stop word.  The absolute output level of the codes (TI's dBV meaning,
  SPEAKER_STAGE3 4.9 assumption 1) stays an assumption until the sense capture exists (S2).
- **Rollback:** stop playback; `SpeakerProtection` = 0 and restart the device (the model disabled: SDZ low through
  the teardown, the circuit not added); a hung guest: m1n1's lease drops SDZ within 250 ms + 50 ms, then the
  operator card's hang procedure; then reinstall the B3 package (or the default package); last resort the m1n1
  image without `APPLE_AUDIO_SDZ_RELEASE`.

## S-RCPT: silent receipts run (after EXP2770; FIRST_SOUND_EXP2770_ANALYSIS.md sections 5 and "EXP2772 receipts")

- **WHY:** EXP2770 played the S tone loud and harsh, and no receipt showed what the hardware was told.  These runs
  read it back with every value judged against EXP2770's plan and Linux's.
- **EXP2772 (package 0.1.12.17, the floor stage, shared pass only), what it showed and what it could not:**
  - the link side was read while running: the MCA cluster-1 and port words, the TX SERDES, NCO 1, ADMAC channel 4,
    the DART and the fetched PCM (a clean sine 0.1 dB below full scale, 24 valid bits MSB-aligned, no jump);
  - the four FAILs were table errors, not hardware deviations (DMA adapter bit 30 and ADMAC CHAN_CTL bits 16/18
    are bits nobody writes; slot 5 is used only with two ACX packets): table v2 below, explanations in the analysis;
  - **correction:** the earlier text of this sheet said the amps go ACTIVE at 0xc8 in the floor build.  They do
    not: at the floor the speaker model is evidence-only, SDZ needs a running sense capture, sense is not built, so
    no release is asked (SdzGuardRcpt grants 0), the amps stay unpowered and SpkAmpRcpt v2 stays empty.  The amp
    side needs the stage-S build (ceiling-only mode releases SDZ without sense).
- **Next run (package 0.1.12.18, stage S, the lowest volume step only):**
  - AppleAudio from branch `audio/receipts-exp2770` with `/p:AaSpeakerProtection=true /p:AaSpkStage=S`; the plans
    and their order byte-identical to 36077e4c5 (`test_plans_identical_to_exp2770_source`); reads only added.
  - m1n1 and Mu: EXP2770's (m1n1 B3-release 4acb7e00, Mu MUAUDSPK001); device key `SpeakerProtection` = 1 (set after
    the install, restart the device), `SpeakerB3Prepare` absent.
  - Receipts before playing: `AaInstance` present; every receipt's instance CURRENT once written (the decoder's
    "Receipt instances" block: a STALE or NO-ID receipt is from another boot or package and is not judged);
    `SpkCircuitRcpt step=522 (created)`; `SpkVolRcpt` StageId 1, CeilingCdb -3000; `SdzGuardRcpt` attached,
    FACTS level RELEASE, hard false.
- **Order:**
  1. Before playing, set the Speakers endpoint to its lowest non-muted step and read `SpkVolRcpt`: AppliedCdb at or
     below -9000 (PLAY_CFG2 0xc0).  Nothing plays before this check passes.
  2. Shared mode: the EXP2770 client (1 kHz sine, 0 dBFS, float32 stereo 48 kHz), 10 s, at that lowest step.
  3. Read `d0-receipt-decode.ps1` while the stream runs (the 1 s capture) and once after it stopped.
  4. Exclusive mode: the same tone through the bench's exclusive-mode probe at 48000 Hz, 32-bit container, 24 valid
     bits (WAVE_FORMAT_EXTENSIBLE PCM), 10 s, the same lowest step.  Read again.
  5. Keep every decoder output (`S-RCPT VERDICT` line included) with the run's evidence.
- **Pass line:** `S-RCPT VERDICT: PASS` in both modes; every receipt CURRENT; SpkLinkRcpt v2 read while running
  (skipped 0); the amps' three slots read (PRE_ACTIVE, PERIODIC, STOP) with extraReadFail 0; SpkPcmRcpt chunks > 0;
  the amp status decode (live and latched flags, TDM_CLK_DETC raw) recorded.  A FAIL is the finding the run exists
  for: record it, do not repeat the run to make it pass.
- **Expected values** (the decoder's table, pinned to the C plans by
  `AppleAudioReceiptsExp2770Tests.test_tables_pinned_to_the_c_plans`; "When": ANY = always, LINK = with the speaker
  link up, RUN = with the speaker data running; the decoder also compares each plan-written value).

  SpkLinkRcpt v2 (MCA cluster 1, ports, switch, NCO 1 and NCO 0, ADMAC channel 4, DART):

  | # | Entry | Address | Expected | When | Linux / note |
  |---|---|---|---|---|---|
  | 0 | FE.STATUS | 0x38404000 | & 0x1 = 0x1 | LINK | same |
  | 1 | FE.MCLK_CONF | 0x38404004 | = 0x00000100 | LINK | same |
  | 2 | FE.SYNCGEN_STATUS | 0x38404100 | & 0x1 = 0x1 | LINK | same |
  | 3 | FE.SYNCGEN_MCLK_SEL | 0x38404104 | = 0x00000002 | LINK | same |
  | 4 | FE.SYNCGEN_HI | 0x38404108 | = 0x0000007f | LINK | same |
  | 5 | FE.SYNCGEN_LO | 0x3840410c | = 0x0000007f | LINK | same |
  | 6 | FE.TX_STATUS | 0x38404300 | & 0x3 = 0x1 | RUN | same |
  | 7 | FE.TX_CONF | 0x38404304 | & 0x771ff = 0x27107 | LINK | same; bits outside 0x771ff: residue |
  | 8 | FE.TX_BITSTART | 0x38404308 | = 0x00000001 | LINK | same (I2S) |
  | 9 | FE.TX_SLOTMASK0 | 0x3840430c | = 0xffffffff | LINK | same |
  | 10 | FE.TX_SLOTMASK1 | 0x38404310 | = 0xfffffffc | LINK | same |
  | 11 | FE.TX_SLOTMASK2 | 0x38404314 | = 0xffffffff | LINK | same |
  | 12 | FE.TX_SLOTMASK3 | 0x38404318 | = 0xffffff00 | LINK | same |
  | 13 | FE.RX_CONF | 0x38404408 | & 0x400 = 0x0 | LINK | same (IB_IF: no BCLK_POL) |
  | 14 | FE.RX_BITSTART | 0x3840440c | = 0x00000001 | LINK | same |
  | 15 | FE.INTSTATE | 0x38404700 | recorded | ANY | same |
  | 16 | FE.INTMASK | 0x38404704 | recorded | ANY | same |
  | 17 | P0.ENABLES | 0x38400600 | & 0xe = 0xe | LINK | same |
  | 18 | P0.CLOCK_SEL | 0x38400604 | = 0x00000200 | LINK | same |
  | 19 | P0.DATA_SEL | 0x38400608 | = 0x00000004 | LINK | same |
  | 20 | P1.ENABLES | 0x38404600 | & 0xe = 0xe | LINK | same |
  | 21 | P1.CLOCK_SEL | 0x38404604 | = 0x00000200 | LINK | same |
  | 22 | P1.DATA_SEL | 0x38404608 | = 0x00000004 | LINK | same |
  | 23 | HP.ENABLES | 0x38408600 | recorded | ANY | headphone port (contrast) |
  | 24 | HP.CLOCK_SEL | 0x38408604 | recorded | ANY | same |
  | 25 | HP.DATA_SEL | 0x38408608 | recorded | ANY | same |
  | 26 | SW.ADAPTER_A_FE | 0x38308000 | & 0xbfffffff = 0x204040 | LINK | S32_LE: same; S24_LE: pad 8. Bit 30 reads 1 in every adapter (reset 0x40400000), written 0 by Linux and us: read-only, recorded |
  | 27 | SW.ADAPTER_B_FE | 0x3830c000 | recorded | ANY | same |
  | 28 | SW.ADAPTER_A_HP | 0x38300000 | recorded | ANY | same |
  | 29 | NCO.CTRL | 0x3b048000 | & 0x80000000 = 0x80000000 | LINK | same: clk-apple-nco RMW of bit 31 only; other bits (EXP2772 bits 20-21) kept, compare NCO0.CTRL |
  | 30 | NCO.DIV | 0x3b048004 | = 0x0000045e | LINK | 12.288 MHz |
  | 31 | NCO.INC1 | 0x3b048008 | = 0x005ad200 | LINK | same |
  | 32 | NCO.INC2 | 0x3b04800c | = 0xff9f5200 | LINK | same |
  | 33 | NCO.ACCINIT | 0x3b048010 | = 0x80000000 | LINK | same |
  | 34 | AD.TX_SRAM_SIZE | 0x38200094 | >= 0x1000 | ANY | H1: TX block 1 needs >= 0x1000 |
  | 35 | AD.RX_SRAM_SIZE | 0x38200098 | recorded | ANY | same |
  | 36 | AD.CHAN_CTL | 0x38208800 | & 0x1 = 0x0 | LINK | apple-admac writes RST_RINGS then 0 and never reads it; bits 16/18 while running: status, recorded |
  | 37 | AD.CHAN_INTSTATUS | 0x38208814 | & 0x40 = 0x0 | ANY | W1C: ERR clear |
  | 38 | AD.CHAN_INTMASK | 0x38208824 | & 0x41 = 0x41 | RUN | same |
  | 39 | AD.BUS_WIDTH | 0x38208840 | & 0xff = 0x12 | RUN | same |
  | 40 | AD.CARVEOUT | 0x38208850 | = 0x08000800 | RUN | TX SRAM block 1 |
  | 41 | AD.FIFOCTL | 0x38208854 | = 0x00c00060 | RUN | same |
  | 42 | AD.RESIDUE | 0x38208864 | recorded | ANY | same |
  | 43 | AD.DESC_RING | 0x38208870 | & 0x400 = 0x0 | ANY | ring ERR clear |
  | 44 | AD.REPORT_RING | 0x38208874 | & 0x400 = 0x0 | ANY | ring ERR clear |
  | 45 | AD.GLOBAL_INTSTATE | 0x38200054 | recorded | ANY | same |
  | 46 | DART.ENABLED_STREAMS | 0x350040fc | & 0x4 = 0x4 | ANY | stream 2 |
  | 47 | DART.TCR2 | 0x35004108 | = 0x00000080 | ANY | translate, no bypass |
  | 48 | DART.TTBR2_0 | 0x35004220 | & 0x80000000 = 0x80000000 | ANY | same |
  | 49 | DART.CONFIG | 0x35004060 | & 0x8000 = 0x0 | ANY | not locked |
  | 50 | PTE.SLOT4.LO | 0x00500000 | written: valid and = written; unwritten: 0 | RUN | same |
  | 51 | PTE.SLOT4.HI | 0x00500000 | written: SP_END set and = written; unwritten: 0 | RUN | same |
  | 52 | PTE.SLOT5.LO | 0x00540000 | written: valid and = written; unwritten: 0 | RUN | second ACX packet only (event-driven); unwritten = 0 |
  | 53 | PTE.SLOT5.HI | 0x00540000 | written: SP_END set and = written; unwritten: 0 | RUN | second ACX packet only (event-driven); unwritten = 0 |
  | 54 | DESC0.IOVA | 0x00000000 | IOVA in 0x500000..0x57ffff | RUN | same |
  | 55 | DESC0.LEN | 0x00000000 | whole frames, <= 0x40000 | RUN | same |
  | 56 | DESC1.IOVA | 0x00000000 | IOVA in 0x500000..0x57ffff | RUN | same |
  | 57 | DESC1.LEN | 0x00000000 | whole frames, <= 0x40000 | RUN | same |
  | 58 | PTE.SLOT4B.LO | 0x00504000 | written: valid and = written; unwritten: 0 | RUN | second 16 KiB page of slot 4 (a one-packet ring > 16 KiB) |
  | 59 | PTE.SLOT4B.HI | 0x00504000 | written: SP_END set and = written; unwritten: 0 | RUN | second 16 KiB page of slot 4 |
  | 60 | NCO0.CTRL | 0x3b044000 | recorded | ANY | headphone NCO (contrast for bits 20-21) |

  SpkAmpRcpt v2 (each amp, left / right where they differ; every slot read; the written byte where a plan writes;
  the live and latched interrupt bits decoded by their tas2770.h names, other set bits printed as unnamed):

  | Reg | Name | Expected | Linux / note |
  |---|---|---|---|
  | 0x00 | PAGE | = 0x00 | same |
  | 0x02 | PWR_CTRL | 0x02 before ACTIVE, 0x00 after | sense power by DAPM switches |
  | 0x03 | PLAY_CFG0 | = 0x0a | gain step 10 = 16 dBV, as macaudio j313 |
  | 0x04 | PLAY_CFG1 | recorded |  |
  | 0x05 | PLAY_CFG2 | 0xc8 before ACTIVE; after: stage S >= 0x3c (0xc0 at the lowest volume step), floor build 0xc8 | same |
  | 0x07 | MSC_CFG0 | recorded |  |
  | 0x0a | TDM_CFG0 | & 0x2f = 0x06 | same: 48k, ramp 44.1/48, FPOL bit0 = 0 |
  | 0x0b | TDM_CFG1 | = 0x03 | same: RX offset 1, falling edge |
  | 0x0c | TDM_CFG2 | = 0x1e | Linux 0x0a (S24_LE) / 0x0e (S32_LE): RX_SCFG 00, RXW 24/32 |
  | 0x0d | TDM_CFG3 | = 0x00 / 0x11 | same: slot 0 / slot 1 |
  | 0x0e | TDM_CFG4 | & 0x30 = 0x20 | same: idle zero (keeper 1, fill 0) |
  | 0x0f | TDM_CFG5 | & 0x7f = 0x42 / 0x46 | same: V sense slot 2 / 6 |
  | 0x10 | TDM_CFG6 | & 0x7f = 0x40 / 0x44 | same: I sense slot 0 / 4 |
  | 0x11 | TDM_CFG7 | recorded |  |
  | 0x1b | BO_PRV0 | recorded |  |
  | 0x20 | INT_MASK0 | recorded |  |
  | 0x21 | INT_MASK1 | recorded |  |
  | 0x22 | LIVE_INT0 | recorded | live flags, bits named by tas2770.h |
  | 0x23 | LIVE_INT1 | recorded | live flags, bits named by tas2770.h |
  | 0x24 | LAT_INT0 | 0x00 | same |
  | 0x25 | LAT_INT1 | 0x00 | same |
  | 0x27 | VBAT_MSB | recorded |  |
  | 0x28 | VBAT_LSB | recorded |  |
  | 0x29 | TEMP_MSB | recorded |  |
  | 0x2a | TEMP_LSB | recorded |  |
  | 0x30 | INT_CFG | recorded |  |
  | 0x31 | DIN_PD | recorded |  |
  | 0x32 | MISC_IRQ | recorded |  |
  | 0x3c | CLK_CFG | recorded |  |
  | 0x77 | TDM_CLK_DETC | recorded | the amp detected SBCLK/FS ratio and rate (raw; encoding: TI datasheet) |
  | 0x7d | REV | recorded |  |
  | 0x7f | BOOK | = 0x00 | same |

  SpkPcmRcpt (each channel): low byte of every word 0 (24 valid bits MSB-aligned), max <= 0x7fffff00 and
  min >= 0x80000100, no jump (a step above 2^30 between consecutive samples), chunks > 0.
- **Stop (any one ends the run: stop playback, then the rollback):**
  - the owner's stop word, or anything louder or different from the expected barely audible tone at -96 dB
    (PLAY_CFG2 0xc0);
  - any FAULT, REVOKE-class or HARD outcome: `SdzGuardRcpt` hard, faults, revokes, a REVOKE-class by_reason;
    `SpkAmpRcpt` faults > 0 or last result FAULT / IO;
  - an amp read-back louder than the lowest step (PLAY_CFG2 below 0xc0) or PLAY_CFG0 not 0x0a.
- **Rollback:** as S-FS: stop playback; `SpeakerProtection` = 0 and restart the device; a hung guest: m1n1's lease
  drops SDZ within 250 ms + 50 ms, then the operator card's hang procedure; then reinstall the EXP2770 package or the
  default package.

## S-SENSE: speaker V/I sense capture, stage 1 (diagnostic; SENSE_CAPTURE_STAGE0.md with its section-0 correction)

- **WHY THIS HYPOTHESIS:**
  1. EXP2770's S tone sounded harsh.
  2. EXP2772 proved the input clean.
  3. EXP2774 proved the link and amp registers equal to the plan and to Linux (TDM_DET 256 fs at 48 kHz, no
     latched clock error).
  4. The one instrument left is the amps' own measurement of their output (V and I sense). It answers whether the
     electrical output is a clean sine or the fault is in the path.
- **Package 0.1.12.19** (stage S, receipts; ATOMIC CONTRACT: none, separate receipts). It is the 0.1.12.18 source
  plus three things:
  - **(a)** SpkPcmRcpt v2, already in 0.1.12.18;
  - **(b)** the approved run-order change: SpkAmpRcpt's 32-register snapshot is taken immediately before FSM_START,
    no longer between the DMA start and ACTIVE;
  - **(c)** the sense capture.
- **What the sense capture is:**
  - diagnostic only: the protection model never gets a sense block (ceiling-only mode as before);
  - a sense failure is the model's ordinary `sense_failed` and never blocks the speakers;
  - the headphone plans and the speaker plans are byte-identical to 36077e4c5 (`test_plans_identical_to_exp2770_source`).
- **Route** (Linux mca.c consumer FE, `USE_RXB_FOR_CAPTURE`):
  - MCA cluster 2 takes BCLK/FSYNC from port 0 (SYNCGEN_MCLK_SEL 7);
  - its RXB SERDES records 16 x 16-bit slots from ports 0 and 1 (RX_SERDES_PORT 0x3), slots 0..3 = L I, L V, R I, R V;
  - DMA adapter B(2) 0x238314000;
  - ADMAC channel 11 (rx2b) in RX SRAM block 1;
  - two 2400-frame chunk buffers in the DART slots after the speaker's (0x580000 / 0x5c0000 from 0.1.12.29 on, 0x280000 / 0x2c0000 before).
- **What it does not write:** no port register, no NCO, no other cluster. Cluster 2's port registers (the jack's)
  are read at three points and judged unchanged.
- **Profile:** EXP2774's m1n1 and Mu MUAUDSPK001, unchanged. Every sense address is passed through today: both launch
  profiles map /arm-io as hardware, and the addresses lie in _CRS ranges 0-2 (stage-1 report, item 1).
- **Power proof (ps_mca2):**
  - SENSE_START reads the SDZ guard page (ID 'SDZG', then FACTS 0xcc) before any cluster-2 access. It refuses unless
    FACTS bit 1 (platform ok) is set.
  - Bit 1 means m1n1's A1 plan polled every mca-switch clock gate, MCA2 included, to ACTIVE (EXP2774: A0 read MCA2
    off, A1 failed_mask 0x0).
  - SpkSenseRcpt records the FACTS word, plus the read-backs taken right after the gate (point BEFORE).
  - It is m1n1's read at launch, not a fresh PMGR read at the write.
- **Decoder:** `d0-receipt-decode.ps1` with `AA_SENSE_STEP` = `1a`, `1a1` (= 1a') or `1b` and `AA_SENSE_LEVEL_DB`
  (1b). It prints the `S-SENSE <step> VERDICT` line. The `S-RCPT VERDICT` line is judged as in EXP2774.
- **Order:**
  1. **1a, silent (the lowest step, as EXP2774; no operator presence needed).**
     - Set the Speakers endpoint to its lowest non-muted step. `SpkVolRcpt` AppliedCdb must be at or below -9000
       before anything plays.
     - Play EXP2770's tone (1 kHz sine, 0 dBFS, float32 stereo 48 kHz) for 10 s in shared mode.
     - Decode with `AA_SENSE_STEP=1a` while it plays and after it stops. Keep every output.
     - **Pass:**
       - `S-SENSE 1a VERDICT: PASS`: FACTS PLATFORM set, start status 0, rate 48000 +-0.5 %, ADMAC errors 0, no short
         chunk, the STARTED read-backs as the C plans wrote them, RX SRAM >= 0x1000, the jack port registers
         unchanged, no rail hit, every channel's |mean| <= 20 LSB;
       - the regression against EXP2774: `S-RCPT VERDICT` as in EXP2774, with SpkLinkRcpt, SpkAmpRcpt and SpkPcmRcpt
         values identical apart from timing and counters (the PRE_ACTIVE slot is now read before FSM_START, with the
         same register values);
       - afterwards the headphones play the H1 tone, unchanged.
     - **Record:** the per-channel noise RMS range and the decoder's "1b level" line.
     - **Fail:** no frames (consumer clock or port mask wrong), a wrong rate, a rail hit or an ADMAC error. Stop and
       report.
     - **Floor:** a V noise floor above 10 LSB rms is a stop, not a reason to raise the level.
  2. **1a': tone at -60 dB (above the lowest step: Pavel present, announced, the stop word).**
     - Set the endpoint level to -60.0 dB. `SpkVolRcpt` AppliedCdb must be -6000 before playing.
     - Play the same tone for 10 s in shared mode. Decode with `AA_SENSE_STEP=1a1`.
     - **Pass line stated now:**
       - a V channel (L V or R V) with THD+N above 50 % = **distorted: stop here, do not go to 1b**. At -60 dB the
         samples are still full scale, so a wrap fault would already show;
       - otherwise the 1a lines hold, and go on to 1b.
  3. **1b: tone at the level 1a stated (Pavel present).**
     - The level is the worse V channel's noise floor + 40 dB, up to the next 0.5 dB step, **capped at -40 dB**.
     - Set the endpoint to it and confirm `SpkVolRcpt`. Play the same tone for 10 s in shared mode.
     - Decode with `AA_SENSE_STEP=1b` and `AA_SENSE_LEVEL_DB=<level>`.
     - **Pass lines stated now:**
       - V fundamental within +-3 dB of 6.31 V x 10^(level/20) (outside +-6 dB: the absolute-level assumption is
         wrong; stop);
       - THD+N per V channel: < 3 % clean (the electrical output is a clean sine; the harshness lies outside the
         electrical path), > 10 % distorted (the 64 raw frames name the mechanism), 3-10 % inconclusive (repeat at
         -6 dB);
       - I/V = 4.9 ohm +-50 %;
       - L and R V within 1 dB.
- **Stop (1a', 1b):**
  - the owner's stop word or anything louder than expected;
  - any FAULT, REVOKE-class or HARD outcome (`SdzGuardRcpt`, `SpkAmpRcpt`);
  - a rail hit on a V channel;
  - the 1a' distortion line;
  - a fundamental outside +-6 dB.
- **Rollback:** as S-RCPT: stop playback; `SpeakerProtection` = 0 and restart the device; a hung guest: m1n1's lease
  drops SDZ within 250 ms + 50 ms, then the operator card's hang procedure; then reinstall 0.1.12.18 or the default
  package.

## S-SENSE v2: one sitting with Pavel - 1a again, 1a', 1b (package 0.1.12.21; architect order after EXP2780)

**0.1.12.23 and 0.1.12.25 are withdrawn (2026-12-25).** **0.1.12.26** replaces them (reviewed; entry
gates of S-LADDER).

**Update 2026-12-25:** S-SILENT (below) runs first. The sitting then uses package **0.1.12.26** (stage S), which is 0.1.12.21
plus the coherent sums of S-SILENT, the latched-fault fix and the volume compare. All lines of this sheet stay as they are. 0.1.12.21 was never run.

- **WHY THIS HYPOTHESIS:**
  1. EXP2780 (0.1.12.19, 1a) proved that the capture works: 203 chunks, 48000.1 frames/s, ADMAC errors 0,
     read-backs as written, playback and headphones undisturbed.
  2. The sense floor with the amps ACTIVE is 7.0-9.8 LSB rms, so broadband THD+N reads about 6 % for a clean output
     at -40 dB. The S-SENSE pass lines above therefore cannot return "clean".
  3. Harmonic bins resolve about 0.2 % per harmonic at -40 dB. The amps-off chunks of the right amp carried
     transients (R I up to 507, R V up to 212 LSB).
- **Package 0.1.12.21** (the package of this sitting; 0.1.12.20 was never run and is replaced by it) = 0.1.12.20 plus
  the protection shadow below. 0.1.12.20 = 0.1.12.19 plus receipts only (SpkSenseRcpt v2, 1288 bytes):
  - every sense chunk is tagged with the amp state. A chunk is ACTIVE only when the amps were ACTIVE at its
    completion and at the previous completion, with no state change or volume write in between;
  - the floor, rails and distortion lines are judged from ACTIVE chunks only; the all-chunk values are printed beside
    them, not judged;
  - per V channel, harmonics 2..10 of 1 kHz by exact bins, power-averaged over the ACTIVE chunks; THD(harmonics) is
    judged;
  - the broadband residual is recorded, not judged.
  - Headphone and speaker plans are byte-identical to 36077e4c5; the sense plans are unchanged from 0.1.12.19.
  - ATOMIC CONTRACT: none (separate receipts). Profile as EXP2780.
- **Decoder:** `AA_SENSE_STEP` = `1a` | `1a1` | `1b`, `AA_SENSE_LEVEL_DB` for 1b. Read the `S-SENSE <step> VERDICT`
  line; `S-RCPT VERDICT` as EXP2774/EXP2780.
- **Order** (about 15 minutes):
  1. **1a again (silent regression; lowest step, AppliedCdb <= -9000).** The EXP2770 tone, 10 s shared mode;
     `AA_SENSE_STEP=1a`.
     - Pass: `S-SENSE 1a VERDICT: PASS`, meaning FACTS, start, rate 48000 +-0.5 %, ADMAC errors 0, read-backs as
       written, at least 20 ACTIVE chunks, no rail hit in an ACTIVE chunk, |mean| <= 20 LSB.
     - Also `S-RCPT VERDICT` as in EXP2780, and the headphones unchanged afterwards.
     - Record the decoder's **1b level**: the worse V channel's floor over the ACTIVE chunks + 40 dB, up to the next
       0.5 dB step, capped at -40 dB. EXP2780's floors give -40 dB.
     - A V floor above 10 LSB rms over the ACTIVE chunks stops the sitting.
  2. **1a' at -60 dB** (above the lowest step: Pavel present, announced, the stop word).
     - Set the endpoint to -60.0 dB and confirm `SpkVolRcpt` AppliedCdb -6000. Same tone, 10 s; `AA_SENSE_STEP=1a1`.
     - **Pass line stated now:** THD(harmonics) > 30 % on a V channel = **distorted: stop, do not go to 1b**. A V
       channel with no judged fundamental also stops (report).
     - Otherwise the 1a lines hold, and go on to 1b.
  3. **1b at the level 1a stated, capped at -40 dB** (Pavel present).
     - Same tone, 10 s; `AA_SENSE_STEP=1b`, `AA_SENSE_LEVEL_DB=<level>`.
     - **Pass lines stated now:**
       - V fundamental (ACTIVE average) within +-3 dB of 6.31 V x 10^(level/20) (outside +-6 dB: stop);
       - **THD(harmonics) < 1 % clean, > 5 % distorted, between: repeat once** (the same level; a second "between"
         is reported as inconclusive);
       - I/V = 4.9 ohm +-50 %;
       - L and R V within 1 dB.
     - The per-harmonic list (h2..h10 in % of the fundamental) is recorded: odd harmonics of tens of percent are the
       wrap/shift signature.
- **Protection shadow (package 0.1.12.21 and later; judged apart, stops nothing):** the thermal model runs on the same
  captured chunks and only writes SpkShadowRcpt. Record the `S-SHADOW VERDICT` line and both speakers' lines in every
  step. Expected: no fault; coil and magnet fall from the worst-case start (120 C); in 1b the ACTIVE power is about
  0.8 mW per speaker (63 mV into 4.9 ohm) and not negative. A NEGATIVE_POWER fault means V and I are swapped or
  reversed: the protection must not be connected until that is explained.
- **Stop:**
  - the owner's stop word or anything louder than expected;
  - any FAULT, REVOKE-class or HARD outcome (`SdzGuardRcpt`, `SpkAmpRcpt`);
  - a rail hit in an ACTIVE V chunk;
  - the 1a' line;
  - a fundamental outside +-6 dB.
- **Rollback:** as S-SENSE: stop playback; `SpeakerProtection` = 0 and restart the device; a hung guest: m1n1's lease
  drops SDZ within 250 ms + 50 ms, then the operator card's hang procedure; reinstall 0.1.12.19 or the default package.

## S-SILENT: does the amplifier receive the right words? (package 0.1.12.22, stage `silent`; nobody present)

One question, **nothing audible**, no person needed. It replaces the -60 dB step of S-SENSE v2 as the first test of the
harsh tone of EXP2770, and it can be repeated after every change.

- **WHY THIS HYPOTHESIS:**
  1. After EXP2772, EXP2774 and EXP2780 only one digital place is unproven: the words as the amplifier itself reads them
     (`FIRST_SOUND_EXP2770_ANALYSIS.md`, second section 9). A word read one bit late is doubled and wrapped. That is the
     only mechanism found that is loud and harsh at once.
  2. Such an error sits **before** the amplifier's digital volume. Its shape is therefore the same at the lowest step.
  3. The tone and the V/I capture share one bit clock (EXP2780: 48000.1 frames/s) and a chunk holds exactly 50 periods. So
     chunks can be added in phase. At -95.5 dB the V sense should show 0.35 LSB peak under 8 LSB rms of noise; 60 s in
     phase resolve about 0.01 LSB. Host test: clean, one bit late, one bit early and no signal are told apart.
- **Package:** `.local/experiments/AUDIO-SPK-0.1.12.22`, sys 8ddb79496552fec0469f6707a8227d3ed5149a972a3d046bf4a03862131d709a, with its
  own decoder. The decoder was run on the builder with synthetic receipts (clean, one bit late,
  one bit early, no signal, muted): each got its right line.
- **Single variable:** what the receipt measures. Speaker, sense and headphone plans are those of 0.1.12.21.
- **Why it cannot get loud:** the `silent` build compiles the volume ceiling to -95.5 dB (code 0xbf), one step above the
  endpoint's minimum. Windows volume at 100 % changes nothing, and the write gate raises any louder code to it. A full-scale
  tone is then 0.11 mV rms at the speaker, 65.5 dB below the November tone.
- **Image correction (2026-12-25, EXP3301):** the release image is **86cda775** (sha256 86cda77560ebac7d8ca86479f9b1ed2a1ba11558514ab14c5d23fefad77ce654),
  the guard image **b016a77a** (sha256 b016a77ae8436d1e5ab64508484303c016892aa6a23f7acf4528e5b96ad70d2f). The former pair 90d06dc0 / 876f8529 was
  built without `APPLE_AUDIO_AMP_BUS=1`; its guard refuses every release, so no speaker step can work on it.
- **Gate (architect's decision, 2026-12-25):** allowed after checkpoint 1 (B2) and B3/S1 have passed, **without** checkpoints 2 and
  3, which the packages before 0.1.12.24 cannot trigger. Reason: the ceiling is compiled in, so a hang would only repeat a tone at -95.5 dB.
  **S-SILENT proves nothing about the lease.** Whatever its result, the automatic mute stays unproven and S-LADDER stays closed.
- **Before:** m1n1 86cda775 + MUAUDSPK002. Headset out.
  `tools/audio_m1n1_preflight.py --level release` must say PASS for the image before the boot, and with `--log` for its launch log
  after the boot (`flags=7 actions=11`, `amp bus planned`, `amp_getter=1`). REFUSED: stop, install no driver.
- **Permission:** Pavel has allowed this -95.5 dB test (2026-12-25, passed on by the architect). Anything louder only with Pavel at the machine.
- **Steps** (about 10 minutes after the boot):
  1. Install 0.1.12.22, `SpeakerProtection` = 1, restart the device. Gate: `SpkVolRcpt` shows `stage=2 (silent)` and
     `ceilingCdB=-9550`. **Any other stage or ceiling: stop, play nothing.**
  2. Set the endpoint to its maximum. `appliedCdB` must stay -9550.
  3. The EXP2770 client, `spk.exe tone 60`: 1 kHz, 0 dBFS, float32, 48 kHz, shared mode, **60 s in one stream**. No other sound may play.
  4. After the stop: decoder with `AA_SENSE_STEP=1s`. Record all `coherent` lines, `S-RCPT VERDICT`, `S-SHADOW VERDICT`.
  5. Control in the same boot: the same 60 s with the endpoint **muted** (the driver then holds the amplifiers at -100 dB,
     code 0xc8, and they stay on). Decoder with `AA_SENSE_LEVEL_DB=-100`. The fundamental must fall by 4.5 +-1.5 dB
     against step 4. If it stays the same, the capture picks the tone up from the bus and not from the amplifier's output,
     and step 4 proves nothing.
- **Pass lines, stated now** (each V channel; level 0.35 LSB peak):

| Line | Rule | Meaning and next step |
|---|---|---|
| WORDS CORRECT | fundamental within +-3 dB of the level, harmonics 2..10 below 30 % | the amplifier reads the sine correctly. The digital path is finished. Left: its output stage at level, or a correct tone heard as harsh. Pavel's hour starts at -60 dB |
| WORD ERROR | harmonics above the fundamental and above 5 times the noise | cause found: the receive setting of the amplifier. The change is tested with this same silent sheet before anybody listens |
| HALF LEVEL | -6 +-1.5 dB, harmonics below 30 % | word one bit early: a clean tone at half level. Same next step |
| INCONCLUSIVE | anything else, or noise above 1/8 of the level | repeat once with 120 s, then report. No conclusion |

- **Result (EXP3308, 2026-12-25): INCONCLUSIVE on both sides, no tone in the V sense.** 0.0027 and 0.0024 LSB peak where 0.351
  was expected, noise per bin 0.008 and 0.005. The incoherent average, which needs no phase, also shows no tone. DMA data and
  registers were right during the tone. **Nothing follows about the words:** this method has never yet seen a tone on this
  machine. The amplifier or its V sense may pass nothing at this level (not known). Do **not** repeat it with 120 s: that
  gains 3 dB, and about 40 dB are missing. The method first needs a level at which the tone is visible (louder, so only with Pavel).
- **What it cannot show:** faults that appear only at a higher level (limiter, output stage), and mechanical rattle.
- **Stop:** as S-SENSE v2: FAULT, REVOKE class or HARD outcome, a rail hit in an ACTIVE chunk, `appliedCdB` above -9550.
- **Rollback:** as S-SENSE v2.

## S-GTEST: guard checkpoints 2 and 3 (package 0.1.12.24, stage `silent`; nothing audible)

Two questions, one boot, about 10 minutes. Does m1n1 mute the speakers **by itself** when the driver goes silent? What do the
amplifiers do when their clock stops and returns? Nothing here has run on hardware.

- **WHY THIS HYPOTHESIS:**
  1. No lease expiry has ever been seen on hardware: EXP2768 ended every grant with a DROP (`renews=0 expiries=0`). The whole
     protection against a hang rests on this.
  2. The same guard source (4e261f5a), compiled for the host and driven by this driver code, mutes within 260 ms with reason
     EXPIRED when the driver stops talking.
- **Package:** `.local/experiments/AUDIO-SPK-0.1.12.24`, sys f5d7b20f298c4a0bbaa773e0a47342343ca37145b857d3ba1690b0634bd6233a, commit 575a45c5,
  **Decoder:** `.local/experiments/AUDIO-SPK-0.1.12.24-decoder/d0-receipt-decode.ps1`, sha256
  4914a5b97f7ea841eb9bc0e4e72b3dd4b13ccfb170491a81660ab58374b59b75. It reads this package's receipt and also applies
  condition B: a real fault bit prints `AMPLIFIER FAULT ... STOP` and fails the verdict. The one in the package folder does not. Test package only: do not keep it, do not use it for S-SILENT or
  S-LADDER.
- **Released** by the architect on 2026-12-25 after an independent review: yes, with conditions A to D below.
- **Difference to 0.1.12.22:** only code behind `AA_SPK_GUARD_TEST`. Without the registry value it behaves like 0.1.12.22.
- **Why it cannot get loud:** ceiling compiled to -95.5 dB; the build stops if the switches are combined with a louder ceiling.
  Checkpoint 2 never makes the amplifiers ACTIVE. Checkpoint 3 runs only while both amplifiers read back 0xc8 (-100 dB) or quieter.
- **Before:** m1n1 **86cda775** + MUAUDSPK002 (b016a77a cannot raise SDZ), `audio_m1n1_preflight.py --level release` PASS for the
  image and with `--log` for the boot. Checkpoint 1 and B3 passed. Headset out. `SpeakerB3Prepare` absent.
- **Conditions of the review:**
  - **A. Leave m1n1 alone during the test.** No proxy session, console work or m1n1 report from the device restart until 2 s after
    it. Exactly one report before and one after.
  - **B. Real amplifier faults are a stop.** The package records the fault bits of checkpoint 3 but does not act on them, and reading
    clears them. **You** must check every sample (table below).
  - **C. The switch can come back.** The delete is not flushed to disk. After a crash or a hard reset during the test the value can
    still be there: delete it by hand **before** anything restarts the audio device, and check that it is gone.
  - **D. The m1n1 transition line decides checkpoint 2, for pass and for fail.** If the driver's own look at the page is lost, the
    receipt says NOT_EXPIRED although m1n1 muted.
- **The switch:** `SpeakerGuardTest` (REG_DWORD) in the device key. The driver deletes it at the next device start, **before** it
  uses it; if the delete fails, nothing runs. Any value other than 2 or 3, or the wrong `SpeakerProtection`: result NOT_ALLOWED.

```powershell
$id = (Get-PnpDevice -InstanceId 'ACPI\APPL0006*').InstanceId
$k  = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id\Device Parameters"
```

### Checkpoint 2: the lease ends without the driver

1. `Set-ItemProperty $k SpeakerProtection 0 -Type DWord; Set-ItemProperty $k SpeakerGuardTest 2 -Type DWord`
2. `pnputil /restart-device "$id"`. No sound client runs. The test takes about 0.5 s at the device start: grant for 250 ms, volume at
   the floor, then 400 ms without a page access.
3. Decoder of the package. `(Get-ItemProperty $k).SpeakerGuardTest` must be empty.

| Where | Pass |
|---|---|
| Receipt | `checkpoint=2 stage=silent result=OK volume amp0=0xc8 amp1=0xc8`, instance CURRENT, `low=1 reason=EXPIRED`, `GUARD TEST VERDICT: PASS` |
| m1n1 report | `expiries=` one higher than before the test |
| **m1n1 report, the actual proof** | the `transition` line whose status ends in `1` (granted) is followed by one that ends in `83` (revoked, EXPIRED); difference of the two `at=` values **at most 6,240,000** (hex, 24 MHz: 260 ms) |

The receipt alone is **not** the proof: the driver's own look at 400 ms would also end an expired lease. Only a transition before
that look (9,600,000 ticks) was made by m1n1 alone.

| Transition line | Receipt | Verdict |
|---|---|---|
| `83` within 6,240,000 ticks | OK | **pass** |
| `83` within 6,240,000 ticks | NOT_EXPIRED, `low=0` | m1n1 muted, the driver's look was lost: repeat once |
| later than 260 ms, another reason, or none after a grant | any | **the automatic mute does not work. End of the speaker work**, S-LADDER stays closed |
| no grant | REFUSED | safe answer of the page: record the reason, repeat once |

### Checkpoint 3: the clock stops and returns

1. `Set-ItemProperty $k SpeakerProtection 1 -Type DWord; Set-ItemProperty $k SpeakerGuardTest 3 -Type DWord`, restart the device.
2. `SpkVolRcpt` must show `stage=2 (silent)` and `ceilingCdB=-9550`. Otherwise stop, play nothing.
3. Speakers endpoint **muted**. Then `spk.exe tone 60`. The test runs once, after 2 s of muted playback, and takes about 0.1 s.
4. End the tone after 10 s, then the decoder.

This is a measurement. `VERDICT: PASS` means only that the sequence ran. Record all four lines (`before`, `stopped`, `restarted`,
`settled`) and the two `ampN:` lines.

**First, in all four samples and for both amplifiers:** INT_LTCH0 bits 0 and 1 (over-temperature, over-current) and INT_LTCH1 bits 1 to 3
(brownout, supply too low, supply too high) must be 0. In numbers: `INT_LTCH0 & 0x03 = 0` and `INT_LTCH1 & 0x0e = 0`. **Anything
else is a real fault: stop, whatever `VERDICT` says.** `not read` counts as not checked, not as good.

| Seen | Meaning |
|---|---|
| clock error while stopped, none after the restart, mode 0x00 | the amplifiers notice the loss and come back by themselves |
| no clock error while stopped | bit 2 of INT_LTCH0 cannot be used as an alarm, or 20 ms is too short |
| still latching after the restart, or mode not 0x00 | they do not come back by themselves: the driver must start them again after a clock loss |
| `result=IO back on=1` and m1n1 shows LINK_OFF (`a3`) | m1n1 muted on the stopped link: valid and safe, record it |
| `back on=0` | the clock did not return; the driver has reported a fault and shut the amplifiers down. Stop, keep the receipt |
| `result=ARMED` | never ran: the endpoint was not muted or no stream ran for 2 s. Repeat with step 1 |

A driver fault after the test is possible (the periodic read-back sees the latched clock error) and harmless; note it.

- **Stop (both):** "Стоп"; any sound; a fault bit as above; stage or ceiling other than above; volume below 0xc8; the pin high after the end; a bugcheck.
- **After:** `SpeakerProtection` = 0, `Remove-ItemProperty $k SpeakerGuardTest -ErrorAction SilentlyContinue`, restart the device, pin
  low in the m1n1 report, then the package of the next step.

## S-RING: what do the amplifiers repeat? (package 0.1.12.27; part A silent, part B with Pavel)

**State (2026-12-25): parts A and A2 ran in EXP3312: the amplifiers get one fixed block that is not our buffer. Part A4 (silent) is the next step
(architect, 2026-12-25), after its review. If package 0.1.12.28 is not ready for the sound boot, part A3 runs instead. Each needs the architect's order. Part B needs the architect's line, the gap reading of gate 1 and a new yes from Pavel.** The ladder below stays closed. The question comes from step 1s of EXP3308: at -80 dB there is no 1 kHz tone, but lines at 3, 6 and 9 kHz.

New in 0.1.12.27 on the 0.1.12.26 source, and nothing else (ceiling -30 dB and protection unchanged):

- `SpkDmaRcpt`, at every speaker start: for each 4 KiB page of the ring, the address the DMA reaches (pushed descriptor, the DART
  stream's TTBR, its tables) beside the CPU's address. Also DART, stream, ADMAC channel, descriptors and period. Reads only.
- `SpkRingRcpt`, at the stop of each capture: the V sense added up at its place in the ring. Data that repeats every 2560 frames,
  or every whole part of that, adds up. A correct 1 kHz tone and the noise do not.
- The averages of the sense receipt belong to one tone. A device restart before each step is no longer needed for them.
- **The endpoint starts at the floor (-96 dB, amplifier at mute), no longer at -30 dB.** Windows may still set a stored volume.

### Gates for both parts

1. Entry gates 1, 4 and 5 of S-LADDER, with these hashes instead: `AppleAudio.sys`
   `d0a4468cb034b45f53a1f3f98f46cb83d3e92fe5bc7bc9db66bf9cfebdd28ee3`, decoder
   `f0dd6b938378d3539621c9106b490621dd95858d009e0737bab919a0a719a96c`.
   Gate 1 is **waived for part A only** (architect: muted, and 3127 to 3129 change only the user-mode driver against the measured 3126).
   For part B it holds: read the gap during a FULL GravityMark with 3129 loaded, in the same boot.
   Portal 2 and Steam are closed **before the audio package is installed**.
   Player: copy the built `spk.exe`, sha256 `abb7e2a3906fb2ec83f713fa2bf496cab1b906680de571d655ba24396a69678b`, and check the hash on the
   bench. Do not compile it there: each build has another hash. Source `spk.cs` sha256
   `aae19f393f67c5199d98aa1286b9d9e5821c67089608df295b2659d0502dbccd`; `zero` is the new mode.
2. Before **every** stream a CURRENT `SpkVolRcpt` with `stage=1`, `ceilingCdB=-3000` and the level of the step. Otherwise play nothing.
3. Save the raw receipts after every stream, before the next one. **Read `SpkRingRcpt` after the stop:** during the tone it is empty.
   Its `capture` must equal `starts` of `SpkSenseRcpt`; otherwise another stream came between, and the step does not count.
   Save the text of `reg query` (the value of `SpkRingRcpt` has 102528 characters) and run `tools/audio/ring_pattern.py <raw.txt>` on the Mac.
4. **A 60 s run counts only if that tool says VALID:** `max_gap_us` below 75000, and `elapsed_us` = (chunks - 1) x 50000 within 5000
   (it runs from the first to the last chunk; EXP3308: 1202 chunks, 60049842 us). A lost chunk moves the sum by 160 frames.
5. The stop table and "Who mutes" of S-LADDER hold, with the rows for step 1s.

### Part A: silent, nobody needed

1. `spk.exe vol low Speakers` (-95.5 dB) **first**, then `spk.exe vol mute Speakers`: an unexpected unmute stays inaudible.
   The volume receipt must then show `muted=1` and `appliedCdB=-10000`.
2. `spk.exe tone 60`. During the tone PLAY_CFG2 must be 0xc8 on both amplifiers.
3. Save the receipts (gate 3) and read the table.
4. Still muted, and only after step 3: `spk.exe tone 5`, save the receipts again under another name, and compare `ERROR=` in the
   `SpkDmaRcpt` line with step 3.
   The driver reads it only at a stream start and never clears it. A **new bit** therefore comes from the first stream or the gap after
   it: report it, no part B. No new bit is no proof if a fault was already recorded at step 3. This short run gives no ring sum.

| `S-DMA VERDICT` | Meaning | Then |
|---|---|---|
| ADDRESSES DIFFER | the DMA reads other memory than the CPU writes: cause proven, without sound | stop, report; no part B |
| ADDRESSES EQUAL | descriptors, tables and buffer agree | part B, on order |
| INCOMPLETE | a page was not read, or a descriptor or the translation is not as expected | stop, report |

EQUAL does not clear everything: a stale translation inside the DART cannot be read, and both addresses are the guest's (the
hypervisor maps this RAM one to one). `DART fault recorded: YES` counts for any stream since the last clear: report it, it does not stop.

**Correction (EXP3312):** this sheet expected NOTHING REPEATS here. That was wrong: "muted" holds the amplifiers at -100 dB (0xc8), it
does not cut the data. Full-scale random data then gives 0.12 LSB rms, just above the detection limit. The muted run is **no control**.

**Result of the 60 s tone (EXP3312):** ADDRESSES EQUAL, run VALID. Fault bit clear (ERROR=0x03010400; the other bits set in it are not
explained by the m1n1 source).
Ring sum without the frequencies that change during the run (right 8.6 to 8.9 kHz, left 1.3 to 1.5 kHz):

| | left | right | full-scale random block, 2560 frames |
|---|---|---|---|
| strength, LSB rms | 0.108 (5.0 sigma, at the limit) | 0.112 (14 sigma) | 0.121 |
| share left at 1280 / 640 / 512 / 256 frames | too weak to judge | 52 / 24 / 21 / 10 % | 50 / 25 / 20 / 10 % |
| rank of shift 0 among all 2560 shifts of one half against the other | 1 | 1 | 1 |

Reading: **the same 2560 frames of random-like data come back every lap, and the tone is missing.** The strength fits step 1s, where
the 3, 6 and 9 kHz lines were seen at -80 dB. The length speaks against one descriptor (1280), a small buffer after the DMA (256, 512)
and distortion (16). Open: whether the block depends on what we write. The decoder's own line for the right side (0.167 LSB,
512=61%) contains the noise at 8.7 kHz: use `ring_pattern.py`, not the decoder, for the ring sum.

### Part A2: silent, nobody needed (done in EXP3312)

One boot and **one device start** for both runs, endpoint muted as in part A, gates 2 to 5 and the waiver as for part A. The kit sends
`sdzg clear` before each stream.

1. `spk.exe tone 60`, save the receipts.
2. `spk.exe zero 60`, save them under another name. `SpkPcmRcpt` must show `or` = 0 for both channels.
3. `ring_pattern.py <tone.txt> <zeros.txt>`; both must be VALID. Judge the **right** side; the left one is at the limit.

| Right side with zeros | `RING PATTERNS` | Reading |
|---|---|---|
| REPEATS | SAME | a fixed block that is not our buffer |
| REPEATS | DIFFERENT | not our buffer either, but the data changes between streams |
| REPEATS | UNCLEAR | no conclusion |
| NOTHING REPEATS | NOT COMPARABLE | the block depends on what we write |

The start of step 2 also reads the DART ERROR left by step 1; this replaces the short tone of part A. In simulation, at the strength
and noise of the right side, 25 of 25 same and 25 of 25 different blocks were told apart, and zeros never gave a repeat.

**Result (EXP3312): SAME.** Files `raw-a60` (part A), `raw-b60` (tone) and `raw-z60` (zeros); all three runs VALID, addresses EQUAL.

| Compared | right | left | shift, frames |
|---|---|---|---|
| tone and zeros, one device start | 16.5 sigma | 8.2 sigma | 2034 |
| part A and the tone, **across a device restart** | 16.8 sigma | 7.2 sigma | 264 |
| part A and zeros | 17.3 sigma | 7.6 sigma | 2298 = 264 + 2034 |

Both sides find the same shifts. In the zeros run our ring held only zeros. Across the restart the ring moved from physical 0x9df3f0000 to
0x9df374000 and had new tables. So the block follows neither our data nor our buffer. A frozen old state of our ring is excluded:
2 to 4 % of the block on the right lies at 750 to 1256 Hz, a frozen 1 kHz tone keeps at least 86 % there.
Unchanged in all runs: device address 0x200000, ADMAC channel 4, MCA cluster 1. A translation of 0x200000 that survives our invalidate
fits best; it is **not proven**.

### Part A3: does the device address decide? Silent, nobody needed (proposed)

Same package 0.1.12.27. An exclusive event-driven stream has two packets of 480 frames, and the driver maps them at **two device
addresses**: 0x200000 (as before) and 0x240000 (not used by the shared engine so far). Endpoint muted, gates as for part A2.

1. Player `next/spk.exe`, sha256 `ed844de912b626e04678556b90b8a94739c68a58b5da79d4c14d16cb5455454f`, checked on the bench.
   Its mode `evtone` has never run. If it prints `SPK FAIL`, stop and report.
2. `spk.exe evtone 60`. During it PLAY_CFG2 must be 0xc8 on both amplifiers; the player must report `frames=480`.
3. Save the receipts. `SpkDmaRcpt` must show `packets=2`, descriptor 0 at 0x00200000 and descriptor 1 at 0x00240000.
4. `ring_pattern.py <evtone.txt> <raw-a60.txt>`: the second file is the known block.
5. If the run is VALID, repeat steps 2 to 4 once in the same boot. Both runs must give the same line; if not, the result is UNCLEAR.
   If it is not VALID, report and do not judge it.

| `RING HALVES` | Reading | Then |
|---|---|---|
| TONE IN ONE HALF, the other half found in the known block | the device address 0x200000 leads to foreign memory; channel, MCA and amplifiers are right | package with the speaker ring at another device address |
| TONE IN BOTH HALVES | the address is not it: the one-packet ring is | compare descriptors and lengths of both kinds of stream |
| NO TONE | the new address does not help: the fault is behind the address, in the channel or the path to MCA, or 0x240000 is stale too | speaker ring on the headphone's proven address, test package |
| UNCLEAR | no conclusion | report |

Right data gives 0.209 LSB at 1 kHz, one sigma is about 0.01. This also shows a repair **without sound**.

### Part A4: one thing changed at a time, silent, nobody needed (package 0.1.12.28)

**Read first (sources, 2026-12-25)**
- *ADMAC SRAM:* channel 4 has its own 2 KiB block (CARVEOUT 0x08000800: size 0x800 at 0x800), the headphones have block 0; the same
  words as Linux `admac_alloc_sram_carveout`. The whole TX SRAM has 16 KiB. The ring has 20 KiB, so the SRAM alone cannot
  repeat it; a loop inside our block would repeat every 256 frames, and it does not.
- *Who touches the DART before us:* the ADT names three users: SIO (stream 0), AES (1) and ADMAC (2). m1n1 switches stream 2 off, clears its
  tables and invalidates **stream 2 only**; our driver also invalidates stream 2 only. Linux switches **all** streams off,
  clears all tables and invalidates all streams at its start (`apple_dart_hw_reset`). Whether the boot chime used
  this DART, and at which address, is not known: no source in the project says it. The receipt below shows what is left.
- *The block's content:* it stayed the same for ten minutes, over a device restart. It is strong enough to confirm one
  given memory page, but a search needs a read of the guest memory. Not planned.

**Package:** 0.1.12.28, test build, `/p:AaSpeakerProtection=true /p:AaSpkStage=silent /p:AaSpkDartTest=true`. The ceiling is compiled in
at -95.5 dB; with a louder stage the test code does not compile. Two DWORD values in the service's `Parameters` key,
read at **every** speaker stream (no restart needed); not there = 0:
- `SpeakerDartPlace`: 0 = 0x200000 as always, 1 = 0x300000 (never used by anybody in this driver), 2 = 0x100000 (the headphones' address).
  Any other value: the stream does not start. With 2, headphones and speakers refuse each other.
- `SpeakerDartFlushAll`: 1 = after the normal mapping, one invalidate for all 16 streams, as Linux does. It drops cached translations, nothing else.

**Runs**, each `spk.exe tone 60`, endpoint muted, one variable against run 1:

| Run | Place | FlushAll | Question |
|---|---|---|---|
| 1 | 0 | 0 | the fault is still there with this build: REPEATS on the right side, no tone |
| 2 | 1 | 0 | does another device address bring the tone? |
| 3 | 2 | 0 | only if run 2 brought no tone: does the headphones' proven address? Headset out |
| 4 | 0 | 1 | only on **GO** (below), always **last**: an invalidate cannot be undone, so no run after it is a baseline |

**Gates before run 1.** Not those of part A2: they name stage 1, -3000 and the files of 0.1.12.27.
- The installed files have the hashes of the 0.1.12.28 folder (`SHA256SUMS`); decoder from the same folder.
- `SpkVolRcpt`: `stage=2 (silent)`, `ceilingCdB=-9550`, after the mute `muted=1`, `appliedCdB=-10000`. Anything else: stop, play nothing.
- `SpeakerProtection` = 1, one device restart, both switches absent. During every run PLAY_CFG2 is 0xc8 on both amplifiers.

**Hard gate before run 4 (review C1).** Decode the receipts saved after **run 1**. Only the line `FULL INVALIDATE: GO` allows run 4. `STOP`, or no such
line: no run 4, ask the architect. STOP means that another stream (SIO, AES) is on and has a table: its table could lie in memory that
has been given away, and the invalidate would make the hardware read it again.
With GO, run 4 is done also after a TONE in run 2 or 3: only it tells whether a stale translation is the cause. Set `SpeakerDartPlace` back to 0 for it.

**After the last run, also after a stop (review C3):** delete `SpeakerDartPlace` and `SpeakerDartFlushAll`, read the key again and record that
both are gone.

Per run: `DART TEST:` line with the place set, status 0x00000000 and a new mapping number; `S-DMA VERDICT: ADDRESSES EQUAL` with the device
address of that place; `ring_pattern.py <run.txt> <raw-a60.txt>`. Rows `PTE.SLOT4*` of S-RCPT do not count in runs 2 and 3: the
ring is not there.

**Judge**, line `coherent R V fundamental` (and L), decoder with `AA_SENSE_LEVEL_DB=-100`:
- **TONE:** 0.15 to 0.27 LSB on both sides (right data 0.209), and the 2560-frame block is gone. This is the silent proof of a repair.
- **NO TONE:** below 0.05 LSB on both sides (part A and A2: 0.006 to 0.009).
- Anything else: report, no conclusion.

| Result | Reading | Then |
|---|---|---|
| run 2 TONE | device address 0x200000 leads elsewhere inside the DART | run 4 says whether a stale translation is the reason |
| run 2 no, run 3 TONE | both high addresses fail, the headphones' works | compare how the DART treats the two ranges |
| runs 2 and 3 no, block SAME as before | the address has no part in it | the fault is behind the DART: ADMAC channel 4 or its way to MCA cluster 1 |
| run 4 TONE | a stale translation, of whichever stream | the driver gets the invalidate at its start; m1n1 is the better place, architect's decision |
| run 1 shows a tone | the fault does not come up in this boot | stop, compare the boots |

If the block of run 1 is SAME as in `raw-a60.txt` although the machine was started anew, its source is fixed content and
not leftover memory.

**Result of part A4 (EXP3314, 2026-12-25): the device address decides.** Judged from the raw receipts, all runs muted and VALID, no DART fault:

| Run | Device address | V tone L / R, expected 0.209 LSB | Block |
|---|---|---|---|
| 1 | 0x200000 | 0.017 / 0.002: NO TONE | there, SAME as in EXP3312 (another boot): shift 2, match 0.96 |
| 2 | 0x300000, same physical memory | 0.212 / 0.222: **TONE** | gone |
| 4 | 0x200000, all 16 streams invalidated | 0.015 / 0.003: NO TONE | back, SAME as run 1: match 0.94 |

Run 3 was not needed. One run per setting, one boot. Ruled out: ADMAC channel 4, its SRAM and the way to MCA cluster 1 (run 2 uses all of them);
a stale translation, as far as an invalidate of all streams clears it (run 4).

**Cause, proven with the firmware bytes read at the proxy stop of EXP3318 (2026-12-25).**
- `/arm-io/sio` `segment-ranges`: `__TEXT` physical 0x801530000, remap address 0x200000, size 0x1c000; `__DATA` remap 0x220000, size 0xf8000.
- `/arm-io/dart-sio` `vm-base` = 0x21c000 = the end of `__TEXT`. Our ring 0x200000..0x205000 lies inside `__TEXT`; the slots of the headphones,
  the microphone and the sense channel do not. 0x300000 and the sense slots lie in the range of `__DATA` and work.
- At 0x200000 the ADMAC gets the SIO firmware's code, whatever our page table says. **Which mechanism does that is still not known.**
- **Proof:** the first 0x5000 bytes of `__TEXT` (physical address from the live ADT, read only; the file stays local) are the recorded block, read
  as 2560 frames of two 32-bit words. The left amplifier plays the even words, the right one the odd words:

| Run | Place in the ring, left / right (frames) | Match with its own words, left / right | Share of the repeating power explained |
|---|---|---|---|
| EXP3312 a60, 0x200000 | 573.6 / 573.7 | 12.6 / 17.5 sigma | 100 % / 96 % |
| EXP3314 run 1, 0x200000 | 575.7 / 575.5 | 13.3 / 16.5 sigma | 145 % / 92 % |
| EXP3314 run 4, 0x200000 | 389.7 / 389.6 | 13.7 / 14.6 sigma | 107 % / 100 % |
| EXP3314 run 2, 0x300000 (control) | none | 3.2 / 3.3 sigma = chance | - |

  The gain from the words to the V sense is 0.17 to 0.27 LSB per full scale up to 18 kHz; our own tone gives 0.209. The same words in random order
  reach at most 4.1 sigma. The shares scatter because the noise is as strong as the block at mute.

### Part B: -80 dB, Pavel at the machine (replaced by S-FIRST, part 2; not to be run)

Level and limits of step 1s (`appliedCdB=-8000`, PLAY_CFG2 0xa0, same stop values). Order fixed, 60 s each, mute between them:

1. `spk.exe tone 60`: full-scale 1 kHz.
2. `spk.exe zero 60`: all samples zero. `SpkPcmRcpt` must show `or` = 0 for both channels, otherwise the step does not count.

Both are expected to be inaudible. A clear tone or any harsh sound: mute at once.

| Ring sum with the tone | with zeros | Reading |
|---|---|---|
| REPEATS | REPEATS, about as strong | the data does not come from our buffer. Compare the two patterns, see below |
| REPEATS, period 16 | NOTHING REPEATS | first suspect **distortion** of the 1 kHz tone: it leaves exactly 3, 6 and 9 kHz, which repeat every 16 frames |
| REPEATS, longer period | NOTHING REPEATS | a stuck **old copy** of our buffer |
| NOTHING REPEATS, 3/6/9 kHz lines still there | any | not tied to the ring: the amplifier itself, or a length that does not divide 2560 |
| NOTHING REPEATS, no lines, 1 kHz present | NOTHING REPEATS | the tone arrives now: compare with EXP3308 before anything else |

Our buffer in the **wrong order** gives NOTHING REPEATS: the tone moves by a third of a period per lap and cancels.

**Offline, for every run:** `tools/audio/ring_pattern.py <tone.txt> <zeros.txt>`. The decoder folds only down to 256 frames, so it
calls a 16-frame repeat "256"; the tool folds down to 16. For row 1 it also compares the two patterns at every shift:
SAME = one fixed block (foreign memory or an old block in a buffer), DIFFERENT = data that changes, UNCLEAR = no conclusion.

The length points to the place: **2560** frames = the whole ring, **1280** = one descriptor again and again, **256 or 512** = a small
buffer after the DMA (ADMAC SRAM, MCA), **16** = distortion. Expected strength for full-scale random data: 1.2 LSB rms; detection limit
about 0.1. Later package: the DART ERROR and its address registers at the stop too.
Report left and right separately. No step after part B, whatever it shows.

## S-FIRST: 0.1.12.29, from the silent proof to the first sound

Order of the acting architect, 2026-12-25, after EXP3314 (S-RING, part A4). 0.1.12.29 moves the audio window to 0x400000, away
from the SIO firmware. Part 1 is silent and needs nobody; **it passed in EXP3318.** **Part 2 is closed until Pavel's own yes, given in the chat of the bench
session, with Pavel at the machine.** Of part 2, step 1 (-80 dB) passed and step 2 (-60 dB) did **not pass**:
no louder step until its cause is known.

| Slots | Device address |
|---|---|
| headphones | 0x400000, 0x440000 |
| microphone | 0x480000, 0x4c0000 |
| speakers | 0x500000, 0x540000 |
| V/I sense | 0x580000, 0x5c0000 |

### Gates (one missing: play nothing)

- Installed files and decoder: the hashes in `SHA256SUMS` of the 0.1.12.29 folder. `SpeakerProtection` = 1. Neither `SpeakerDartPlace` nor
  `SpeakerDartFlushAll` in the service's `Parameters` (0.1.12.28 only; 0.1.12.29 does not read them). Built with `AaSpkStage=S` and
  `AaSpkSense=diagnostic`, no guard test. **No `evidence` build before the SS_FEED limits are set again:** they were provisional.
- **Mute around every device restart, the install included.** The amplifiers stay at mute (0xc8) until Windows asks for a volume, but
  Windows may bring back an older one, at most -30 dB: audible, harmless for the coil. So:
  1. **Before** the install and before **every** restart: mute the endpoint, set its volume to the minimum. The Windows sound scheme stays as it is
     (Pavel, 2026-12-25), so a system sound can play at the volume that is set: the mute is what keeps this silent.
  2. **After** it: mute again, because the driver writes the receipt only at a volume or mute call. Then read a **CURRENT** `SpkVolRcpt`:
     `stage=1`, `ceilingCdB=-3000`, `muted=1`, `appliedCdB=-10000`. Anything else, or a STALE receipt: stop, play nothing.
- Only `spk.exe` plays: Steam, games, browser and players closed. m1n1 guard gates as in S-RING.
- Restart the audio device before every run; the decoder must show `starts=1`. Save the raw receipts after every run, before anything else.

### Part 1: silent, nobody needed

| Run | Play, endpoint muted | Question |
|---|---|---|
| 1 | `spk.exe tone 60` | does our tone arrive? |
| 2 | device restart, `spk.exe tone 60` | again, with new tables and new memory? |
| 3 | device restart, `spk.exe zero 60` | is it really our data? |

**Judge**, `AA_SENSE_STEP=1s`, `AA_SENSE_LEVEL_DB=-100`:
- **Runs 1 and 2, both sides:** coherent V fundamental 0.15 to 0.27 LSB (right data 0.209), WORDS CORRECT, and `ring_pattern.py <run.txt>
  <raw-a60.txt of EXP3312>`: NOTHING REPEATS. The decoder does not judge the ring any more.
- **Run 3, both sides:** V fundamental below 0.05 LSB, NOTHING REPEATS. `SpkPcmRcpt` shows `or` = 0 for both channels.
- **Every run:** `S-DMA VERDICT: ADDRESSES EQUAL`, descriptor 0 at 0x00500000; `PTE.SLOT4.*`, `PTE.SLOT4B.*`, `DESC0.*` and `DESC1.*` PASS;
  `S-DART VERDICT: NO FAULT`; no guard violation, link fault or lease expiry. The V/I sense channel is tested by this too: its words
  arrive at 0x580000.
- `S-RCPT VERDICT` is no gate here. After a stop it says FAIL for ten clock and port rows whose written value is the stop's zero, although
  the value read is right (EXP3314, all runs).
- Anything else: report, no further run, no part 2.

**Regression of the headphone path, silent:** jack empty, nobody's headset in it. `ForceJackPlugged` = 1 in the device key, device restart,
headphone endpoint muted, 10 s tone on the headphones. Pass: `StreamRcptTx` with `admacErrors=0` and about 48000 frames per second in
`PosRcptTx`, no step FAIL that 0.1.12.12 did not show. Its ring is now at 0x400000. Afterwards `ForceJackPlugged` = 0, device restart, read back.

**The microphone** (now at 0x480000) has no endpoint without a headset. When Pavel offers one: record 10 s, `StreamRcptRx` with
`admacErrors=0`, the recording is not all zeros. Until then the microphone counts as **not tested** with 0.1.12.29.

**What the headphones play is not proven at 0x400000.** The silent run shows that the DMA runs, not that the right data arrives: the wrong
data at 0x200000 caused no DART fault either. Only when Pavel offers: the first playback with the **headset off the ears**, lowest
level, a known tone (1 kHz). On the ears only after that tone is clean.

**Result of part 1 (EXP3318, 2026-12-25, 19:18 to 19:23Z, one boot, all muted): PASSED.** V fundamental in LSB peak:

| Run | Left | Right | Ring | SIO firmware bytes |
|---|---|---|---|---|
| 1, tone | 0.2177 | 0.2207 | NOTHING REPEATS | not found |
| 2, tone after device restarts | 0.2137 | 0.2254 | NOTHING REPEATS | not found |
| 3, zeros after device restarts | 0.0156 | 0.0040 | NOTHING REPEATS | not found |

- All runs: WORDS CORRECT in runs 1 and 2, `or` = 0 in run 3, S-DMA ADDRESSES EQUAL, S-DART NO FAULT, one grant and one drop, no amplifier fault,
  no violation, no expiry. "Not found": the firmware words reach at most 4.2 sigma, as much as chance; in EXP3312 and EXP3314 it was 12.6 to 17.5.
- Run 2 has one `SpkPcmRcpt` jump. It lies in the last completed chunk (2251), 160 frames before its end: the player had stopped, and the end
  of the tone meets older data in the ring. It can only click at the end of a stream. A jump at any **other** completion is a finding.
- **Headphone path:** all stream steps status 0, 377 completions in 10 s = 48000 frames per second, `admacErrors=0`. What it plays stays unproven.
  Its Windows volume stood at **0 dB, the maximum** (muted): before anybody listens, set the lowest level first.
- **Microphone:** not tested.

### Part 2: audible steps, each with Pavel's own yes for that step

Before the first: part 1 passed, Pavel at the machine, headset out, stop word "Стоп" / "Stop". The start state is muted. Set the level, read
`appliedCdB`, then play. Mute after every step; read before asking for the next. Never skip a step, **never above -30 dB**. "No
sound" is a reading, not a reason to go louder. Protection, stop values and the row for the current: S-LADDER; its gates 2 and 5 are
replaced by part 1 and the gates above.

| Step | Level | Play | `appliedCdB` | PLAY_CFG2 | Pass on both sides | Yes |
|---|---|---|---|---|---|---|
| 1 | -80 dB | tone 60 s | -8000 | 0xa0 | the list below; nothing to hear | own yes |
| 2 | -60 dB | tone 10 s | -6000 | 0x78 | `1a1` "not distorted"; level, see below; Pavel: no buzz | own yes |
| 3 | -40 dB | tone 10 s | -4000 | 0x50 | `1b`, level -40: CLEAN; Pavel: even tone | own yes |
| 4 | -30 dB, the end | tone 5 s | -3000 | 0x3c | `1b`, level -30: CLEAN, 10 dB +-1 dB above step 3; Pavel accepts the sound | own yes |

**Step 1, numbers only** (`AA_SENSE_STEP=1s`, `AA_SENSE_LEVEL_DB=-80`), left and right:

| What | Expected | Pass |
|---|---|---|
| 1 kHz in V | 2.09 LSB peak | 1.48 to 2.95, WORDS CORRECT |
| 3, 6 and 9 kHz in V | noise, about 0.01 LSB each | each at most 0.10 LSB (5 % of the tone); EXP3308 had 0.034 to 0.073 **without** any tone |
| Repeated data, `ring_pattern.py <run.txt> <raw-a60.txt>` | NOTHING REPEATS | NOTHING REPEATS. The old block would be 1.2 LSB rms here, over ten times the limit |
| Harmonics 2 to 10 together | a few % | below 30 % |
| 1 kHz in I | 1.59 LSB peak | at most 2.25; a low current is only written down |

REPEATS every 16 frames with the tone present: that is distortion of our tone, not the old block. Report, no louder step.
A clear tone at -80 dB, or any harsh sound: mute at once.

**Result of step 1 (EXP3318, 2026-12-25, 19:31 to 19:32Z, Pavel's yes in the bench chat): PASSED.** LSB peak:

| | Left | Right | Limit |
|---|---|---|---|
| 1 kHz in V, expected 2.09 | 2.1527 | 2.0829 | 1.48 to 2.95 |
| Largest of 3, 6, 9 kHz in V | 0.0145 | 0.0083 | 0.10 |
| Harmonics 2 to 10 | 0.4 % | 0 % | 30 % |
| 1 kHz in I | 1.7812 | 1.8308 | 2.25 |

- WORDS CORRECT, NOTHING REPEATS, the SIO firmware bytes not found, PLAY_CFG2 0xa0 in all 57 readings, no fault, one grant and one drop.
- From mute (-100 dB) to -80 dB the tone rose by 20.0 dB left and 19.4 dB right (mean of runs 1 and 2). **The volume really works there.**
- V over I gives about 4.5 ohm left and 4.2 ohm right, inside 2.45 to 7.35.
- **The single peak on the right is no reason to stop.** Loudest ACTIVE I chunk 25.8 LSB rms, V 15.6, shadow power maximum 507 microwatt. It is in all nine
  muted runs of EXP3312, EXP3314 and EXP3318 too, with zeros as well: 24.0 to 26.8 LSB rms and 435 to 578 microwatt. So it does not come from what is
  played. It is already in the first reading, 1.2 to 2.7 s after the start, and nothing louder came later. EXP3312 caught the stream at its second
  50 ms chunk: 96.8 LSB rms with a DC offset, zeros playing, not yet ACTIVE. So it is the right amplifier's start; that 25.8 is the first ACTIVE chunk is
  an inference. It is 16 times below the 8.1 mW of the ceiling. New is: above 30 LSB rms (35 at -60 dB, the tone adds to it), or on the left side.

**Step 2 also judges the level.** "fundamental avg" of the L V and R V lines: about 15 LSB rms (6.3 mV) per side. **Above 29 LSB rms (12.6 mV,
+6 dB) on either side: stop.** Read it yourself, the decoder does not judge it.

**Limits used for step 2** (10 s, decoder `1a1`, level -60): V 10.5 to 20.9 LSB rms, stop above 29; I at most 15.9 LSB rms; 3, 6 and 9 kHz in V at most
0.20 LSB peak each (1 % of the tone); right current chunk at most 35 LSB rms. The V floor limit of 10 does not apply, the tone is in that number.

**Result of step 2 (EXP3318, 2026-12-25, 19:36Z, Pavel's yes in the bench chat): NOT PASSED, no stop value reached.** Pavel heard a clear, very quiet tone.

| | Left | Right |
|---|---|---|
| V, I fundamental, LSB rms | 14.84, 12.64 | 14.64, 13.10 |
| 2, 3, 4 kHz in V, LSB peak (noise 0.02) | **0.530, 0.240, 0.106** | 0.020, 0.010, 0.010 |
| V from -80 to -60 dB, against exactly ten times | -2.55 % +-0.37 % | -0.64 % +-0.38 % |
| I from -80 to -60 dB, against exactly ten times | +0.37 % +-0.44 % | +1.15 % +-0.43 % |

- **Not our data:** both channels get the same samples, no jump, the right side is clean. **Hardly the speaker:** the amplifier sets this voltage [inference].
- **Left amplifier or its voltage sense.** The left current grew as it should, the left voltage reading did not: that points to the sense. Not proven, because the
  receipt has harmonics for the V channels only.
- **They grow faster than the tone** (corrected, the first version called the growth unknown). A fixed share of the tone would be 0.054 LSB at 2 kHz at -80 dB;
  measured 0.005 +-0.008, 6 sigma below. The power is at least 1.4; the square fits (0.0053). Anything in the data, before the amplifier's
  digital volume, would keep its share: **so it is not the data, whatever the ring holds.**
- **Not the rounding of the sense:** without any noise a perfect sine of 21 LSB shows at most 0.17 LSB at 2 kHz and 0.18 at 3 kHz; the 9 LSB rms of
  noise before the rounding take even that away.
- **Not the settings:** 32 registers per amplifier, read in three slots, are equal left and right except the audio slots (0x0D, 0x0F, 0x10), temperature
  and battery voltage. Against Linux: word length 32 and RX_SCFG 01, on both sides. There is no macOS reading of these registers.
- **Not only at the start:** 2 kHz was 0.50 +-0.04 after 2.1 s and 0.53 +-0.02 over the 10 s.
- **Next:** S-HARM. No louder step before that.

**What makes -30 dB safe** is the calculation: 8 mW for a sine, 16 mW for a square wave, per speaker. That EXP2770 already played at
-30 dB proves less: it probably played the wrong block, and a real full-scale tone has about 1.5 times its power.

## S-HARM: 0.1.12.30, the amplifier or its voltage sense?

Order of the acting architect, 2026-12-25, after step 2 of S-FIRST. 0.1.12.30 = 0.1.12.29 plus one thing: the sense receipt also has harmonics 2 to 10
of both **current** channels. Volume, ceiling and protection are unchanged. **Every audible run needs Pavel's own yes for that run, with Pavel at the
machine; nothing louder than -60 dB.** Four runs of 60 s, about 15 minutes.

**Idea:** a bent output voltage drives a current through the speaker, so V and I both show the harmonic. One that only the V sense makes is not in the current.

### Before

- Gates of S-FIRST, with the hashes of the 0.1.12.30 folder. Player: `spk.exe` from `AUDIO-RING-TOOLS/next30` (`tone`, `ltone` = left only, `rtone` = right only).
- **Silent first:** muted, `spk.exe tone 60`, judged as run 1 of S-FIRST part 1. Not passed: no audible run.
- Restart the audio device before every run (muted before and after), save the raw receipts after every run, mute between the runs.

### Runs, the quieter one first

| Run | Level | Play | `appliedCdB` | PLAY_CFG2 | Question | Yes |
|---|---|---|---|---|---|---|
| 1 | -70 dB | `tone 60` | -7000 | 0x8c | with run 2: how does it grow? | own yes |
| 2 | -60 dB | `tone 60` | -6000 | 0x78 | **is it in the current?** | own yes |
| 3 | -60 dB | `ltone 60` | -6000 | 0x78 | does it need the right side? | own yes |
| 4 | -60 dB | `rtone 60` | -6000 | 0x78 | does the right side reach the left sense? | own yes |

If the time runs out, run 2 counts most. `SpkPcmRcpt` shows `or` = 0 for the silent side in runs 3 and 4, otherwise the run does not count.

### Limits, set before the run

| What, per playing side | -70 dB | -60 dB |
|---|---|---|
| 1 kHz in V, LSB peak | 6.6, pass 4.7 to 9.3 | 20.9, pass 14.8 to 29.5 |
| 1 kHz in I, LSB peak | at most 7.1 | at most 22.5 |
| **Each of 2 to 10 kHz, in V and in I** | **1 % of the tone: 0.066** | **1 % of the tone: 0.21** |

**Stop** (mute, no further run): V above 29 LSB rms or 1 kHz above twice the expected value; right I chunk above 35 LSB rms, left above 30; any amplifier fault, guard violation
or lease expiry; a buzz or any harsh sound; Pavel says stop.

**Why 1 %, and why the same for every line:**
- Step 3 of S-FIRST demands less than 1 % for all harmonics together, so a single line above 1 % can never pass there.
- The healthy right side has 0.1 %, ten times less. The noise of a 60 s run is about 0.008 LSB, eight times below the limit even at -70 dB.
- Relative, because wrong data in the ring (what 3, 6 and 9 kHz were watched for) scales with the volume too. A limit never lies below five times the noise.
- This loosens nothing: at -60 dB it is 0.21 against the old 0.20 for 3 kHz. The left side of EXP3318 fails it at 3 kHz (0.24) **and now at 2 kHz** (0.53).

### Judge

`python3 tools/audio/sense_harmonics.py <run1.txt> <run2.txt>`: amplitude, phase to the tone, one verdict per side, and the law of growth.
**2 kHz, 3 kHz and the strongest line must all say the same**, otherwise UNCLEAR. Expected in the left current: 0.45 LSB at 2 kHz, 0.20 at 3 kHz.

| Verdict, left, run 2 | Left current, each judged line | Meaning | Then |
|---|---|---|---|
| IN THE OUTPUT | 0.5 to 1.5 times the expected value, **and** its phase within 45 degrees of V, each against its own tone | the output is bent, most likely | the settings are equal already: registers we do not read yet, against Linux. No louder step |
| ONLY IN THE V SENSE | below a quarter of the expected value | the sound is right, the measurement is not | the rule for the protection, below. Then the architect may decide about -40 dB |
| UNCLEAR | anything else | no conclusion | no louder step |
| CLEAN | | nothing above the limit | run 2: it has gone, the start or the package matters; repeat run 2 |

- IN THE OUTPUT is **the weaker verdict**: a reference or supply that both senses share, or a speaker whose own current is bent, can look the same.
- The phase: no speaker takes a current that is turned by more than that, or one above what its coil resistance allows. At 1 kHz V and I are 3 to 6 degrees apart (EXP3318).
- **CLEAN at -70 dB does not mean that the fault is gone:** a square law gives 0.053 LSB there, below the limit of 0.066. The tool then names the line; judge the growth.
- **Growth, runs 1 and 2, 2 kHz:** power 2 gives 0.053 LSB at -70 dB, power 1.4 gives 0.106. Three levels with EXP3318, not two.
- **Run 3:** the harmonics stay: the left side alone. They vanish: the right side takes part.
- **Run 4:** the tool's verdict for a silent side does not count. Left V and I at 1 kHz: below 0.21 LSB, more is crosstalk.
- The growth of runs 3 and 4 is not judged; the tool compares both sides only.

### If it is the sense: what the protection must do before -40 dB

- The model multiplies V and I. A left V that reads 2.55 % low makes the power 2.55 % low, and at the limit (70 K above the start of 50 C) the coil 1.8 K hotter than
  calculated. The 15 K of headroom cover a V error up to 17.6 % (70 K / (1 - e) = 85 K). **At -40 dB the error is unknown:** 25 % if the square goes on, that is
  23 K, more than the headroom.
- Today this harms nothing: the model is a shadow. The volume ceiling protects, and it does not use the sense.
- **Rule for the model, before it may protect** (review of b84a10d2c; not coded, not in 0.1.12.30): never believe a V lower than the one we sent.
  1. Per block the power is the largest of: measured V times I; sent V times I; sent V squared over the coil resistance (in case I reads low).
     The maximum is taken on the power of the block, never per sample.
  2. Sent V comes from the samples and from the volume and gain **read back** from the amplifier, plus a tolerance.
  3. The measured V stays one half of the maximum, and a large difference to the sent V is a fault: EXP2770 played firmware although we "sent" something else.
     Today that check reacts only below half (`SS_FEED_LOW`).
  4. The sent V is never used to calculate the coil resistance.
- **-40 dB stays closed until S-HARM is judged.**

## S-LADDER: the attended part after S-SILENT, on one page (package 0.1.12.26; Pavel at the machine)

Condensed 2026-12-25 from S-SENSE v2, S-FS and `SOUND_HOUR_BENCH.md` 5.3. **Where they differ, this page counts.** New limits: only
step 1s and the V floor rule (architect, 2026-12-25). Nothing here has run with 0.1.12.26.

### What protects the speakers, and what does not

- **Protects:** the volume ceiling compiled into the driver (-30 dB, code 0x3c, 16 dBV gain step), whatever Windows asks; the
  m1n1 lease, which mutes about 300 ms after the driver stops renewing; the amplifier's own fault shutdown; the person who mutes.
- **New in 0.1.12.26:** the driver compares the volume and gain it reads back with what it set, on both amplifiers: right before
  ACTIVE, right after it, once a second, and at the stop. Louder than set, or another gain, takes the amplifiers down
  (`LEVEL` in the decoder). This is the only fault that could really harm: a volume that does not attenuate. During play
  it can take up to about 1 s until the next compare.
- **Does not protect yet:** the temperature model. In 0.1.12.26 it is a **shadow**: it calculates, but lowers and stops nothing.
  Its temperatures are calculated, not measured, and start at the worst case of 120 C. So **-30 dB is the end of the ladder**,
  and somebody must read the numbers after every step.
- The highest power at the ceiling is 8.1 mW for a sine and 16.25 mW for any signal, per speaker (SPEAKER_STAGE3 4.9). That is
  about 0.5 C and 1 C of coil heating. It rests on TI's meaning of the gain codes, which step 3 measures for the first time.

### Entry gates (one missing: no attended part)

1. Checkpoint 1 on b016a77a and checkpoints 2 and 3 on 86cda775 passed (`SPEAKER_GUARD_DEEP_IDLE.md` section 6), with the
   graphics package that is installed now. 2 and 3 (S-GTEST, 0.1.12.24): **passed in EXP3308.** 2: m1n1 took the grant away by
   itself 250.1 ms after it (transitions 8 and 9, EXPIRED). 3: only the clock error 0x04 during 22.6 ms without a clock, none after it.
   **Review of 0.1.12.26 (2026-12-25): yes with conditions, no code defect; the conditions are on this page. The ladder stays
   closed until all gates have passed and the architect opens it.**
   **0.1.12.23 and 0.1.12.25 are withdrawn (architect, 2026-12-25); never install them for sound.**
   0.1.12.23 reads the amplifiers' latched faults a second time for the receipt and ignores that answer. Reading clears them, so
   a short over-current or over-temperature fault between the two reads is lost. 0.1.12.25 fixed only that. 0.1.12.26 also
   compares volume and gain, and masks no latched bit by the reading before ACTIVE. An over-temperature, over-current or
   supply fault, or a wrong level, mutes the amplifiers, and they stay muted until the audio device restarts. A fault
   already present before the start prevents the start.
2. S-SILENT: **WORDS CORRECT on both sides**, and the muted control fell by 4.5 +-1.5 dB. WORD ERROR, HALF LEVEL or
   INCONCLUSIVE: nobody listens; report. **Not met: EXP3308 was INCONCLUSIVE. Step 1s replaces this gate
   (architect, 2026-12-25), but only with WORDS CORRECT on both sides. Step 1s needs Pavel's own yes first:** given on
   2026-12-25, passed on by the architect, with Pavel at the machine. Nothing louder is covered by it.
3. Pavel at the Mac, headset out, stop word "Стоп" / "Stop" agreed, each step announced with a clock time.
4. Steam, games, browser and players closed: only `spk.exe` may play. The endpoint also carries game and system sounds.
5. **0.1.12.26** installed, pinned by the hash of the installed file, not by its version: `AppleAudio.sys` sha256
   `234fa36406b1c7fe8fe9307b825caedf17d456237064cab9c1d9b84f8b239f91`. The file must **not** contain the text
   `SpeakerGuardTest` (UTF-16; 0.1.12.24 does), and the **device key** (`$k` of S-GTEST, where `SpeakerProtection` is) must have no
   such value. It is not in the service's Parameters.
   `SpeakerProtection` = 1, device restarted. Decoder of the same package, sha256
   `042b34c5302acfcbd1a2a1041bea076b1639ff98660ea3bb101792babd692650`. The endpoint of 0.1.12.26 comes up at **-30 dB**,
   so the ARMLOW step of EXP2770 must lower it at once. From 0.1.12.27 on it starts at the floor, but Windows may bring back an older volume. Then `SpkVolRcpt`: `stage=1`, `ceilingCdB=-3000`, `appliedCdB` <= -9000.
   Any other value, hash or text found: play nothing.

### The steps

Tone = `spk.exe tone <s>`: 1 kHz, full scale, both speakers, 48 kHz, shared mode. Set the volume, read `appliedCdB`, **then**
play. **Restart the audio device before every step.** The driver clears the noise, voltage, distortion and rail numbers of the sense receipt
only at a device start, not at a new tone. Without the restart they are averages over all steps so far: with correct levels
step 3 would read 4.7 dB and step 4 7.7 dB too low, so a level that is too loud could look right. The decoder must show `starts=1`.
After each restart 0.1.12.26 is back at -30 dB; from 0.1.12.27 on the driver starts at the floor, but Windows may bring back an older
volume, at most -30 dB. In both cases: mute before the restart, lower the endpoint after it and wait for a **CURRENT** `SpkVolRcpt` (the driver
writes it only at a volume or mute call, so it can be missing at first). Only then play.
This also holds for the muted control of step 1s. **Save the raw receipts after every stream, before the next restart or stream:**
the raw data of the tone run of EXP3308 was lost because the control overwrote it.
One stream per step. Mute after each step; the next one starts only after the reading. **Never skip a step.**
**"No sound" is a reading, not a reason to go louder:** read the receipt; never repeat at, or go to, a louder step to hear something.

| # | Level | Play | `appliedCdB` | PLAY_CFG2 | Voltage, current per speaker | Decoder | Next step only if |
|---|---|---|---|---|---|---|---|
| 1 | -95.5 dB | tone 10 s | -9550 | 0xbf | 0.1 mV (below the noise) | `1a` | PASS; Pavel hears nothing |
| **1s** | **-80 dB** | tone **60 s** | -8000 | 0xa0 | 0.63 mV, 0.13 mA | `1s`, level -80 | WORDS CORRECT on **both** sides and the muted control passes (below) |
| 2 | -60 dB | tone 10 s | -6000 | 0x78 | 6.3 mV, 1.3 mA | `1a1` | "not distorted"; Pavel: no buzz |
| 3 | -40 dB | tone 10 s | -4000 | 0x50 | 63 mV, 13 mA | `1b`, level -40 | CLEAN on both sides, all `1b` lines pass; Pavel: even tone |
| 4 | **-30 dB, the end** | tone **5 s** | -3000 | 0x3c | 200 mV, 41 mA | `1b`, level -30 | CLEAN on both sides; Pavel accepts the sound |
| 5 | -30 dB | `spk.exe music 10` | -3000 | 0x3c | - | receipts, full stop table | no stop value |
| 6 | -30 dB | `spk.exe music 20` | -3000 | 0x3c | - | receipts, full stop table | end |

- **Order: 1, 1s, muted control of 1s, 2, and so on.** Step 1s is the first measurement of a known tone on this machine.
- If the loudest ACTIVE chunk of step 1 is above 10, the decoder prints no 1b level and `S-SENSE 1a VERDICT: FAIL`. If "V noise floor" is
  its **only** FAIL line and the floor row below is met, step 1 counts as passed; step 3 then uses -40 dB.
- **Music only if the volume really works:** the measured voltage must rise from step 3 (-40 dB) to step 4 (-30 dB) by **10 dB
  +-1 dB, on each side**. Otherwise no step 5. If step 3 ran at another level, there is no music.
- `1b` "BETWEEN" (1 to 5 %): repeat the same step once. A second BETWEEN ends the ladder as inconclusive.
- If step 1 prints a 1b level below -40 dB, step 3 uses that level; the ladder then ends after step 3.
- Left and right alone are not in this ladder: `spk.exe` has no recorded option for it (S2 stays open).

### Step 1s: does the amplifier play the right words? (-80 dB, 60 s)

**Before:** Pavel's yes, Pavel at the machine, step 1 passed. Restart, lower the endpoint, wait for a CURRENT `SpkVolRcpt`, set -80 dB,
read `appliedCdB=-8000`. Any other value: play nothing. **After a restart 0.1.12.26 starts at -30 dB until the first volume call (later versions at the floor):
no stream and no other player before the receipt of this instance (CURRENT, not STALE) says -8000.** **5 s into the tone** read `SpkAmpRcpt`, slot PERIODIC: PLAY_CFG2 0xa0,
PLAY_CFG0 0x0a, PWR_CTRL 0x00 on both amplifiers. Anything else: mute. **Mute at once, too, if Pavel hears a clear tone:** at -80 dB none is expected.

Decoder: `AA_SENSE_STEP=1s`, `AA_SENSE_LEVEL_DB=-80`. Each line counts for **both** sides, "coherent L V" and "coherent R V":

| What | Expected | Pass | Stop and report, no louder step |
|---|---|---|---|
| Fundamental | 2.09 LSB peak | **1.48 to 2.95** (+-3 dB) | outside, or no tone |
| Current fundamental, "coherent L I" and "R I" | 1.59 LSB peak (0.13 mA rms at 4.9 ohm) | at most **2.25** (+3 dB) | above 2.25 on either side |
| Harmonics 2 to 10 | a few % (noise); about 15 % if the amplifier cuts at 16 bits | **below 30 %** | 30 % or more |
| Noise per bin | 0.005 to 0.008 LSB | at most **0.26** (1/8 of the level) | above |
| Verdict per side | WORDS CORRECT | WORDS CORRECT, twice | WORD ERROR, HALF LEVEL, INCONCLUSIVE, or one side only |
| V floor, quietest and last ACTIVE chunk | about 7 to 9.5 LSB rms | at most **10** | above 10 (loudest chunk: floor row below) |

**The current is only reported beside the voltage.** Both sides must show the tone in V. A low current, down to none, fails nothing: write
it down. The real impedance at 1 kHz is not known; 2.45 to 7.35 ohm would give 3.18 to 1.06 LSB. The stop value of 2.25 is
therefore the strict one. The loudest I chunk has its own stop, see the current row below.

The rest of the table below counts too. **Then the muted control:** restart, endpoint muted, `SpkVolRcpt` with `muted=1` and
`appliedCdB=-10000`, the same 60 s tone, `AA_SENSE_LEVEL_DB=-100`. During the tone PLAY_CFG2 must be 0xc8. Pass: the coherent V
fundamental is **at most 0.30 LSB peak** on both sides (0.21 calculated for -100 dB, plus 3 dB). `1s ... FAIL` is expected here and does
not count: read the number. Above 0.30, the tone does not come from the amplifier's output, and step 1s proves nothing: stop.

**Power:** 0.08 microwatt expected. If the volume attenuated only what EXP3308 showed at -95.5 dB (59.5 dB right, 64.1 dB left) and its
steps are right, it would be 0.32 mW for a sine and 0.65 mW for a square wave, below 1 mW. This assumes that the senses show the
real output, which step 1s is the first to test. EXP2770 has already played at -30 dB, 100 volume steps louder, but probably the wrong block;
a real tone has about 1.5 times its power. The calculated 8 mW (sine) and 16 mW (square) at -30 dB are the safety case.

**No tone at -80 dB:** cutting at 16 bits is then ruled out as the cause. The ladder stays closed.

**Result (EXP3308, 2026-12-25, 0.1.12.26): the tone does not arrive, but the amplifiers are not silent either.
The ladder stays closed.** Tone 13:45:45-13:46:49Z, muted control 13:50:22-13:51:26Z (third try; the first two lasted only
seconds). Both have 599 + 600 chunks. V in LSB peak:

| | Left | Right |
|---|---|---|
| 1 kHz at -80 dB, expected 2.09 | 0.0070 (noise 0.012) | 0.0052 (noise 0.003) |
| 3, 6, 9 kHz at -80 dB | 0.068, 0.073, 0.034 | 0.041, 0.042, 0.034 |
| 3, 6, 9 kHz muted | 0.006, 0.000, 0.010 | 0.007, 0.006, 0.008 |
| 2, 4, 5, 7, 8, 10 kHz at -80 dB | 0.003 to 0.019 | 0.001 to 0.005 |
| Power between the lines, against muted | +3.8 % +- 2.2 % | +11.1 % +- 2.2 % |

- **Measured:** the 3, 6 and 9 kHz lines are there at -80 dB and gone when muted, so they come through the amplifier.
  They do not belong to the 1 kHz tone, which is absent on both sides (V and I).
- **Excluded:** cutting at 16 bits (would leave 1.7 LSB at 1 kHz) and words shifted by 1 to 22 bits (would leave at least
  0.35 LSB in several harmonics).
- **Also excluded (calculated later):** 85 fixed ways to misplace or reorder the bits, bytes, words or channels of the right data.
- **Fits best [inference]:** both amplifiers repeat a fixed block of unrelated data. A block that repeats every 2560 frames,
  the length of the DMA ring, or every 256, 512 or 1280, can show only 3, 6 and 9 kHz among the ten measured frequencies. Full-scale random data would give
  0.05 LSB per line and the same per bin between the lines (simulated); measured are 0.061 / 0.039 and 0.044 / 0.040. A
  256-frame block would leave nothing between the lines; it fits only if the raised floor there is the amplifier's own noise.
- **Wrong memory address: possible, but not the first guess.** The DART finds its own tables, written the same way and only
  144 KiB below the ring, so addresses and uncached writes agree there. Speakers and headphones use the same buffer code.
  At -30 dB such data would be loud and harsh, as heard in EXP2770.
- **Not excluded:** noise and idle tones that the amplifier makes itself when it is not muted.
- **Proven only up to memory:** the CPU reads the right sine in the ring (`SpkPcmRcpt`), and the DMA ran in step (2252
  completions, no error). No receipt shows which words the DMA fetched or the MCA sent.
- `covered_long` rises by one with every m1n1 report, also with no tone in between; `gap_max_clr` stays below 1 ms.
- **Next (needs an order):** S-RING above, package 0.1.12.27.

**What the harmonics say** (calculated, V in LSB peak, tone 3.23 steps of 16 bits; noise per bin 0.005 to 0.008):

| Behind the volume | Fundamental | h3 | h5 | h7 | Sum of h2 to h10 |
|---|---|---|---|---|---|
| not cut at 16 bits | 2.06 | 0 | 0 | 0 | noise only |
| cut towards zero | 1.71 | **0.21** | 0.02 | 0.13 | about 15 % |
| rounded to nearest | 2.04 | 0.05 | 0.06 | 0.07 | about 6 % |

- **Cutting towards zero is confirmed** by h3 near 0.21 and h7 near 0.13 on both sides, with a fundamental near 1.71, and it would explain
  EXP3308. It is **refuted** by h3 and h7 at the noise. The fundamental alone decides nothing: a gain error looks the same.
- **It cannot be the harsh tone of EXP2770.** At -30 dB the tone is 1021 steps high, and cutting at 16 bits then makes only 0.03 % of
  harmonics. For 10 % at -30 dB only about 8 bits could be left, and then nothing at all would come out at -80 dB. So a visible
  tone at -80 dB also refutes that. A clean step 1s speaks against wrong words as such; it leaves what appears only at higher level
  (output stage, limiter, mechanical rattle), which steps 2 to 4 measure.

### Read after every step (decoder with `AA_SENSE_STEP` and `AA_SENSE_LEVEL_DB`)

| What | Good | **Stop** |
|---|---|---|
| Volume: `appliedCdB`, PLAY_CFG2, both amplifiers | as in the table | louder than the table (a **smaller** code) |
| **Read during the tone**, both amplifiers: PLAY_CFG2, PLAY_CFG0, PWR_CTRL (`SpkAmpRcpt`, slot PERIODIC) | as in the table, 0x0a, 0x00 | anything else, or no new PERIODIC reading in this step |
| Amplifier faults: `SpkAmpRcpt` | faults 0, readFail 0, LAT_INT0/1 0x00 | any fault (`FAULT`, `LEVEL`) or latched bit |
| Baseline before ACTIVE, both amplifiers | **0x00/0x00** | anything else |
| Guard: `SdzGuardRcpt` | grants = drops after the stop, hard false, clamped 0, refused 0 | hard, REVOKE, EXPIRED, clamped or refused above 0 |
| Guard line of m1n1, each tone step | attached, mute low after the stop; `gap_max_clr` <= 40000us; `long` unchanged since the report before the step; `covered_long` up by **at most one per host report** taken since then | pin high after the stop; `gap_max_clr` above 40 ms, or `covered_long` up by more than the reports |
| Current chunks (steps 1 and 1s and the control), L I and R I: "noise a..b" of the ACTIVE chunks, and `acRms` of "last chunk" | last chunk about 9 to 11; loudest L about 10 to 16, R about 26, once 106 | quietest chunk a or last chunk above **125 LSB rms**: mute at once. The **loudest** chunk b above 125 is recorded and stops nothing; finish the reading, then no next step until the architect has looked |
| V floor (steps 1 and 1s), L V and R V: "noise a..b" of the ACTIVE chunks, and `acRms` of "last chunk" | a and last chunk about 7 to 9.5 LSB rms | quietest chunk a or last chunk above **10 LSB rms**. The loudest chunk b is **recorded and stops nothing**; above **20** in step 1s: no next step until the architect has looked |
| V fundamental (step 2), "fundamental avg" of the L V and R V lines | about 15 LSB rms (6.3 mV) | above **29 LSB rms** (12.6 mV, +6 dB) on either side. **Read it yourself: the decoder does not judge it** |
| Voltage (steps 3, 4) | within +-3 dB | outside **+-6 dB**; 3 to 6 dB off: no next step |
| Current (steps 3, 4) = voltage / impedance line | 2.45 to 7.35 ohm | outside that range |
| Distortion | step 2 below 30 %, steps 3 and 4 below 1 % | step 2 above **30 %**, steps 3 and 4 above **5 %** |
| Power (`S-SHADOW`) | at most about 8 mW in steps 3 and 4, 16 mW with music | max above **30 mW** (16.25 mW plus noise) or min below **-10 mW** |
| Temperature (`S-SHADOW`, calculated) | coil and magnet end below their start; coil max 120 C | coil max above **121 C**, or any model fault |
| Sense | no rail hit, ADMAC errors 0 | rail hit in an ACTIVE chunk, any ADMAC error |
| Pavel | what the step says | "Стоп", louder than announced, harsh, rattling, a smell |

**Why 125 LSB rms for the current** (confirmed by the architect, 2026-12-25; the loudest chunk does not fail the step): this limit must work even if the V sense shows nothing. Step 1s was allowed on the condition that it stays
below 1 mW. The heat in the coil is I x I x 4.9 ohm, and 1 mW is 14.3 mA, which is 125 LSB rms. The loudest chunk ever seen while muted was
106 (12.1 mA, 0.72 mW, right, checkpoint 3) and 108 outside the ACTIVE chunks, so a lower number would stop falsely on the switch-on
transient. A switch-on transient lasts one chunk, so it cannot reach the
quietest or the last one; a current that stays is not a transient and is muted. At full output it would be about 11,250. A small error of the volume
does **not** reach 125 (with only 59.5 dB at -95.5 dB, step 1s would give about 71); that is what the current fundamental above 2.25 is for.

**"Last chunk"** means the last ACTIVE one: read it during the tone too, because after the stop the last chunk may not be ACTIVE.

**Why 10 and 20 LSB rms for the V floor** (architect, 2026-12-25): the quietest and the last chunk show whether the floor itself is
high (10, unchanged). The loudest chunk is judged by hazard: 20 LSB rms is about 8.5 mV, about 15 microwatt, in one 50 ms chunk, while full
output is near 14,700 LSB rms. It does not stop a step, because the right side has shown one loud chunk while muted: 64 LSB rms (27 mV,
about 0.15 mW) in checkpoint 3, where the clock also stopped once. In the tone run of EXP3308 its 64 lay outside the ACTIVE chunks.

**Steps 5 and 6 use this whole table too**, power and calculated temperature included. Only three rows need a sine and cannot be
read with music: voltage, current, distortion. For these, steps 3 and 4 and the 10 dB rule stand in.

**`S-RCPT VERDICT: FAIL (131 pass, 10 fail)` after a stop is known and harmless** if the ten are FE.STATUS, FE.SYNCGEN_STATUS,
FE.TX_STATUS, ENABLES, CLOCK_SEL and DATA_SEL of P0 and P1, and NCO.CTRL, each read as expected with `written=` 0: the stop
sequence has already written its zeros over the start values. The same ten appeared in EXP2780; during play it passed there.

**Clear the m1n1 gap window before each tone step**, while muted: `hv_sdzg_report(clear=True)`. In EXP3308 it held an uncovered 96 ms gap
since before S1. The clear resets **only** `gap_max_clr` and the poll figures. `covered_max` (70.9 ms in EXP3308) and both `long` counters run on
since the boot, so for these the change between the report before and the report after the step counts, not the value.
**Every host report is itself a covered gap** (EXP3308: 10 to 11 with no tone in between), so `covered_long` may rise by at most one per
report (architect, 2026-12-25). `gap_max_clr` still judges the step itself: at most 40 ms.

**m1n1 report only while muted and with no stream open**, so after the mute, never during a tone or music.

**`FAULT` with LAT_INT0/1 = 0x00 is still a real fault.** The driver keeps a fault bit it saw earlier, but the receipt shows only
the last reading. Stop as for any fault.

**A clock-error bit (LAT_INT0 = 0x04) around the start may be a false stop:** the clock may only just have started. It is
still a stop. Read the receipt and report; do not try again, and never louder.

**A wrong level can be missed at the end of a step:** at a normal stop the driver writes the floor before it reads, so a wrong
volume that appears after the last reading of the poll is not recorded. The PERIODIC reading and the measured voltage count,
not the STOP reading.

**Known gap in 0.1.12.26 (rated low):** if amplifier 0 shows a bit without a name (a clock error, for example) and m1n1 revokes
the grant before amplifier 1 is read, that bit is not judged. The revoke has already taken the amplifiers' power. It shows as
REVOKE, which is a stop value anyway.

Counters count from the reading **before** the step: checkpoint 2 leaves an EXPIRED on purpose in the same boot.

**Any stop ends the ladder for today.** No repeat at the same or a higher level, except the one BETWEEN repeat.

**Done in 0.1.12.27:** the driver starts at the floor instead of -30 dB, and the sense averages are cleared at each tone. This page still
describes 0.1.12.26; it must be brought to 0.1.12.27 before the ladder may open.

### Who mutes

1. **The bench session (fork 6) mutes**, always and without asking: at "Стоп", at a stop value, or if a tone lasts more than
   2 s too long. Prepared **before** each tone in a second open SSH session: end `spk.exe`, endpoint mute, then
   `SpeakerProtection` = 0 and device restart (the EXP2770 rollback).
2. **Pavel can always mute on the spot:** speaker icon in the taskbar, mute.
3. **If SSH is gone while sound plays:** the tone ends by itself (10 s at most, music 20 s, step 1s 60 s). If it does not, Pavel holds the power
   button for 10 s. Tell Pavel this before step 1.
4. **If Windows hangs,** m1n1 mutes within about 300 ms. Checkpoint 2 must have proved that in this session.

**After the last step:** endpoint muted, `SpeakerProtection` = 0, device restarted, guard line shows the pin low, back to the
standing pair. No unattended playback at any level above S-SILENT.

### Graphics package

The sheets were written with 3119. They need nothing from the graphics driver except a stable screen and load for checkpoint 1.
**3126 is fine for this block:** compared with 3119 in source, no change found to the hypervisor interface, memory ranges or audio
registers. It has not run on the audio pair, so checkpoint 1 must run **with 3126 loaded**, and the package must not change between
checkpoint 1 and the end of the ladder. Any GPU reset or device loss: mute first, then look.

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

---

# Bench order to S3 (rev 2, 2026-11-18; accepted plan, sheets for cross-review)

Architect decision 2026-11-18:
- the speaker hooks (the P2 guard page and the R3 AP GPIO filter) get declared owner budgets in **launch contract v2** (128 stage-2 mappings, 32 routes, per-owner budgets); they are not fitted into v1's last free slots;
- every boot below runs on the v2 base after its own E0 / E(a) / E(b) bench validation;
- order: B1 (A0 rev 6 + R3 count-only), B2 = S0, B3 = S1, B4 = S2, B5 = S3;
- Pavel is needed only for B4 and B5, and his explicit go comes before the first speaker sound (B5);
- each sheet is cross-reviewed before it is scheduled; artifact hashes are filled in at preregistration.

**State: B1 and B2 below are drafts.**
- Not schedulable until P1 (amp bus), P2 (guard page) and R3 (filter, count-only and deny) are built and pass their host tests, and the v2 base is validated.
- `<...>` marks a value fixed at preregistration.

## B1: A0 rev 6 (read-only) + R3 count-only boot, no amp access, no sound

- **WHY THIS HYPOTHESIS:**
  1. `AP_GPIO_INVENTORY.md` (source + ADT): the only guest user of the AP GPIO block is AppleInput pin 195. EL2 owns 181 (SDZ), 106 (USB-PD IRQ) and 152 (Wi-Fi PERST#). If a guest component we have not found touches another pin, deny mode would silently break it. Count-only mode shows that first, at zero risk.
  2. P1 needs the live `/arm-io/i2c1` facts (reg, clock-gates, children: the left amp at 0x31 and nothing else the guest drives) and the I2C function of the SDA/SCL pins 199/201. Only 72/73 (I2C3) are proven, by EXP2705/2726.
- **Variable:**
  - m1n1 = the v2 audio image + R3 filter linked in **count-only** mode: every guest access to the AP GPIO block passes through to the hardware unchanged and is counted per pin and per reason;
  - no `APPLE_AUDIO_AMP_BUS`, no `APPLE_AUDIO_SDZ_RELEASE`;
  - Mu MUAUD004 (unchanged); AppleAudio 0.1.12.10 (or the package of the day, unchanged).
- **Steps:**
  1. At `Running proxy`, before the guest: A0 rev 6 script `<command>`. It reads only: `/arm-io/i2c1` reg/clock-gates/interrupts/children with addresses, and the AP GPIO pin words of 199, 201, 181, 195, 106 and 152.
  2. Launch the v2 audio image with the filter in count-only mode.
  3. Normal guest use for 10 minutes, unattended: keyboard and trackpad typing through the bench's synthetic input, Wi-Fi traffic, one headphone tone with ForceJackPlugged (empty jack), then sleep/wake is NOT exercised.
  4. Read the filter counters (the HV line or the proxy command `<...>`) at the start, after each use and at the end.
- **Expected (pass):**
  - A0 (`tools/audio_a0_inventory.py`, 01ae44b88; dry run on the EXP2417 ADT: A0_MISMATCHES 0): i2c1 reg[0] 0x2_3501_4000 + 0x4000, exactly one child at 0x31 (the left amp), pins 199/201 named by gpio-iic and in the I2C function (PERIPH 1); `A0_MISMATCHES 0`. The words of 181/195/106/152 are recorded, not judged (A0 runs at `Running proxy`, before the HV plan drives SDZ); after launch the A1 line logs the SDZ word (output, data 0).
  - Counters: guest accesses only to pin 195 (reads plus the reset-pulse writes at AppleInput start) and nothing else; no access to the IRQ registers (+0x800...). Keyboard, Wi-Fi and the tone work as before.
- **Failure:**
  - any other child on i2c1, or pins 199/201 not in the I2C function: stop P1 for review;
  - any counted access outside pin 195: name the component (time correlation with the use step) and stop R3's deny until the allowlist is reviewed;
  - any boot regression against the v2 base without the filter: the filter link is the cause; recovery.
- **Recovery:** the v2 audio image without the filter (validated in E0..E(b)); if Windows is unreachable, the normal recovery procedure on the operator card.
- **Evidence:** the A0 rev 6 log, the filter counter lines, `d0-receipt-decode.ps1`, AppleInput receipts, the Wi-Fi link state.

## B2 split into a one-variable chain (rev 3, 2026-11-18; review audio-p1-01211 F3: NO-GO for B2 as one run)

**Superseded:** B2 "S0 rev 2" bundled the amp bus, the guard page, R3 deny, new tables and a new driver in one run, and it
expected a guard page that the P2 build does not create without `APPLE_AUDIO_SDZ_RELEASE`.

**Guard build levels (architect decision; applied to hv_apple_audio_guard.{c,h} together with the guard review's
findings, one incremental review):**
- **GUARD** = page, tick, quiesce (D-SDZ-1), counters, tick-gap record; every RELEASE refused; the code that writes the
  pin high is compiled out, so "refused" is true by construction and visible in the binary;
- **RELEASE** = GUARD + the raise path. B3 (S1) is exactly the step GUARD -> RELEASE.

**Chain.** Each link = the previous accepted link + one variable. Each has its own pass line and its rollback to the
previous link's image/package.

| Link | One variable | Pass (besides: boot, keyboard, Wi-Fi, headphone tone with ForceJackPlugged, receipts as R1 step 3) | Rollback |
|---|---|---|---|
| L1 = B1 | m1n1 v2 audio image + R3 filter **count-only**; live A0 rev 6 at `Running proxy` (read-only, before launch) | A0: `A0_MISMATCHES 0`; counters: guest accesses only to pin 195 during 10 min of use | v2 audio image |
| L2 | + `APPLE_AUDIO_AMP_BUS=1` (P1) | A1 summary `actions=11 failed_mask=0x0`; line `HV: audio amp bus planned (failure=0 ...)`; headphones as before | L1 image |
| L3 | R3 count-only -> **deny** | the deliberate guest write to pin 181's word is refused and counted, pin data reads 0 from EL2; no other refusal; keyboard (pin 195) works | L2 image |
| L4 = B2-pre | AppleAudio 0.1.12.12 (`drv-audio-pkg-a5bcd24f`, sys 524bcb3c...) on the current MUAUD004 | device starts (D0STEP 499), tone plays, R1 step 3 receipts; nothing else differs from 0.1.12.11 | 0.1.12.11 / 0.1.12.10 by sys hash |
| L5 | m1n1 guard at **GUARD** level, from a clean build (flag in build_cfg.h); tables unchanged: the guest has no `_CRS` for the page and never touches it | **pass line (review audio-p2-guard verdict):** the prepare line prints the SDZ pin-word address = AP GPIO base + 0x2d4; the report trigger shows: the largest gap between consecutive polls on ANY CPU <= 40 ms across the run with a GPU load (2 min) and a >= 2 GiB disk copy (tick gaps, covered/uncovered, lock-skipped ticks = diagnostics); pin-word violations 0; QUIESCE counts match the proxy/exit events of the run; REVOKES 0; SDZ data 0. R3 deny proven in this same image by the deliberate guest write to pin 181's word (refused, counted, data 0). **Gated-read step:** with no grant, the report's SERDES-read counter on a gated MCA cluster records what the read returns (all-ones / fault), so B3 does not depend on it | L3 image |
| L6 | Mu SpeakerPrereq tables (`J313AppleAudioSpeakerPrereq.asl.inc`, 6 + amp + guard) with 0.1.12.12 | device starts with 8 ranges (0.1.12.12 maps 6 and 7 and has no amp or page code); everything as L4. Later drivers keep range 6 (I2C1) untouched until m1n1 grants a RELEASE (review track A F-A2: the adapter brings I2C1 up lazily, under the grant, which m1n1 gives only after its amp-bus power action ran cleanly, D6), so no driver touches it on a GUARD-level image or on an image without P1 | MUAUD004 |
| L7 | first driver that talks to the page (new version: reads ID, asks RELEASE; **GUARD-level image only** - the probe is compiled out of every package unless built with the explicit L7 property, until protocol v4's facts register lets it refuse a RELEASE-level image itself) | ID 'SDZG'; RELEASE -> DENIED by construction (GUARD level); the page's per-reason deny counters (protocol v4) move as the driver's requests, cross-checked against the driver's SdzGuardRcpt; SDZ data 0; clock ratio (KeQueryInterruptTime vs the HV counter) recorded | 0.1.12.12 |
| B3 = S1 | GUARD -> **RELEASE** | as S1 (prepare without run, amps at the floor, no sound). The first guest access to I2C1 (range 6): the adapter brings the controller up inside B3's first transfer, after the granted RELEASE, never at D0 entry (F-A2); the image must carry P1 (the amp-bus power action is the grant's D6 condition). **Preconditions (review audio-p2-guard, NO-GO until all hold):** call sites merged and reviewed against review section 4; D1-D6 implemented and incrementally reviewed; the guest page protocol and a guest test tool written and reviewed; the amp-write gate (SPEAKER_STAGE3 4.8) | L7 image |

- **L7 and B3: what the flag build adds besides the page (first-sound review, conditions (a) 4 and (b)).**
  The L7 and B3 packages are built from 4add16997 with `/p:AaSpeakerProtection=true` and the default stage
  (floor).  That build also:
  - creates the "Speakers" ACX circuit at DeviceAdd (steps 501-522) but adds it to the device only with
    `SpeakerProtection` = 1 (AddStep 302).  With the switch 0 (L7, B3): **AddStep = 301, AddStatus = 0x0** after
    the start (PrepareHardware's capture circuit is the last receipt; 999 at the end of DeviceAdd overwrites the
    5xx steps); **302 never appears**.  In that build the volume element's Maximum (-96 dB = -6291456) lies below its
    Minimum (-95.95 dB = -6288000), so `AcxVolumeCreate` (step 520) may refuse it; either way no speaker endpoint
    exists and AddStep does not show it (fixed after 4add16997: F6, and `SpkCircuitRcpt` records the outcome);
  - gives the speaker direction ADMAC channel 4 (`HasChannel`), so every ADMAC interrupt also reads
    CHAN_INTSTATUS(4) at irq index 1.  With channel 4 idle it reads 0: nothing is acknowledged, no DMA_FAULT, no
    speaker work.  Expected: `StreamRcptSpk` and `PosRcptSpk` absent, `AdmacErrSpk` absent or 0 (written as 0 by
    any headphone fault work item).
  Harmless (no amp access, no speaker stream); a different 5xx/302 value or a non-zero `AdmacErrSpk` is a deviation
  to record.
- **L5 conditions (round-2 reviews of the guard and the call sites: GUARD level GO-with-conditions).**
  - Boot exactly the reviewed merged hash. The prepare line shows the layout version, level GUARD, `sdz_word` = AP GPIO base + 0x2d4, and the amp getter present.
  - The BEFORE entry names the 1 Hz no-grant SERDES read as part of the experiment. It is the first EL2 read of that register with the MCA cluster possibly gated:
    - a late SError ends in a reboot;
    - a read that never completes stalls the big lock;
    - SDZ is low in both cases.
  - Receipts are read by the A5 rule until the gap ring exists: a covered gap counts only if a quiesce lies inside it near its start.
  - Liveness is not read as tick evidence until D2 (executed tick only) is in the booted hash.
  - A-B against the audio-deny image (same tree without the guard): Counter-Strike fps, the GravityMark PERF window, and the lock-wait counters. No loss beyond run-to-run noise.
- **L5 reading rule (guard review round 3, section 4.6; rev 4 of the chain, replaces the A5 rule).**
  1. Take report R0 with the guest up, run the load with no host session, then take R1, and R2 after at least 50 ms more of guest run. Judge R2 against R0; R1's own stall is closed only in R2.
  2. Tick gaps:
     - `long` does not grow;
     - each new ring entry passes only when its reasons and length are explained: PROXY with a logged host session of that length, a terminal bit, or CPU_ON / CONSOLE_FLUSH with a length of milliseconds. Anything else is an uncovered stall;
     - `covered_long` grows by exactly the number of explained events (more than 8 new entries: the window is not judged, repeat);
     - `skips` does not grow.
  3. Executed ticks: the no-grant SERDES reads grow by about 1 per second.
  4. Poll gaps on guest CPUs: uncovered at most 40 ms, ignoring a CPU turned off and on in the window, and the session-hosting CPU if `smp` calls ran in the session. `nested` = 0.
  5. **Event stream, a condition of the boot:** one deliberate host session of at least 2 s. Each waiting CPU shows a lock wait of about that length, and an uncovered poll gap that did NOT grow to it. This is the only evidence that EL2 `wfe` wakes on the event stream on this core; the pause build is checked the same way.
  6. A guest tool that reads the page is not run beside the driver.

  **Round 4 (guard layout 5, m1n1 2cae8193) replaces points 1-2 and 4 with the header's rule:**
  - the host clear (`hv_apple_audio_guard_clear_max`, from the report proxy command) opens the window;
  - `gap_max_clr` <= 40000 us and `long` does not grow; both include the open interval;
  - every new ring entry names a covering reason whose length the logged event explains (PROXY = a logged session; CONSOLE_FLUSH / CPU_OFF of the tick CPU = milliseconds; a terminal reason ends the run). `covered_max_by_reason` shows the longest per reason;
  - poll gaps uncovered since the clear <= 40000 us; a CPU turned off and on reads covered once the m1n1 line calls `cpu_leaving`.
  Points 3, 5 and 6 are unchanged.
- **L5 BEFORE entry names:**
  - the 1 Hz no-grant SERDES read;
  - the event-stream (default) or pause build;
  - the prepare line to check: `layout 4, guard`, `cpus=`, `sdz_word=` = AP GPIO base + 0x2d4, `amp_getter=1`;
  - the A-B against audio-deny with the lock-wait receipt in both wait modes.
- **B3 prerequisites, in addition to those in the chain table:**
  - the launch log proves that the GPIO block is the deny hook after the final pass-through, by a deliberate guest pin-181 write counted as refused;
  - assisted launch only;
  - L5 passed on the same tree;
  - guest page protocol v4 and the amp-write gate reviewed;
  - the RELEASE-level grant defects of round 2 fixed (D2 executed tick only, D1 terminal latch) and re-reviewed (round 3: GO-with-conditions);
  - round-3 B1 (a fatal exception inside the quiesce primitive also latches) fixed, with a test of a fault that does not return; it must be fixed before any playback stage in any case;
  - the guest side checked against the protocol notes of round-3 B6: the sequence is never 0, each command gets a fresh sequence, RESULT's reason is the current one, there is one writer, and RELEASE waits 10 ms after the last high-to-low edge.

- **Hardware unknowns: count-only reads at the earliest safe link (architect 2026-11-18).** None of them changes behaviour.

| Unknown | Read | Earliest link | Recorded as |
|---|---|---|---|
| SDZ pin word (AP GPIO 181, base + 0x2d4) after a SoC reset | m1n1 prints the raw word in m1n1_main right after pmgr_init (m1n1 line), before any audio plan; A0 rev 6 reads it again at `Running proxy` | L1, and every later boot; also every boot that follows a crash or watchdog reset (note which) | word, data bit, mode; per boot, with the reset cause when known |
| Speaker TX SERDES read on a gated MCA cluster, with no grant | the guard's 1 Hz no-grant measurement (GUARD level) | L5 | value class (all-ones / zero / other) and count, LINK_FAULTS |
| SError unmask in the guarded read | the same 1 Hz guarded read | L5 | LINK_FAULTS and any SError line; the guest keeps running |
| CNTFRQ_EL0 | the guard prepare line (audio line adds the field) or the m1n1 boot banner | L5 (L1 if m1n1 already prints it) | the value; the guard's ms/tick conversion is checked against it |
| Does a short SDZ low pulse reset the TAS5770L? | needs SDZ high once, so not before B3: with no data, write one known non-default, harmless amp register; cause one quiesce (e.g. a proxy entry), so the inhibit and 10 ms low time apply; re-grant; read the register back | B3 (S1) sub-step, before any data | register value before/after; "reset" if back at default |

- **Order rule:** the filter in deny mode (L3) comes before any link in which the guest can command an amplifier. No
  driver writes an amplifier before B3, and B3 also needs the amp-write gate of SPEAKER_STAGE3 section 4.8.
- **Movable links:** L4 depends on nothing in m1n1 and may run in the R1 session. L5 must come before L7, and L6
  before L7. No ATOMIC CONTRACT is claimed: L6 does not need L5, because the driver maps the guard range and never
  touches it.
- **P1/P2 interplay (review F8):** an `amp_bus_refused` leaves the A1 plan clean. Decision for B3: a refused amp bus
  must deny the grant. This goes into the GUARD/RELEASE change.
- **Evidence for every link:** the HV lines, the report trigger (from L5), the filter counters, d0-receipt-decode,
  and AppleInput / Wi-Fi state.

## (superseded) B2: S0 rev 2: platform prerequisites with R3 deny, no amp access, no sound

- **WHY THIS HYPOTHESIS:** B1 passed: the facts are proven and no non-195 access was counted. The new EL2 surface (P1 power entry, P2 guard page, R3 deny) must be proven read-only before anything can raise SDZ.
- **D-SDZ-1 (architect, binding for B3 and later):** SDZ may be high only while the guard's tick runs; every EL2 path
  that stops or suspends the tick (all hv_exc_proxy reasons, EL2 fatal / panic / reboot, hv_exit_guest, chainload,
  PSCI) drives SDZ low first and revokes the grant with a counted reason; no automatic re-grant. B2's image carries the
  quiesce entry (audio line) and its call sites (m1n1 line) even though B2 cannot grant.
- **Variable (one image change against B1):**
  - m1n1 = the v2 audio image + `APPLE_AUDIO_AMP_BUS=1` (P1: power i2c1, fact check) + the P2 guard page built in **without** `APPLE_AUDIO_SDZ_RELEASE` (the page answers, cannot grant) + R3 in **deny** mode (pin 181 not writable from the guest; only 195 passes);
  - Mu with the I2C1 range and the guard page in AUDI `_CRS` (`<MUAUD005>`);
  - AppleAudio **rebuilt** with the optional-range tolerance (cb8b79706 + the sdz_guard role): the installed 0.1.12.10 refuses any seventh `_CRS` range with STATUS_DEVICE_CONFIGURATION_ERROR (Code 10, headphones lost), so it must never meet this Mu. The rebuilt driver accepts the 6 required ranges plus any subset of {amp_i2c, sdz_guard} with exact base/size, maps them and never touches them. Its headphone behaviour equals the driver of the day (diff reviewed); the Mu variant is the generated `SpeakerPrereq` ASL.
  - Bundling note: P1, P2 and R3 change together here by design, because none can raise SDZ in this image. A new failure is attributed from the A1 line, the guard STATUS and the filter counters, not by isolation.
- **Expected (pass):**
  - the A1 line lists `power i2c1` with failed_mask 0 and refusal 0;
  - the guard page reads ID 'SDZG' and STATUS = LOW;
  - a CTRL = REQUEST write from a guest test tool returns DENIED (reason: flag not built);
  - the SDZ pin word is unchanged (output, data 0);
  - a guest write to pin 181's config word through the AP block is refused and counted (test tool), and the pin still reads data 0 from EL2's view;
  - headphones H1/H2 pass (tone with ForceJackPlugged), the keyboard works, Wi-Fi up; the counters show no access outside pin 195 apart from the deliberate 181 test write.
  - **Tick cadence (D-SDZ-1, measured answer to ">= 25 Hz in every runtime profile"):** the guard's largest observed
    tick gap since start <= 40 ms and its count of gaps > 40 ms = 0 across the whole run, which includes a GPU load
    (a 3D benchmark or the D3D12 test scene, 2 min) and a disk copy (>= 2 GiB file copy on the guest). Read from the
    guard page / HV line at start, after each load and at the end.
  - Gated MCA read: the guard's count of all-ones SERDES reads (no grant in B2, so the read path runs only if the
    m1n1 line exercises it; record the count, confirm "all-ones = off" as an observation).
  - Prerequisite run **B2-pre** (one variable: the driver): the rebuilt driver (next version = 0.1.12.11 + optional-role
    acceptance, nothing else) on the CURRENT six-range MUAUD004: device starts, tone plays, receipts as R1 step 3.
    B2 then changes only the firmware tables (SpeakerPrereq) with that same driver.
- **Failure:** any I2C1 action failed or refused, a page fault on the guard page, SDZ data 1 at any read, a tick gap
  > 40 ms, or keyboard / headphones / Wi-Fi regressions -> recovery; no B3.
- **Recovery:** the B1 image (count-only); then the v2 audio image.
- **Evidence:** the A1 line, the guard STATUS before and after, the filter counters, and the same guest receipts as B1.
