# PWR5 — sleep on J313: S0 low-power idle vs S3 (design note, no code)

Status: design only (2026-11-17). Extends the stage table in PWR2 §4 (S-a … S-e) with the
contracts behind each stage. Nothing here is implemented or measured.

## Sources inspected

- m1n1 bench 6a9c2435 `hv_psci.c`: the PSCI capability set and `valid_idle_states[]`.
- Asahi `drivers/cpuidle/cpuidle-apple.c`, `macsmc-input.c` (`wakeup_mode`), `macsmc.c`
  (`apple_smc_enter_atomic`).
- Mu MUCPC001/MUSMC001: FADT flags; DSDT `_LPI` (commented out).
- WDK `poclass.h` / `batclass.h` for the button/battery side. The Modern Standby and PEP
  documentation was **not** read: it is not available offline (DOWNLOADS WANTED). Statements
  about Windows below are marked either "header" (read) or "HYPOTHESIS" (from general
  knowledge, to confirm).

## 1. WINDOWS CONTRACT

| Item | Contract | Basis |
|---|---|---|
| Sleep model on ARM64 | Windows on ARM PCs use Modern Standby (S0 low-power idle). S3 is not offered. | HYPOTHESIS (general knowledge; confirm on MS Learn) |
| Enabling | FADT `LOW_POWER_S0_IDLE_CAPABLE` (set in Mu today); `powercfg /a` then lists "Standby (S0 Low Power Idle)" if no other blocker | FADT read in Mu; `powercfg /a` output unknown (PWR-R2 records it) |
| CPU idle | processor idle states from `_LPI` (ACPI 6.x) with PSCI `CPU_SUSPEND` power_state values as the entry method; Windows' processor driver selects by latency/residency | ACPI spec; Mu has `_LPI` commented out |
| Platform idle (DRIPS) | a Power Engine Plug-in (PEP) tells Windows when the whole platform can enter its deepest idle state. Without a PEP, devices still go to D3 through their own drivers, but no platform-wide low-power state is reached | HYPOTHESIS |
| Devices in standby | every device in D3 (or idle-capable D0) when the screen is off; wake sources = interrupts marked wake-capable in `_CRS`, armed by the driver | ACPI resource descriptors; KMDF S0-idle/wake settings |
| Entry/exit triggers | lid close / power key / idle timeout → standby; power key / lid open / input → resume. The button interfaces are those in PWR4 §3 | `poclass.h` |
| S4 (hibernate) | image written to disk, then system power-off; resume through the normal boot path | needs real power-off (PWR6) |

## 2. ASAHI CONTRACT (the evidence for what the hardware supports outside macOS)

| Item | Asahi |
|---|---|
| System sleep | **s2idle only**. There is no suspend-to-RAM path: no firmware or SoC sleep sequence, no PSCI `SYSTEM_SUSPEND` |
| CPU idle states | `WFI` (clock-gated, exit 1 µs, residency 1 µs) and `CPU PD` (deep WFI: `CYC_OVRD[25:24]=3` then WFI; core/cluster powered down by hardware; exit 10 µs, residency 10 ms; FP state lost, `cpu_pm_enter`). Both states are used for s2idle too |
| Devices | runtime PM per driver; PMGR power domains switch off when unused |
| Wake | SMC mailbox IRQ: power key and lid open in `wakeup_mode`, and a power-key press while suspended does not also produce `KEY_POWER`. Other wakes come from ordinary device IRQs |
| Before shutdown | `NTAP=0` (`apple_smc_enter_atomic`) |

So the best demonstrated non-macOS sleep on this SoC is: all devices runtime-suspended, CPUs
in deep WFI, SMC IRQ armed. That corresponds to Windows' S0 low-power idle, not to S3.

## 3. M1N1 CONTRACT (bench 6a9c2435)

