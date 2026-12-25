# J313 audio for Windows — design (speakers, headphone jack, microphones)

Status 2026-11-12: **offline design + stage-1 offline implementation. Nothing has
run on hardware.** Speakers are muted by construction (no speaker circuit, no
speaker code path, contract refuses `speakers.enabled`, m1n1 holds SDZ low once
change M3 lands). Hardware work waits for the GPU gate (GPU within 5 % of macOS,
announced by the architect session).

Contents
1. Sources inspected and licence boundary
2. Per-path contracts (WINDOWS / HARDWARE-ASAHI / TRANSLATION / UNKNOWN)
3. Ownership, layer differences, DMA and interrupt model
4. Speaker protection (complete design; implementation core done, not linked)
5. Architecture choice (ACX)
6. Staged plan, falsifiable checkpoints and recovery
7. Build and install recipe
8. Open decisions and unknowns register
9. Portability (M2, M3, M4, M5)

---

## 1. Sources inspected and licence boundary

| Layer | Source (read-only) | What it settled |
|---|---|---|
| Asahi DT | `.worktrees/integration-ad04-windows-compiler/.local/reference/asahi-linux-asahi/arch/arm64/boot/dts/apple/t8103.dtsi`, `t8103-j313.dts`, `t8103-jxxx.dtsi` | MMIO/IRQ of MCA (`0x2_3840_0000`+`0x18000`, switch `0x2_3830_0000`+`0x30000`, IRQ 619–624), ADMAC (`0x2_3820_0000`+`0x34000`, IRQ 626 on output 1, `iommus=<&sio_dart 2>`, no `dma-coherent`), NCO (`0x2_3b04_4000`+`0x14000`, ref 900 MHz), I2C1/I2C3 (`0x2_3501_4000`/`0x2_3501_c000`, IRQ 628/630), SIO DART (`0x2_3500_4000`, IRQ 635), power domains (`ps_audio_p`, `ps_mca0..5`, `ps_sio_adma`, `ps_sio_cpu`, `ps_i2c1/3`), board wiring (amps TAS5770L L=i2c1@0x31, R=i2c3@0x34, SDZ AP GPIO 181, IRQ AP GPIO 182, imon/vmon slots 0/2 and 4/6; CS42L83 i2c3@0x48, reset nub GPIO 11, IRQ AP GPIO 183, `cirrus,ts-inv`; speakers on MCA ports 0+1, jack on port 2; AOP audio node for mics) |
| Asahi kernel (fetched 2026-11-12 with user permission to `/Volumes/pwdev/public_windows/.local/reference/asahi-audio-src/linux/`, branch `asahi`, SHA-256 list in `SHA256SUMS.txt`) | `sound/soc/apple/{mca.c,macaudio.c,aop_audio.rs}`, `sound/soc/codecs/{tas2770.[ch],cs42l42.[ch],cs42l83-i2c.c}`, `include/sound/cs42l42.h`, `drivers/dma/apple-admac.c`, `drivers/clk/clk-apple-nco.c`, `drivers/i2c/busses/i2c-pasemi-*`, `drivers/pinctrl/pinctrl-apple-gpio.c`, `drivers/pmdomain/apple/pmgr-pwrstate.c`, DT bindings | MCA register map and DPCM sequencing, ADMAC ring protocol, NCO divider encoding, CS42L83 PLL/ASP/power sequence, TAS2770 register map and control ranges, macaudio speaker lock |
| speakersafetyd (`.local/reference/asahi-audio-src/speakersafetyd/`, main) | `src/{main,types,helpers}.rs`, `conf/apple/j313.conf`, `docs/speakers.txt` | thermal model, fail-safe rules, J313 parameters |
| asahi-audio (`.local/reference/asahi-audio-src/asahi-audio/`) | `firs/j313/{graph,mic}.json`, `conf/asahi-lock-volume.lua` | DSP (EQ/bass) is quality, not protection; mic gain staging |
| m1n1 | `m1n1_windows/src/{clk.c,kboot.c,hv.c,hv_irq_routes.c,hv_apple_input.c,hv_autonomous_runtime.c,i2c.c}`, `proxyclient/m1n1/hw/{mca,nco,admac,i2c}.py`, `proxyclient/experiments/{speaker_amp,audio_capture,aop_audio}.py` (MIT) | which state m1n1 sets (MCA clock muxes only in `kboot_boot`), passthrough/route pattern, independent register cross-checks |
| Mu / ACPI | `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/{DSDT.asl,J313AppleInput.asl.inc}`, `tools/generate_apple_input_contract.py` | generated-contract pattern, `_CRS` style |
| Windows | learn.microsoft.com ACX overview, ACX streaming, acxcircuit/acxpin/acxstreams/acxdevice reference, ACX version overview, APO pages (fetched by a subagent 2026-11-12) | ACX 1.1 (KMDF ≥ 1.31) recommended for new drivers; RT packet stream model, packet MDLs supplied by the driver, packets must be system memory (rebalance), jacks are pin objects (`AcxJackCreate`, `AcxJackChangeStateNotification`) |
| Repository | `drivers/apple-input/windows/*` (GPIO register encoding, KMDF style), `drivers/storage/appleans/*`, `documentation/ROADMAP.md` Phase 6 | existing patterns; no audio code existed (`git log --all --grep=audio`: nothing audio-related) |

No live J313 ADT capture of the audio nodes exists in the repository
(`tests/fixtures` only hold AGX and input subtrees). Every address/IRQ above is
from the Asahi DT and is **unverified against the live ADT** until checkpoint A0.

**Licence boundary.** The repository is MIT. m1n1 is MIT (used as an oracle in
tests, nothing copied). The Asahi kernel and speakersafetyd ≥ 2.0.3 are
GPL-2.0-only; nothing was copied. Register addresses, bit positions, PLL table
rows (CS42L42 datasheet table 4-5) and the J313 speaker parameters are used as
hardware facts with citations; the code is an independent implementation. The
use of the J313 numeric parameters from a GPL configuration file is flagged for
the owner's licence review (decision D7).

---

## 2. Per-path contracts

### 2.1 Shared audio fabric (MCA, NCO, ADMAC, SIO DART, power, interrupts)

