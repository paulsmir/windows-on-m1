# Speaker guard on the standing m1n1 with deep idle: safety design (2026-12-24)

**Status (2026-12-24, late evening):** the guard is merged onto the standing m1n1 on branch `audio/guard-standing-c8caa0c4`,
offline, behind its build flags; layer 4 is written there behind its own flag, default off (section 7). Nothing has run on
hardware. Base: standing m1n1 c8caa0c4 (HV_DEEP_WFI=1); guard source: bcdca88a (SDZ guard page, layout 5,
SPEAKER_STAGE3 sections 4.3 to 4.7b).

| Image from m1n1 `4e261f5a` (standing flags plus) | sha256 | |
|---|---|---|
| nothing | 750619fa | the standing image, byte for byte |
| headphone flags | a41c5572 | the earlier headphone image, byte for byte |
| **guard page + `APPLE_AUDIO_AMP_BUS=1`** | **b016a77a** | cannot raise SDZ; **use this one** |
| **release level + `APPLE_AUDIO_AMP_BUS=1`**, no watchdog | **86cda775** | **use this one** |
| guard page, no amplifier bus | 876f8529 | **wrong build** (EXP3301), only for the poll gap measurement |
| release level, no amplifier bus | 90d06dc0 | **wrong build**, never booted; the guard refuses every release |
| release level, `APPLE_AUDIO_SDZ_WDT=measure` | a8a08971 | writes no watchdog register |
| release level, `APPLE_AUDIO_SDZ_WDT=1` | 46a9675f | **not for hardware** before 7.4 |

All images from the guard page on have the AP GPIO filter in deny mode, as in EXP2768. The two watchdog images were built
without the amplifier bus as well and need a new build before use.

**Correction (2026-12-25, EXP3301):** the images of 2026-12-24 lacked `APPLE_AUDIO_AMP_BUS=1`. Without it m1n1 never powers the
left amplifier's bus, and the guard refuses every release (reason AMP_BUS). The boot showed it: `flags=3 actions=10`, no line
`audio amp bus planned`, `amp_getter=0`. The mistake was in the list of flags for the build, not in the source.

- **New pair, same source 4e261f5a:** guard b016a77a, release 86cda775. The flags are those of November's L5 and B3
  (`sdz-chain/b3/matrix.txt`) plus the two later standing flags `HV_DEEP_WFI` and `HV_SOC_PERFSTATE`; nothing else differs.
  In the same run the old flags gave 876f8529 again bit for bit, so the added flag is the only change.
- **Before every speaker or headset boot:** `tools/audio_m1n1_preflight.py --level guard|release|headset --standing <750619fa> --sha256 <hash> IMAGE`.
  It passes November's images (77b1c92f, 9ae0c56a, 4acb7e00) and the headset image a41c5572, and refuses 876f8529 and
  90d06dc0. After the boot, `--log full.log` checks the launch lines: it passes EXP2763, EXP2768 and EXP3299 and refuses EXP3301.
- **Limit:** it proves what was compiled in, by the texts in the image. A flag without a text of its own does not show.

**Answer:** deep idle does not remove the event that keeps the guard alive. The guard needs no new wake source. A guest
that hangs with the amps on is muted after at most **about 255 ms**, or **about 265 ms** when the tick CPU is stuck too.
One case has no bound today: every CPU stuck inside EL2. The amp's own clock check does not cover it. Only the SoC
watchdog can.

## 1. Sources read

- m1n1 c8caa0c4: `hv_idle.[ch]`, `cpu_idle_table.generated.h`, `hv_exc.c` (WFI trap, FIQ), `hv.c` (`hv_tick`, `hv_arm_tick`),
  `hv_tick_policy.c`, `hv_wdt.c`, `wdt.c`.
- m1n1 bcdca88a: `hv_apple_audio_guard.[ch]`, `hv_sdz_quiesce.h`.
- TI TAS2770 datasheet SLASEM6E: 8.4.7.1 and 8.4.7.2 (p. 46), the protection text after table 8-77 (p. 47), clock detection
  (p. 25), turn-off time (p. 9), registers 0x24 to 0x3C. The board's part is a TAS5770L. Its likeness to the TAS2770
  comes from the Linux driver, not from a TI document.

## 2. What keeps the guard alive

