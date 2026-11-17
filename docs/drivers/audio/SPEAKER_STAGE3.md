# Audio speaker stage 3: protection model, executor, gated glue (design, 2026-11-17)

**Status:** offline only. Nothing staged, nothing packaged. A cross-review comes before any hardware
step.
**Commits:**
- 7f401c967 model;
- 6dbebfae0 executor;
- 4a9e17dfa gated glue;
- 8f1629a97 attribution.

## 1. Sources inspected

- **This repository:**
  - `speaker_protection.[ch]`: integer thermal model, as of stage 2;
  - `speaker_supervisor.[ch]`: stage 2 decision logic, replaced here;
  - `apple_audio_stream_fsm.[ch]`, `apple_audio_dev_model.[ch]`: the event/action model pattern
    reused here;
  - `apple_audio_codecs.c`: TAS2770 plans;
  - `config/j313-audio.json`;
  - `DESIGN.md` sections 2.4 and 4.
- **Asahi Linux (behaviour only):**
  - `sound/soc/apple/macaudio.c`: codec TDM slot assignment, volume lock;
  - `sound/soc/codecs/tas2770.c`: TDM, sense slots, reset;
  - speakersafetyd `conf/apple/j313.conf` (parameters, D7) and its model description.
- **m1n1 (integration v2, acd87ec0):**
  - `hv_exc.c` `hv_handle_smc`: every guest SMC goes to PSCI; no SiP IDs are in use;
  - `hv_map_hook` users (`hv_agx_power_mmio.c` power broker, `hv_ans_platform.c` broker page):
    the emulated guest page pattern;
  - `hv_apple_audio.c`: SDZ guard, A1 plan.
- **Microsoft:** KMDF passive-level timers (`WdfExecutionLevelPassive`), `WdfDeviceOpenRegistryKey`
  (`PLUGPLAY_REGKEY_DEVICE`), INF `DDInstall.HW` AddReg flags (`0x00010001` = DWORD, overwritten on
  install).

## 2. Contract

Safety invariant (architect): **SDZ low, or the amp digital-volume register at the lock floor, unless
fresh sense data and a valid model exist.**

