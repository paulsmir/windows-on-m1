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
- **Asahi `mca.c` and `macaudio.c` for P3** (section 5b): consumer FE prepare, SERDES configuration,
  BE startup/prepare, the Speaker Sense link.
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

Rework after the cross-review (2026-11-17; review-audio-speaker-stage3.md findings 1-8):
- **Held register:** the register the amps hold is state. While the volume is open it must always
  equal `SpAmpDvcReg` now, so graded limiting reaches the amps; it is not just a 135 °C cut (finding 1).
- **Time:** time is in the search. TIME (one timer period passes, no driver action) moves the
  evidence age and m1n1's lease, so late, skipped or blocked ticks and stalled sense are covered
  (findings 3, 5).
- **Lease:** the m1n1 lease is state. Before the volume opens, the lease is shortened to the remaining
  freshness, and every renewal is the model's `SDZ_RENEW` action. Even with no driver running at all,
  SDZ drops no later than the evidence expires.
- **Failed drop:** a failed `SDZ_LOW` keeps SDZ high and latches FAULT. The model then writes the I2C
  floor and shutdown, retries the drop at the next event and takes the link down. Only when both
  paths fail is the lease the bound, and those states are counted (finding 4).

| Layer | Owns |
|---|---|
| m1n1 | The SDZ line. Held low from M0 on; low at every PSCI reset/off (hook under RST-1's 3 s arm). Proposed: released only to the driver's lease request (section 4). |
| Speaker model `apple_audio_spk_model.c` | Every speaker decision: stream FSM, sense on/off, SDZ request/drop, amp floor/open/active/shutdown, teardown order, fault latch. |
| Executor `speaker_supervisor.c` | Plans only for the model's amp actions. `SpAmpDvcReg` is the only volume source; the floor is `SpAmpDvcReg` at the lock level. Amp bring-up after an SDZ grant, with no volume write. Sense blocks and ticks become model events. |
| Protection `speaker_protection.c` | The thermal model and LOCKED / PROTECTED / FAULT. The executor mirrors it into the model. |
| Glue `windows/src/speaker.c` | Events under its own SpkLock (no headphone path can delay it); TIME applied before every event; actions executed one at a time; the 50 ms one-shot protection timer; the INF switch. |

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
- `apple_audio_spk_model_test.c`: BFS over all reachable states with time.
  - Size: 3694 states, 1.1 M driver transitions, every action-failure pattern, plus a TIME step from
    every state.
  - The invariant holds in every settled state; a breaking driver event is repaired by the very next
    action; TIME never breaks it.
  - Disabled means no action, ever.
  - Lease-bound (both drops failed) states are counted.
- `apple_audio_spk_loop_test.c`: closed loop with a TAS2770/SDZ/m1n1-lease simulator.
  - 1 M random steps.
  - The timer is late, skipped or blocked for up to 300 ms; sense stalls for up to 500 ms; I2C,
    grant and drop failures are injected.
  - H1 on the simulated hardware: an ACTIVE amp with a non-floor register always has evidence
    captured within the last 250 ms.
  - H6: the held register is at least as attenuating as the current limit.
- Overflow: `Step()` has no int64 overflow (finding 2). An exact-arithmetic sweep covers coil
  51-134 °C, and all four C suites run under UBSan.
- Mutants: 8 regression mutants killed by the model test (1 equivalent) and 6 by the loop alone.

## 3. Build flag and INF switch

| Gate | Default | Effect |
|---|---|---|
| vcxproj `AaSpeakerProtection` | false | When false, the speaker sources are not compiled and `AA_SPEAKER_PROTECTION` is not defined. The default binary has no speaker code. |
| INF `HKR,,SpeakerProtection,0x00010001,0` (device hardware key) | 0 at every install | Read once at PrepareHardware. Only the value 1 enables the model; disabled refuses every speaker event and returns no action. |

The package test enforces "present but unreachable":
- speaker code exists only in `speaker.c` and in `#ifdef AA_SPEAKER_PROTECTION` blocks;
- the INF has exactly that one speaker line;
- the glue's single `SsPrepare` takes `on == 1u`.

**Builder:** both configurations build clean at /W4 /WX (after the rework: default sys 487b7dd2…,
flag sys 8bf882c1…). Neither is packaged.

**Timer:** the protection timer is one-shot and passive-level, re-armed in its callback, like the jack
timer of the shipped 0.1.11.0 (finding 8: no periodic passive timer).

## 4. SDZ release request (P2, proposal; re-reviewed 2026-11-17, N1 settled; not built until ordered)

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
| 0x04 | CTRL (WO) | 0 = DROP now. 1 = RELEASE: a new grant, only from LOW; the amps power up at reset defaults; generation + 1. 2 = RENEW: valid only while GRANTED and before the deadline, sets the new deadline; a RENEW that lands at or after the deadline, or after a revoke, is refused as REVOKED and SDZ stays low. It never re-grants (re-review N1). |
| 0x08 | LEASE_MS (RW) | 1..250 (m1n1 refuses more: finding 6). It is set only by the model's `SDZ_RELEASE` (250 at the floor) and `SDZ_RENEW` actions. While the volume is open the lease is at most the remaining freshness (≤ 200 ms), measured to the model's period boundary. Renewal happens only when the model wants SDZ: never during a lock, a fault or a teardown. |
| 0x0c | STATUS (RO) | GRANTED / DENIED(reason) / REVOKED(reason) / LOW; revoke counter; last revoke reason; grant generation (diagnostic: the driver records it at RELEASE, and a different value at RENEW means an unseen re-grant, reported as a fault) |

**Why RENEW is a separate opcode (re-review N1):** with one opcode for "request" and "renew", a
renewal issued just before the model's period boundary and landing just after m1n1's deadline is a
new request. m1n1 would grant again, the amps would come up at their reset defaults (software
shutdown, 0 dB volume), and the model would still believe its old state. A later AMP_ACTIVE would then
run with the floor unwritten.

The loop test reproduces this. Its legacy page mode (CTRL = 1 for both) gives 44 invariant
violations in one 200k-step run: H2 (ACTIVE with the volume unwritten), H1, H6 and the lease belief.
With the RENEW opcode, all six runs are clean, with 4-16 late renewals each. On the model side, the
only way the model gets SDZ is `SDZ_RELEASE`, which always sets the amps to "freshly reset"
(software shutdown, volume unknown, so the floor comes first). A refused `SDZ_RENEW` makes the model
drop SDZ next.

### 4.3 Who may raise SDZ, and when (R1)

A write of CTRL = 1 raises SDZ only if all of these hold. Otherwise the answer is DENIED and SDZ stays
low.
- The flag is set.
- The A1 plan ran with failed_mask = 0 and refused = 0.
- The guard is armed: the pin is proven from the ADT.
- The speaker hardware conditions in 4.4 hold now.
- No PSCI reset/off is in progress.

**Lease:** at most 250 ms at the floor, and at most the remaining evidence while open (≤ 200 ms).
It is checked every m1n1 HV tick; the runtime tick is 5 kHz (`hv_tick_policy.c`), so expiry is acted
on within 0.2 ms.

**Threat model, stated (finding 6): the guest kernel is trusted.**
- Who can write: m1n1 cannot tell which guest kernel code writes the page. Any EL1 code can map a
  physical address; EL0 cannot. So any kernel-mode component could raise and renew SDZ.
- Why that is acceptable: the amps' I2C is pass-through to the guest as well. A hostile kernel
  component could open the amp volume directly, with or without this page.
- What the lease protects against: a dead, hung or buggy driver, and a guest that stopped
  cooperating (reset, hung bugcheck, D3 without teardown). It does not protect against a malicious
  kernel.
- Closing that would need m1n1 to verify the amp DVC writes itself: trap the amp I2C, check each
  write against its own copy of the protection state. That is a different design (protection in
  EL2), not proposed here.

### 4.4 What drops SDZ without the guest (R2)

| Trigger | How m1n1 sees it, without guest cooperation | Latency |
|---|---|---|
| Lease expiry | HV tick compares the deadline | ≤ the lease (≤ remaining evidence while open; ≤ 250 ms at the floor) + 0.2 ms |
| Guest reset / power-off | PSCI SYSTEM_RESET / SYSTEM_OFF hook (exists; under RST-1's 3 s arm) | at the call |
| Bugcheck | A bugcheck that resets goes through the PSCI hook. One that hangs (dump writing, a stuck CPU) stops renewing, so lease expiry. | ≤ the lease |
| D-state change | m1n1 cannot see Windows D-states. It can see their hardware consequence: with SDZ high, every HV tick reads the speaker cluster's TX SERDES status (one MMIO read per tick; m1n1 owns the MCA power, so the guest cannot cut it) and drops SDZ the moment the speaker TX SERDES is not enabled. A D3 exit always stops the speaker link (model teardown). A guest that enters D3 without stopping it stops renewing, so lease expiry. | ≤ 0.2 ms (SERDES) or ≤ the lease |
| Guest hang (no reset) | No renew, so lease expiry. A looping ADMAC ring keeps playing only until then. | ≤ the lease |
| A1 failure after grant | m1n1 sets refused / failed bits | at once |

### 4.4a Cost of the per-tick check, and how coarse the tick may be (architect question 2026-11-18)

What the check does, only while the page is GRANTED (nothing at all otherwise):
1. read the counter (`CNTPCT`, one system-register read) and compare with the 64-bit deadline: tens of ns;
2. read the speaker cluster's TX SERDES status: one device MMIO read, typically well under 1 us (HYP: not measured
   on J313; m1n1 can time it once with the counter);
3. only on expiry or SERDES-off: the SDZ read-modify-write (two MMIO accesses) and the state change.

Cost at the current rates (EXP logs: "HV: tick rates boot=5000Hz secondary=100Hz", `hv_tick_policy.c`):
- on the 5 kHz boot-CPU tick: 5000 x (~1 us) ~ 5 ms per second ~ 0.5 % of one CPU while a lease is granted (worst
  case, dominated by the MMIO read); 0 when no lease is granted;
- on a 100 Hz cadence: 100 x ~1 us ~ 0.01 %.

How coarse may it be? The bound to keep is S4 "amps locked within 250 ms of the last fresh evidence". While the
volume is open the lease never extends past the evidence window: lease end <= capture time + K, K = 200 ms
(AA_SPK_FRESH_UNITS 4 x 50 ms). m1n1 acts on an expiry at most one check period P later, so
`200 ms + P <= 250 ms`, i.e. **P <= 50 ms**. The same P bounds the SERDES-off drop.
- 5 kHz (P = 0.2 ms): margin 49.8 ms, cost ~0.5 % while granted.
- **100 Hz (P = 10 ms): margin 40 ms, cost ~0.01 %. Recommended**: every 50th boot-CPU tick, or the 100 Hz secondary
  tick, whichever is guaranteed to run while the guest is busy (the boot CPU's tick is the one that always runs).
- 20 Hz (P = 50 ms): meets the bound with zero margin; not recommended.
At the floor (lease up to 250 ms, volume at the lock floor) the speakers are not heating; the bound there is the
lease itself plus P.

### 4.5 Raw GPIO (R3) and what closing it costs

**Inventory (2026-11-18):** `AP_GPIO_INVENTORY.md` lists every pin user from the ADT, ACPI, all guest drivers and m1n1; the only guest user of the AP block is AppleInput's pin 195 config word.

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

### 4.6 P2 implementation list (m1n1 + Mu; sources)

| Piece | Where | Pattern / source |
|---|---|---|
| Guard page (ID / CTRL / LEASE_MS / STATUS, opcodes 0/1/2) | new `hv_apple_audio_guard.c`, `hv_map_hook` on a free IPA page | AGX power broker (`hv_agx_power_mmio.c`), ANS broker (`hv_ans_platform.c`) |
| Grant conditions | the A1 plan result (`failed_mask`, `refused`), `sdz_guard_armed` | `hv_apple_audio.c` |
| Lease deadline + speaker TX SERDES check every HV tick | the HV tick path, only while GRANTED | `hv_tick_policy.c` (5 kHz runtime tick), MCA cluster 1 TX `SERDES_STATUS` |
| Drop paths | guest DROP, lease expiry, SERDES off, PSCI hook (exists), A1 failure | `hv_psci.c` hook, `hv_apple_audio_speaker_guard` |
| Raw AP GPIO closed (R3) | link `hv_apgpio_filter` with pin 181 off the allowlist, after the guest-user inventory and one counter boot | `hv_apgpio_filter.[ch]` (9275073e) |
| Flag | `APPLE_AUDIO_SDZ_RELEASE` (default off, separate from PLATFORM) | Makefile flag pattern of the audio flags |
| Mu | AUDI `_CRS` gains the guard page; the driver's `_CRS` contract gains `AA_MMIO_SDZ_GUARD` | generated ASL (`J313AppleAudio.asl.inc`) |
| Host tests first | page semantics (late RENEW → REVOKED), lease expiry, SERDES-off drop, no GPIO path to pin 181 | the existing m1n1 host-test harness |
| Launch-contract budget (EXP2668) | every `hv_map_hook` (guard page, AP GPIO filter) is one stage-2 operation in the 64-slot launch-contract record; the bench base already uses 61 at checkpoint 2, so P2 needs the integration line's budget (or a contract schema change) first; the replay test in `hv_apple_audio_test.c` covers it | `hv_stage2_state.c`, `hv_launch_j313.c` |

### 4.7 As built (2026-11-18, m1n1 branch audio/p2-sdz-guard d2527e4d tests RED, ee1192b8 GREEN; offline)
- Page at IPA 0x300020000 (4 KiB; the first free 64 KiB slot of the synthetic EL2 window after the AGX broker 0x300000000
  and ANS 0x300010000); one stage-2 hook declared for the launch-contract v2 audio owner budget
  (`HV_APPLE_AUDIO_GUARD_STAGE2_HOOKS`), not fitted into v1. Flag `APPLE_AUDIO_SDZ_RELEASE` (default off, requires
  PLATFORM): without it no object, hook or mapping.
- Registers: 0x00 ID 'SDZG'; 0x04 CTRL (0 DROP, 1 RELEASE, 2 RENEW); 0x08 LEASE_MS 1..250; 0x0c STATUS (state, reason,
  last revoke reason, last result, revoke count, generation); 0x10 VERSION 1; 0x14 GENERATION; 0x18 REVOKES;
  0x1c REFUSALS. States LOW / GRANTED / DENIED / REVOKED; DENIED and REVOKED are left only by DROP.
- Grant only from LOW with: the flag, the A1 plan clean, the SDZ hold armed, a tick cadence meeting P <= 50 ms, no
  PSCI reset/off latched, a valid lease. Expiry checked every HV tick; speaker TX SERDES (MCA cluster 1 TXA) read every
  10 ms while GRANTED. The PSCI hook latches before its SDZ write; a raise re-checks the latch after its write.
- Deviations from 4.1-4.6: (1) version is its own register; (2) the link-off drop arms only after the TX SERDES ran in
  the current grant (SDZ_RELEASE precedes FSM_START and the driver enables the SERDES only at TxRun; until then the lease
  bounds the grant); (3) protocol errors (RELEASE while GRANTED, RENEW without a grant) revoke; (4) no page without the
  flag (4.2 said DENIED: the m1n1 line chose no mapping at all).
- **Open, safety (before B3/S1):** while the host holds the HV in the proxy, HV ticks stop, so lease expiry and the
  SERDES check do not run while a cyclic ADMAC ring keeps playing. Proposal: drop SDZ on entry to the proxy
  (hv_exc_proxy) when GRANTED. Owner: the m1n1 line.
- Also open: the cost of the SERDES read and what a gated MCA cluster returns (all-ones is treated as off) - measured
  at B3; the guard tick runs on the interruptible CPU's tick (>= 25 Hz in every runtime profile to be confirmed).

### 4.7a Pending for the GUARD/RELEASE change (not implemented; goes in with the guard review findings)
- **D-SDZ-2 (architect, 2026-11-18): lease expiry must not depend on the big HV lock.**
  - Found by the m1n1 line: a CPU stuck in a forwarded PCIe BAR access holds the lock unbounded (EXP2579), and hv_tick needs that lock.
  - The tick runs only on the pinned CPU, and PSCI CPU_OFF of that CPU stops it (the m1n1 line adds a quiesce there).
- **Guard side (audio line):** a lock-free poll.
  - No grant: one atomic load.
  - With a grant: compare the clock with the published deadline; if past, the quiesce pin-low path with reason EXPIRY.
  - The deadline is published so that the poll reads it consistently with the grant state without the guard lock.
- **m1n1 side:** the call at the top of hv_exc_entry, before the lock, on every CPU.
- **B2/L5 acceptance figure becomes the largest gap between consecutive polls on any CPU.** The tick-gap figures stay as diagnostics.
- **Fuzz invariant gains:** past the deadline and a poll has run ⇒ SDZ low.

### 4.7b Guard review round (review-audio-p2-guard, 2026-11-18): verdicts and decisions
- **Verdicts on 5cd8afa0.** B2 NO-GO as built (no refuse-only level; the receipt cannot carry the pass line). B3 NO-GO (blockers: findings 1-6, 8, 9). The lock-free layer is sound on ARMv8.
- **Decisions (architect), implemented on audio/p2-sdz-guard in the next round:**
  - **D1.** Quiesce is a level: it sets "inhibited", and only an executed guard tick clears it. While inhibited, RELEASE is denied and RENEW revokes. No reason is terminal; PSCI keeps its latch until re-init.
  - **D2.** A guard tick or poll within 40 ms is a condition for RELEASE and RENEW.
  - **D3 (= D-SDZ-2, section 9 of the review).** One published 64-bit word: 0 = no live grant, else the deadline. It is written only by the lock holder (renew by CAS); a lock-free poll at hv_exc_entry on every CPU claims expiry by CAS and drops SDZ with reason EXPIRY.
  - **D4.** At least two guest CPUs online (an m1n1 counter; quiesce at the CPU_OFF that leaves fewer).
  - **D5.** R3 deny active is a grant fact. While not granted, the tick re-asserts the pin low at 100 Hz and counts violations.
  - **D6.** A refused amp bus denies the grant.
  - **D7 (recorded, not for B3-B5).** Before unattended playback at open volume, a last backstop for "no CPU reaches a poll": for example the SoC watchdog armed while a grant is live. Open questions come first: the pin state at and after a SoC reset, and the watchdog's other users.
- **Ownership.** The audio line owns hv_apple_audio_guard.{c,h}, their tests and the flag lines. The m1n1 line owns the call sites (tick first in hv_tick, quiesce on every tick-stopping path, poll at hv_exc_entry), the online-CPU count and the filter-deny getter.
- **Link rule (finding 13).** "TX SERDES enable" is a guest-owned enable bit, not proof of a running clock. Dropping on link-off catches a stopped stream, not a lying guest.
- **Guest side (section 8).** The driver's page protocol and a guest test tool do not exist yet. They are a B3 precondition with their own review. The supervisor no longer produces a 0 ms lease (9a067e14d, finding 11).

### 4.8 Who may write the amplifiers: trust base and the amp-write gate (architect, 2026-11-18)
- **Trust base (accepted):** the guest driver is trusted, as in Linux.
  - EL2 adds no trap on the I2C controllers.
  - The right amp (0x34 on I2C3, the codec's bus) is reachable by the guest today; P1 adds the left amp (0x31 on I2C1).
  - Both share SDZ (AP GPIO 181), which raw GPIO writes can raise until the R3 filter denies them (chain link L3).
  - The EL2 lease (P2) is a dead-man on top; it does not police amp register writes.
- **Conditions before B4 (S2):**
  1. **One gate function.** Every amplifier register write in AppleAudio goes through one function that clamps the gain/volume fields to the protection model's limit and refuses any register not on an explicit write list (address, register, allowed value or field range), with unit tests on the clamp and on refusal.
  2. **Named review item.** That function and its write list are a named item in the review before the first run in which the driver writes an amplifier (B3 at the earliest, with no data flowing).
- Today no build writes an amp: `AmpRun` returns STATUS_NOT_SUPPORTED, and every `AaI2cWrite` caller uses the codec address 0x48 (review audio-p1-01211 A2).
- **As built (offline, flag build only; named review item "amp-write gate"):**
  - **The one function:** `SsAmpExecute` (speaker_supervisor.c): `SsAmpGate` over `AgPlan` (common/src/speaker_amp_gate.c),
    then the gated copy op by op on the amp bus (MODIFY = read, then write). `AmpRun`, the driver's only amp executor,
    calls it; with no amp bus before P1 every gated plan fails as a transfer failure (STATUS_NOT_SUPPORTED). A refused
    op refuses the whole plan (nothing written) and is counted by kind (not listed / value / unit / not an amp write /
    ACTIVE before a volume write); the counts by kind, clamps and failed transfers are in SdzGuardRcpt (v2).
  - **Write list** (TAS2770 register map, both amps; derived from `Tas2770PlanInit` / `PlanMode` / `PlanDvc`; the host
    test proves each op of those plans matches exactly one row and every row is used).  Portability (review track A
    item 6): the list, the read list, the power modes and the volume range are the TAS2770 backend's table
    (`struct aa_amp_ops` in `apple_audio_codecs.c`, contract in `apple_audio_amp.h`), selected by the machine entry's amp
    kind; the gate and the supervisor name no part.  The amp count is bounded by `AA_MAX_AMPS`, the gain cap is the
    machine table's `amp_gain_cap_step`, and the ceiling is the compile-time S in centi-dB converted by the backend:

    | Reg | Name | Op, mask | Allowed |
    |---|---|---|---|
    | 0x00 | PAGE | WRITE 0xff | 0x00 |
    | 0x7f | BOOK | WRITE 0xff | 0x00 |
    | 0x01 | SW_RST | WRITE 0xff | 0x01 (clears "volume written") |
    | 0x02 | PWR_CTRL | WRITE 0xff (whole byte; default 0x0e) | ACTIVE 0x00 / MUTE 0x01 / SHUTDOWN 0x02 (V/I sense powered, bits 7:2 zero); ACTIVE only after a completed PLAY_CFG0 **and** PLAY_CFG2 write since the last reset or SDZ low (D8) |
    | 0x03 | PLAY_CFG0 | WRITE 0xff (whole byte; default 0x10) | amp gain, **clamped down** to min(the protection model's `amp_gain_step`, the machine table's `amp_gain_cap_step`, J313 10 = 16 dBV); bits 7:5 zero.  The generator refuses a machine whose cap and impedance put a full-scale square at S above its `speakers.stage_s_max_mw` (J313 16.25 mW <= 17) |
    | 0x05 | PLAY_CFG2 | WRITE 0xff | digital volume, **raised** to max(the protection limit `SpAmpDvcReg(prot, amp, 0 dB)`, the compile-time stage ceiling `AA_SPK_STAGE_CEILING_CDB` as the backend's code (`AgCeilingDvc`): 0xc8 floor by default, 0x3c = S with /p:AaSpkStage=S); above 0xc9 refused (D8) |
    | 0x0a | TDM_CFG0 | MODIFY 0x2f, keeps 0xd0 | 0x06 (48 kHz) or 0x26 (44.1 kHz); the whole byte judged (AgModify) |
    | 0x0b | TDM_CFG1 | WRITE 0xff (default 0x02) | 0x03 |
    | 0x0c | TDM_CFG2 | WRITE 0xff (default 0x0a) | 0x1e |
    | 0x0d | TDM_CFG3 | WRITE 0xff | (s << 4) \| s, s <= 15 |
    | 0x0e | TDM_CFG4 | MODIFY 0x30, keeps 0xcf | 0x20 |
    | 0x0f | TDM_CFG5 | MODIFY 0x7f, keeps 0x80 | 0x40 \| V-sense slot |
    | 0x10 | TDM_CFG6 | MODIFY 0x7f, keeps 0x80 | 0x40 \| I-sense slot |

    The four MODIFYs left touch TDM format registers whose reset defaults are not in the reference: the executor reads
    the byte, keeps only the declared bits, writes the judged whole byte, and a failed read writes nothing (M12).
    Listed reads (AgRead): PAGE, BOOK, PWR_CTRL, PLAY_CFG0, PLAY_CFG2, TDM_CFG0-6, LAT_INT0/1. No transfer runs within
    2 ms of SDZ going high (F6: the init plan starts with the delay; the gate refuses earlier transfers).
    Also allowed: a delay op up to 10 ms. Everything else is refused: any other register, op kind or mask, a value
    with bits outside the mask, an amp index beyond the machine's, reads, any non-amp block.
  - **First-sound review (round 7) additions:**
    - F2: SDZ only while the stream is meant to stream: Pause = floor, shutdown, SDZ low (our DROP: no LINK_OFF
      revoke, no short-grant count), then FSM_STOP; Run = a fresh grant and the init before FSM_START.  A NAK after
      m1n1 revoked the grant meanwhile (SdzpCheck) is SDZ_LOST and ask again, not a fault.
    - C3 / F1: the amps are read back in the stream path (latched baseline before ACTIVE, the registers after
      ACTIVE, at most 1 Hz while ACTIVE, before SHUTDOWN at a stop) into SpkAmpRcpt with the model state; a latched
      fault the reference names, or a latched bit new since the baseline, is a protection fault (SDZ low first).
    - F9: one late landing is corrected by a RENEW with the lease recomputed at that write; only a second late
      landing gives the grant back.  F8: the gate's view resets at every power edge.  F5: the TX run in the same
      StreamLock section as the channel start.  F6: the volume element in whole 0.5 dB steps, Minimum -96 dB.
  - **Review track A (round 6) additions:**
    - F-A1: the 2 ms waits are clock facts. The executor waits until the bus clock (`now_us`, the interrupt time)
      shows each delay, calling the delay again when it returned early (at most `SS_WAIT_TRIES`); the gate counts a
      wait only by its measured length (`AgWaited`), requires a 2 ms wait after a software reset too (per amp), and
      checks every transfer right before it goes out (`AgLive`).
    - F-A2: no amp controller is touched without m1n1's grant (`SsAmpBusPowered`: m1n1 grants only after its
      amp-bus power action ran cleanly, D6). The D0 entry brings up no amp controller; I2C1 comes up inside the
      adapter at the first granted transfer of each D0 period.
    - F-B1: RELEASE / RENEW carry the model's own end (`SsLeaseEnd`); the page layer computes the milliseconds with
      the clock read right before the CTRL write and gives back, at once, a grant that landed more than
      `SDZP_LEASE_SLACK` (2 ms) late (REVOKE `L_LATE`). SdzGuardRcpt v5 (by_reason slot 44, `ctrl_resends`).
    - Low items: a MODIFY reads its byte twice and a kept bit that differs refuses the write; a dropped CTRL write
      is sent again with the same sequence (at most `SDZP_CTRL_RESENDS`) before HARD; each amp bus's speed comes from
      the machine table; a DROP that fails after a grant holds link bring-up off until the model's end + slack +
      m1n1's drop bound.
  - **Clamp semantics:** the floor is the maximum attenuation the model ever requires; the gate never makes a write
    louder, only more attenuating (volume) or lower (gain). In the closed-loop test (six runs on the RENEW page, 1.2M steps, every amp plan executed through the gate)
    the gate never refuses or clamps a model plan: the clamp is a backstop, not a second decision maker.
  - **"Volume written" = a completed transfer (architect 2026-11-19).** The gate only checks; the executor reports
    each transfer (`AgDone`). A PLAY_CFG2 write that fails or is not acknowledged leaves the register unknown (ACTIVE
    refused again); any attempted software reset does too. A failed lowering write (AMP_DVC toward the floor,
    AMP_SHUTDOWN) is a failed model action: protection FAULT, then SDZ_LOW, which DROPs through the page. The model
    never believes a level the amp did not acknowledge.
  - **Not policed:** the order of plans beyond "ACTIVE after a volume write" (the model owns sequencing).
  - **HARD latch (page protocol, architect-accepted classes).** NOT_BUILT, PLATFORM, NOT_ARMED, CPUS, FILTER, AMP_BUS,
    and also LATCHED (layout 4's name for RESET: a terminal quiesce, cleared only by an m1n1 re-init), LEASE, CADENCE
    and PROTOCOL, plus unknown codes, a lost page (all-ones read), a RESULT with a foreign sequence (protocol v4: the
    command was lost or another writer acted) and a wrong ID/layout, latch HARD for the device's lifetime: no RELEASE reaches the page again (counted in SdzGuardRcpt). It survives
    PrepareHardware/ReleaseHardware; only a device restart (disable/enable in Device Manager, or a reboot) clears it.
    What the user sees: the speakers stay silent and absent from playback (today no speaker endpoint exists yet, P3);
    the headphones and the headset microphone are unaffected.
  - **L7 probe and the clock sample.** The PrepareHardware probe (ID/VERSION/FACTS, one 1 ms RELEASE, DROP) is compiled
    only with `/p:AaSdzL7Probe=true` for a GUARD-level L7 package, never with an image that can grant; the default flag
    build has none (outer guard, until FACTS is proven on hardware). Inside it, the probe asks only when FACTS bit 0
    says level GUARD and records why it did not ask otherwise (inner guard, protocol v4). Every flag build samples the interrupt time and CNTVCT twice,
    100 ms apart, plus CNTFRQ at PrepareHardware; the receipt carries the deltas and the decoder prints the ratio.
  - **Tests:** `speaker_amp_gate_test.c` (list = plans, refusals, clamps, ACTIVE rule, all-or-nothing, supervisor
    limits per protection state), `speaker_sdz_page_test.c` (a fake amp bus that NAKs or does not acknowledge: the
    model faults and SDZ is DROPped), the closed loop through `SsAmpExecute`, and a source scan
    (`test_amp_writes_only_through_the_gate`): amp ops only from `Tas2770Plan*`, built only by the supervisor, no amp
    op, plan or address in the driver outside `AmpRun`, `AmpRun` goes through `SsAmpExecute`.

### 4.9 D11: the unconditionally safe level S (architect 2026-11-19) and its power arithmetic
- **Rule.** S is a compile-time constant of the build, at most -30 dB below full scale at the J313 gain cap. Invariant: SDZ low, OR the volume is at or below S, OR the protection evidence is fresh.
  - At or below S the model opens the volume without sense data ("ceiling-only").
  - Above S nothing changes: fresh evidence is required as now.
  - The gate's compile-time stage ceiling (D8) equals S in every build until the sense loop is validated on hardware.
  - The first-sound package is: gate ceiling = S = -30 dB, the model in ceiling-only mode, user volume clamped under S.
- **Arithmetic** (TAS2770 / TAS5770L; gain in dBV = output level in Vrms for a full-scale digital sine; J313 cap = amp_gain_step 10 = 11 + 0.5 x 10 = **16 dBV**, macaudio j313 cfg; the speaker nominal impedance is z_nominal **4.9 ohm**, speakersafetyd j313.conf):

  | Signal at the digital input | Output at 0 dB volume | Output at S = -30 dB | Power into 4.9 ohm at S |
  |---|---|---|---|
  | full-scale sine | 6.31 Vrms | 0.1995 Vrms | **8.1 mW** |
  | full-scale square (worst case for RMS: crest factor 1) | 8.93 Vrms | 0.282 Vrms | **16.2 mW** |
  | full-scale DC (the amp's DC blocking ignored) | 8.93 V | 0.282 V | **16.2 mW** |

- **Against the speaker's rating.**
  - The reference tree gives no electrical power rating. It gives the thermal model: tr_coil 29 °C/W + tr_magnet 36 °C/W = 65 °C/W from coil to ambient; t_limit 120 °C, t_headroom 15 °C, t_ambient 50 °C (j313.conf).
  - The steady-state power the protection itself allows is therefore (120 - 15 - 50) / 65 ≈ **0.85 W**.
  - S's worst case (16.2 mW) gives a steady-state coil rise of 65 x 0.0162 ≈ **1.05 °C**: 52x below the allowed power, for any signal and any duration. The coil time constants (2.4 s / 80 s) only make transients smaller than steady state.
- **What the claim rests on (to be reviewed):**
  - the gain register really cannot exceed the cap: the gate clamps PLAY_CFG0 to step 10, and the D8 rule requires the gain write before ACTIVE (reset default 0x10 = 19 dBV is above the cap);
  - the volume code for -30 dB at that gain is the gate's compile-time ceiling;
  - the TLV in dBV is TI's datasheet meaning (full-scale sine → Vrms);
  - S excludes any software gain above 0 dBFS (the gate sees register codes, not samples, so this holds by construction).
- **LOCKED and FAULT at or below S (first-sound review F7; decision: the document follows the code).** In the S
  build the model does not write the floor when the protection model locks: holding the ceiling (CEIL, <= S) in
  LOCKED is what ceiling-only means, and evidence lost from OPEN goes straight down to CEIL.  On a FAULT the model
  drops SDZ first and writes the floor (then shutdown) only when that drop fails.  The invariant "SDZ low, or the
  held volume <= S, or fresh evidence" holds in every state (model BFS); the earlier wording "the model still
  writes the floor when it locks or faults" is replaced by this.
- **Assumptions that are not facts from the sources (review track A item 9; the claim stands, these are its open inputs):**
  1. **The absolute output level the codes map to.** That gain step 10 = 16 dBV means 6.31 Vrms at the speaker terminals for a full-scale sine is TI's datasheet meaning of the PLAY_CFG0 TLV (dBV = Vrms of a full-scale sine) as reflected in the Linux tas2770 control ranges; the reference tree states the dB steps, not a measured voltage on this machine, and the TAS5770L's own datasheet is not in the inspected sources.
  2. **The 4.9 ohm impedance.** z_nominal from speakersafetyd j313.conf: a nominal figure the protection model uses, not a measured impedance at the frequencies played (a lower real impedance raises the power; the generator's `stage_s_max_mw` bound is computed at this figure).
  3. **The speaker's power rating.** No electrical rating exists in the sources; the comparison above uses the thermal model's allowed steady-state power (0.85 W), not a manufacturer rating.
  - **Bench measurement for (1):** the S1/S2 sense capture (the V-sense channel reads the amp's output voltage once the sense loop is mapped and its scale `vs_scale` is applied), or, before sense exists, a voltage reading at the speaker terminals with a true-RMS meter while the first-sound package plays a full-scale sine at S: expected 0.1995 Vrms (8.1 mW into 4.9 ohm), and a reading above 0.282 Vrms (the square-wave worst case) stops the series. (2) needs an impedance reading of the unpowered speaker (outside these sheets); (3) stays the thermal bound.

### 4.10 Sense connected to the protection model (2026-12-24, offline; `/p:AaSpkSense=evidence`, default `diagnostic`)

- **Path:** the ADMAC DPC copies each 50 ms block with its sequence number and time into a queue of four slots
  (`apple_audio_spk_feed.[ch]`). A passive worker judges the block and feeds the thermal model (`SsSenseFeed`).
- **Ceiling-only mode is off in this build.** Without fresh evidence the volume is the floor. Stage S (-30 dB) is unchanged.
- **Doubt** = missing, late, early or empty block; a channel that does not move; samples at full scale; V/I outside 0.6 to 3
  times the nominal impedance; V more than 6 dB away from what was sent. The block is not used, the volume goes to the floor
  at once, the temperatures restart from the worst case, and 20 clean blocks (1 s) must follow before it opens again.
- **The third implausible block latches a fault** (SDZ low until the device restarts); 10 clean minutes forgive one.
- **Bounds in the closed-loop test:** lost block 120 ms; stopped capture, full queue or hung driver 250 ms; stuck channel,
  rails, wrong V/I ratio 110 ms; both scales wrong together 160 ms.
- **Provisional limits.** Only the noise floor is measured (EXP2780: 7 to 10 LSB). Level, impedance and polarity wait for
  sheet S-SENSE v2. **Do not run this build before that sheet has passed.**
- **Not covered:** below about 28 mV at the speaker the V/I ratio is not judged, and below 40 mV the level is not judged. Real
  music was not used, only tones with level jumps.
- Receipt: SpkFeedRcpt v1 (counts per reason).

## 5. Platform prerequisites (none exist today)

| # | What | Owner | Blocks |
|---|---|---|---|
| P1 | Left amp on **I2C1** (0x2_3501_4000, power domain ps_i2c1): needs the AUDI `_CRS` range and an A1 plan power entry (no map: the launcher passes /arm-io through, EXP2668). The right amp shares I2C3 with the codec (address 0x34). | Mu + m1n1 A1 | S1 onward |
| P2 | Audio guard page (section 4) and the m1n1 flag `APPLE_AUDIO_SDZ_RELEASE`; R3 input = `AP_GPIO_INVENTORY.md` | m1n1 + Mu | S1 onward |
| P3 | Speaker ACX render circuit ("Speakers": MCA cluster 1 TX on ports 0+1, its ADMAC TX channel) and the V/I sense capture (cluster 2 RX, 4 x 16-bit channels at 48 kHz, ADMAC RX channel, blocks carrying a capture sequence number) | AppleAudio | S2 onward |
| P3 detail | Sense FE from Asahi `mca.c` + `macaudio.c`: cluster 2, capture only, clock consumer (`SND_SOC_DAIFMT_CBP_CFP`, GATED, IB_IF). FE prepare: `SYNCGEN_MCLK_SEL = port + 7`, then SYNCGEN enable. RX SERDES: 16 slots x 16 bit, rx mask 0xffff cropped to 4 channels; channels 0..3 = L I, L V, R I, R V (j313.conf `channels = 4`, is/vs 0/1, 2/3). Sense data flows only while the speaker FE clocks run. **Still open (U13):** which BE port(s) carry the amps' sense output (ports 0+1), and the DMA adapter packing for 16-bit samples. A full read of the consumer BE prepare in `mca.c` comes first; S2 measures. Also: lifting the stage-1 forbidden-speaker-port guard in the TX plans (`AaTxAllowed`) must be the model's decision and gets its own review. | AppleAudio | S2 onward |
| P4 | Cold-boot marker (volatile registry key). Until it exists, every start is warm: coil at its limit, the conservative case. | AppleAudio | none (it only restricts) |

## 5a. P1 proposal: I2C1 for the left amplifier (later step, after headphones pass)

**As built (2026-11-18, offline):** m1n1 audio/p1-i2c1 e6ea8915 (RED) / 95b39ba7 (GREEN): flag `APPLE_AUDIO_AMP_BUS`
(default off, requires PLATFORM) appends ONE action, power `/arm-io/i2c1` (no map, no route; plan 10 -> 11 actions);
fact check (i2c1 reg[0] 0x235014000 + 0x4000, exactly one child, the left amp at 0x31 from its `reg`) refuses with
HV_AUDIO_FAIL_AMP_I2C_ADT = 10 in `plan.amp_bus_refused`, which drops only that action. Contract role `amp_i2c`
(optional, 56b4768c1), AmpBus ACPI variant, driver tolerance (cb8b79706), A0 rev 6 (01ae44b88). The "map I2C1" action
and "two new plan indices" below are superseded by this.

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

## 5b. P3 proposal: speaker circuit, TX and V/I sense DMA (offline design; later step)

### Sources read

- Asahi `sound/soc/apple/macaudio.c`:
  - FE links: the Secondary FE at bclk_ratio 256 for the speakers; "Speaker Sense" is capture-only,
    `SND_SOC_DAIFMT_CBP_CFP | GATED | IB_IF`, with `snd_soc_dai_set_tdm_slot(cpu, 0, 0xffff, 16, 16)`;
  - the codec TDM slot assignment: the i-th codec gets the i-th set bit of the link mask;
  - "sense stream will not return data while playback is inactive".
- Asahi `sound/soc/apple/mca.c`:
  - `mca_fe_prepare` for a clock-consumer FE: `SYNCGEN_MCLK_SEL = port + 7`, with port = the first
    port of the FE's port mask; then SYNCGEN enable;
  - `mca_configure_serdes`: RX takes 16 slots x 16 bit, the mask cropped to the channel count, and the
    port mask;
  - `mca_be_startup` / `mca_be_prepare`: with a consumer FE the BE port gets no clock or data
    selection of its own; the providing FE (speaker playback) drives the port clocks;
  - `mca_fe_early_trigger`: the SERDES reset/resync sequence.
- speakersafetyd `j313.conf` (D7): 4 channels, I/V = 0/1 left, 2/3 right.
- `config/j313-audio.json`: speakers on FE cluster 1, ports 0+1, sense FE cluster 2, bclk 256,
  slot width 32.

### What P3 adds to AppleAudio (all behind the flag; the model already decides every step)

| Part | Content | Owner |
|---|---|---|
| ACX circuit "Speakers" | render only, 2 channels, 48 kHz (the rate the protection alphas are computed for). Created only when the speaker model is enabled, so with the switch at 0 the endpoint does not exist. | circuit.c (new speaker circuit) |
| TX link (`AA_SA_FSM_PREPARE/START/STOP/UNPREPARE`) | FE cluster 1 as clock provider, BE ports 0+1 (TX data select = cluster 1); 8 slots x 32 bit (bclk 256); the codec slots come from the machine table; the ADMAC TX channel of cluster 1 (machine table) | executor plans, reusing `AaMcaPlanTx*` with a speaker link config |
| Sense RX (`AA_SA_SENSE_START/STOP`) | FE cluster 2 as clock consumer: `SYNCGEN_MCLK_SEL = 0 + 7`, SYNCGEN enable; RX SERDES of 16 slots x 16 bit, mask 0xf (4 channels), port mask 0x3; the ADMAC RX channel of cluster 2; packets as a cyclic ring | new `AaMcaPlanSenseRx*` builders, host-tested against the mca.c sequence |
| Block delivery (finding 7) | ADMAC DPC: completion count = block sequence, capture start = completion time − block duration. A work item then calls `SsSenseBlock` under SpkLock. The latency counts in the block's age. | speaker.c |
| Forbidden-port guard | Today `AaTxAllowed` refuses the speaker ports in every TX plan. P3 lets only the speaker executor's plans address them, and only as the model's FSM actions. The headphone link keeps refusing them. | apple_audio_hw.c + test |

### N3 (re-review): one common short lock for shared MCA state

- The speaker model runs under SpkLock and the headphone model under LinkLock; neither waits for the
  other.
- MCA state that both links can touch gets one common spin lock (`McaLock`), held only for a single
  register read-modify-write and never across a wait or an I2C operation:
  - the MCA switch block and its DMA adapters;
  - the NCO channels;
  - any read-modify-write word of a port that both a headphone and a speaker cluster address.
- **Lock order** (enforced by a static test): `SpkLock` or `LinkLock` → `I2cLock` → `McaLock`.
  `SpkLock` and `LinkLock` are never held together.
- The amp on I2C3 shares the codec's `I2cLock`, so a codec I2C timeout can delay an amp write. That
  is acceptable because the safety bound does not depend on it: the m1n1 lease drops SDZ by itself.

### Still open (measure, do not guess)

- **16-bit DMA packing:** the DMA adapter setting for 16-bit sense samples (`mca_fe_hw_params` path).
  To read in full before the builders are written.
- **The sense-slot map:** I/V order and the 8-bit-unit TX slots 0/2/4/6 mapping to 16-bit channels
  0-3. S2 measures it.
- **The ADMAC channels** of clusters 1 and 2: from the device tree's MCA DMA references, cross-checked
  against the live ADT. A0 rev 6 records them next to the I2C1 facts; the property is to be identified
  in that pass, not assumed.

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
