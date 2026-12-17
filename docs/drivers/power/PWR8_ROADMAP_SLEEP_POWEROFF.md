# PWR8 — roadmap to sleep (S0 low-power idle) and a real power-off, with what each step needs

Written 2026-11-19, offline. It builds on PWR5 (sleep model), PWR6 (shutdown) and PWR7 (after W0). It
ends with the owner questions, in one block, worded so that they can be put to him in one message.

## Sources inspected
- m1n1 integration line 81c450e2 (launch contract v2): `src/hv_psci.c`
  (`valid_idle_states[]`, CPU_SUSPEND power-down path), `src/hv_psci_off_hold.c`
  (PSCI_OFF_HOLD, commits 9a5253e3 + f4a42d00), `src/hv_launch_budget.h`,
  `src/hv_irq_routes.h` (SMC owner: 0 maps, 1 route), `src/hv_smc_irq.c` (eef16288).
- m1n1 `fix/psci-affinity-init` 8775cdb4 + 3c3ef579 (commit messages and diffs). The commit
  messages say:
  - per-CPU PSCI state was wrong at init;
  - CPU_ON did not mark the target on;
  - CPU_ON of a running CPU hung the caller;
  - "CPU_ON after a CPU_OFF of the same core … probably still hangs" (not fixed).
- PWR5 §3/§4, PWR6 §2–§4, RUNSHEETS PWR-S1/E1/W0, EXP2734 (W0 PASS: battery 100 %, online).
- Asahi `cpuidle-apple.c`, `macsmc-reboot.c`, `macsmc-input.c` (as cited in PWR5/PWR6).

## 0. What the power line depends on in PSCI (answer to the m1n1 line's finding)

| Power-line path | PSCI calls it makes | Affected by the affinity-init defect? | Evidence / falsifier |
|---|---|---|---|
| PWR-S1 (`_LPI` C1 = FFH 0xFFFFFFFF, plain WFI) | **by design none**: WFI is executed by the guest and trapped by m1n1 (HCR_TWI) | **no**, provided Windows executes the FFH WFI encoding as WFI | **Not measurable today.** m1n1 deliberately does not log PSCI calls ("the guest polls PSCI in bursts", `hv_exc.c` `hv_handle_smc`). The bench's `dPSCI` counts host-log lines containing "PSCI", which are reset/off lines only. Needs a per-function PSCI call counter in m1n1 (request below) |
| Windows core parking, and Windows' idle **today** | unknown. m1n1's comment shows that Windows already calls PSCI repeatedly at run time, which function is not recorded. It could be CPU_SUSPEND standby or cluster standby, both accepted by `valid_idle_states[]` | **possibly already exposed today**: if those bursts are cluster-level CPU_SUSPEND, today's bench is in the defect's path, independent of any power-line change | the same counter, read on today's GPU pair (no _LPI), then in S1 |
| PWR-S2 (`_LPI` C2 = CPU_SUSPEND power-down / deep WFI) | CPU_SUSPEND at core level; `valid_idle_states[]` also accepts **cluster standby**, which is coordinated across siblings | **yes, directly**. With the zero-image state, a running sibling looked as if it requested OFF at cluster level, so one core's cluster-level CPU_SUSPEND could coordinate the cluster down under running cores. S2 must not run before `fix/psci-affinity-init` passes its hardware check | the m1n1 line's hardware check (CPU_ON of all secondaries, CPU_SUSPEND/parking, CPU_OFF→CPU_ON) |
| Modern Standby (all CPUs idle, devices D3) | as S1 or S2, nothing else (no SYSTEM_SUSPEND; m1n1 has none) | as S1/S2 | — |
| Shutdown / restart | Windows stops its other processors, then SYSTEM_OFF / SYSTEM_RESET (PSCI_OFF_HOLD comment: "Windows has already stopped its other processors before it calls SYSTEM_OFF") | **no**: nothing is turned on again. The unfixed CPU_OFF→CPU_ON hang is not on this path | the PSCI_OFF_HOLD run (`HV POWEROFF` line) |
| Hibernate (S4) | SYSTEM_OFF, then a cold boot | no (cold boot) | — |
| CPU hot-remove / processor offlining | CPU_OFF, then CPU_ON | **yes**: the unfixed CPU_OFF→CPU_ON hang | not used by any power-line step |