| Item | Today | Needed for deeper sleep |
|---|---|---|
| PSCI functions | CPU_OFF, CPU_ON, CPU_SUSPEND, SYSTEM_OFF (= reboot to proxy, PWR6), MEM_PROTECT; **no SYSTEM_SUSPEND** | none for S0ix; SYSTEM_SUSPEND only for an S3-like path (rejected, §4) |
| CPU_SUSPEND states accepted | core standby (WFI) and cluster standby ("deep WFI" retention); the core power-down state is commented out "for testing"; cluster-off and system-retention are "not supported, pending an understanding" | power-down with context save/restore in EL2; the guest's vtimer and IPIs must still wake a powered-down core |
| Guest WFI | trapped to EL2 (HCR_TWI). Idle CPUs cost an EL2 round trip, and the physical core state is m1n1's choice | either stop trapping WFI for idle cores, or have m1n1 enter deep WFI on the guest's behalf |
| Interrupt routing | vGIC; device IRQs routed per line | SMC IRQ 403 → GSIV 962 (wake source, PWR4 §5) |

## 4. TRANSLATION

| Windows notion | PSCI / m1n1 | Apple hardware (Asahi) | Owner | Status |
|---|---|---|---|---|
| C1 (`_LPI` state 0, WFI) | `CPU_SUSPEND` standby, core level | WFI (clock-gated) | m1n1 (accepts) + Mu (`_LPI`) | m1n1 accepts the state; Mu does not return `_LPI` yet |
| C2 (`_LPI` state 1, power-down) | `CPU_SUSPEND` power-down, core/cluster level | deep WFI: `CYC_OVRD[25:24]=3` + WFI | m1n1: implement power-down with state save; Mu: `_LPI` with exit 10 µs and residency 10 ms (Asahi numbers, to be measured) | missing in m1n1 |
| S0 low-power idle ("Sleep" in Windows) | no extra PSCI call: all CPUs idle in C2, every device in D3 | s2idle as in Asahi | every driver line (D3 + wake) + AppleSmc (button/lid, wake IRQ) | partial: display-off idle works (S-a) |
| DRIPS / platform idle | — (no PSCI system-level idle state accepted) | no platform state known beyond s2idle | a PEP would own it | not planned for v1 |
| S3 (suspend-to-RAM) | `SYSTEM_SUSPEND` absent | DRAM self-refresh + SoC power-down sequence (AOP, PMU, DCP, SEP, memory controller) — not public, not implemented by Asahi | — | **rejected**: no documented hardware sequence; ARM64 Windows does not use S3 (HYPOTHESIS) |
| S4 (hibernate) | SYSTEM_OFF must really power off | SMC `MBSE` + PMU `shutdown_flag` | m1n1 (W2) | blocked on PWR6 decision |

What S0ix needs, in order (each step measurable on its own):
1. **Mu `_LPI` with C1 only**: the state m1n1 already accepts. Falsifiable: Windows' idle
   accounting shows C1 residency and nothing changes otherwise. Owner: Mu.
2. **m1n1 core power-down `CPU_SUSPEND`** (deep WFI) plus `_LPI` C2. Falsifiable: the SMC system-power
   key `PSTR` (a read) drops at idle versus step 1. Owner: m1n1 + Mu.
3. **Device D3 per line**: GPU, display, NVMe (ANS), USB, Wi-Fi, keyboard. Each line's own
   done-list.
4. **SMC wake** (PWR4 B3: NTAP + IRQ 962 + `ExclusiveAndWake`). Falsifiable: power key and
   lid open resume from screen-off standby.
5. **"Sleep" as a user-visible state**: `powercfg /a` lists S0 low-power idle, a
   `powercfg /sleepstudy` report exists, lid close enters standby.

## 5. WHAT IS STILL UNKNOWN

- Whether Windows offers "Sleep" at all without a PEP on this platform: read `powercfg /a` in
  PWR-R2. This needs no change.
- The real exit latency and power of deep WFI under EL2 (the Asahi numbers are bare-metal).
- How m1n1 keeps a guest's vtimer and IPI wake working for a powered-down core.
- Which device lines can enter D3 and wake again today (owned by each line).
- The MS Learn Modern Standby / PEP requirements for ARM64 (DOWNLOADS WANTED).

## PORTABILITY

- Idle states are per core type. The deep-WFI register (`CYC_OVRD`) and the latencies belong
  in m1n1's per-SoC CPU tables, and Mu's `_LPI` values are generated from the same table; no
  literal in the DSDT source.
- PSCI power_state encodings are a shared contract: Mu must emit exactly the values m1n1's
  `valid_idle_states[]` accepts. A generator plus a test across both (future) keeps them in
  step on M2+.
- The SMC wake source is the same mailbox IRQ on every Apple SoC. Only its AIC number changes
  (ADT).
