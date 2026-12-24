# Speaker guard on the standing m1n1 with deep idle: safety design (2026-12-24)

**Status:** design only. No m1n1 code changed, nothing merged, nothing run. Base: standing m1n1 c8caa0c4 (HV_DEEP_WFI=1);
guard source: bcdca88a (SDZ guard page, layout 5, SPEAKER_STAGE3 sections 4.3 to 4.7b).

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
4. **New, for the unbounded case: SoC watchdog while a grant is live** (decision D7 of section 4.7b). A grant arms it for
   500 ms, the guard tick re-arms it every 10 ms, and a drop or quiesce disarms it. If all of EL2 dies, the SoC resets
   within 500 ms.
   - Price: that hang becomes a reset, so its state is lost for debugging.
   - It shares the one watchdog with the reset (3 s) and power-off holds, so one owner function must arbitrate.
   - Open: the level of pin 181 after a SoC reset is not recorded. If it floats high, the stopped clocks are what mutes.

Layers 1 and 2 are enough for the supervised steps at or below -30 dB. Layer 4 is a condition for unattended playback at
normal volume.

## 6. Smallest hardware checkpoints (each needs its own order)

1. **Guard level only, silent (this image cannot raise SDZ).** Standing m1n1 + guard page, deep idle on, 10 minutes idle and
   10 minutes load. Pass: no uncovered tick gap above 40 ms, and the since-clear poll gap <= 40 ms on every CPU that stayed
   online. Fail: any P core above 40 ms, meaning deep idle does lose the HV timer.
   Recovery: the standing m1n1 750619fa.
2. **At the volume floor, no data:** the driver stops renewing. Pass: SDZ low with reason EXPIRED within 260 ms.
3. **At the volume floor, amps ACTIVE:** stop the speaker clocks, then restart them. Record INT_LTCH0 bit 2 and whether the
   amp returns to ACTIVE by itself.

**Stop line:** an uncovered gap above 40 ms, or a pin that reads high after a drop, ends the speaker work until explained.
