# Speaker V/I sense capture, stage 0: design note (2026-11-19, offline)

Purpose:
- Record the TAS5770L amplifiers' own voltage and current measurement of their output, as an instrument for the EXP2770 fault (a clean sine heard harsh at S).
- Later, the same capture is the protection model's evidence.

This is stage 0 only: design, no code. Stage 1 starts after the architect's review.

## 0. Correction (stage 1, item 1, 2026-11-19)

Rows of the first version of this note (dd1563058) were wrong.
- Linux mca.c defines `USE_RXB_FOR_CAPTURE`, so every capture FE uses:
  - the **RXB** SERDES (+0x400), not RXA (+0x200);
  - DMA adapter **B** (`REG_DMA_ADAPTER_B(cl)` = 0x8000 x cl + 0x4000), not A;
  - the dma-name `rx%db`, which is ADMAC channel 4 x cluster + 3.
- Our headset capture already does this:
  - `AA_MCA_RX_OFF` = RXB;
  - `AaMcaPlanRxConfigure` writes the adapter at c x 0x8000 + 0x4000;
  - J313 capture channel 3 = rx0b.

The sense route is therefore:

| Item | Corrected value |
|---|---|
| RX SERDES | cluster 2 **RXB +0x400..+0x414** |
| DMA adapter | **B(2) = switch + 0x14000** (0x238314000) |
| ADMAC channel | **11 (rx2b)** |
| DART | one IOVA slot per sense chunk, as for every other direction: **0x280000 and 0x2c0000** (slots 6 and 7 after the speaker's 4 and 5) |

Unchanged: SYNCGEN, RX_SERDES_PORT 0x3, the slot masks and RX SRAM block 1.

The Linux consumer FE (mca_be_startup / mca_be_prepare return early for a non-provider FE) writes **no port register** for the sense route.

Pass-through:
- Every one of these addresses lies in the /arm-io ranges that both launch profiles map as hardware.
- Every one lies in the MUAUDSPK001 _CRS ranges 0-2.
- No m1n1 or Mu change is needed. Evidence with file:line is in the stage-1 report.

Sources:
- Asahi `arch/arm64/boot/dts/apple/t8103-j313.dts` and `t8103.dtsi`;
- `sound/soc/apple/mca.c` and `macaudio.c`;
- speakersafetyd `conf/apple/j313.conf`;
- the TI TAS2770 datasheet SLASEM6E;
- our `config/j313-audio.json`;
- EXP2758 / EXP2772 / EXP2774 receipts.

## 1. The route on J313 (Linux = our plan)

| Item | Linux source | Value |
|---|---|---|
| Speaker playback FE | macaudio `secondary` = `mca-pcm-1`, bclk 256 | cluster 1 (block 0x238404000), clock provider |
| Headphone FE | macaudio `primary` = `mca-pcm-0`, bclk 64; also `PCM0 RX` = headset capture | **cluster 0** (block 0x238400000) |
| Sense FE | macaudio `sense` = `mca-pcm-2`, capture only, `I2S \| CBP_CFP \| GATED \| IB_IF` | **cluster 2** (block 0x238408000), **clock consumer** |
| BE ports | DT `Speakers` cpu = `<&mca 0>, <&mca 1>`; `Headphone Jack` cpu = `<&mca 2>` | speakers on ports 0 and 1; jack on port 2 |
| Sense TDM (FE side) | `macaudio_fe_init`: `set_tdm_slot(cpu, 0, 0xffff, 16, 16)` | 16 slots x 16 bits on the speaker link's BCLK/FSYNC (256 fs) |
| Amp sense slots | DT `ti,imon-slot-no` / `ti,vmon-slot-no` | left I 0 / V 2, right I 4 / V 6 (16-bit slots); speakersafetyd channels 0..3 = L I, L V, R I, R V |
| Sense consumer clocks | mca.c `mca_fe_prepare` (consumer): `SYNCGEN_MCLK_SEL = port + 7` with port = the first BE port | 7 (port 0), then SYNCGEN_EN |
| RX SERDES (cluster 2 +0x200; **corrected: RXB +0x400**, section 0) | `mca_configure_serdes(..., is_tx = false)` | CONF: NCHANS 15, WIDTH 16, SYNC_SEL 3, UNK1 \| UNK2 \| NO_DATA_FEEDBACK; BITSTART 1 (I2S); BCLK_POL clear (IB); SLOTMASK +0x10 = 0xffffffff, +0x14 = ~0x000f (4 channels); RX_SERDES_PORT = 0x3 (ports 0 and 1) |
| DMA adapter | `REG_DMA_ADAPTER_A(2)` = switch + 0x10000 (**corrected: B(2) = switch + 0x14000**, section 0) | NCHANS 4, pad = 32 - 16 = 16 |
| ADMAC channel | t8103.dtsi `dma-names` rule 4 x cluster + 1 = `rx2a` (**corrected: + 3 = `rx2b`**, section 0) | channel 9 (**corrected: 11**) |

**Correction to the request's premise.** The headphone link's FE is cluster 0, in Linux and in our plan (`headphone.fe_cluster` 0, `be_port` 2). What sits in block 2 (0x238408000) is the **headphone BE port 2's port registers** at +0x600..+0x608: PORT_ENABLES, CLOCK_SEL, DATA_SEL. Port registers live in the block of the same index. That is why the receipts show 0x238408600-0x238408608.

**Coexistence in block 2.**
- The sense FE uses block 2's cluster registers: STATUS +0x000, SYNCGEN +0x100, RXA SERDES +0x200..+0x214. The headphone path uses only block 2's port registers (+0x600..+0x608). These are disjoint registers in one 16 KiB block, on one power domain (ps_mca2, already powered by A1 for the jack).
- The headset microphone is captured by **cluster 0's** RX SERDES through port 2 (RX_SERDES_PORT bit 2), not cluster 2. The sense route does not touch the microphone path.
- Two rules follow:
  - no block-wide write or reset of block 2, a rule our plans already keep (fix candidate (a) writes registers in full, never the block);
  - cluster 2's RX SERDES never selects port 2: RX_SERDES_PORT = 0x3, pinned by a test.

## 2. What stage 1 changes in the running speaker path

- **Playback (cluster 1 TX, ports 0/1, ADMAC 4):** nothing.
  - The amps already transmit their sense: the init plan writes TDM_CFG5/6 = 0x40 | slot (V and I TX enable with the DT slots).
  - The init plan writes TDM_CFG4 TX_KEEPER.
  - PWR_CTRL 0x00 (ACTIVE) leaves sense powered (the ISNS/VSNS power-down bits clear).
  - The sense data appears on SDOUT only while the link clocks run, that is while playback runs (macaudio: "Sense stream will not return data while playback is inactive").
- **Model:** SENSE_START / SENSE_STOP (today NOT_SUPPORTED) become the capture start/stop. In stage 1 the capture is **diagnostic only**: the model stays in ceiling-only mode and does not consume the blocks as evidence. Feeding the protection model is a later stage with its own review.
- **Order:** the RX arm/run comes after the playback FSM_START (the consumer needs the provider's clocks) and the RX stop before the playback stop. The ADMAC RX channel 9 uses the same interrupt line as channel 4 (one AIC line for the controller).
- **SRAM budget:** RX SRAM is 0x4000 (EXP2772 H1) = 8 blocks of 2048. Headset capture uses RX block 0, so sense takes RX block 1 (carve-out 0x08000800 on channel 9). TX blocks are unchanged (0 headphones, 1 speakers).
- **DART budget:**
  - one new IOVA slot after the speaker slots: 0x280000, 256 KiB, the same L2 table;
  - the sense buffer: 4 channels x 2 bytes x 4800 frames (100 ms) = 37.5 KiB = 3 pages of 16 KiB, a cyclic ring of 2 chunks of 2400 frames (50 ms each);
  - 3 page entries, unmapped before the free as for the speaker slots.
- **m1n1 guard/filter: no change expected.**
  - Cluster 2's registers lie in the MCA cluster range (0x238400000 + 0x18000), passed through like clusters 0 and 1.
  - The DMA adapter of cluster 2 lies in the mca-switch range (0x238300000 + 0x30000).
  - ADMAC channel 9 lies in the ADMAC range; its interrupt is the existing AIC 626 → vINTID 963.
  - The power domain ps_mca2 is already enabled by A1 (all six mca-switch gates).
  - The guard's SERDES check reads cluster 1 TX only.
  - To confirm with the m1n1 line: no per-cluster stage-2 restriction exists inside the MCA range.
- **Receipt `SpkSenseRcpt` v1** (DPC, per completed sense chunk, window-free: the capture writes, the driver reads behind the DMA). Per channel (L I, L V, R I, R V):
  - frames, min/max, mean, RMS;
  - the 1 kHz fundamental amplitude (Goertzel over each chunk, 2400 frames = 50 periods: exact bin);
  - the residual RMS, so THD+N = residual / fundamental;
  - rail hits (±32767);
  - 64 raw frames of one chunk;
  - the instance trailer;
  - plus the RX SERDES / SYNCGEN / port-mask / adapter / channel 9 entries in SpkLinkRcpt (written and read back).

  Decoder with pass lines.

## 3. Levels: the S/N arithmetic

- V-sense full scale: speakersafetyd `vs_scale = 14`, so a 16-bit code spans ±14 V and 1 LSB = 14 / 32768 = **0.43 mV**. I-sense: `is_scale = 3.75` (±3.75 A; 1 LSB = 0.11 mA).
- Output for a full-scale sine at gain step 10 (16 dBV = 6.31 Vrms), by volume, under the TI dBV assumption:

| Volume | V rms | V peak in LSB | I rms into 4.9 Ω | Power |
|---|---|---|---|---|
| -95.5 dB (0xbf, EXP2774) | 0.11 mV | 0.4 | 0.02 mA | 2.5 nW |
| -60 dB | 6.3 mV | 21 | 1.3 mA | 8 µW |
| **-40 dB** | **63 mV** | **208** | **12.9 mA** | **0.81 mW** |
| -30 dB (S) | 200 mV | 660 | 41 mA | 8.1 mW |

- Measuring THD+N at about 1 % (-40 dB) needs the fundamental about 40 dB above the sense noise floor.
  - 16-bit quantisation alone gives 0.29 LSB rms. A realistic analog sense floor is 1-4 LSB rms (unknown until 1a measures it).
  - At -40 dB the fundamental is 147 LSB rms, so the SNR is 31-54 dB.
  - At -60 dB it is 15 LSB rms, so 11-34 dB: too low to call "clean".
- -40 dB is the lowest level that can return a "clean" verdict. A "distorted" verdict (the wrap model: THD+N > 100 %) would already show at -60 dB.
- **The 1b level is decided from 1a's measured noise:** level = noise floor + 40 dB, rounded up to the next volume step, **capped at -40 dB**. If 1a shows a floor above 10 LSB rms, stop and report instead of raising the level.

## 4. First hardware steps

**Package:** the stage-S receipts build of the next package (with the run-order change already approved), plus `SpkSenseRcpt`; capture diagnostic only.

**1a: silent.**
- Stage-S build, endpoint at the lowest step (amps ACTIVE at 0xbf, as EXP2774), the same 1 kHz tone 10 s in shared mode.
- Pass:
  - the sense chunks arrive at 48 000 ± 0.5 % frames/s on channel 9;
  - ADMAC errors 0;
  - 4 channels; no rail hit;
  - each channel's mean within ±20 LSB; noise RMS recorded per channel;
  - the speaker-path receipts identical to EXP2774's (no TX change);
  - headphones afterwards: the H1 tone, unchanged.
- Fail: no frames (consumer clock or port mask wrong), frames at the wrong rate, or any rail or ADMAC error. Stop and report.

**1b: tone at the level from section 3** (-40 dB at most; Pavel present; the stop word; first sound since EXP2770, so the sheet treats it as audible).
- Pass, with these thresholds stated before the run:
  - **V fundamental** (L and R): 63 mV rms ±3 dB at -40 dB. This also measures the absolute-level assumption (SPEAKER_STAGE3 4.9 assumption 1); outside ±6 dB = the level assumption is wrong. Report and stop.
  - **THD+N** (residual / fundamental, per V channel):
    - **< 3 % = clean**: the electrical output is a clean sine, and EXP2770's harshness lies outside the electrical path (acoustics, or the level);
    - **> 10 % = distorted**: the fault is in the path, and its spectrum (the 64 raw frames) names the mechanism (a wrap shows odd harmonics and a large residual);
    - 3-10 % = inconclusive (repeat with -6 dB).
  - **I/V ratio:** I fundamental ≈ V / 4.9 Ω ±50 % (the impedance assumption, 4.9 assumption 2).
  - L and R agree within 1 dB.
- Stop: anything the owner calls loud; any FAULT, revoke or hard outcome; a rail hit on a V channel.

## 5. Estimate (stage 1, my own hours)

| Piece | Hours |
|---|---|
| Cluster 2 RX plans (consumer syncgen, RX SERDES, port mask, adapter) + tests incl. headphone plans byte-identical | 4-5 |
| ADMAC channel 9 (setup, carve-out block 1, descriptors, the shared ISR/DPC) + DART slot 0x280000 + buffer | 3-4 |
| Model hooks SENSE_START/STOP (diagnostic only, ceiling-only unchanged) + order tests | 2 |
| SpkSenseRcpt (Goertzel, residual, raw frames) + decoder pass lines + host tests on synthetic sense data | 3 |
| Sheet S-SENSE (1a / 1b), registry, builder builds | 1-2 |
| **Total** | **13-16 h**, plus one review round |