**WINDOWS CONTRACT.** One ACPI device `ACPI\APPL0006` (HID claimed in the shared
side-session registry) with `Name (AMID, "<machine>")`; the driver looks the
string up in the generated machine table and fails closed for unknown ids. `_CRS` in fixed order: memory 0 MCA clusters, 1 MCA
switch, 2 ADMAC, 3 NCO, 4 I2C3; interrupts 0 ADMAC (GSIV/vINTID 963), 1 I2C3
(GSIV/vINTID 964; registry .local/handoff/IPA-GSIV-REGISTRY.md, 889/890 until 2026-11-17 collided with the AGX scanout vINTID 889), level, active-high. `_CCA = 0` (non-coherent DMA). The driver
validates every base/size against the generated header and fails
`PrepareHardware` on any deviation.

**HARDWARE-ASAHI CONTRACT.**
- MCA: six clusters (stride 0x4000), each with SYNCGEN, MCLK, TXA/RXA/TXB/RXB
  SERDES, and a port (pins) that can be fed by any cluster. Asahi treats
  clusters as frontends (FE) and ports as backends (BE). DMA adapters live in
  the switch block at `0x8000*cl` (A) / `+0x4000` (B).
- Sequencing (mca.c): FE `set_fmt` (BCLK_POL, BITSTART) → BE startup (port
  DATA_SEL, TX_DATA enable, CLOCK_SEL, CLOCKS enable) → FE `hw_params` (SERDES
  conf, slot masks, DMA adapter, SYNCGEN periods, MCLK div 1, NCO rate =
  bclk_ratio·Fs) → BE prepare (NCO enable, SYNCGEN_MCLK_SEL = cl+1, SYNCGEN
  EN, MCLK EN) → early trigger (SYNC_SEL 0→7, SERDES reset, 50 µs, check RST
  clear, SYNC_SEL 0→cl+1, 100 µs) → ADMAC start → trigger (SERDES EN).
- NCO: per-channel CTRL/DIV/INC1/INC2/ACCINIT; DIV coarse field is an 11-bit
  Galois LFSR state (poly 0xa01, init 0x7ff), offset 2; `div = 2·fin/fout`,
  `inc1 = 2·fin − div·fout`, `inc2 = inc1 − fout`. Reference 900 MHz.
- MCA clock muxes (`mca-switch` reg[2]) must select NCO 5+min(i,4). m1n1 does
  this in `clk_set_mca_muxes()`, called only from `kboot_boot()` (Linux
  boot) — not on the Windows HV path as read in source (U2).
- ADMAC: 24 channels; channel = 4·cluster + {txa, rxa, txb, rxb}; per-channel
  SRAM carveout (2 KiB blocks of TX/RX SRAM), BUS_WIDTH (word/frame), FIFOCTL
  (limit 0x30·w, threshold 0x18·w), descriptor ring (4 words: addr lo/hi,
  length, NOTIFY) and report ring; start/stop bit = ch/2; interrupt output 1 is
  the AP's (IRQ 626). Addresses are SIO DART stream 2 IOVAs.
- Power: `ps_audio_p` (also the MCA/ADMAC reset), `ps_mca0..5`,
  `ps_sio_adma`, `ps_sio_cpu` (DART), `ps_i2c1/3`.

**TRANSLATION.** All register sequences are pure plans
(`drivers/audio/common/src/apple_audio_hw.c`) executed by a bounds-checked
executor (`windows/src/hw_exec.c`); every cluster/port/channel number comes
from the machine table (section 9). PMGR, clock muxes, DART are m1n1's
(section 3). The NCO, MCA cluster 0 / port 2, ADMAC channel 0 are the driver's.

**WHAT IS STILL UNKNOWN.** U1 live ADT values; U2 MCA mux state on the
Windows path; U3 power state of the audio domains at guest entry; U4 HV
delivery/EOI of AIC 626/630 (explicit routes proposed); U5 SIO DART state
(enabled? locked TTBRs? bypass?) under the HV; U8 ADMAC SRAM sizes.

### 2.2 Headphone jack (CS42L83) — stage 1

**WINDOWS CONTRACT.** ACX render circuit "Headphones": sink (host) pin with
48 kHz and 44.1 kHz, 2 ch, 32-bit container / 24 valid bits; source (bridge)
pin with an `ACXJACK`; volume/mute via the codec mixer (−63…0 dB). RT packet
stream, two packets (ping-pong), packets in non-cached system memory, mapped
into SIO DART by the m1n1 broker. Jack presence: polled every 500 ms
(stage 1b), reported with `AcxJackChangeStateNotification`.

**HARDWARE-ASAHI CONTRACT.** Link: FE cluster 0 → port 2, I2S, MCA is clock
provider, `IB_IF`, 64 BCLK/frame (2×32-bit slots), BCLK ≤ 24.576 MHz.
CS42L83 = CS42L42 register map (paged: page byte to reg 0x00, then low byte),
chip id 0x42A83, only reset default deviation `MCLK_CTL = 0`. Init: PWR_CTL1
global on/blocks off, ASP consumer, 50/50 frame, FSD 1.0, LRCLK inverted.
hw_params: ASP RX channel resolution/position, SP_RX_CH_SEL, ASP_RX_DAI0_EN,
PLL row for SCLK (3.072 MHz @48 k → PLL int 0x3E frac 0x800000 mode 3 divout
0x10 cal 125, MCLKint 12 MHz), FSYNC period/width, ASRC clocks. Power-up
(DAPM): SCLK_EN, DAI/MIXER/HP on, 20 ms. Unmute: PLL start, lock poll
(1.25 ms), MCLK_SRC→PLL, SCLK_PRESENT (150 µs), HP_CTL unmute. Mute: reverse,
SCLK still running during the oscillator switch.

**TRANSLATION.** `Cs42l83PlanInit/PlaybackConfigure/PlaybackUnmute/PlaybackMute`
plans; ACX `EVT_ACX_STREAM_PREPARE_HARDWARE` = MCA/codec configure + clocks on
+ codec power/unmute; `RUN` = SERDES arm, ADMAC start, SERDES enable; `PAUSE`
= SERDES/ADMAC stop; `RELEASE_HARDWARE` = codec mute/power-down, then MCA
clocks/port off. D0Exit always quiesces.

**WHAT IS STILL UNKNOWN.** U6 codec reset state at guest entry (nub GPIO 11)
— m1n1 change M4 releases it; U-J1 tip-sense enable sequence for jack
detection (`cs42l42_setup_hs_type_detect`, `ts-inv`), therefore stage 1a
reports the jack as always present; U-J2 headset-mic type detection (stage 2b).