| Layer | Owns |
|---|---|
| m1n1 | The SDZ line. Held low from M0 on; low at every PSCI reset/off (hook under RST-1's 3 s arm). Proposed: released only to the driver's lease request (section 4). |
| Speaker model `apple_audio_spk_model.c` | Every speaker decision: stream FSM, sense on/off, SDZ request/drop, amp floor/open/active/shutdown, teardown order, fault latch. |
| Executor `speaker_supervisor.c` | Plans only for the model's amp actions. `SpAmpDvcReg` is the only volume source; the floor is `SpAmpDvcReg` at the lock level. Amp bring-up after an SDZ grant, with no volume write. Sense blocks and ticks become model events. |
| Protection `speaker_protection.c` | The thermal model and LOCKED / PROTECTED / FAULT. The executor mirrors it into the model. |
| Glue `windows/src/speaker.c` | Events under LinkLock; actions executed one at a time; the 50 ms protection timer; the INF switch. |

**Bring-up order (model):** FSM_PREPARE (link and clocks), SENSE_START, SDZ_RELEASE (+ amp reset and
config), AMP_DVC floor, FSM_START (data), AMP_ACTIVE at the floor, then on the first fresh block,
AMP_DVC open.

**Fresh:** protection PROTECTED, and the block's capture began after AMP_ACTIVE. In sequence terms,
the block's sequence > the ACTIVE sequence + 1, because the block completing next may hold earlier
samples.

**Teardown order:**
- SDZ low first on any fault (one m1n1 request, no I2C needed);
- otherwise floor, then shutdown, then SDZ low, then sense stop, then data stop, then link down.
The link goes down only with the amps unpowered.

**Lock latency:** at most lock_timeout (250 ms, from the Asahi kernel) plus one timer period (50 ms).

**Verification:**
- `apple_audio_spk_model_test.c`: BFS over all reachable states (109 states, 22896 transitions,
  every action-failure pattern). The invariant holds in every settled state, and a breaking event is
  repaired by the very next action. Disabled means no action, ever.
- `apple_audio_spk_loop_test.c`: closed loop with a TAS2770/SDZ register simulator over 600k random
  steps. Sense delivery is delayed, a periodic timer runs, and I2C, m1n1 and sense faults are
  injected. The invariant is checked on the simulated registers.
- 9 safety mutants, each killed by at least one suite.

## 3. Build flag and INF switch

| Gate | Default | Effect |
|---|---|---|
| vcxproj `AaSpeakerProtection` | false | When false, the speaker sources are not compiled and `AA_SPEAKER_PROTECTION` is not defined. The default binary has no speaker code. |
| INF `HKR,,SpeakerProtection,0x00010001,0` (device hardware key) | 0 at every install | Read once at PrepareHardware. Only the value 1 enables the model; disabled refuses every speaker event and returns no action. |

The package test enforces "present but unreachable":
- speaker code exists only in `speaker.c` and in `#ifdef AA_SPEAKER_PROTECTION` blocks;
- the INF has exactly that one speaker line;
- the glue's single `SsPrepare` takes `on == 1u`.

**Builder:** both configurations build clean at /W4 /WX: default sys b222f7de, flag sys 31db4805.
Neither is packaged.

## 4. SDZ release request (P2, proposal, not implemented)

**Channel:** a 4 KiB page that m1n1 emulates (`hv_map_hook`), listed in the AUDI `_CRS` next to the
audio MMIO. This is the same pattern as the AGX power broker and the ANS broker pages. The driver uses
only `MmMapIoSpaceEx` and register writes, which are documented Windows interfaces; a guest SMC has
no documented interface from a KMDF driver.

| Offset | Register | Meaning |
|---|---|---|
| 0x00 | ID (RO) | 'SDZG' + version |
| 0x04 | CTRL (WO) | 1 = request/renew the release with LEASE_MS; 0 = drop now |
| 0x08 | LEASE_MS (RW) | 100..1000; the driver renews at half the lease from its protection timer |
| 0x0c | STATUS (RO) | GRANTED / DENIED(reason) / REVOKED(reason) / LOW, plus a revoke counter |

**Who may raise SDZ:** only a guest write of CTRL = 1, and only if all of these hold:
- the m1n1 build has the new flag `APPLE_AUDIO_SDZ_RELEASE` (default off, separate from PLATFORM);
- the A1 plan finished with failed_mask = 0 and refused = 0;
- the SDZ guard is armed (pin proven from the ADT);
- no PSCI reset/off is in progress.
Otherwise the result is DENIED, and SDZ stays low.

**What drops SDZ (any one):**
- the guest writes CTRL = 0;
- the lease expires: m1n1's HV tick checks the deadline. This covers a hung guest whose ADMAC ring
  would otherwise keep looping a buffer into active amps;
- the PSCI reset/off hook (exists today);
- any later A1 failure.
A drop that the driver did not ask for shows as REVOKED. The glue turns that into the model's
`SDZ_LOST`, and the model does not re-request within the same prepare.

**Model side:** done. `SDZ_RELEASE` may be refused; `SDZ_LOST` is an event; the exhaustive and the
loop tests cover both. Until the page exists, `SdzRequest` returns `STATUS_NOT_SUPPORTED`, so the
release is refused and the amps stay unpowered.

## 5. Platform prerequisites (none exist today)

| # | What | Owner | Blocks |
|---|---|---|---|
| P1 | Left amp on **I2C1** (0x2_3501_4000, power domain ps_i2c1): needs the AUDI `_CRS` range and an A1 plan entry (power + map). The right amp shares I2C3 with the codec (address 0x34). | Mu + m1n1 A1 | S1 onward |
| P2 | Audio guard page (section 4) and the m1n1 flag `APPLE_AUDIO_SDZ_RELEASE` | m1n1 + Mu | S1 onward |
| P3 | Speaker ACX render circuit ("Speakers": MCA cluster 1 TX on ports 0+1, its ADMAC TX channel) and the V/I sense capture (cluster 2 RX, 4 x 16-bit channels at 48 kHz, ADMAC RX channel, blocks carrying a capture sequence number) | AppleAudio | S2 onward |
| P3 detail | Sense FE from Asahi `mca.c` + `macaudio.c`: cluster 2, capture only, clock consumer (`SND_SOC_DAIFMT_CBP_CFP`, GATED, IB_IF). FE prepare: `SYNCGEN_MCLK_SEL = port + 7`, then SYNCGEN enable. RX SERDES: 16 slots x 16 bit, rx mask 0xffff cropped to 4 channels; channels 0..3 = L I, L V, R I, R V (j313.conf `channels = 4`, is/vs 0/1, 2/3). Sense data flows only while the speaker FE clocks run. **Still open (U13):** which BE port(s) carry the amps' sense output (ports 0+1), and the DMA adapter packing for 16-bit samples. A full read of the consumer BE prepare in `mca.c` comes first; S2 measures. Also: lifting the stage-1 forbidden-speaker-port guard in the TX plans (`AaTxAllowed`) must be the model's decision and gets its own review. | AppleAudio | S2 onward |
| P4 | Cold-boot marker (volatile registry key). Until it exists, every start is warm: coil at its limit, the conservative case. | AppleAudio | none (it only restricts) |

## 6. Differences from Asahi

- Asahi splits the work between the kernel (volume lock) and speakersafetyd (model). Here both run
  in the driver, so there is no user-space dependency, and the sense path cannot be hijacked from
  user space.
- Asahi's lock timeout is the only time bound. Here the timeout adds the driver's timer period
  (50 ms).
- Asahi relies on the kernel staying alive. Here the m1n1 lease bounds a hung guest.
- The volume opens only on a block captured after ACTIVE. Asahi has no capture-sequence rule.

## 7. PORTABILITY

- **Machine data:** every per-machine value (amps, I2C buses, TDM slots, sense channels, protection
  parameters, gain caps, SDZ pin) is in `config/<machine>-audio.json` and the generated table.
- **Machine-independent code:** the model, the executor and the protection code contain no machine
  names, and the contract test enforces that.
- **New machines:** M2 and later machines with TAS2764/TAS2770-family amps need:
  - a JSON entry;
  - an `aa_amp_ops` backend if the part differs;
  - their own speakersafetyd-equivalent parameters, with attribution.
- **SDZ page:** its layout is versioned through the ID register.
