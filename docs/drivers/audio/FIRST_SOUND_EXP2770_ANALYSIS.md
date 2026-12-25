# First sound EXP2770: why a clean 1 kHz sine at S sounded loud and harsh (offline analysis)

Scope: offline. Source read at `audio/speaker-first-sound` 36077e4c5 (the 0.1.12.16 package source). Facts from the
bench file `FIRST-SOUND-EXP2770-FACTS.txt` (2026-11-19T11:55:59Z). Linux reference: Asahi
`sound/soc/apple/mca.c`, `sound/soc/apple/macaudio.c`, `sound/soc/codecs/tas2770.c` and `tas2770.h` in
`.local/reference/asahi-audio-src/linux`.

Tags: **[src]** read in source, **[rcpt]** shown by an EXP2770 receipt, **[calc]** computed here,
**[hyp]** hypothesis, not resolved.

## 0. Result in one paragraph

On paper, the amplifiers decode exactly the value the application sent:
- Bit by bit, the plan we wrote equals Linux's configuration for this link (section 2) [src].
- The only register differences are two TDM_CFG2 fields, and neither changes the decoded value:
  - RX_SCFG: ours 01, Linux leaves the reset 00;
  - RX word length: ours 32, Linux 24 for S24_LE (32 for S32_LE).
- The frame rate is measured at 48 kHz: 1280 frames every 26.65 to 26.68 ms [rcpt].
- No clock error latched, and the volume and gain read back as planned [rcpt].
- The loudness fits a correct signal at S: 60 to 73 dB SPL at 0.5 m for typical micro-speaker sensitivity [calc].
  A 1 kHz pure tone at that level in a quiet room is loud and piercing.

What the bench cannot tell is whether the **hardware** held what the plan wrote:
- No receipt carries any MCA, NCO, ADMAC or amp TDM register (FACTS section 9).
- A single wrong bit there produces exactly the reported sound. A late frame start, for example, doubles and
  wraps every sample: harsh buzz, fundamental at -18.5 dB, about 600 % harmonic distortion (THD) [calc].

So the candidates cannot be ranked to one. The first fix is the receipts in section 5, read during a **silent** run
(floor-stage build) before any further sound. After that, the speaker's own V/I sense (section 6) is the objective
waveform check.

## 1. What EXP2770 established (facts, not inference)

| Fact | Value | Source |
|---|---|---|
| Pin format the engine opened | 48000 Hz, 2 ch, 32-bit container, 24 valid bits, block align 8, KSDATAFORMAT_SUBTYPE_PCM; the client fed float32 in shared mode | StreamRcptSpk [rcpt] |
| Packet geometry | 1 ACX packet of 20480 B (2560 frames, 53.3 ms); DMA chunk 10240 B (1280 frames) | StreamRcptSpk [rcpt] |
| DMA completion interval | 26650..26676 us per 1280 frames, 37-38 per second: 48.00 kHz, within 0.05 % against the guest's QPC | PosRcptSpk [rcpt] |
| Amp volume / gain / power, both amps at S | PLAY_CFG2 0x3c (-30.0 dB), PLAY_CFG0 0x0a (16 dBV), PWR_CTRL 0x00 (ACTIVE, V/I sense powered), LAT_INT0/1 0x00 | SpkAmpRcpt [rcpt] |
| Clock error in the amps | none latched (LAT_INT0/1 = 0 at every read, baseline 0) | SpkAmpRcpt [rcpt] |
| Gate | 19 plans, 116 ops, nothing refused, nothing clamped, no I/O failure | SdzGuardRcpt [rcpt] |
| Position | 329 queries, all on the residue path, largest gap 11.4 ms, 0 rejects, 0 fully stale chunks | PosRcptSpk [rcpt] |
| Partially stale chunks | 80 of 122 chunks with ~1.75 of 16 probes equal to the previous lap (bitmap 0x0018) | PosRcptSpk [rcpt] |
| Clock mux 1 | 0x86100000 = NCO 1 (EXP2758, read at Running proxy, not during the stream) | FACTS section 9 |
| Not in any receipt | MCA cluster 1 and port registers, TX SERDES words, NCO 1, ADMAC channel 4 setup, amp TDM/format registers | FACTS section 9 |

The guest clock ratio CNTVCT / interrupt time is 0.977 (SdzGuardRcpt). The 48 kHz figure above is measured
against the QPC, not against an independent clock. A 2.3 % rate error would shift the pitch, not make the tone harsh.

## 2. Bit by bit: one sample through our plan and through Linux

Example values: left channel +0.5 FS, right channel -0.5 FS (a different value per channel, so a slot swap would
show).

### 2.1 Our path (0.1.12.16 plan) [src]

**1. The engine writes the DMA buffer** (KSDATAFORMAT PCM, 32-bit container, 24 valid bits).
- Valid bits are MSB-aligned and the 8 LSBs are zero (WAVEFORMATEXTENSIBLE).
- Corroboration: the headphone path decodes the top 24 bits at a normal level. Right-justified data would sound
  48 dB quieter there.
- In this run the format is from StreamRcptSpk [rcpt]; the justification is not yet observed. Section 5.3
  publishes the words.

| | 24-bit value | 32-bit container | Bytes in memory (LE), frame of 8 B |
|---|---|---|---|
| L = +0.5 | 0x400000 | 0x40000000 | 00 00 00 40 |
| R = -0.5 | 0xC00000 | 0xC0000000 | 00 00 00 C0 |
| full-scale +1.0 (clipped by the engine) | 0x7FFFFF | 0x7FFFFF00 | 00 FF FF 7F |

**2. ADMAC channel 4.**
- BUS_WIDTH 0x12: 4-byte words, 2 words per frame. FIFOCTL 0x00c00060. CARVEOUT 0x08000800 (TX SRAM block 1).
- It hands the MCA DMA adapter 32-bit words: L, R, L, R.

**3. DMA adapter A, cluster 1** (switch + 0x8000) = **0x204040**.
- NCHANS 2 (bits 22:20), TX_NCHANS field 2, RX_NCHANS field 2, TX_LSB_PAD 0, RX_MSB_PAD 0.
- Pad 0: the 32-bit word goes to the SERDES unchanged.