### 2.3 Microphones — stage 2

**WINDOWS CONTRACT.** ACX capture circuit "Microphone Array", 48 kHz, 3 ch
raw + (later) a beamformed 1-ch mode; mic array geometry via the standard
microphone-array property; jack headset mic as a second capture circuit.

**HARDWARE-ASAHI CONTRACT.** Internal mics are 3 PDM microphones behind the
**AOP** (Always-On Processor, RTKit firmware, EPIC services). Asahi
`aop_audio.rs` attaches device `pdm0`/`lpai`/`hpai`, programs decimator
coefficients, sets power `pwrd`, and streams 3 ch @ 48 kHz through
`aop_admac` channel 1 behind `aop_dart` stream 7. User-space applies gain
(asahi-audio `mic.json`) and optional beamforming. Headset mic: CS42L83 ADC on
MCA cluster 0 RXB → ADMAC channel 3.

**TRANSLATION.** Separate stage: needs an AOP RTKit/EPIC client (the repo has
RTKit/AFK machinery in m1n1 and AGX; ownership of the AOP coprocessor between
m1n1 and Windows is decision D5). Gain/beamforming in an APO (quality, not
safety).

**WHAT IS STILL UNKNOWN.** U9 whether AOP firmware is running at guest entry
and who boots it; U10 `aop.rs` core protocol (not fetched; needs permission);
U11 AOP DART/ADMAC state under HV.

### 2.4 Speakers (2 × TAS5770L) — stage 3, protection mandatory

**WINDOWS CONTRACT.** ACX render circuit "Speakers" + an internal (not
user-visible) capture of V/I sense. Exposed only after the section 4 review
and checkpoints S1–S4 pass.

**HARDWARE-ASAHI CONTRACT.** TAS2770 register map. PWR_CTRL (0x02) bits[1:0]
active/mute/shutdown, ISENSE/VSENSE power bits 3/2; amp gain PLAY_CFG0 (0x03)
= 11 dBV + 0.5 dB·n, n ≤ 0x14, **J313 cap n = 10 → 16 dBV**; digital volume
PLAY_CFG2 (0x05) = attenuation 0.5 dB·n, n ≤ 0xC9 (locked value 0xC8 =
−100 dB); TDM slots: RX slot select (REG3), sense TX slots (REG5/6, 8-bit
slot units: J313 L I=0,V=2; R I=4,V=6 → 4×16-bit channels); latched faults
LAT_INT0 (OCE, OTE) and LAT_INT1 (VBAT OV/UV, brown-out); SDZ shared GPIO
181; IRQ shared GPIO 182. Speaker FE = cluster 1 (`bclk_ratio` 256, 8×32-bit
slots), BE = ports 0+1; sense FE = cluster 2 as clock consumer, 16×16-bit
slots. If the amp loses its serial clock it drops to software shutdown
(m1n1 `speaker_amp.py` note, TAS2770 datasheet clock-error behaviour).

**TRANSLATION.** Amp backend `Tas2770PlanInit/Mode/Dvc` (apple_audio_codecs.c):
page/book 0, software reset, shutdown with V/I sense powered, TDM for the
Apple link (I2S + IB_IF -> RX falling edge, start slot 1, FPOL rising; 32-bit
words/slots; ASI1 = Left; REG3 = this amp's slot: J313 left 0x00, right 0x11;
idle SDOUT zero; VSENSE 0x40|2 / 0x46, ISENSE 0x40|0 / 0x44), amp gain clamped
to the machine cap, digital volume at the lock floor; never leaves shutdown.
The **speaker supervisor** (`speaker_supervisor.c`) is the only producer of
amp writes: start = lock floor then ACTIVE; every sense block / tick / user
volume change re-syncs the register to `SpAmpDvcReg`; any fault -> all amps
SHUTDOWN + SDZ-low request, latched. Host tests check these invariants on every
generated plan. Not built into the driver yet: speaker ACX circuit, MCA
cluster 1 -> ports 0+1 TX, sense capture (cluster 2 RX, 16 x 16-bit slots)
with its ADMAC channel, I2C1 resource, SDZ raise (D8).
**UNKNOWN.** U12 boot state of SDZ and amp registers; U13 exact sense slot ↔
channel mapping on hardware (S2).

---

## 3. Ownership, layer differences, DMA and interrupt model

### 3.1 Ownership table

| Concern | m1n1 | Mu / ACPI | Windows AppleAudio |
|---|---|---|---|
| Power domains (`ps_audio_p`, `ps_mca0/2`, `ps_sio_adma`, `ps_sio_cpu`, `ps_i2c3`; later `ps_mca1`, `ps_i2c1`) | **owns**: power on before guest entry (M1) | — | never touches PMGR |
| MCA clock muxes | **owns**: `clk_set_mca_muxes()` on the Windows path (M2) | — | — |
| Speaker SDZ (GPIO 181) | **owns**: drive low at launch and on every guest reset/bugcheck/PSCI off (M3) | — | stage 3 only, through the reviewed speaker module |
| Codec reset (nub GPIO 11) | **owns**: release at launch (M4) | — | — |
| SIO DART | **owns** tables; maps only driver-submitted pages (broker M5) | — | requests map/unmap |
| AIC → vGIC routes 626→963, 630→964 | **owns** (M6) | publishes vINTIDs | connects ADMAC ISR |
| MCA FE0/BE2, NCO0, ADMAC ch0, I2C3 init/runtime | passthrough mapping of the MMIO pages | `_CRS` | **owns** |
| Interrupts (ADMAC) | routes | `_CRS` | ISR/DPC |
| DMA buffers | validates + maps | `_CCA=0` | allocates (system memory, non-cached) |
| Power runtime (D0/D3) | — | — | mute → stop → clocks off on D0Exit |
| Recovery | known-good m1n1 profile without audio routes; SDZ low | known-good Mu | disable devnode (`pnputil /disable-device`) |
| Speaker protection | SDZ guard (M3), hard state on reset | — | interlock + thermal model in-driver (section 4) |

### 3.2 Differences between Asahi, m1n1, Mu and Windows expectations

