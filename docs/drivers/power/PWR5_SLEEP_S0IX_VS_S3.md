# PWR5 — sleep on J313: S0 low-power idle vs S3 (design note, no code)

Status: design only (2026-11-17). Extends the stage table in PWR2 §4 (S-a … S-e) with the
contracts behind each stage. Nothing here is implemented or measured.

## Sources inspected

- m1n1 bench 6a9c2435 `hv_psci.c`: the PSCI capability set and `valid_idle_states[]`.
- Asahi `drivers/cpuidle/cpuidle-apple.c`, `macsmc-input.c` (`wakeup_mode`), `macsmc.c`
  (`apple_smc_enter_atomic`).
- Mu MUCPC001/MUSMC001: FADT flags; DSDT `_LPI` (commented out).
- WDK `poclass.h` / `batclass.h` for the button/battery side.
- Microsoft Learn, read 2026-11-17 (round 2), cited as [MS-n]:
  - [MS-1] https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/modern-standby
  - [MS-2] .../device-experiences/modern-standby-vs-s3
  - [MS-3] .../device-experiences/prepare-hardware-for-modern-standby
  - [MS-4] .../device-experiences/modern-standby-wake-sources (updated 2025-04-15)
  - [MS-5] .../device-experiences/modern-standby-sleepstudy
  - [MS-6] .../device-experiences/modern-standby-firmware-notifications
  - [MS-7] https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/overview-of-the-power-management-framework
    and .../device-power-management-reference
- Linux `drivers/acpi/processor_idle.c` (master): the LPI enter path accepts only FFH entry
  methods.
- Not reachable: the ACPI 6.5 spec on uefi.org (HTTP 403), Arm DEN0048 (FFH spec; the page
  returned only a title), Linux `arch/arm64/kernel/cpuidle.c` (404/429). Statements still
  resting on memory are labelled HYPOTHESIS.

## 1. WINDOWS CONTRACT

| Item | Contract | Basis |
|---|---|---|
| Sleep model on ARM64 | Modern Standby "uses the S0 low power idle model" [MS-1]; wake-source behaviour is "consistent across all Modern Standby PCs, regardless of processor architecture (x86, x64 or Arm)" [MS-4]; on low battery, Windows "will hibernate (x86) or shut down (Arm)" [MS-1]. No page read says that Arm cannot use S3. | Modern Standby on Arm: **cited**. "Arm has no S3": still a HYPOTHESIS. The S3 rejection (§4) stands on the m1n1/hardware evidence alone |
| Enabling | FADT `LOW_POWER_S0_IDLE_CAPABLE` (set in Mu today); `powercfg /a` then lists "Standby (S0 Low Power Idle)" if no other blocker. Switching between S3 and Modern Standby "cannot be done by changing a setting in the BIOS" [MS-1/2] | The FADT flag is not named on any MS page read (ACPI spec unreachable): flag from Mu source, Windows behaviour a HYPOTHESIS; `powercfg /a` recorded in PWR-R2 |
| Firmware notifications | optional: a device with `_CID` "PNP0D80" and a `_DSM` receives display-off / sleep-entry notifications [MS-6] | needed only if firmware must act on entry/exit; not planned |
| CPU idle | processor idle states from `_LPI` (ACPI 6.x) with FFH entry methods: PSCI `CPU_SUSPEND` power_state values, or 0xFFFFFFFF = WFI | Linux accepts only FFH LPI entry methods (`acpi_idle_lpi_enter`, cited). The WFI encoding and **Windows' use of `_LPI` on Arm** are HYPOTHESES: the only MS statement read is "Windows continually manages the power state of the CPUs" [MS-3]. PWR-S1 is the falsifying run |
| Platform idle (DRIPS) | "The SoC vendor provides a power engine plug-in (PEP)"; "For Intel based SoCs, the PEP is provided inbox" [MS-3]. The lowest SoC power state is DRIPS [MS-3]. Device drivers are the power policy owners under PoFx, and a driver "can change performance states without assistance from the platform extension plug-in" [MS-7]. SleepStudy reports hardware DRIPS "on Intel and Qualcomm SoC-based Windows PCs only" [MS-5] | Cited: the PEP is SoC-vendor supplied, and only Intel's is inbox, so J313 has none. **Not stated anywhere**: that a PEP is mandatory for Modern Standby. Expected consequence (HYPOTHESIS): S0ix works without DRIPS accounting; SleepStudy shows software residency only |
| Devices in standby | every device in D3 (or idle-capable D0) when the screen is off; wake sources = interrupts marked wake-capable in `_CRS`, armed by the driver | ACPI resource descriptors; KMDF S0-idle/wake settings |
| Entry/exit triggers | lid close / power key / idle timeout → standby; power key / lid open / input → resume. "All Modern Standby PCs must ensure the power button can always send a wake interrupt to the SoC" [MS-4]; lid switch types "are treated similarly by Windows" [MS-4]. No page read names a required ACPI ID (PNP0C0C/PNP0C0D/ACPI0011) or `GUID_DEVICE_LID` | Power-button wake is a **cited requirement**, so PWR4 B3 (SMC IRQ 962 wake-capable + NTAP) is mandatory for Modern Standby, not optional. The interface for a non-ACPI lid remains a HYPOTHESIS |
| Measurement | `powercfg /sleepstudy` (HTML report: "% LOW POWER STATE TIME", drain rate) [MS-5] | cited; per-CPU idle counters (`% C1 Time`) are not documented on the pages read |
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
   accounting shows C1 residency and nothing changes otherwise. Owner: Mu. **Built as
   MULPI001; run sheet PWR-S1.**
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
  PWR-R2. This needs no change. MS pages do not call the PEP mandatory; they also do not say
  it is optional for Arm.
- Whether Windows parses `_LPI` on Arm and whether 0xFFFFFFFF is the WFI encoding: PWR-S1
  (Mu MULPI001, built: FD `6107715b…593c`) answers both with event 55 and the C1 counters.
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