**4. TX SERDES A, cluster 1.**
- CONF = MODIFY mask 0x771ff, value 0x27107:
  - NCHANS field 7 (8 slots), WIDTH 32 (0x100), SYNC_SEL 2 (cluster 1 + 1);
  - UNK1, UNK2, UNK3 set; BCLK_POL (bit 10) cleared.
- BITSTART 1 (I2S).
- Slot masks: +0x30c 0xffffffff, +0x310 0xfffffffc, +0x314 0xffffffff, +0x318 0xffffff00.
- Frame sync: SYNCGEN HI_PERIOD 127, LO_PERIOD 127 (128 BCLK high, 128 low). MCLK_CONF 0x100.
- BCLK = NCO 1 at 12.288 MHz: DIV 0x0000045e, INC1 0x005ad200, INC2 0xff9f5200, ACCINIT 0x80000000.
  AaNcoRate gives exactly 12288000 [calc].

**5. Ports 0 and 1** (port registers at cluster 0 / cluster 1 base + 0x600):
- DATA_SEL 0x4 (TXA of cluster 1), CLOCK_SEL 0x200 (cluster 1's clock), ENABLES 0xe (TX data + clocks).
- Both ports carry the same TDM stream.

**What goes on the wire, per frame and per port:**
- The frame starts at the FSYNC edge chosen by the IB_IF format.
- 1 BCLK of delay (BITSTART 1), then 8 slots of 32 BCLK, MSB first.

| Slot | Bits on the wire (MSB first) | Content |
|---|---|---|
| 0 | 0100 0000 0000 0000 0000 0000 0000 0000 | L = 0x40000000 |
| 1 | 1100 0000 0000 0000 0000 0000 0000 0000 | R = 0xC0000000 |
| 2..7 | masked by TX SLOTMASK (~0x3) | idle: zero or not driven. The MCA register semantics do not say which [hyp]; the amps listen only to their own slot |

**6. Amps** (Tas2770PlanInit as built; registers after the software reset):

| Register | Left amp (0x31) | Right amp (0x34) | Meaning |
|---|---|---|---|
| TDM_CFG0 0x0a (MODIFY 0x2f) | 0x06 in [5,3:0] | same | SMP 48k family (bit 5 = 0), ramp 44.1/48 (bits 3:1 = 011), FPOL bit 0 = 0 (tas2770.h names this `FPOL_RSING`: frame starts on the rising FSYNC edge) |
| TDM_CFG1 0x0b | 0x03 | 0x03 | RX_OFFSET (bits 5:1) = 1 BCLK, RX_EDGE (bit 0) = 1 = falling |
| TDM_CFG2 0x0c | 0x1e | 0x1e | RX_SCFG (bits 5:4) = 01, RXW (bits 3:2) = 32 bit, RXS (bits 1:0) = 32 bit |
| TDM_CFG3 0x0d | 0x00 | 0x11 | RX slot fields (bits 7:4 / 3:0) = 0 / 1 |
| TDM_CFG4 0x0e (MODIFY 0x30) | keeper 1, fill 0 | same | idle SDOUT slots driven to zero (DT idle mode "zero") |
| TDM_CFG5 0x0f (MODIFY 0x7f) | 0x42 | 0x46 | V sense on, TX slot 2 / 6 |
| TDM_CFG6 0x10 (MODIFY 0x7f) | 0x40 | 0x44 | I sense on, TX slot 0 / 4 |
| PLAY_CFG0 0x03 | 0x0a | 0x0a | 16 dBV (read back [rcpt]) |
| PLAY_CFG2 0x05 | 0x3c | 0x3c | -30 dB (read back [rcpt]) |
| PWR_CTRL 0x02 | 0x00 | 0x00 | ACTIVE, V/I sense powered (read back [rcpt]) |

**What each amp decodes:**
- Left amp: from the rising FSYNC edge it counts 1 BCLK, then samples 32 bits of slot 0 on falling BCLK edges,
  MSB first. 0x40000000 as a 32-bit two's-complement word = **+0.5 FS**.
- Right amp: slot 1, 0xC0000000 = **-0.5 FS**.
- At volume -30 dB and gain 16 dBV, a full-scale sine comes out at 0.1995 Vrms.

This holds only if the hardware holds these values, and none of them is confirmed (FACTS section 9).

### 2.2 Linux for the same link [src]

- **macaudio.c.**
  - The FE and both BE links use `MACAUDIO_DAI_FMT` = I2S | CBC_CFC | GATED | IB_IF; macaudio.c line 451 sets the
    BE links' dai_fmt to it.
  - Secondary FE: bclk_ratio 256. `macaudio_fe_init`: 8 slots x 32, TX mask 0xff.
  - Speaker BEs: two BEs (mca 0, mca 1), one codec each. tdm_mask: left_mask 0x1 for BE 0, right_mask 0x2 for BE 1.
  - `macaudio_be_assign_tdm` gives each codec `set_tdm_slot(1 << slot, 0, nslots = __fls(mask) + 1, 32)`:
    left slot 0, right slot 1.
- **mca.c.**
  - `mca_fe_set_fmt`: I2S → bitstart 1. IB_IF → fpol_inv = 1 and no BCLK_POL. No frame-polarity bit is written:
    the polarity is implicit.
  - `mca_configure_serdes`: NCHANS = slots - 1 = 7, WIDTH 32, SYNC_SEL cluster + 1, UNK1..3. Slot masks 0xffffffff,
    ~crop(0xff, channels), 0xffffffff, ~0xff.
  - `mca_fe_hw_params`: DMA adapter NCHANS = channels, TX/RX_NCHANS 2, pad = 32 - params_width (S24_LE: 8;
    S32_LE: 0). SYNCGEN HI/LO = bclk/2 - 1, MCLK_CONF DIV 1. clk_set_rate(NCO, 256 x fs).
  - `mca_be_startup`: DATA_SEL = TXA(FE), TX_DATA enable, CLOCK_SEL = FE + 1, clocks enable. One BE per port.
- **tas2770.c.**
  - `set_fmt(I2S | IB_IF)`:
    - TDM_CFG1 RX_EDGE = FALING (bit 0 = 1), RX start slot = 1 (bits 5:1);
    - TDM_CFG0 FPOL: (fpol_preinv 0) XOR (invert_fpol 1) = 1, which tas2770.h names `FPOL_RSING` and defines as
      **0** in bit 0. So TDM_CFG0 bit 0 = 0.
  - `set_tdm_slot`: TDM_CFG3 [3:0] = left slot, [7:4] = right slot (both = this codec's one slot); TDM_CFG2
    RXS = 32 bit.
  - `hw_params`: TDM_CFG2 RXW from the format (S24_LE 24 bit, S32_LE 32 bit); TDM_CFG0 SMP 48k + ramp 44.1/48.
  - `probe`: TDM_CFG5 = VSNS enable | vmon slot, TDM_CFG6 = ISNS enable | imon slot.
  - `set_tdm_idle(ZERO)`: TDM_CFG4 keeper 1, fill 0.
  - TDM_CFG2 RX_SCFG (bits 5:4): never written, stays at the reset default 0x0a → 00.

**Linux decoding, S24_LE stream** (Asahi's usual format; S32_LE behaves exactly like ours):
- Memory word 0x00400000 (24 bits low-aligned). The adapter pads 8 LSBs, so 0x40000000 goes on the wire, as in ours.
- RXW 24: the amp reads the first 24 bits of slot 0, 0x400000 = **+0.5 FS**. Same value as ours.

### 2.3 Where our plan and Linux differ

| Item | Ours | Linux | Changes the decoded value? |
|---|---|---|---|
| MCA FE format, BITSTART, BCLK_POL, SERDES CONF, slot masks, SYNCGEN, MCLK_CONF | as Linux | | no |
| DMA adapter pad | 0 (32-bit containers, data MSB-aligned) | 8 for S24_LE / 0 for S32_LE | no (both put 0x40000000 on the wire) |
| BE ports 0/1 | as Linux | | no |
| TDM_CFG0 FPOL, rate | as Linux | | no |
| TDM_CFG1 0x03 | as Linux | | no |
| TDM_CFG2 RXW | 32 | 24 (S24_LE) / 32 (S32_LE) | no: with MSB-aligned data the top 24 bits are the same |
| **TDM_CFG2 RX_SCFG** | **01** | **00 (reset)** | **Value: no. Slot choice: maybe.** Per the TAS2770 datasheet as recalled [hyp]: 00 = mono with the slot taken from the I2C address offset, 01 = mono left (TDM_CFG3 [3:0]), 11 = stereo downmix. Worst case one amp plays the other channel or an idle slot: a channel swap or silence, not harshness |
| TDM_CFG3, TDM_CFG4, TDM_CFG5/6 | as Linux | | no |
| PWR_CTRL [3:2] | sense powered | DAPM switches (powered only when the sense path is used) | no effect on playback [hyp: from the datasheet's power-down bits] |
| MCA block reset | none: m1n1 A1 powers the domain, nobody resets cluster 1 | mca has `resets = <&ps_audio_p>`, so the block is reset at probe | **Only through residue.** CONF is MODIFY 0x771ff: bits 9, 11, 15 (NO_DATA_FEEDBACK) and 19..31 keep whatever was there. If firmware left a value, ours differs from Linux. Shown only by a read-back (section 5.1) |

## 3. Candidates (not ranked to one; each with its sound and its evidence)

**A. No defect: a correct S output that sounds loud and "electric".**
- For:
  - Every planned register equals Linux's (section 2.3).
  - The frame rate is 48 kHz [rcpt]; no clock error; level and gain read back.
  - The level fits (section 7).
  - A pure 1 kHz tone at 60-73 dB SPL from a small un-equalised driver can sound piercing and buzzy, and an
    enclosure rattle adds that "wire" quality.
- Against: nothing measured. The hardware state is not confirmed.
- Shown by: V/I sense (section 6), or a phone recording's spectrum (clean fundamental vs harmonics).

**B. Hardware state different from the plan.**
- How: a lost or partial write, or firmware residue in bits our MODIFY ops keep. Spots: TX CONF bits outside
  0x771ff, the slot masks, BITSTART, DMA adapter, port DATA/CLOCK_SEL, amp TDM_CFG0/4/5/6 kept bits.
- What each sub-case sounds like:
  - **One BCLK late frame start** (amp offset 2 against the sent offset 1, or MCA BITSTART 0 against amp
    offset 1): the amp reads bit 30 as MSB, so every sample is doubled and wrapped mod 2^32 [calc]. For a 0 dBFS
    sine: RMS -2.8 dB, fundamental -18.5 dB, THD ~600 %, peak still full scale. That is a harsh sawtooth-like
    buzz at 1 kHz pitch: "electric", "bare wire", fairly loud.
  - **One BCLK early**: the amp's MSB is the previous slot's last bit (0 here). The sample is halved: a clean
    tone 6 dB quieter. Does not fit.
  - **Wrong sampling edge** (RX_EDGE against the MCA's data-change edge): bits sampled on transitions give
    random bit errors in every word. Noise or crackle with the tone underneath; fits "electric".
  - **Wrong slot or SCFG**: the wrong channel, or an idle slot (silence, or noise if the idle slot is driven
    with junk). Noise fits; silence does not (sound was heard).
  - **Wrong FSYNC polarity with 50 % duty**: the frame shifts by 128 BCLK = 4 slots, so the amp reads slot 4/5,
    which are idle. Silence or junk. Junk fits; silence does not.
- Shown by: section 5.1 (MCA, as written and read back) and 5.2 (amp TDM registers read back).
  - TDM_CLK_DETC (0x77) is the amp's own detection of the SBCLK/FS ratio and rate.
  - The FSYNC-edge cases can only be seen on the wire or in the sense data. A register snapshot shows only that
    both sides were *told* the same thing.

**C. Data feed glitches** (engine late, ADMAC channel 4 FIFO underrun).
- Sound: discontinuities about 37.5 times per second (twice per 53.3 ms lap). A buzz riding on the tone.
- For: 80 of 122 chunks had 1-2 probes equal to the previous lap (bitmap 0x0018).
- Against:
  - 0 fully stale chunks.
  - The same partial pattern on the headphone path (EXP2748, about 2 probes per chunk, nothing heard) is an
    artefact of the probe's timing under the residue position.
  - The engine path, geometry and DMA code are identical to the clean headphone path.
- Shown by: the PCM probe (section 5.3: discontinuities in the words actually read), ADMAC channel 4 status
  ERR / ring ERR bits (section 5.1), V/I sense.

**D. The absolute level is higher than assumed.**
- The S arithmetic uses the TAS2770 table: gain 11 + 0.5 x step dBV, volume 0.5 dB per code. The parts are
  TAS5770L, an Apple variant, whose table is taken from the Linux TAS2770 TLV and is not independently verified.
- Sound: louder, but clean.
- Shown by: V sense RMS for a known input (section 6).

**E. RX_SCFG = 01 against Linux's 00.** Channel or slot choice only (section 2.3). Not harshness.
- Shown by: TDM_CFG2/3 read-back plus V sense per amp (left and right signals differ in the test, section 6).

**F. Clock.** Low weight.
- NCO 1 programmed for 12.288 MHz exactly [calc]; frames at 48 kHz [rcpt]; mux 1 = NCO 1 [EXP2758]; no clock
  error latched.
- The fractional NCO (DIV 146 / 147 alternation from 900 MHz) jitters about 0.5 ns, the same mechanism as the
  clean headphone link at 3.072 MHz.
- Shown by: NCO 1 read-back (5.1) and amp TDM_CLK_DETC (5.2).

Ranking by evidence:
- None is proven. B and A are not separable without section 5 and 6 data.
- C is weakened by its headphone precedent; D explains loudness but not harshness; E and F do not explain harshness.
- The +6 dB wrap (sub-case of B) is the only source-level mechanism found that produces **both** "fairly loud"
  and "harsh / electric". It is excluded on paper (both sides offset 1, same edge as Linux) but not in hardware.

## 4. The difference from the headphone path

- **Identical:** engine format, ACX packet geometry, DMA chunking, ADMAC code, DART code, position code, MCA plan
  builders (same functions), FE format I2S | IB_IF, bitstart 1, BCLK_POL cleared.
- **Different:**
  - FE cluster 1 instead of 0, never reset by anyone (residue risk, see 2.3);
  - 8 slots x 32 at 256 fs instead of 2 x 32 at 64 fs;
  - NCO 1 at 12.288 MHz instead of NCO 0 at 3.072 MHz;
  - two BE ports in other clusters' register blocks;
  - ADMAC channel 4 with TX SRAM block 1;
  - DART slots at 0x200000/0x240000;
  - the receiving parts: TAS5770L in TDM mode (offset/edge/FPOL/slot from our registers) instead of the CS42L83
    ASP, whose format comes from the codec plan proven on hardware.
- **Unverified on hardware:** the TDM-mode receive configuration of the amps (TDM_CFG0..3) and its pairing with an
  8-slot, 50 %-duty frame are new, and are exactly what the receipts do not carry.

## 5. Receipts the next package must publish (specification, not implemented)

All three are written under `Services\AppleAudio\Parameters`, REG_BINARY, little-endian, by the speaker build only.
Each has a fixed layout, a version, a capture point and a sequence number. The decoder prints them against the
expected-value tables below. The host test pins the layout and generates the "Written" column from the same plan
builders the driver executes.

### 5.1 `SpkLinkRcpt` v1: MCA, ports, switch, NCO 1, ADMAC channel 4, DART (as written and read back)

**Header (16 B):**
- `u32 Version = 1`.
- `u32 Point`:
  - 1 = after FSM_PREPARE (TxConfigure + ClocksOn executed);
  - 2 = after FSM_START (TxArm + ADMAC start + TxRun);
  - 3 = periodic while streaming (with SpkAmpRcpt's periodic publish);
  - 4 = at FSM_STOP before the stop plan.
- `u32 Seq`.
- `u32 Flags`: bit 0 = SpkLinkValid, bit 1 = SpkDmaGranted, bit 2 = Running.

**Then N fixed entries of 16 B:** `u32 Addr` (physical address, low 32 bits), `u32 WrittenValue`, `u32 WrittenMask`,
`u32 Read`.
- WrittenMask: 0xffffffff for a WRITE, the plan's mask for a MODIFY, 0 if the plan did not write that register in
  this action. WrittenValue = the value & mask of the LAST plan op addressing it, taken from the plan as executed
  (match on block + unit + offset).
- Read = READ_REGISTER_ULONG at the capture point, under StreamLock (same section as the ADMAC start at point 2).
- The DART PTE entries are memory reads of the L2 table, with Addr = the IOVA.

The expected values (the "Expected" column) are what the decoder checks against:

| # | Addr | Register | Expected (plan / Linux) |
|---|---|---|---|
| 1 | 0x38404000 | c1 STATUS | bit 0 MCLK_EN = 1 after point 1 |
| 2 | 0x38404004 | c1 MCLK_CONF | 0x00000100 |
| 3 | 0x38404100 | c1 SYNCGEN_STATUS | bit 0 = 1 |
| 4 | 0x38404104 | c1 SYNCGEN_MCLK_SEL | 2 |
| 5 | 0x38404108 | c1 SYNCGEN_HI_PERIOD | 127 |
| 6 | 0x3840410c | c1 SYNCGEN_LO_PERIOD | 127 |
| 7 | 0x38404300 | c1 TXA SERDES STATUS | point 2: EN = 1, RST = 0 |
| 8 | 0x38404304 | c1 TXA SERDES CONF | (read & 0x771ff) = 0x27107; bits outside the mask recorded (residue) |
| 9 | 0x38404308 | c1 TXA BITSTART | 1 |
| 10-13 | 0x3840430c, 0x38404310, 0x38404314, 0x38404318 | c1 TXA SLOTMASK +0/+4/+8/+c | 0xffffffff, 0xfffffffc, 0xffffffff, 0xffffff00 |
| 14 | 0x38404408 | c1 RXB SERDES CONF | BCLK_POL (bit 10) = 0 |
| 15 | 0x3840440c | c1 RXB BITSTART | 1 |
| 16, 17 | 0x38404700, 0x38404704 | c1 INTSTATE, INTMASK | recorded (no plan value) |
| 18-20 | 0x38400600, 0x38400604, 0x38400608 | port 0 ENABLES, CLOCK_SEL, DATA_SEL | 0xe (bits 3:1), 0x200, 0x4 |
| 21-23 | 0x38404600, 0x38404604, 0x38404608 | port 1 same | 0xe, 0x200, 0x4 |
| 24-26 | 0x38408600, 0x38408604, 0x38408608 | port 2 (headphone, contrast) | 0 while headphones idle |
| 27 | 0x38308000 | DMA adapter A, cluster 1 | 0x00204040 |
| 28 | 0x3830c000 | DMA adapter B, cluster 1 | recorded |
| 29 | 0x38300000 | DMA adapter A, cluster 0 (headphone, contrast) | recorded |
| 30-34 | 0x3b048000, 0x3b048004, 0x3b048008, 0x3b04800c, 0x3b048010 | NCO 1 CTRL, DIV, INC1, INC2, ACCINIT | bit 31 = 1; 0x0000045e; 0x005ad200; 0xff9f5200; 0x80000000 |
| 35 | 0x38200094 | ADMAC TX_SRAM_SIZE | >= 0x1000 (H1) |
| 36 | 0x38200098 | ADMAC RX_SRAM_SIZE | recorded |
| 37 | 0x38208800 | CHAN_CTL(4) | 0 after the ring reset |
| 38 | 0x38208814 | CHAN_INTSTATUS(4, 1) | ERR (0x40) = 0 |
| 39 | 0x38208824 | CHAN_INTMASK(4, 1) | 0x41 while running |
| 40 | 0x38208840 | BUS_WIDTH(4) | (read & 0xff) = 0x12 |
| 41 | 0x38208850 | CARVEOUT(4) | 0x08000800 |
| 42 | 0x38208854 | FIFOCTL(4) | 0x00c00060 |
| 43-45 | 0x38208864, 0x38208870, 0x38208874 | RESIDUE(4), DESC_RING(4), REPORT_RING(4) | recorded; ERR bit 10 = 0 |
| 46 | 0x38200054 | GLOBAL_INTSTATE(1) | recorded |
| 47 | 0x350040fc | DART ENABLED_STREAMS | bit 2 = 1 |
| 48 | 0x35004108 | DART TCR(2) | 0x80 |
| 49 | 0x35004220 | DART TTBR(2, 0) | VALID | L1 PA >> 12 |
| 50 | 0x35004060 | DART CONFIG | LOCK = 0 |
| 51, 52 | IOVA 0x00200000, 0x00240000 | L2 PTE of the speaker slots (memory) | PA \| SP_END \| DISABLE_SP \| VALID of the packet buffer |
| 53, 54 | (none) | the two ADMAC descriptors last pushed: low IOVA, length | IOVA in 0x200000..0x27ffff, length 10240 |

That is 54 entries, 880 B with the header.
- Clock mux 1 (0x23b0400d8) lies outside AppleAudio's _CRS and cannot be read from the guest. The EXP2758 proxy
  read stands; an m1n1 log line at A1 would cover it.
- TX_START (0x38200000) is left out: a read of a write-1-to-start register has no documented semantics.

### 5.2 `SpkAmpRcpt` v2: the amps' format registers, written and read back

Extends v1 (track A owns the amp reads: each read must be on the gate's listed-read table, through `SsAmpRead`).
- **Per amp,** 29 entries of 4 B: `u8 Reg`, `u8 Flags` (bit 0 = written by a plan, bit 1 = read OK),
  `u8 Written`, `u8 Read`.
- **Registers** (TAS2770 map, page 0): 0x00 PAGE, 0x02 PWR_CTRL, 0x03 PLAY_CFG0, 0x04 PLAY_CFG1, 0x05 PLAY_CFG2,
  0x07 MSC_CFG0, 0x0a..0x11 TDM_CFG0..7, 0x1b BO_PRV0, 0x20/0x21 INT_MASK0/1, 0x22/0x23 live interrupts,
  0x24/0x25 latched interrupts, 0x27/0x28 VBAT, 0x29/0x2a TEMP, 0x30 INT_CFG, 0x31 DIN_PD, 0x32 MISC_IRQ,
  0x3c CLK_CFG, **0x77 TDM_CLK_DETC** (the amp's own detected SBCLK/FS ratio and rate, recorded raw), 0x7d REV.
- **Capture points:** after the init plan (amp in shutdown), after AMP_ACTIVE, the existing periodic read, at STOP.
- **Expected (plan / Linux):**
  - TDM_CFG0 & 0x2f = 0x06; TDM_CFG1 = 0x03; TDM_CFG2 = 0x1e (Linux 0x0a / 0x0e);
  - TDM_CFG3 = 0x00 (left) / 0x11 (right); TDM_CFG4 bits 5:4 = 10;
  - TDM_CFG5 = 0x42 / 0x46, TDM_CFG6 = 0x40 / 0x44 (bit 7 recorded);
  - PLAY_CFG0 0x0a, PLAY_CFG2 = the stage code, PWR_CTRL 0x00;
  - LAT 0/0; CLK_CFG and TDM_CLK_DETC recorded.
- The latched interrupt registers keep their existing handling (read, compare with the baseline). If a read clears
  them on this part, v1's fault logic already accounts for it.

### 5.3 `SpkPcmRcpt` v1: the words the DMA actually fetched

- **When:** at the completion of the 4th chunk after RUN, and at every live publish, from the chunk just completed.
  Read-only, in the DPC, under StreamLock, next to AdStaleProbe.
- **Layout (128 B):**
  - `u32 Version`, `u32 Seq`, `u32 Completion`;
  - per channel: `i32 MaxWord`, `i32 MinWord`, `u32 OrWords`, `u32 AndWords`;
  - `u32 MaxStep` (largest |w[n] - w[n-1]| per channel: a discontinuity detector);
  - `u32 FirstFrames[16]` (8 frames raw).
- **Expected for a 0 dBFS sine:**
  - MaxWord about 0x7fffff00, MinWord about 0x80000100;
  - (OrWords & 0xff) = 0: the low byte unused, i.e. 24-in-32 MSB-aligned, confirmed;
  - MaxStep about 2π x 1000 / 48000 x 2^31 ≈ 0x10c0_0000 (1 kHz at 48 kHz). A glitch shows as MaxStep near 2^32.

### 5.4 The first run with these receipts is silent

- Build the speaker build at the **floor stage** (`/p:AaSpeakerProtection=true`, `/p:AaSpkStage` left at floor):
  ceiling -100 dB, model evidence-only, amps ACTIVE at 0xc8. Switch on, the same 1 kHz 0 dBFS client, 10 s.
- Pass line: every "Expected" in 5.1 and 5.2 holds, TDM_CLK_DETC is recorded, 5.3 shows MSB-aligned words with no
  discontinuity, no latched fault. Any deviation is the defect, found without a listener.
- Only then a second sound run, and only after the architect has read the receipts.

## 6. Discriminators (cheapest first)

| # | Check | Needs sound? | Separates | Cost |
|---|---|---|---|---|
| 1 | Receipts 5.1 + 5.2 + 5.3 in a floor-stage run | no (amps at -100 dB) | B (any register or residue deviation, wrong RXW/SCFG/offset/edge as told, TDM_CLK_DETC disagreeing), C (PCM discontinuities, ADMAC ERR), F | about 4-6 h: receipt structs, capture points, plan-echo table, decoder, host tests for the layout and the expected-value table. Plus about 1 h on track A's side for the extra listed amp reads |
| 2 | Phone recording of the same tone at S, spectrum analysed offline | yes (one more S tone) | A vs B-wrap (fundamental -18.5 dB with dense harmonics) vs B-edge (broadband noise) vs C (sidebands at 37.5 Hz spacing) vs clean | 0 h of code; an operator action; the architect decides whether another S tone is allowed |
| 3 | V/I sense capture (cluster 2 RX, the amps' own output waveform) | the measurement needs signal: at the floor the sense words are noise; at -68 dB about 2.5 mV out, near the sense LSB; at S about 0.2 Vrms, which measures distortion to about -50 dB | A vs B vs C vs D on the actual output: THD, amplitude (D), discontinuities (C), per amp (E: give left and right different tones) | about 1.5-2.5 days: cluster 2 RX plan (FE consumer, SYNCGEN_MCLK_SEL = port + 7), ADMAC RX channel, the open 16-bit packing question (U13), block delivery, decoder. It is the next piece of the plan anyway |

The cheapest objective check is #1. It needs no listener and no sound, and it resolves everything up to the amps'
input decoder as configured. That includes the amps' own clock detection, and the exact data words the hardware
fetched. It cannot see an FSYNC-edge pairing error (both sides told the same thing, but the wire differs) or the
acoustic output. #3 settles those; #2 is a zero-code shortcut if the architect allows one more S tone.

## 7. "Relatively loud" at S: what the bound implies [calc]

- **Electrical level** (reviewed bound, SPEAKER_STAGE3 4.9): full-scale sine at -30 dB below the 16 dBV cap =
  0.1995 Vrms = **8.1 mW** into 4.9 Ω per speaker. Square or DC: 16.2 mW.
- **Acoustic level.** Typical micro-speaker sensitivity in a laptop enclosure is 75-85 dB SPL at 1 W / 1 m around
  1 kHz [hyp: no J313 figure in the sources].

| Sensitivity (1 W / 1 m) | One speaker, 1 m | One speaker, 0.5 m | Both speakers, 0.5 m |
|---|---|---|---|
| 75 dB | 54 dB SPL | 60 | 63 |
| 80 dB | 59 | 65 | 68 |
| 85 dB | 64 | 70 | 73 |

- For comparison: normal speech is about 60 dB SPL at 1 m, and the ear is near its most sensitive at 1 kHz. A
  continuous pure tone at 63-73 dB in a quiet room is "relatively loud". **The owner's loudness impression fits a
  correct signal at S.** The -68 dB pass (2 code steps per 1 dB → code 0x88; 38 dB lower, 25-35 dB SPL) heard as
  nothing fits as well.
- **A doubled-and-wrapped signal (B, one bit late)** does not raise the RMS (-2.8 dB). It moves the energy into
  harmonics up to 24 kHz, where small drivers are efficient and the ear is sensitive. It would sound **both**
  louder and harsh. A format error therefore fits "fairly loud and electric" without raising the electrical bound:
  the 8.1 / 16.2 mW figures assume a full-scale input, and a wrapped word is still at most full scale.
- **The bound held by the registers:** PLAY_CFG2 0x3c and PLAY_CFG0 0x0a were read back [rcpt]. The **absolute**
  level still rests on two unverified points:
  - the TAS5770L gain and volume table (D);
  - the engine's float → integer conversion not exceeding full scale. It cannot: a 0 dBFS float clips at 0x7fffff00.
- Only V sense (6 #3) measures the volts. Until then, the electrical maximum at S (16.2 mW per speaker) is the
  reviewed figure, not a measurement.

## 8. What this analysis did not do

- No hardware, no package, no code change.
- The TAS2770 RX_SCFG semantics and the MCA's idle-slot behaviour are recalled from the datasheet, or not
  documented in the Linux sources. They are marked [hyp].
- The TAS5770L tables are assumed equal to the TAS2770's, as Linux does.

## 9. EXP2772 receipts (silent receipts run, package 0.1.12.17, floor stage, shared pass)

Source: the bench file `SPK-RCPT-EXP2772.txt` (decoder output while the speaker stream ran). Linux references:
`sound/soc/apple/mca.c`, `drivers/dma/apple-admac.c`, `drivers/clk/clk-apple-nco.c` in
`.local/reference/asahi-audio-src/linux`.

### 9.1 What the run established [rcpt]

- **The data the DMA fetched (SpkPcmRcpt).** 136 chunks. Both channels:
  - max 0x7e160600, min 0x81e9fa00: a sine 0.1 dB below full scale;
  - low byte 0 in every word (24 valid bits MSB-aligned, as in section 2.1);
  - no jump.
  - Candidate C (feed glitches) is out on the input side.
- **The link as written and as read** (SpkLinkRcpt, 58 entries, 11 plans echoed). Every MCA word our plan writes
  reads back as written, and each equals Linux's value for this link:
  - FE cluster 1: MCLK_CONF, SYNCGEN, TX SERDES conf 0x00027107 (no residue in the conf), BITSTART 1, the four slot
    masks;
  - ports 0 and 1: ENABLES 0xe, CLOCK_SEL 0x200, DATA_SEL 0x4;
  - NCO 1: DIV, INC1, INC2, ACCINIT;
  - ADMAC channel 4: carve-out, bus width, FIFO, interrupt mask;
  - DART stream 2: translate on, not locked; the page entry of the first page.
- **H1 resolved:** TX_SRAM_SIZE = RX_SRAM_SIZE = 0x4000, i.e. 8 blocks of 2 KiB, so TX block 1 exists.
- **No amp data.** The floor build never asked for an SDZ release (grants 0). The amps stayed unpowered and
  SpkAmpRcpt v2 is empty.
  - Reason: in the floor build the speaker model is evidence-only. SDZ needs a running sense capture, and sense is
    not built. Only the stage-S build (ceiling-only mode, D11) releases SDZ without sense.
  - The sheet's statement "the amps go ACTIVE at 0xc8 in the floor build" was wrong and is corrected.
- **A stale receipt.** The SpkAmpRcpt v1 that the bench read in this run was left from EXP2770 (stage S, 39 reads).
  The Parameters key survives reboots, and nothing told the reader. See 9.3.

### 9.2 The four FAIL lines and the kept bits, explained

| Entry | Written | Read | Explanation | Verdict |
|---|---|---|---|---|
| SW.ADAPTER_A_FE | 0x00204040 | 0x40204040 | Linux `mca_fe_hw_params` writes the adapter word in full with `writel_relaxed`: NCHANS [22:20], TX_NCHANS [6:5], RX_NCHANS [14:13], TX_LSB_PAD [4:0], RX_MSB_PAD [12:8], bit 30 = 0. The two adapters nobody wrote this boot (cluster 1 B, cluster 0 A) read 0x40400000: the reset value (NCHANS 4) with bit 30 set. Our full write cleared every field we own and bit 30 still reads 1, so bit 30 is read-only (or ignores writes). Linux writes the same 0 there and would read the same 1. | not a deviation; table error. v2 compares `& 0xbfffffff` and records bit 30 |
| AD.CHAN_CTL | 0x00000000 | 0x00050000 (running) | `apple-admac.c` defines only `REG_CHAN_CTL_RST_RINGS` (bit 0). It writes RST_RINGS, then 0, then 0 again in `admac_start_current_tx`, and never reads the register. Ours is the same sequence. Bits 16 and 18 appear while the channel runs although nothing writes them: hardware channel state. The PREPARE capture (before channel setup) and the STOP capture of the next run show them outside a run. | not a deviation; table error. v2 checks bit 0 only and records the rest |
| PTE.SLOT5.LO / .HI | not written | 0 | The engine opened a timer-driven stream: 1 ACX packet of 20480 B (StreamRcptSpk count 1), so only buffer 0 exists. `AaDmaMap` maps buffer i at IOVA slot 2 x dir + i, so slot 5 (0x240000) is used only by a second ACX packet (event-driven streams). Both ring descriptors are the two halves of the one packet: 0x200000 and 0x202800, 10240 B each. | table error. v2 expects 0 when unwritten |
| (not checked by v1) | | | Our "slot" is a 256 KiB IOVA region; the DART L2 granule is one 16 KiB page per entry. The 20480-byte buffer is allocated as 32 KiB: two pages, 0x200000 and 0x204000, both inside slot 4. DESC1 (0x202800..0x204fff) crosses into the second page. One slot covering both is correct, but it takes two page entries, and v1 checked only the first. | v2 adds PTE.SLOT4B (0x204000), written and read |
| NCO.CTRL | 0x80000000 (mask bit 31) | 0x80300000 | `clk-apple-nco.c` enables and disables by read-modify-write of `CTRL_ENABLE` (bit 31) only, keeping every other bit. `set_rate` writes DIV, INC1, INC2 and ACCINIT (1 << 31), and never CTRL's other bits. Our plan is the same (MODIFY mask 0x80000000, disable then enable). Bits 20-21 are therefore whatever was there before (firmware) or hardware status, the same under Linux. The rate fields read back exactly, and the measured frame rate is 48 kHz. | same as Linux. v2 reads NCO 0's CTRL beside it: the same bits on the clean headphone NCO would make them common |
| SW.ADAPTER_B_FE, SW.ADAPTER_A_HP | not written | 0x40400000 | the reset value of an adapter nobody configured this boot (see bit 30 above) | recorded |
| AD.DESC_RING 0x12, CHAN_INTSTATUS 0x510, FE.RX_CONF 0x00070000, FE.INTSTATE 0x1100 | | | Ring slots (write 2, read 1, no error); interrupt status without ERR (bit 6). RX conf SYNC_SEL 7 sits in a SERDES we never enable for this link (outside the BCLK_POL bit we write). Cluster interrupt state is recorded only. | recorded |

**Result for section 3:** up to the pins, every register our plan writes holds the plan's value, and that value is
Linux's for this link. The bits that differ from what was written are bits nobody writes (Linux included).
Candidate B is narrowed to the amp side (TDM_CFG0..6 as held, the amps' clock detection), which needs a granted
run. Candidates A and D remain open.

### 9.3 Receipt changes for the next package (0.1.12.18, stage S, lowest volume step)

- **Instance identity on every receipt.**
  - At AddDevice the driver writes `AaInstance`: 24 bytes, {magic `AAIN`, version 1, a 64-bit instance id (performance
    counter, interrupt time, context address), boot time = system time minus interrupt time}.
  - Every REG_BINARY receipt under the service Parameters key carries the same 24 bytes appended after its own layout:
    StreamRcpt*, PosRcpt*, JackRcpt, SdzGuardRcpt, SpkB3Rcpt, SpkAmpRcpt, SpkCircuitRcpt, SpkVolRcpt, SpkLinkRcpt,
    SpkPcmRcpt.
  - The decoder lists each receipt's instance as CURRENT, STALE or NO-ID. A non-current receipt is not judged: one
    FAIL and its checks skipped.
- **SpkLinkRcpt v2** (61 entries, 1016 B): + PTE.SLOT4B (lo/hi), + NCO0.CTRL. Page entries are echoed per 16 KiB
  page by IOVA. A receipt never captured in this instance gives every entry SKIP and the verdict NO DATA.
- **Amp status** (SpkAmpRcpt v2 already reads 0x22-0x25 and 0x77):
  - the decoder names the live and latched interrupt bits that `tas2770.h` names: LAT/LIVE 0 bit 0 OTE, bit 1 OCE;
    LAT/LIVE 1 bit 1 brownout, bit 2 VBAT_UV, bit 3 VBAT_OV;
  - any other set bit is printed as unnamed. The Linux sources name no clock-error or TDM-error bit;
    INT_MASK1's reset 0xb1 leaves bit 6 unmasked without naming it;
  - TDM_CLK_DETC (0x77) is printed raw with its two 3-bit fields. Linux defines only its address, so the ratio and
    rate encoding needs the TI datasheet [hyp until then].
- **The plans are unchanged:** `test_plans_identical_to_exp2770_source` still passes.

## 9. Second offline pass (2026-12-24): what the later receipts exclude

Sources read again: Asahi `mca.c`, `macaudio.c`, `tas2770.c`, `tas2770.h` (local reference), m1n1 `hw/mca.py`; receipts of
EXP2772, EXP2774, EXP2780. No new hardware run (0.1.12.20 and sheet S-SENSE v2 were never run).

**Every digital candidate of section 3 now has evidence against it:**

| Candidate | Evidence | Status |
|---|---|---|
| Sample format, justification | DMA words fetched during play: 24 valid bits MSB-aligned, left = right, a pure 1 kHz sine (recurrence error 2.4e-7 of full scale), peak 0.1 dB below full scale | excluded |
| Feed glitches (C) | SpkPcmRcpt v2, EXP2780: 377 chunk boundaries, 0 discontinuities, engine lead at most 30 ms of a 53 ms ring; ADMAC errors 0; MCA INTSTATE 0x1100 in every read: bit 5 (TX underflow, m1n1 mca.py) never set | excluded at the lowest volume step; the DMA data do not depend on the volume |
| Kept firmware bits, slot masks, LSB-first, polarity (B) | EXP2774: TX_CONF reads 0x00027107 exactly, bit 11 (LSB first) and bit 10 (BCLK polarity) clear; every amp register of the Linux path reads as written | excluded |
| BCLK ratio, rate (F) | TDM_CLK_DETC 0x43 = 256 fs at 44.1/48 kHz on both amps; no clock error latched, also at S | excluded |
| Frame start off by one bit (B, the only mechanism found that is both loud and harsh) | see below | excluded by inference |

**The frame-start argument.** The amp has one frame-start setting (TDM_CFG0 bit 0) for both directions. It sends V/I with
offset 1 (TDM_CFG4 0x23) and listens with offset 1 (TDM_CFG1 0x03); the MCA uses bit start 1 in both directions.
EXP2780's raw V/I words with the amps ACTIVE (16 frames, 64 words) show that the return direction is aligned to the bit:
- one bit late would double every word and put the next slot's sign into the lowest bit: 26 of 64 words violate that;
- one bit early would put the previous word's lowest bit into the sign, i.e. jumps of 16384: the largest word is 18.
So the amp and the MCA agree on where the frame starts. The transmit side of the same MCA block with the same bit start is
heard clean on the headphone link (EXP2743, EXP2748). [inference: it assumes the two offset fields count from the same edge,
as the datasheet draws them; not a direct observation of the playback words inside the amp]

**What is left**, in order:
1. The electrical output is a correct sine and the harshness is acoustic or a matter of level: a full-scale 1 kHz tone on
   small speakers without Asahi's equaliser, heard once, on a day without a reference (candidate A).
2. Something inside the amplifier's output stage at that level (limiter, output stage): no live or latched flag was set at S,
   the supply reads the same at idle; no mechanism found.
3. A playback word error that the return direction does not show (sampling edge of the amp's receiver only).

**The one measurement that separates 1 from 2 and 3:** harmonics 2..10 at the amp's own voltage sense, sheet S-SENSE v2
(1a, 1a' at -60 dB, 1b at -40 dB or lower). A word error (3) gives tens of percent already at -60 dB; a clean result at -40 dB
leaves 1, or 2 at S only. There is no source-level fix to make before it: our plan equals the driver that plays music on
this machine.

### 9.1 The same question without a sound (2026-12-25)

The measurement above needs -60 dB and a person. It does not have to: a word error sits before the amplifier's digital volume,
so its shape is the same at -95.5 dB. There the tone is 0.35 LSB peak at the V sense, 20 times below the noise, and the energy
sums of SpkSenseRcpt v2 cannot see it. Tone and capture share one bit clock, so SpkSenseRcpt v3 adds the chunks in phase:
60 s resolve about 0.01 LSB. Sheet S-SILENT of `SPEAKER_SHEETS.md`, package 0.1.12.22 with the volume limit compiled to
-95.5 dB. It confirms or rejects cause 3. Causes 1 and 2 still need the sitting.

A third comparison with Asahi (`mca.c`, `macaudio.c`, `tas2770.c`) found no new difference. The two known ones stay: TDM_CFG2
RX_SCFG 01 against the reset 00, and RX word length 32 against 24. Neither changes the decoded value on paper, so neither is
changed without a measurement.