| Topic | Asahi | m1n1 today | Mu/ACPI | Windows | Resolution |
|---|---|---|---|---|---|
| Power/reset | Linux genpd + reset driver | powers only what launches need | no PMGR methods | no Apple PMGR driver | m1n1 static power-on (M1); runtime PM later |
| MCA muxes | m1n1 sets in `kboot_boot` | not on HV path (U2) | — | — | M2 |
| DMA | Linux IOMMU (DART driver) | DART owned only for scanout | `_CCA` | Windows assumes IOMMU-less physical DMA; ACX packets must be system memory | m1n1 DART broker (M5); `_CCA=0`, non-cached packets |
| GPIO | pinctrl driver, shared | input passthrough maps whole AP/nub GPIO blocks | input `_CRS` already claims the GPIO MMIO | two drivers cannot both claim it | stage 1 needs no GPIO (M3/M4 + polled jack); a GpioClx controller driver is decision D2 |
| Codec control bus | Linux I2C core | m1n1 `i2c.c` | `_CRS` memory | SpbCx is the generic model | I2C1/I2C3 carry only audio parts on J313 → owned directly by AppleAudio (D4) |
| Speaker safety | kernel lock + user daemon | — | — | no OS-provided protection | in-driver model + m1n1 SDZ guard |
| Mics | AOP rust driver | AOP experiment script | — | ACX capture | stage 2, D5 |

### 3.3 Interrupts

AIC 626 (ADMAC output 1) and 630 (I2C3) get explicit routes in m1n1
(`hv_irq_route_register`) to vINTIDs 963/964 (registry reservation; formerly 889/890, which collided with AGX scanout 889) (unused: 857 usb, 865 input,
880–888 AGX G2, 64 NVMe synthetic). I2C3 is polled in stage 1 (codec traffic is
small); the resource is reserved. Level semantics follow the reviewed input
route pattern.

### 3.4 DMA (driver-owned DART stream) — revised 2026-11-17

Superseded design: an m1n1 map/unmap broker (decision D3).  Chosen design,
same model as AppleAns (ANS-DIRECT, user decision 2026-11-07: ordinary driver,
no EL2 broker in the data path):

- m1n1 only powers the SIO DART (dart-sio clock gates) and passes its MMIO
  page through (sixth `_CRS` memory resource, A1 plan maps six regions).
- AppleAudio owns exactly one stream (machine table `dma.dart_stream`, 2 on
  J313): it allocates one L1 and one L2 table and the RT packets in
  non-cached contiguous memory inside the identity guest-RAM range (IPA ==
  PA; `dma.ram_identity_base/end`), never touching the alias backing of the
  low IPA window (`dma.alias_pa/size`, from config/j313-guest-layout.json),
  16 KiB aligned (DART page).
- Stream bring-up (`AaDartPlanStreamEnable`): CONFIG.LOCK read first (locked
  -> fail closed), enable the stream bit, TTBR[0] <- L1, TTBR[1..3] cleared,
  TCR <- translate; TLB invalidate selects only this stream.  Bypass is never
  set; teardown writes TCR 0 (faults, not bypass).  D0Exit tears down.
- Packets are mapped at IOVA `dma.iova_base + AaRtIovaOffset` (8 slots of 256 KiB: headphones, microphone,
  speakers, V/I sense); ADMAC descriptors carry those IOVAs.  The window must lie at or above the DART's `vm-base` and
  beside every firmware segment of the DART's other users (ADT `segment-ranges`, remap address): on J313 the SIO
  coprocessor's code owns 0x200000..0x21bfff, and a speaker ring there never reached the amplifiers (EXP3314).  The machine
  contract carries these ADT facts and `tools/generate_audio_contract.py` refuses a window that breaks the rule;
  `tools/audio/adt_dma_window.py` prints the facts and the lowest good window from an ADT dump of any machine.
- Encodings (`apple_dart.c`) are host-tested against the m1n1 dart.c (MIT)
  first-generation definitions.  The DART generation is a machine-table field
  (`soc.dart_type`); a later DART layout adds a backend, not a condition.
- Unknown until hardware: whether the SIO DART is locked or already
  translating stream 2 at guest entry (A0 records CONFIG via the A1 boot log
  only indirectly; H2 is the first real use).

**Architect conditions (accepted in principle 2026-11-17) and how they are met**

1. *The stream is exclusively ours.* Asahi `t8103.dtsi`: `sio_dart` has exactly
   two users, `sio` (`iommus = <&sio_dart 0>`, the SIO coprocessor, disabled in
   the DT) and `admac` (`iommus = <&sio_dart 2>`); `dpaudio0/1` DMA goes through
   the SIO coprocessor (`dmas = <&sio ...>`), i.e. stream 0, never stream 2.
   Page tables are per stream (TTBR[sid][0..3]), so L1/L2 of stream 2 are
   private to AppleAudio. Shared DART registers (ENABLED_STREAMS,
   STREAM_SELECT/COMMAND, CONFIG) are touched only as read-modify of our bit
   and a select mask of our stream (host-tested). Live confirmation: A0 records
   every ADT property naming the DART phandle (`dart_refs`) and fails on any
   user other than admac-sio / sio (`tools/audio_a0_inventory.py`, tested).
2. *m1n1 leaves a defined state at guest entry.* A1 (m1n1 50c0afe7) turns
   stream 2 off after powering the blocks: TCR 0 (no translation, no bypass),
   TTBR[2][0..3] 0, TLB invalidate selected to stream 2; a locked DART is left
   as found and reported in `failed_mask` (the driver then fails closed on the
   same LOCK bit). The PSCI reset/off guard repeats it with the SDZ guard.
3. *Teardown and recovery are specified.*
   | Event | Driver action | Result |
   |---|---|---|
   | stream stop / pause | ADMAC channel stop, SERDES off | DART mappings stay, no DMA in flight |
   | RT packet free | PTEs cleared, stream TLB invalidate | IOVAs unmapped |
   | D0Exit (sleep, disable, shutdown) | quiesce + `AaDartShutdown` (TCR 0, TTBRs 0, invalidate, tables freed) | stream off; re-enabled on next map |
   | surprise removal / stop | `ReleaseHardware` repeats quiesce + `AaDartShutdown` before unmapping MMIO (idempotent) | stream off even without D0Exit |
   | driver crash / bugcheck | none possible | guest reset -> m1n1 PSCI guard: stream off, SDZ low; next launch A1 again |
   | locked DART / bad buffer range | stream creation fails, device stays started | no DMA, endpoint reports error |