**Bottom line.**
- No power-line step prepared today (S1, E1, W0 follow-ups) adds a CPU_SUSPEND, CPU_OFF or
  CPU_ON call by design.
- What Windows already calls at idle is unmeasured. **Request to the m1n1 line:** a per-function
  PSCI call counter (CPU_SUSPEND by power_state, CPU_OFF, CPU_ON, others), kept in memory and
  printed only on request or in a periodic summary, so that no UART time is stolen. One read on
  today's GPU pair answers whether the affinity defect is already on the bench's path. The
  same read before and after S1 shows whether `_LPI` changes the calls.
- S2 and everything after it that uses deep idle depends on `fix/psci-affinity-init` being
  hardware-checked and integrated first.
- S1 is the step that measures whether Windows makes PSCI calls at idle at all.

## 1. Sleep: steps, each with what it needs

| Step | What | Hypervisor (m1n1) | Firmware tables (Mu) | Driver | Owner | State |
|---|---|---|---|---|---|---|
| S1 | `_LPI` C1 (WFI) on all 8 CPUs | nothing | MULPI001 (`6107715b…`) | none | nothing (unattended) | **sheet ready** (RUNSHEETS PWR-S1) |
| B0 | SMC woken at every boot (battery, lid and key need a live SMC; EXP2607 showed live attach does not work without a wake) | nothing | MUSMC001 (`9eb5958b…`) | AppleSmc 0.1.0.10. Today the wake is one-shot per arm. A standing mode would be a new default (`AllowRtkitWake` persistent), not code | **Q-A** | W0 proved the wake once |
| E1 | SMC mailbox IRQ → guest (`403 → 962`, level) | v2 image `48933756…` (81c450e2 GPU flags + `HV_SMC_IRQ_ROUTE=1`); budget 59 maps / 13 routes | MUSMCIRQ001 (`ea496dc3…`) | 0.1.0.10 (ISR/DPC already in) | needs B0 (every E1 boot wakes the SMC) | sheet E1, re-pinned to v2 in RUNSHEETS |
| E1-4 | lid / power key reported to Windows (MSLD/bHLD reads, polled) | nothing more | nothing more | `ButtonsEnabled=1` | **Q-C** guest power plan (lid/key → "do nothing" during the test) | sheet E1-4 |
| W1 | `NTAP=1`: events arrive without polling, wake-capable | nothing more | `ExclusiveAndWake` already in MUSMCIRQ001 | write NTAP at start / NTAP=0 at quiesce | **Q-B** (SMC key write) | not prepared |
| S2 | `_LPI` C2 deep WFI | core power-down CPU_SUSPEND with context save (commented out in `valid_idle_states[]` today); **after** the PSCI affinity fix | `_LPI` second state with the exact power_state value m1n1 accepts; exit 10 µs, residency 10 ms (Asahi numbers, to measure) | none | m1n1 change (allowed since 2026-11-06, preregistered) | design (PWR5 §4 step 2) |
| S3 | device D3 / wake arming in AppleSmc (KMDF S0-idle with the 962 wake interrupt) | 962 must wake a WFI/deep-WFI core (vGIC) | as E1 | `WdfDeviceAssignS0IdleSettings` + wake | none beyond W1 | design |
| S4 | "Sleep" visible and used: lid close / key → Modern Standby, resume on key/lid | as S2/S3 | FADT `LOW_POWER_S0_IDLE_CAPABLE` (already set) | every driver line must reach D3 or idle-capable D0 | **Q-C** (lid/key actions) | measurement: `powercfg /sleepstudy` |

