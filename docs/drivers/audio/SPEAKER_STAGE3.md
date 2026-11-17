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

**Lock latency:** at most lock_timeout (200 ms) plus one timer period (50 ms), so no later than the Asahi kernel's 250 ms. This is the architect's decision of 2026-11-17: never looser than the reference. A package test pins the sum at 250 ms or less.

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

## 4. SDZ release request (P2, proposal; not decided until the cross-review)

### 4.1 Architect's requirements (2026-11-17)

- R1: only an explicit, time-limited lease from our driver can raise SDZ.
- R2: m1n1 drops SDZ, without the guest's cooperation, on:
  - lease expiry;
  - guest reset;
  - bugcheck;
  - D-state change.
- R3: no guest write to the raw GPIO can raise SDZ.

### 4.2 Channel

- **The page:** a 4 KiB page that m1n1 emulates (`hv_map_hook`), listed in the AUDI `_CRS`. This is
  the pattern of the AGX power broker and the ANS broker pages.
- **Driver side:** only `MmMapIoSpaceEx` and register writes, which are documented Windows
  interfaces. A guest SMC has no documented interface from a KMDF driver.
- **New m1n1 flag:** `APPLE_AUDIO_SDZ_RELEASE`, default off and separate from PLATFORM. Without it the
  page answers DENIED.

| Offset | Register | Meaning |
|---|---|---|
| 0x00 | ID (RO) | 'SDZG' + layout version |
| 0x04 | CTRL (WO) | 1 = request/renew with LEASE_MS; 0 = drop now |
| 0x08 | LEASE_MS (RW) | 20..100; the driver renews every protection timer tick (50 ms) while the model is not FAULT |
| 0x0c | STATUS (RO) | GRANTED / DENIED(reason) / REVOKED(reason) / LOW; revoke counter; last revoke reason |

### 4.3 Who may raise SDZ, and when (R1)

A write of CTRL = 1 raises SDZ only if all of these hold. Otherwise the answer is DENIED and SDZ stays
low.
- The flag is set.
- The A1 plan ran with failed_mask = 0 and refused = 0.
- The guard is armed: the pin is proven from the ADT.
- The speaker hardware conditions in 4.4 hold now.
- No PSCI reset/off is in progress.

**Lease:** at most 100 ms, checked every m1n1 HV tick. The runtime tick is 5 kHz
(`hv_tick_policy.c`), so expiry is acted on within 0.2 ms.

**Honest limit on "our driver":** m1n1 cannot tell which guest kernel code writes the page. Any EL1
code can map a physical address. EL0 cannot. The page narrows the trust to "guest kernel", the same
as every other broker page. m1n1 cannot enforce more than that without guest cooperation.

### 4.4 What drops SDZ without the guest (R2)

| Trigger | How m1n1 sees it, without guest cooperation | Latency |
|---|---|---|
| Lease expiry | HV tick compares the deadline | ≤ lease (100 ms) + 0.2 ms |
| Guest reset / power-off | PSCI SYSTEM_RESET / SYSTEM_OFF hook (exists; under RST-1's 3 s arm) | at the call |
| Bugcheck | A bugcheck that resets goes through the PSCI hook. One that hangs (dump writing, a stuck CPU) stops renewing, so lease expiry. | ≤ the lease |
| D-state change | m1n1 cannot see Windows D-states. It can see their hardware consequence: with SDZ high, every HV tick reads the speaker cluster's TX SERDES status (one MMIO read per tick; m1n1 owns the MCA power, so the guest cannot cut it) and drops SDZ the moment the speaker TX SERDES is not enabled. A D3 exit always stops the speaker link (model teardown). A guest that enters D3 without stopping it stops renewing, so lease expiry. | ≤ 0.2 ms (SERDES) or ≤ the lease |
| Guest hang (no reset) | No renew, so lease expiry. A looping ADMAC ring keeps playing only until then. | ≤ the lease |
| A1 failure after grant | m1n1 sets refused / failed bits | at once |

### 4.5 Raw GPIO (R3) and what closing it costs

**Today:** on the bench the guest has raw access to the whole AP GPIO block. ASSUMPTIONS A1d covers
this. A guest write of pin 181's word can raise SDZ right now. Nothing installed writes it, but
nothing prevents it either.

**The fix exists, unlinked:** m1n1 already has a filtered guest view of that block,
`hv_apgpio_filter.[ch]` (commit 9275073e, "host-tested, not linked"). It is deny-by-default:
- reads as zero and writes ignored, both counted;
- only AppleInput's spi_en pin 195 config word is allowed, and only mode/data changes.

**Closing the gap** = link the filter: `hv_map_hook` over the AP GPIO block (1 MiB on J313) with pin
181 not on the allowlist. SDZ is then reachable only through the guard page.

**Cost:**
1. **Trap cost:** every guest AP GPIO access traps (a few µs each). The known user, AppleInput,
   touches pin 195 only at power transitions, so this is negligible.
2. **Breakage risk (the real cost):** any guest user of the block that is not on the allowlist breaks
   silently, because reads return 0. Before linking, inventory every guest driver and the Mu runtime:
   - **known:** AppleInput (pin 195);
   - **to check:** keyboard backlight, Wi-Fi / BT power and reset lines, camera, USB-PD, Mu
     runtime services.
   Then run one hardware boot with the filter's refusal counters printed (every refused offset
   logged) under the normal device set. That boot is its own sheet, before any S sheet.