---

## 4. Speaker protection

### 4.1 What Asahi does (studied, not copied)

Two cooperating layers:

1. **Kernel lock (macaudio.c).**
   - Per-model table: J313 `enable_speakers=1, AMP_TAS5770, 1 woofer/ch,
     stereo, amp_gain cap 10, safe_vol −20` → `has_safety`.
   - The amp gain control is limited to 10 steps (16 dBV) with
     `snd_soc_limit_volume`; the user can never exceed it.
   - The speaker digital volume control is limited to raw value 1
     (≈ −100 dB, effectively silent) while **locked**.
   - Unlock requires: a process holds the ALSA "Speaker Volume Unlock"
     control lock, the same process owns every limited control, and it wrote
     the magic `0xdec1be15` within the last **250 ms**. The 250 ms timer only
     runs while a speaker playback backend is active.
   - On timeout the volume is re-locked and the next write returns
     `-ETIMEDOUT` (the daemon then panics and restarts).
   - Models without a validated config have speakers removed unless the
     module parameter `please_blow_up_my_speakers` is set.
2. **speakersafetyd (user space).**
   - Reads V/I sense (4 × int16 @ speaker rate) from the sense PCM.
   - Two-pole thermal model per speaker: `p = v·i`;
     `T_coil ← T_coil + α_c (T_mag + p·Rth_coil − T_coil)`,
     `T_mag ← T_mag + α_m (T_amb + p·Rth_mag − T_mag)`, `α = Δt/(τ+Δt)`.
   - Hysteresis: `T_h = min(max(T_h, T), T + t_hyst)`, temp = max(coil, magnet).
   - Gain limit: `g = min_gain · max(0, (temp − (T_lim − t_win)) / t_win)` dB,
     with `min_gain = 10·log10(P_max/P_peak)`,
     `P_max = (T_lim − T_amb)/(Rth_coil+Rth_mag)`,
     `P_peak = 2·10^(amp_dBV/10)/Z`. Applied to the amp digital volume.
   - Panic (→ kernel re-locks within 250 ms): T > T_lim + headroom,
     average power < −0.01 W (bad sense), sample rate 0, lost lock.
   - Start temperature: cold boot (no `/run` flag) T = T_lim − t_win − 1 °C;
     restart within the same boot T = T_lim (worst case).
   - Gaps longer than 4 periods are bridged by the exact two-pole cooling
     solution.
   - J313 (`conf/apple/j313.conf`): T_amb 50 °C, hyst 5, window 20, period
     4096, Rth_coil 29 K/W, Rth_mag 36 K/W, τ_coil 2.4 s, τ_mag 80 s,
     T_lim 120 °C, headroom 15, Z 4.9 Ω, is_scale 3.75 A, vs_scale 14 V,
     channels L(I0,V1) R(I2,V3).
   - **Daemon absent or late:** volume stays at the −100 dB lock floor;
     speakers are effectively silent. Daemon crash: lock times out within
     250 ms of playback, volume falls to the floor.
3. **asahi-audio** adds EQ/bass enhancement; it is not a protection layer.

Derived J313 numbers: P_max = 70/65 = 1.077 W; amp 16 dBV → P_peak =
2·39.81/4.9 = 16.25 W; min_gain = −11.786 dB → −11.79 dB (−1179 cdB, rounded
toward attenuation). At T_lim the speaker is attenuated by ≥ 11.8 dB; above
T_lim the attenuation keeps growing linearly; at 135 °C protection latches.

### 4.2 Windows design

**Placement: inside the kernel driver that owns the amplifiers, with a
hardware-level guard in m1n1.** Rationale:

- Windows has no equivalent of the ALSA control-lock handshake, and a
  user-mode service or APO can be stopped, crash, start late, or be bypassed:
  exclusive-mode WASAPI and RAW-mode streams skip SFX/MFX APOs, and any
  application can open the endpoint. Protection must therefore act on the
  amplifier registers, below every stream path.
- The same driver produces the playback stream, captures the V/I sense and
  writes the amp volume over I2C, so the model and its actuator share one
  failure domain: if the driver is not running, nothing drives the
  amplifiers.
- The model is integer-only (`speaker_protection.c`): no FP state at
  DISPATCH_LEVEL, deterministic, host-testable, compared against a float
  oracle in `tests/test_apple_audio_core.py` (temperatures within 0.05 °C,
  gain never less attenuating than the float model).