| Event | Where | Rate | With deep idle |
|---|---|---|---|
| EL2 physical timer on the tick CPU: guard tick (deadline, TX SERDES, pin check, liveness stamp) | CPU0, `hv_tick` | 5000 Hz | unchanged: `idle_deep_decide` refuses the tick CPU (`IDLE_DEEP_TICK_CPU`), and the whole E cluster has `deep = 0` |
| The same timer on every other online CPU: the lock-free lease poll, first statement of each EL2 vector | CPU1 to CPU7 | 100 Hz | P cores may sleep deep, but this timer is one of the deadlines `idle_next_deadline` reads and it ends the sleep; exit about 10 us (table value from Asahi) |
| Lock waits: the poll inside `spin_lock` | any CPU | >= 1 kHz | unchanged; the new broker lock (AGX_BROKER_LOCK_SPLIT) uses the same `spin_lock` |

- A WFI is a trap: the CPU sleeps in EL2 without the big lock. After the wake the pending timer enters the vector and polls.
- **Rule for the merge:** the tick CPU must stay out of deep idle while the guard is built in. Make it a build check, not a
  comment: a future SoC table with `deep = 1` on the tick CPU's cluster is still safe only through `IDLE_DEEP_TICK_CPU`.
- **Not measured:** nobody has seen the poll gaps of the P cores with deep idle on. That is the first checkpoint (section 6).

## 3. The guest hangs with the amps on

Lease L: at most 250 ms; with the volume open on evidence, at most the evidence left (200 ms from the capture start).

| What hangs | What still runs | SDZ low after | Speaker silent (amp ramp 4.7 ms typical) |
|---|---|---|---|
| The driver, or all of Windows | HV ticks on all CPUs | L + 0.2 ms | <= 255 ms |
| Windows, and CPU0 inside EL2 (forwarded PCIe access, lock) | 100 Hz polls on the other CPUs | L + 10 ms | <= 265 ms |
| Reset, power-off, bugcheck that resets | PSCI hook | at the call | about 5 ms |
| Host opens a proxy session | quiesce before the session | at once | about 5 ms |
| CPU0 leaves (CPU_OFF), or fewer than two CPUs are online | quiesce | at once | about 5 ms |
| **Every CPU stuck inside EL2, or the pin write itself never completes** | nothing | **no bound** | **no bound** |

- 4.7 ms is TI's figure for software shutdown with the volume ramp. TI gives no time for the SDZ pin; S1 can measure it.
- What the amps play meanwhile: the driver queues two DMA chunks and refills them from its DPC. If the DPC still runs, the
  tone goes on until the lease ends. If it is dead, the queue runs dry first. What the link then carries is **not measured**.
- SDZ low clears all amp registers (TI 8.4.7.1), so a later grant starts from the driver's full init, never from an old volume.

## 4. Guard in m1n1 against guard in the amp