3. **The port-controller interrupt pin** (106 on J313) already belongs to EL2 in the filter's
   design; linking it confirms that.
4. **Ownership:** the filter is the m1n1 line's work (USB-D1/D11 owner). This proposal only asks for
   pin 181 to stay off the allowlist and the guard page to be the one writer.

## 5. Platform prerequisites (none exist today)

| # | What | Owner | Blocks |
|---|---|---|---|
| P1 | Left amp on **I2C1** (0x2_3501_4000, power domain ps_i2c1): needs the AUDI `_CRS` range and an A1 plan entry (power + map). The right amp shares I2C3 with the codec (address 0x34). | Mu + m1n1 A1 | S1 onward |
| P2 | Audio guard page (section 4) and the m1n1 flag `APPLE_AUDIO_SDZ_RELEASE` | m1n1 + Mu | S1 onward |
| P3 | Speaker ACX render circuit ("Speakers": MCA cluster 1 TX on ports 0+1, its ADMAC TX channel) and the V/I sense capture (cluster 2 RX, 4 x 16-bit channels at 48 kHz, ADMAC RX channel, blocks carrying a capture sequence number) | AppleAudio | S2 onward |
| P3 detail | Sense FE from Asahi `mca.c` + `macaudio.c`: cluster 2, capture only, clock consumer (`SND_SOC_DAIFMT_CBP_CFP`, GATED, IB_IF). FE prepare: `SYNCGEN_MCLK_SEL = port + 7`, then SYNCGEN enable. RX SERDES: 16 slots x 16 bit, rx mask 0xffff cropped to 4 channels; channels 0..3 = L I, L V, R I, R V (j313.conf `channels = 4`, is/vs 0/1, 2/3). Sense data flows only while the speaker FE clocks run. **Still open (U13):** which BE port(s) carry the amps' sense output (ports 0+1), and the DMA adapter packing for 16-bit samples. A full read of the consumer BE prepare in `mca.c` comes first; S2 measures. Also: lifting the stage-1 forbidden-speaker-port guard in the TX plans (`AaTxAllowed`) must be the model's decision and gets its own review. | AppleAudio | S2 onward |
| P4 | Cold-boot marker (volatile registry key). Until it exists, every start is warm: coil at its limit, the conservative case. | AppleAudio | none (it only restricts) |

## 5a. P1 proposal: I2C1 for the left amplifier (later step, after headphones pass)

- **Timing:** its own step, with its own Mu candidate and m1n1 commit. No build before H2 passes.
- **What the A1 plan adds** (same rules as today's I2C3 entry):

| Action | Source of every value (read from the live ADT at run time, refused on mismatch) | Depends on |
|---|---|---|
| power i2c1 | `/arm-io/i2c1` `clock-gates`, resolved to its PMGR device: one `pmgr_adt_power_enable`, the same call as for i2c3 | - |
| map I2C1 | `/arm-io/i2c1` `reg[0]` (DT base 0x2_3501_4000; the size comes from the ADT, A0 rev 6 records it; contract-generated and compared like the other six ranges) | power i2c1 |
| (no IRQ route) | AppleAudio polls I2C (IMASK 0) and connects no I2C interrupt, so the AIC line (628 in the DT) stays unrouted and is not in `_CRS` | - |

- **Plan index and failure:** two new plan indices with their own failed/skipped bits, and a new
  refusal code if the `/arm-io/i2c1` facts differ from the contract. A refusal keeps the SDZ hold
  and skips every I2C1 action, as the current platform check does.
- **Watchdog budget:** +1 power and +1 map action, still far under the 1.9 s budget inside the 10 s
  window. The window, its arm/disarm lines and the "nothing after the disarm" contract test stay as
  in A1.
- **A0 first (rev 6):**
  - record `/arm-io/i2c1` reg, clock-gates, interrupts, and every child node with its address;
  - the step requires the left amp at 0x31 to be the only child the guest is meant to drive;
  - any other child, or any m1n1 user of i2c1, stops the step for review.
  - The USB-PD controllers that m1n1 drives sit on another bus; A0 confirms this.
- **Mu:** AUDI `_CRS` gains the I2C1 range. The generated ASL and the driver's `_CRS` contract
  check (`mmio[]`) grow by one role (`AA_MMIO_AMP_I2C`). With a default package the driver maps it
  but never touches it: no speaker code.
- **Smallest checkpoint:** an A1' boot with this plan and no package:
  - the line shows power i2c1 and map I2C1 with failed_mask 0;
  - H1/H2 still pass.
  Recovery: the A1 macho of tonight.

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