- Deliberate deviations from speakersafetyd, all in the conservative
  direction: idle-gap cooling uses 100 ms backward-Euler steps (decays slower
  than the exact two-pole solution) capped at 800 s; no cooling credit across
  sleep; heating steps round up by 1 n°C. Sense gaps (stage 3, 2026-11-17,
  correcting the earlier wording "any sense gap during playback restarts the
  model", which the code did only beyond the lock timeout):
  - a gap longer than lock_timeout during playback -> LOCKED, model restarts
    at T_lim;
  - a shorter gap with playback in it earns no cooling credit (speakersafetyd
    cools any gap of 4+ periods: there the sense stream exists only while
    playing; here sense runs whenever the link is up, so a playing gap is lost
    data, and its unmodelled heating is bounded by lock_timeout);
  - only the part of a gap after playback stopped is cooled
    (`play_end_ticks`; test TestSenseGapWhilePlaying).

**State machine** (`SpInit/SpPlayback/SpSense/SpProcessBlock/SpTick/SpAmpFault`):

| State | Amp volume register | Entered when |
|---|---|---|
| LOCKED | 0xC8 (−100 dB) | init; sense stream not running; no sense block yet; no block for > lock_timeout (200 ms; + the 50 ms driver timer = Asahi's 250 ms) during playback (and the model then restarts at worst case T_lim) |
| PROTECTED | max(user attenuation, model attenuation) | sense running, fresh blocks, valid params, no fault |
| FAULT (latched until device restart) | none: PWR_CTRL = shutdown, SDZ low | T > T_lim + headroom; average power < −0.01 W; bad rate/block; amp latched OCE/OTE/brown-out/VBAT; invalid params |

`SpAmpDvcReg()` is the **only** value the speaker module may write to
PLAY_CFG2; amp gain is always `Tas2770AmpGainReg()` (cap 10).

**Scenario coverage**

| Scenario | Behaviour | Where enforced |
|---|---|---|
| Firmware boot, before Windows | SDZ low (amps in hardware shutdown) | m1n1 M3 at launch |
| Driver load | LOCKED; amp gain capped; volume −100 dB until sense flows | driver |
| Cold vs warm start | volatile registry marker (`HKLM\...\AppleAudio\Volatile`, REG_OPTION_VOLATILE) absent → cold (T_lim − 21 °C), present → warm (T_lim). Equivalent of `/run/speakersafetyd.flag` | driver |
| Sense capture stops/glitches | LOCKED within ≤ 250 ms (200 ms timeout + 50 ms timer, independent of the sense path), model restarts worst-case | driver timer `SpTick` |
| Driver unload / disable / D3 / surprise removal | PWR_CTRL shutdown, SDZ low via m1n1 request, MCA clocks off (amps auto-shutdown on clock loss) | driver + hardware |
| Driver crash (bugcheck) or Windows hang | serial clocks stop → amp software shutdown; m1n1 drives SDZ low on bugcheck/PSCI reset/watchdog | hardware + m1n1 M3 |
| Sleep / resume | D0Exit shuts amps down; on resume model keeps its pre-sleep temperatures (no credit for cooling during sleep: conservative) | driver |
| Sample-rate change | alphas recomputed per block from the actual rate; rate outside 8–192 kHz → FAULT | model |
| Third-party app / exclusive mode / RAW / ASIO-style | all paths reach the same circuit; the clamp is on the amp register | driver |
| Wrong/missing parameters | params checksum + validation; FAULT; speakers never unlock | driver |
| Model bug | float oracle test; review checklist; S-checkpoints on hardware with thermocouple-free observations (gain trace vs. modelled power) | tests + review |

**Why this is fail-safe.** Every failure removes energy from the speakers
rather than adding it: the default register state is the lock floor, the
unlock condition is the conjunction of positive evidence (fresh sense data +
valid model), loss of any evidence re-locks, faults latch to shutdown, and the
lowest layer (m1n1) can force SDZ low without Windows' cooperation.

**Review checklist before stage 3 (owner sign-off required):**
1. Parameter provenance and licence (D7); 2. integer model vs float oracle
across cold/warm/overload/negative/gap scenarios (tests in place);
3. m1n1 M3 implemented and hardware-checked (S0); 4. sense mapping verified
(S2); 5. ramp-up checkpoint S3 at ≤ −30 dB user volume with live model trace;
6. fault injection S4 (stop sense capture during playback → lock ≤ 250 ms).

### 4.3 Protection contract (what must run, how often, what happens when it stops)

| Asahi element | Contract | Windows equivalent (AppleAudio) |
|---|---|---|
| kernel volume lock | amp digital volume pinned at the lock floor unless the model is alive | `SpAmpDvcReg` returns the floor in LOCKED; the speaker module writes only that value |
| amp gain cap | amp gain register never above the model's cap (J313: 10 -> 16 dBV) | `Tas2770AmpGainReg(req, cap)`; cap from the machine table |
| daemon heartbeat 250 ms while playing | no fresh model update for > 200 ms during playback -> lock at the next 50 ms timer tick, so no later than 250 ms | `SpTick` from a driver timer independent of the sense path (period 50 ms) |
| model rate | every V/I sense period (Asahi: 4096 frames @ 48 kHz = 85 ms) | every sense DMA period (driver DPC; <= 85 ms blocks) |
| daemon absent at start | volume stays locked | LOCKED until the first valid sense block after sense start |
| daemon crash / restart | lock within 250 ms; restart assumes T = T_lim | timeout -> LOCKED + model restart at T_lim; driver restart same boot -> warm start (volatile registry marker) |
| bad sense data / overtemperature | daemon panics -> lock | FAULT latched: PWR_CTRL shutdown + SDZ request, until device restart |
| suspend | daemon reopens PCM | D0Exit: amps shut down; no cooling credit across sleep |

**Placement decision: limiter inside the kernel driver, not an APO.**
Microsoft's audio processing objects run in the audio engine graph as SFX/MFX/EFX
effects on shared-mode streams; RAW signal-processing mode and exclusive-mode
(and offloaded) streams are not guaranteed to pass through them, and an APO can
be disabled per endpoint ("enhancements off") or fail to load. A protection
that an application can route around is not fail-closed. The limiter therefore
acts on the amplifier's own digital-volume register, written by the driver that
owns the amplifiers, after every stream path. An APO may still be added later
for EQ/loudness (asahi-audio equivalent) - quality only.
(Citations to the Microsoft APO architecture / audio signal processing modes
pages are to be refreshed when web access is available; the fetched pages this
session confirmed only the offload APO keys - marked as a doc check, not a
hardware unknown.)

**Signal-path rule for any speaker run sheet:** a speaker checkpoint may exist
only when (a) the speaker circuit's render path cannot start unless the
protection context is PROTECTED, (b) the amp volume register is written only
through `SpAmpDvcReg`, (c) the sense capture runs whenever the speaker render
runs, and (d) m1n1 M0/A1 hold SDZ low until the driver's speaker module
deliberately raises it. Today (a)-(c) are designed and partly host-tested, not
built: no speaker sheet exists.

Implementation status: `speaker_protection.[ch]` implemented and tested
offline; **not compiled into the driver** (test gate
`test_project_compiles_every_driver_source_and_no_speaker_module`).

---

## 5. Architecture choice

**ACX (Audio Class eXtensions, KMDF) over PortCls/WaveRT.** ACX 1.1 is
Microsoft's recommended model for new audio drivers (ACX version overview),
it is KMDF-based (same model as AppleInput/AppleAns, WDF power/PnP, no WDM
miniport plumbing), it gives the RT packet stream with driver-supplied MDLs
(required for the DART broker) and models jacks as pin objects. It supports
multi-circuit endpoints (composite templates), which later lets the speaker
circuit and a separate AOP mic driver compose endpoints. PortCls would require
WaveRT miniports and the legacy topology/wave filter pair and gives no benefit
here. Not confirmed offline: ACX availability on the pinned Windows 11 ARM64
build (expected: ACX ships with Windows 11; check `Acx01000.sys` presence on
the guest at checkpoint B0), exact struct field names (`VERIFY(acx)` markers).

APOs: optional quality-only effects (EQ like asahi-audio, mic gain/beamforming)
in stage 4. Never used for protection.

---

## 6. Staged plan, falsifiable checkpoints, recovery

Order: headphones → microphones → speakers. Each checkpoint changes one
variable. Recovery for every stage: known-good m1n1 (without audio routes/
broker) + known-good Mu; on Windows `pnputil /disable-device "ACPI\APPL0006\0"`
and `pnputil /delete-driver <oem>.inf /uninstall`; nothing in stages 1–2 can
energize the speakers (SDZ low, no code path).

| ID | Stage | Single variable | Pass | Fail → recovery |
|---|---|---|---|---|
| A0 | prerequisite | read-only live ADT dump of `/arm-io/{mca-switch,admac-sio,nco,i2c1,i2c3,dart-sio,gpio,nub-gpio,aop*,audio*}` + PMGR state + `/arm-io` clock-frequencies via proxy | all bases/sizes/IRQs equal `config/j313-audio.json`; nco ref = 900 MHz | fix contract, no hardware writes |
| M0 | m1n1 | M3 only (SDZ low at launch) on the current GPU profile | GPIO 181 register reads data=0/output; guest unaffected (GPU perf gate unchanged) | previous m1n1 |
| A1 | m1n1 | M1+M2+M4 (power, muxes, codec reset) | proxy read: NCO/MCA regs readable, mux values 5+min(i,4), codec I2C DEVID 0x42A83 | previous m1n1 |
| H0 | Mu | add `AUDI` (APPL0006) only, driver not installed | Device Manager shows `ACPI\APPL0006` with Code 28; no other device changes | previous Mu |
| H1 | Windows | install AppleAudio (broker still closed) | device starts, codec probe OK, "Headphones" endpoint visible; starting a stream fails cleanly (`STATUS_NOT_SUPPORTED`), no bugcheck | disable devnode, delete driver |
| H2 | m1n1 | M5 broker + M6 routes | 10 s 1 kHz −20 dBFS tone audible on headphones only; ADMAC IRQ count ≈ 100/s; no DART faults (IRQ 635 quiet) | previous m1n1; devnode disable |
| H3 | Windows | 60 min playback + sleep/resume ×10 | no underrun/IRQ storm; resume plays | as H1 |
| H4 | Windows | jack detection (stage 1b, `AA_JACK_DETECT_VERIFIED`) | plug/unplug toggles endpoint within 1 s | rebuild without define |
| C1–C3 | mics | headset mic (CS42L83 ADC), then AOP bring-up (D5), then AOP capture | levels sane, no AOP crash | disable capture circuit |
| S0 | speakers | m1n1 SDZ-low-on-reset (bugcheck, PSCI, watchdog) | after forced bugcheck in a test guest, SDZ reads 0 | previous m1n1 |
| S1 | speakers | speaker module linked, amps powered, **volume locked** (no unlock path compiled) | amp registers read back cap 10 / 0xC8; LAT_INT clean | remove package |
| S2 | speakers | sense capture only, amps muted | 4-ch sense stream valid, channel map L I/V, R I/V matches slots | as S1 |
| S3 | speakers | unlock with model, user volume ≤ −30 dB, 60 s | model gain trace sane, coil estimate < 100 °C | as S1 |
| S4 | speakers | fault injection: stop sense during playback | lock ≤ 250 ms, volume register 0xC8 | as S1 |

The hardware BEFORE texts for M0, A0, A1, H0, H1, H2 are in
`docs/drivers/audio/BEFORE_TEXTS.md` (to be copied into
`investigation/EXPERIMENTS.md` with real hashes/UTC only when a run is
actually preregistered).

---

## 7. Build and install recipe (not executed offline)

1. **Offline gates (Mac):**
   `python3 tools/generate_audio_contract.py --check` and
   `cd tests && python3 run_against_baseline.py test_apple_audio_core test_audio_contract test_apple_audio_windows_package`.
2. **B1 build + package (builder):** extract the source tree (with the repo
   `Directory.Build.props`) on the builder and run
   `powershell -ExecutionPolicy Bypass -File drivers\audio\windows\scripts\package-driver.ps1 -Packages "C:\Users\pauls\APPLE AGX\active\packages" -Out <dir>`.
   Toolchain: pinned NuGet WDK/SDK 10.0.28000.2526, MSBuild 18 (VS 18; the
   WDK tasks are *.18.0.dll), ACX 1.1 (`ACX_VERSION_MAJOR/MINOR`, KMDF 1.33,
   `acxstub.lib`). First clean build: 2026-11-17, /W4 /WX, 0 warnings.
3. **Package:** done by the same script: `Inf2Cat /os:10_NI_ARM64`, `.sys`
   and `.cat` signed with the bench test signer 35F48BAE… (trusted by the
   guest); record the printed SHA-256 lines in the BEFORE text.
4. **Mu:** copy `drivers/audio/acpi/J313AppleAudio.asl.inc` to
   `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/`, add
   `Include ("J313AppleAudio.asl.inc")` once in `DSDT.asl` inside `\_SB`,
   build Mu with the standard profile (commit in the mu repository, never
   stage the gitlink here).
5. **m1n1:** M1–M6 as separate commits in `m1n1_windows` using
   `drivers/audio/m1n1/hv_apple_audio_<machine>.generated.h`.
6. **Install (guest, elevated SSH):**
   `pnputil /add-driver AppleAudio.inf /install`; verify
   `Get-PnpDevice -InstanceId 'ACPI\APPL0006\0'`.

---

## 8. Open decisions and unknowns register
9. Portability (M2, M3, M4, M5)

| ID | Decision | Recommendation |
|---|---|---|
| D1 | Audio HID | APPL0006 (claimed in the shared registry) |
| D2 | GPIO ownership for jack IRQ / SDZ | stage 1–2 avoid GPIO in Windows; later a GpioClx Apple GPIO controller driver shared with input (cross-session) |
| D3 | DMA translation owner | resolved 2026-11-17: driver owns DART stream 2 (section 3.4), no new HVC |
| D4 | I2C model | AppleAudio owns I2C1/I2C3 directly (only audio parts on them); SpbCx controller only if another device appears there |
| D5 | AOP ownership (mics) | Windows AOP client vs m1n1 proxy service — needs separate design |
| D6 | Exposing 44.1 kHz | yes (PLL row exists); confirm audibly at H2 |
| D7 | Licence review of J313 speaker parameters copied from GPL `j313.conf` | owner decision before stage 3 |
| D8 | Who raises the shared speaker SDZ line (AP GPIO 181) in stage 3 | m1n1 owns it today (held low). Options: (a) m1n1 raises it only on a driver request through the audio contract and drops it on any guest reset (keeps the hardware guard); (b) Windows owns one GPIO pin through a GpioClx controller (D2). Recommendation (a). |

Unknowns: U1 live ADT; U2 MCA muxes on HV path; U3 power at guest entry; U4 HV
route/EOI for 626/630; U5 SIO DART state; U6 codec reset state; U8 ADMAC SRAM
sizes; U9–U11 AOP; U12 SDZ/amp boot state; U13 sense slot mapping;
U-J1/U-J2 jack/headset detection sequences.

---

## 9. Portability (M2, M3, M4, M5)

Rule: driver logic contains no machine or SoC constants and no machine/SoC
names. Enforced by `tests/test_audio_contract.py::test_common_code_has_no_machine_or_soc_names`
and `tests/test_apple_audio_windows_package.py::test_driver_has_no_machine_or_soc_constants`
(no `jNNN`/`t8NNN`/`t60NN` names and no physical-address literals in
`drivers/audio/common` (except the generated table) and `drivers/audio/windows`).

### 9.1 Where machine-specific data lives

| Data | Location | Consumer |
|---|---|---|
| MMIO bases/sizes, AIC numbers, guest vINTIDs | `config/<machine>-audio.json` → generated ACPI `_CRS`, m1n1 header, `struct aa_machine.mmio` | m1n1 passthrough/routes, Windows resource validation |
| SoC block facts: NCO reference, I2C reference, MCA cluster count, cluster→NCO wiring, ADMAC channel count and AP interrupt output | `soc` object in the JSON → `struct aa_soc_desc` (shared by machines on the same SoC) | link builder, I2C init, ADMAC |
| MCA routing: headphone FE cluster/port, speaker FE cluster/ports, sense FE, BCLK ratios, slot widths, ADMAC channel numbers | `headphone` / `speakers` in the JSON → `struct aa_link_desc` | `AaMachineHeadphoneLink()` (the only producer of `aa_link_config`) |
| Codec part, bus address, tip-sense polarity | `headphone.codec`, `codec_i2c_addr`, `codec_ts_inv` (DT `cirrus,ts-inv`) → `struct aa_codec_desc` + backend `aa_hp_codec_ops` (init, clocks, jack init/decode, capture) | `headphone.c`, `hw_exec.c` |
| Headset bias settling and auto-detect bound | `headphone.hsbias_ramp_ms`, `hsdet_timeout_ms` + mandatory `hsbias_timing_source` note (J313 values are NOT FROM SOURCE conservative bounds, U-J2a) → `aa_codec_desc` | `headphone.c` headset detection |
| RT packet slots (render 0..1, capture 2..3, each window/4) | derived from `dma.window_bytes` by `AaRtSlotBytes`/`AaRtIovaOffset` (no per-machine code) | `dart.c`, `circuit.c` |
| DART generation, stream, IOVA window, identity-RAM and alias ranges | `soc.dart_type`, `dma.*` → `aa_soc_desc.dart_type`, `aa_dma_desc` | `dart.c`, m1n1 A1 |
| Amp TDM slots, sense slots, gain cap | `speakers.amps[]`, `amp_gain_cap_step` → `tas2770_link_cfg` (built by the speaker module) | speaker supervisor |
| Amplifier part, count, gain cap, SDZ/IRQ pins, sense slots | `speakers.*` → `struct aa_amp_desc` + backend `aa_amp_ops` | speaker module (stage 3), m1n1 SDZ guard |
| Speaker protection parameters (thermal model, scales, channels, lock timeout) | `speakers.protection` → `struct sp_model_params`; `min_gain` computed by the generator from the parameters | `speaker_protection.c` |
| Codec register maps, PLL tables, amp register maps | part backends in `apple_audio_codecs.c` (per part, not per machine) | ops tables in `apple_audio_machine.c` |
| Firmware-version-dependent layouts (AOP EPIC structures for mics, stage 2) | one versioned module keyed by the AOP firmware version reported at handshake | mic driver (stage 2) |
| m1n1 platform init (power-domain names, mux rule, SDZ, codec reset) | `m1n1_platform_init` in the JSON, generated m1n1 header | m1n1 M1–M6 |

The driver selects the machine at `PrepareHardware` from ACPI `AMID`; an
unknown id, a missing codec backend or any `_CRS` deviation fails the device.

### 9.2 What a port changes

| Target | Expected differences (from the Asahi DTs, to be confirmed by live ADT) | Work |
|---|---|---|
| Another M1 (t8103) machine, e.g. J293/J274/J456 | same SoC table; different routing (single speaker on J274, SSM3515 amps on J456), different protection parameters, some without speaker sense | new `config/<machine>-audio.json`; SSM3515 needs a new amp backend; machines without sense keep speakers locked (macaudio does the same) |
| M2 (t8112), e.g. J413/J493 | different MMIO bases and AIC numbers; CS42L84 jack codec; SN012776 amps with sense; different NCO/cluster counts possible | JSON + `soc` object; CS42L84 codec backend; SN012776 amp backend (gain cap/lock floor per Asahi macaudio); new protection parameters |
| M1 Pro/Max (t600x), M3 (t8122/t603x), M4/M5 | multi-die addressing, more clusters, ADMAC quirk (Asahi `T603X_UNK_28_VAL` write on t603x), possibly different DART and AOP firmware | `soc` table fields; an ADMAC quirk flag in the SoC table (not a code branch on SoC name); AOP versioned module |

No driver source changes are expected for a port that reuses known parts;
a new part adds one backend (plans + ops table) with its own host tests.

### 9.3 What is still SoC-shaped in code (to watch)

- The plan builders encode MCA/ADMAC/NCO/I2C **register layouts** that are
  the same on all Apple SoCs supported by Asahi today; a SoC that changes a
  layout gets a versioned backend selected from the SoC table, not a
  condition on the SoC name.
- The protection model is part-independent; the amp backend provides the
  register mapping (`dvc_reg_for_cdb`, lock floor, gain-cap clamp).