| Question | m1n1 guard (SDZ pin) | Amp clock-error shutdown |
|---|---|---|
| Triggered by | no renewal, SERDES off, reset, host session | SBCLK or FSYNC halted, wrong ratio, wrong rate |
| Sees a hung guest? | **yes** | **no**: the MCA clock generator needs no CPU once started (Linux `mca.c`; not measured with a hung guest), so the clocks stay valid |
| Sees a stuck or too loud signal? | no (the driver's sense model does) | no; TI describes only die temperature and output current |
| Time | L + 0.2 to 10 ms | "as quickly as possible"; no figure in the datasheet |
| Afterwards | latched low until a new, checked grant | **resumes by itself**: once the clocks are valid the volume ramps back to its old setting |
| Works with all of EL2 dead? | no | only if something stops the clocks |

- So the amp's check **cannot replace** the guard. It never fires in the case that matters most, and it does not latch.
- It is still useful as a **second way to switch off**: stopping the speaker cluster's clock generator mutes the amps
  without the SDZ pin. m1n1 already reads that cluster every 10 ms.
- Its state is visible: INT_LTCH0 bit 2 (TDM clock error, cleared by reading). It never latched during EXP2770 playback.
- Because the amp resumes by itself, the driver must put the volume at the floor before the clocks return. The evidence
  build does this: no sense blocks means the floor within 200 ms (`apple_audio_spk_feed_test.c`, clock stop).

## 5. Proposed layers

1. **Driver (built, offline):** sense evidence; any doubt puts the volume at the floor.
2. **m1n1 lease (exists at bcdca88a):** merge it onto the standing m1n1. The two conflicts are resolved the same way: the
   guard comes first. In `hv_tick`, `hv_apple_audio_guard_tick()` goes before `HV_LEVER_TICK()`; in `hv_exc.c`,
   `HV_SDZ_POLL()` stays the first statement inside each `HV_EXC_BODY`. The quiesce goes inside the throttled
   `HV_C1_PROXY` branch, so it runs exactly when a session starts.
3. **New, small: clock stop as the second switch.** After a drop m1n1 reads the pin word back. If it is still high, m1n1
   clears the speaker cluster's clock-generator enable once. Not on every drop: the driver owns that cluster.
4. **New, for the unbounded case: SoC watchdog while a grant is live** (decision D7 of section 4.7b). If all of EL2 dies,
   the SoC resets within 500 ms. Where it is restarted, who stops it, and the margin: section 7.
   - Price: that hang becomes a reset, so its state is lost for debugging.
   - Open: the level of pin 181 after a SoC reset is not recorded. If it floats high, the stopped clocks are what mutes.

Layers 1 and 2 are enough for the supervised steps at or below -30 dB. Layer 4 is a condition for unattended playback at
normal volume.

## 6. Smallest hardware checkpoints (each needs its own order)

1. **Guard level only, silent (this image cannot raise SDZ).** Standing m1n1 + guard page, deep idle on, 10 minutes idle and
   10 minutes load. Pass: no uncovered tick gap above 40 ms, and the since-clear poll gap <= 40 ms on every CPU that stayed
   online. Fail: any P core above 40 ms, meaning deep idle does lose the HV timer.
   Recovery: the standing m1n1 750619fa.
   Image: b016a77a. Poll gaps measured on 876f8529 are a diagnostic: tick and poll code are the same source, but the boot
   lines (`flags=7 actions=11`, `amp bus planned`, `amp_getter=1`) must be seen on b016a77a itself.
2. **At the volume floor, no data:** the driver stops renewing. Pass: SDZ low with reason EXPIRED within 260 ms.
3. **At the volume floor, amps ACTIVE:** stop the speaker clocks, then restart them. Record INT_LTCH0 bit 2 and whether the
   amp returns to ACTIVE by itself.

**Correction 2026-12-25: checkpoints 2 and 3 cannot be run with any package built so far** (0.1.12.15, .22 and .23 checked in
source). No registry value or tool makes the driver stop renewing or stop the speaker clocks: the only bench switches are
`SpeakerProtection` and `SpeakerB3Prepare`, and B3 ends each grant itself with a DROP (EXP2768: `renews=0`, `expiries=0`). A lease
expiry has never been seen on hardware, November included. Both need a new test package with one-shot switches. Do not
improvise them (hang, bugcheck, killed process, host session): those end in another reason or prove something else.

**Later the same day:** package 0.1.12.24 (`AaSpkGuardTest`) has both switches. Sheet S-GTEST in `SPEAKER_SHEETS.md`. Not run yet.

**Stop line:** an uncovered gap above 40 ms, or a pin that reads high after a drop, ends the speaker work until explained.

## 7. SoC watchdog while the speakers are released

Flag `APPLE_AUDIO_SDZ_WDT`: absent (default) = not built; `measure` = the same logic and receipts, no register write;
`1` = armed. It needs level RELEASE. **Not to be armed before the measurement below has run.**

### 7.1 Where it is restarted: the poll, not the tick

The first idea was to restart it in the guard tick on CPU0. The sources rule that out: CPU0 can legitimately stay away
longer than any useful alarm.

| What keeps CPU0 away from its tick | Longest time | Source |
|---|---|---|
| Measured, idle and 2 min of CPU and disk load, no host session | 0.34 ms | EXP2762, EXP2764 (`gap_max_clr`) |
| Broker lock held under GPU load, longest in 64 bench logs (EXP32xx) | 29.7 ms (page pool), 16.9 ms (retained RAM) | `BROKERLOCK split`, `h` maxima; EXP3245, EXP3212 |
| Forwarded PCIe access that the device never completes | **no bound** in the standing build; 16 to 55 ms only with APCIE_BAR_BOUND | `hv_apcie_ecam.c`, EXP2579 |
| One CPU on its own before the others start (storage hand-off) | 107 to 160 ms | boot figures of EXP2762, EXP2764, EXP2768 |
| xHCI hand-off reset | up to 1 s | `hv_vgic.c`, `poll32(..., 1000000)` |
| A print with the USB ring full and no host reading it | **no bound** | `usb_dwc3_queue`, `while (count)` |
| Host session | 2.06 s in EXP2762, otherwise as long as the host wants | EXP2762 |

With a 500 ms alarm the tick has a margin below 1: pulling the USB cable at the wrong moment would reset a healthy Mac.
A longer alarm does not help, because three rows have no bound.

**The poll has the margin.** It is the first statement of every EL2 entry on every CPU, and it also runs inside every lock
wait. While one CPU is away, the others keep polling: 100 Hz from their own timer, more than 1 kHz while they wait for the
lock. The watchdog then answers the right question, "is there any CPU left that could still mute?".

| Restart by the poll of any CPU | Time | Factor to 500 ms |
|---|---|---|
| Two CPUs online (the minimum for a grant), one of them away: the other polls at 100 Hz | 10 ms, plus the 25 ms restart spacing | **14** |
| Measured per CPU, worst of eight, EXP2764 | 10.016 ms | 14 with the spacing |

500 ms therefore stays, at the other place. These poll gaps were measured without deep idle and without GPU load.

### 7.2 Who stops it

It stops with every SDZ low write, so with every quiesce, before that path does anything slow.

| Path | What stops it |
|---|---|
| Driver stops playback; lease ends; link goes off | the drop, the expiry poll, the guard tick |
| Host session (proxy), console flush, EL2 stage-2 edit | the quiesce that is the first statement of each |
| Chainload, `p.reboot()`, guest exit, EL2 panic or assert | the latching quiesce at the start of the path |
| Ordered restart and power-off (PSCI) | the PSCI latch, then the reset path arms its own 3 s, or 150 s for the off hold |
| Windows bugcheck and crash dump | the driver no longer renews. All CPUs still take their HV timer, so a poll mutes and stops the watchdog within the lease (<= 250 ms). Writing the dump takes longer, and runs without the watchdog |
| Panel swaps, SMC, SoC performance steps | nothing to stop: these are short EL2 stays on one CPU, the others poll |

- A poll restarts it only while the lease is live. Past the deadline nothing restarts it, so a mute that fails also ends in
  the reset.
- No watchdog registers known at boot means no release at all.

### 7.3 Who else uses it

Four users, none during a normal guest run: the boot code (off), the audio platform plan in `hv_init` (10 s, before the
guest), the PSCI reset (3 s) and the power-off hold (150 s, build flag). `hv_wdt.c` is a software watchdog and does not
touch it. Mu's GTDT publishes no watchdog (`WATCHDOG_COUNT 0`), so Windows is not told of one.
`hv_sdz_dog_contract_test.py` pins this list.

**A conflict that had to be solved:** the PSCI path runs without the big lock. A CPU that lowers the pin at the same moment
could have switched off the 3 s reset alarm that another CPU had just armed. The guard now marks the registers as busy
while it writes them; the PSCI latch waits for that, and no start is possible after the latch.

### 7.4 Before anyone arms it

1. Build with `APPLE_AUDIO_SDZ_WDT=measure` and run it with the first supervised release run (deep idle on, GPU load, one
   host session, one ordered restart). Line to read: `HV: audio SDZ guard soc-wdt measure-only ... gap_max=`.
   Pass: `gap_max` <= 125 ms (factor 4), `stuck=0`, `starts` equal to `stops` after the last drop.
2. Record the level of pin 181 at the first m1n1 entry after a watchdog reset (the boot line `SDZ boot word`).
3. Only then a build with `=1`, supervised.

**Unattended playback stays forbidden until steps 1 and 2 are recorded.**

### 7.5 Later SoCs

m1n1's tick policy runs the secondary CPUs of a chip with ECV at 1 Hz instead of 100 Hz (the T8103 has no ECV: boot log of
EXP3270). Their poll would then mute up to one second late. The guard's cadence check looked only at the tick CPU; it now
covers the secondaries, so such a machine is refused a release until its secondaries tick at 25 Hz or more while a grant
is live.