## 2. Power-off: steps

| Step | What | Hypervisor | Tables | Driver | Owner | State |
|---|---|---|---|---|---|---|
| P0 | `SYSTEM_OFF` → **hold** at the proxy (`HV POWEROFF`), no reset, no SMC/PMU | `PSCI_OFF_HOLD=1` (on the v2 line: 9a5253e3, f4a42d00; m1n1 line's work) | none | none | **Q-D** (bench behaviour; an m1n1 flag) | implemented by the m1n1 line, not run |
| P1 | real power-off: PMU `shutdown_flag` + `boot_stage=0`, then SMC `MBSE=off1` (Asahi `macsmc-reboot`) | m1n1's SYSTEM_OFF owns it: Windows reaches it only through PSCI, and the guest is stopped first | none | none (the guest only calls PSCI) | **Q-E** (= W2) | design (PWR6) |
| P2 | restart via `MBSE` instead of the watchdog | m1n1 | none | none | only if R1-bis shows that the watchdog counts as a panic (also W2) | open |
| W3 / W4 | charge limit (`CHLS`) / RTC + wake alarms (PMU) | W4: m1n1 or a PMU driver | W4: an RTC device | W3: AppleSmc setting | **Q-F** | not covered by any permission, not prepared |

## 3. The owner questions (one message, in this order)

- **Q-A — SMC wake at every boot.**
  - Question: "May Windows wake the SMC coprocessor at every boot, the way it did in W0
    (RTKit wake, no key write, quiesced at shutdown)? Without this, no battery, lid or power
    key in Windows."
  - Options: yes / only at attended boots / no.
  - What changes: the one-shot arm becomes a standing setting. The worst case is the W0 card:
    a hung SMC needs the 10 s power-key hold.
  - Precondition: none beyond W0's PASS. Quiesce on hardware is not yet proven, so the first
    standing boot includes `/disable-device /force`.
- **Q-B — NTAP write (W1).**
  - Question: "May the driver write the SMC key NTAP=1 after each wake (and 0 before
    quiesce), so lid, power key, AC and critical-battery events arrive by interrupt?"
  - What changes: the first SMC key write. It is benign in Asahi. Whether NTAP is volatile
    (cleared by the SMC's own restart) is not verified.
- **Q-C — lid and power-key actions.**
  - Question 1: "During the lid/key test, may the guest power plan set lid and power-key
    actions to 'do nothing', restored afterwards?"
  - Question 2, later: "When sleep works, should lid close and the power key put Windows to
    sleep?"
- **Q-D — shutdown holds at the proxy (P0).**
  - Question: "May a bench m1n1 with PSCI_OFF_HOLD make Windows 'Shut down' stop at the proxy
    instead of rebooting?"
  - No SMC or PMU access. A 150 s watchdog still returns the machine to the proxy on its own.
- **Q-E — real power-off (W2).**
  - Question: "May m1n1 really power the Mac off on Windows 'Shut down' (PMU flag + SMC MBSE)?"
  - Consequence: the Mac then stays off until the power key is pressed. The bench cannot
    return by itself.
  - Recommended: later, after Q-D's hold run and R1-bis.
- **Q-F — charge limit and clock.**
  - Charge limit (W3): "May Windows set an 80 % charge limit (SMC CHLS write)?"
  - RTC (W4): "May Windows set the hardware clock and wake alarms (PMU writes)?"
  - Recommended: not now.

## PORTABILITY

- The PSCI side (S1/S2 states, SYSTEM_OFF hold) is SoC-independent. Only the idle-state table
  and its latencies are per core type, and they come from the same table in m1n1 and Mu.
- The SMC side (B0, E1, W1, P1) is the same protocol on M1/M2. AIC line numbers and key sets
  come from the ADT and the per-key report (PWR7 v4), never from constants.
