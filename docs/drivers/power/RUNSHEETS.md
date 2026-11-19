# PWR run sheets — first hardware checkpoints (preregistration drafts)

Order is the safest first. PWR-R1 and PWR-R2/R3 never write an SMC key, never change
charging, never touch NVRAM / PMU NVMEM, and (revision 2, after the bench review of 2026-11-17)
**never send an RTKit management message**: no IOP/AP power state, no HELLO reply, no STARTEP,
no quiesce. Each run gets an `investigation/EXPERIMENTS.md` BEFORE entry (ID, UTC, hashes) from the
bench owner at run time; these sheets carry the hypothesis, single variable, checkpoint, failure
criterion and recovery.

Package: `.local/handoff/night-20261117/drv-power-pkg-PWR-SMC-0.1.0.3/` in this worktree, built
from branch `claude/driver-power-934be9` (CHANGES row PWR1-APPLESMC-V1.3):
AppleSmc.sys `abcdc2cc449593844d86757df890a5505067e91816815378e55ff63e7ded7d7e`,
AppleSmc.inf `546f1df48bf1259297acdef3eac2f4e8adebbe51309348c9baba6a94d34b08b6`,
applesmc.cat `637f16cc2fce3a8304625c3b6bc6253db63a276dc82e85c32aef6010c7b80b51`,
signer 35F48BAE, DriverVer 0.1.0.3. 0.1.0.0–0.1.0.2 are superseded (0.1.0.2 woke the SMC with the
RTKit handshake at every D0 and quiesced it at every D0Exit).

Images: m1n1 = the bench standard 6a9c2435 (`54c329a4`) **unchanged** for R1-R3 (SMC mailbox and
SRAM are inside the `/arm-io` pass-through, `add_tracer(..., TraceMode.OFF)` / `map_arm_io_ranges`;
v1 needs no IRQ route). Mu for R2/R3 = **MUSMC001** `J313_EFI-musmc001.fd`
`9eb5958b289898536f8ee47dd51b59fe4c4477cc784207982207241bc7ae62ae` (= MUCPC001 + Device SMC0 only;
DSDT disassembly diff adds SMC0 and removes nothing; build record `MUSMC001/BUILD-INFO.txt` in the
Mac offload directory, path in the night report). R1 uses the bench MUCPC001. Recovery for
everything: bench pair 6a9c2435 + MUCPC001.

## What touches the SMC coprocessor, and why (evidence)

| Message / action | Effect on the coprocessor | Who sends it in this line |
|---|---|---|
| Passive register reads (ASC CPU_CONTROL +0x44, CPU_STATUS +0x48, mailbox A2I/I2A CONTROL) | none | R1 |
| Popping a message from the I2A FIFO | consumes firmware output nobody else reads today | R1 (before its probe, max 64), AppleSmc (replies, syslog/ioreport while live) |
| SMC `READ_KEY` (ep 0x20, cmd 0x10, size ≤ 4) | key read, answer in the reply | R1, AppleSmc (live mode) |
| ioreport/syslog echo acks (ep 4 / ep 2) | acknowledges a firmware message the SMC sent ("must be ACKed or the co-processor will hang", Asahi `rtkit.c`) | AppleSmc only when such a message arrives |
| RTKit mgmt `SET_IOP_PWR(INIT 0x220)`, `HELLO_REPLY`, EPMAP replies, `STARTEP`, `SET_AP_PWR(ON)`, SMC `INITIALIZE` | AP-side session (re)start | **nobody by default**; AppleSmc only with `AllowRtkitWake=1` (not set by the INF, not in R2) |
| RTKit mgmt `SET_AP_PWR(QUIESCED)` + `SET_IOP_PWR(QUIESCED)` | AP session ended; Asahi `rtkit.c:13`: QUIESCED = "running but no communication" | AppleSmc only on device **removal** of a session it woke itself (never in R1/R2) |
| SMC `WRITE_KEY` / `RW_KEY` | key write | nobody (W1–W6 need the user's yes) |

Evidence for the removal-only quiesce of a self-woken session: Asahi `drivers/mfd/macsmc.c:394-436`
registers `apple_smc_rtkit_shutdown` (→ `apple_rtkit_quiesce`) as a devm action, i.e. on driver
unbind only — macsmc has no suspend and no shutdown callback; m1n1 `src/dcp.c:892-896` (desktops)
does `smc_init` (full wake) → GPIO writes → `smc_shutdown` (`rtkit_quiesce`) before chainloading,
and Linux then wakes the SMC again in `macsmc` probe. On J313 m1n1 never opens the SMC, so what
iBoot leaves is what Windows inherits today; R1 records it without changing it.

## PWR-R1 — SMC census that leaves the coprocessor as found (0 extra boots, operator: none)

WHY THIS HYPOTHESIS:
1. On J313 nothing after iBoot opens the SMC (m1n1 `dcp.c` SMC use is desktop-only), so whether
   the SMC endpoint 0x20 answers a plain request without any AP-side RTKit handshake decides
   whether AppleSmc can work without ever changing the coprocessor's power/session state.
2. Key sizes, BCF0 layout (B0RM byte order), AC-n/AC-i, CHWA vs CHLS and the initial NTAP value
   decide the driver table; only the live SMC can tell.

- **Hypothesis.** A `READ_KEY "#KEY"` on endpoint 0x20, with no other message before it, is
  answered within 500 ms; the battery keys of PWR1 §1.3 answer `READ_KEY` with their table sizes.
- **Single variable.** One read-only proxy script before the normal standard launch. No image,
  Mu, m1n1 or package change.
- **Exact messages sent** (`tools/smc_census.py`, schema `apple-smc-census/2`; host-tested: the
  transport refuses anything else, also under `python -O`):
  - live endpoint: `1 + 48 + 1 = 50` messages, all endpoint 0x20, cmd `READ_KEY` 0x10, size 1–4:
    probe `#KEY`/4 (id 15), the 48 `VALUE_KEYS` reads (ids 1–14 rolling; BCF0 twice, size 1 and 4),
    end check `#KEY`/4 (id 15);
  - endpoint not live: exactly **1** message (`#KEY`/4, id 15), then nothing.
  - **rev 3 (2026-11-17, needs the architect's acceptance):** in addition, for every RTKit system
    request the tool pops while draining or waiting, one ack:
    - a `SYSLOG_LOG` (endpoint 2, type 5) or an `IOREPORT` type 0x8/0xc (endpoint 4);
    - the ack is the received message echoed unchanged on the same endpoint;
    - no reply for anything else.
    
    Reason: popping such a request without its ack can hang the co-processor. Asahi
    `rtkit.c` `apple_rtkit_ioreport_rx` says "must be ACKed or the co-processor will hang", and
    `apple_rtkit_syslog_rx_log` ends with `apple_rtkit_send_message(rtk, EP_SYSLOG, msg)`; m1n1
    `rtkit.c` does `asc_try_send` of the received message. Rev 2 drained up to 64 waiting
    messages and could have dropped such a request. The ack is a separately gated path
    (`Mailbox._ack`: only the message just received, only those types), host-tested, and listed
    in `acked` in the receipt. With no such request waiting, the message set is exactly rev 2.
  - Never: endpoint 0 (RTKit management), INITIALIZE (0x17), GET_KEY_INFO (needs the shared
    buffer), writes 0x11/0x20, ASC `CPU_CONTROL` writes, `stop()`.
  - The tool does **not** import `m1n1.setup` (its import calls `PMU(u).reset_panic_counter()`
    twice — an SPMI NVMEM write); it connects like `run_uefi.py` (proxy + bootstrap + utils).
  - PMU: SPMI `EXT_READL` of boot_stage `0x9f01`, error_counts `0x9f02`, boot_error_stage
    `0x9f03`, shutdown flag byte `0x9f0f`, pm_setting `0xd001`, rtc_offset `0xd100`(6) — reads only.
- **Preconditions.** Bench free and released to this line; machine at `Running proxy` (check the
  proxy/vUART endpoints first, AGENTS rule); no guest running; charger state recorded; disk gate ≥ 6 GiB.
- **Command** (bench env from `~/.config/agx-bench.env`, never written into tracked files):
  ```bash
  M1N1DEVICE="$AGX_PROXY_PORT_A" python3 tools/smc_census.py --out .local/experiments/PWR-R1/smc-census.json
  ```
  then `shasum -a 256` of the receipt into the ledger, then the normal standard launch (bench m1n1 +
  MUCPC001, no AppleSmc package) to SSH as a control.
- **Expected checkpoint.** `endpoint_live: true`; `end_check_ok: true` (the SMC still answers a read
  after the census, same `#KEY` value); key values for BUIC (≈ menu-bar %), B0AV, CHIS, NTAP, MSLD,
  bHLD; `sent` list = 50 READ_KEY; `asc_cpu_control_after == passive.asc_cpu_control`; PMU cells
  read; normal launch reaches SSH.
- **If `endpoint_live: false`.** Not a failure of the run: it proves the SMC needs an AP-side wake
  to answer. Then R2 as written reports "not connected" (driver default) and a separate decision is
  needed whether AppleSmc may perform the Asahi wake (`AllowRtkitWake=1`) — with the message list
  above and the evidence for leaving that session awake until removal.
- **Failure criteria.** SMC crash (Mac reboots by itself within seconds, Asahi); `end_check_ok`
  false; any register write other than A2I SEND0/SEND1 in the receipt (impossible by
  construction).
- **Recovery.** The census changes no SMC state, so none is needed; proxy reboot if the launcher
  refuses because of proxy marker state.
- **Optional R1-bis (same sitting, 0 extra boots).** After the normal launch reaches SSH, do the
  usual Windows restart (watchdog path) and run the census again at the proxy **before** any
  launcher run: the PMU `error_counts` delta says whether a watchdog restart is logged as a panic
  (PWR2 §1.2). The previous launcher run does not reset the counter (`run_uefi.py` does not import
  `m1n1.setup`); proxyclient `tools/run_guest.py`/`reboot.py` would.
- **Evidence.** `.local/experiments/PWR-R1/smc-census.json` (+ sha256), proxy log, launch log.

---

## PWR-R2 — Windows battery visible (1 boot, operator: none)

> **2026-11-18:** EXP2607 showed the SMC endpoint is not live without a wake. So R2 and R2b
> (both live-attach only) would see "no battery". Their battery criteria now run **inside the
> PWR-W0 boot**, right after the wake, with AppleSmc 0.1.0.9 (see PWR-W0 "Follow-ups that need
> nobody"). The sections below stay as the reference for the commands and criteria.

WHY THIS HYPOTHESIS:
1. PWR-R1 shows endpoint 0x20 answers reads without any AP-side handshake and the key sizes match
   (prerequisite; do not run R2 before R1 passes with `endpoint_live: true`).
2. `/arm-io` is passed through wholesale by m1n1 (`hv_autonomous_runtime.c map_arm_io_ranges`,
   proxyclient `map_hw` of `/arm-io` ranges), so the mailbox page and SRAM in SMC0 `_CRS` are
   guest-accessible without any m1n1 change.

- **Hypothesis.** With `ACPI\APPL0008` in the DSDT and AppleSmc 0.1.0.3 bound, the driver attaches
  live (reads only), probes the battery keys by reading them, and Windows shows a battery whose
  percentage matches BUIC.
- **Exact messages AppleSmc 0.1.0.3 sends** (default; `AllowRtkitWake` absent):
  - D0Entry (first): `READ_KEY #KEY`/4 (id 15). If unanswered in 500 ms: nothing more, device stays
    started with "no battery", telemetry `LastStartStatus = STATUS_DEVICE_NOT_CONNECTED`.
    If answered: one `READ_KEY` per battery-table key of size ≤ 4 (BCF0 at 1, then 4 if refused)
    = 26–27 reads, then the first poll.
  - Runtime: every 5 s one `READ_KEY` per usable key (≤ 26); every 100 ms the mailbox is drained;
    ioreport 0x8/0xc and syslog LOG messages are echoed (only if the SMC sends them).
  - Battery class queries: `READ_KEY` of the same keys; strings (BMDN/BMSN/BMDT) are not read in live
    mode (no shared buffer) — fixed fall-back names.
  - D0Exit / Dx / system shutdown / restart: **nothing** (the tick stops).
  - Device removal: nothing in live mode (quiesce only for a session the driver woke itself, which
    needs `AllowRtkitWake=1`).
  - Never: RTKit management messages, INITIALIZE, GET_KEY_INFO, key writes.
- **Single variable.** The Mu FD: MUSMC001 instead of MUCPC001 (built, hash above). The package
  is staged in the previous boot and is inert without the devnode (checked).
- **Stage (previous normal boot, SSH):**
  ```powershell
  pnputil /add-driver C:\stage\PWR-SMC-0.1.0.3\AppleSmc.inf /install
  Get-PnpDevice -InstanceId 'ACPI\APPL0008*' -ErrorAction SilentlyContinue   # expect nothing
  ```
- **Run.** Reboot with MUSMC001 (`AGX_MU_FD` = `J313_EFI-musmc001.fd`, m1n1 unchanged). Then over SSH:
  ```powershell
  Get-PnpDevice -InstanceId 'ACPI\APPL0008*' | Format-List Status,Problem,Class,FriendlyName
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0008\0\Device Parameters" /v SmcTelemetry
  Get-CimInstance Win32_Battery | Format-List EstimatedChargeRemaining,BatteryStatus,EstimatedRunTime
  powercfg /batteryreport /output C:\stage\pwr-r2-battery.html
  powercfg /a
  ```
  Decode `SmcTelemetry` with the `APPLESMC_TELEMETRY` layout (`windows/include/applesmc_ioctl.h`).
- **Expected checkpoint.** Status OK, Class Battery; telemetry Magic `SMC1` Version 2, RtkPhase 4
  (READY), RtkFlags has 0x200 (LIVE) and not 0x400 (WOKEN), RtkFault 0, KeysUsable ≥ 20,
  BatteryTag ≠ 0, AllowRtkitWake 0; `EstimatedChargeRemaining` = BUIC ± 1; BatteryStatus
  2 (AC) / 1 (discharging) matching the charger; design capacity ≈ 49.9 Wh (B0DC × 3 × 3.8 V);
  `powercfg /a` output recorded (S0 low-power idle question, PWR1 §9.6).
- **Failure criteria.** Code 10 / 31 (INF or resources), LastStartStatus ≠ 0 (0xC000009D = not
  live, contradicting R1), RtkFault 7 (three consecutive read time-outs), Win32_Battery empty while telemetry
  READY (miniport issue), any bugcheck (m1n1 BUGCHECK print).
- **Recovery.** `pnputil /remove-device` of the APPL0008 devnode and
  `pnputil /delete-driver oemNN.inf /uninstall /force`, then boot the bench-standard FD (the device
  disappears with the FD). An SMC crash reboots the Mac by itself → recovery as usual.
- **Evidence.** Telemetry hex, battery report, `powercfg /a`, device status, m1n1 log.

## PWR-R3 — AC unplug / replug (same boot as R2, operator: 2 actions, ~1 min)

WHY THIS HYPOTHESIS: the 5 s poll re-reads CHIS/CHCE and calls `BatteryClassStatusNotify` on a
power-state change (`smc_battery_status_changed`, host-tested); NTAP is not needed for that.

- **Operator.** Unplug the charger, wait 15 s, replug, wait 15 s (times called out over chat).
- **Check.** `Get-CimInstance Win32_Battery` BatteryStatus flips 2 → 1 → 2 within ≤ 10 s each;
  telemetry PowerState bit0 follows; Rate sign negative on battery, positive when charging
  (records B0AP sign convention for PWR1 §9.3).
- **Failure.** No flip after 15 s ⇒ CHIS/CHCE semantics differ (read the raw block); not a safety
  issue.

## PWR-R2b — battery class complete: AppleSmc 0.1.0.4 (package swap + 1 reboot in the R2 profile, operator: none)

WHY THIS HYPOTHESIS:
1. MS Learn "DispatchSystemControl routine of a battery miniclass driver": miniclass drivers
   "must support Windows Management Instrumentation (WMI)" through `BatteryClassSystemControl`,
   and the QueryWmiDataBlock callback "must call the BatteryClassQueryWmiDataBlock routine"
   (win32 batclass page). 0.1.0.3 does not, so `Win32_Battery` and `powercfg /batteryreport`
   may come back empty even with a correct miniport. 0.1.0.4 does (PWR3 §2).
2. MS Learn `BATTERY_INFORMATION`: Alert1 is the low/critical alert and Alert2 the warning/low
   alert. Under either reading Alert2 is the higher threshold. 0.1.0.3 had them the other way
   round (7 %/4 %); 0.1.0.4 reports 4 %/7 %.

- **Precondition.** PWR-R2 ran on MUSMC001 with 0.1.0.3 and pinned SSH is alive in that boot.
  R2b replaces only the package (the R54 series pattern: evidence first, then the next
  hash-verified package). If R2 did not reach `RtkPhase 4`, R2b is not run (its variable cannot
  be observed).
- **Single variable.** AppleSmc 0.1.0.3 → 0.1.0.4. Mu stays MUSMC001 and m1n1 stays the bench
  6a9c2435. 0.1.0.4 = 0.1.0.3 plus battery-class WMI, plus the alert order, plus `Rate` =
  `BATTERY_UNKNOWN_RATE` in relative mode (inactive when BNCB/B0FC/B0DC/B0RM are read). The core
  was moved into the tested common code with no behavioural change otherwise.
- **SMC message set: identical to R2.** No new key, no write, no management message. WMI only
  re-serves the cached view through battc.
- **Package** `.local/handoff/night-20261117/drv-power-pkg-PWR-SMC-0.1.0.4/` (built on the
  builder, /W4 /WX + Code Analysis 0 warnings, InfVerif VALID, test-signed 35F48BAE):
  - `AppleSmc.sys` `130049bc7e81f1cc296269dc18d31530f90d6e80b10ef00139139189e67152d2`
  - `AppleSmc.inf` `3d8f70e4c9c90ca272a4359067be071f16ad302a2d880174e7fdca4de602db70` (DriverVer 0.1.0.4)
  - `AppleSmc.cat` `cef020e3fcbf4ade4e5f87a137462d29f56b4c48f7dae955eead1a0f66bac6db`
  - `AppleSmc.pdb` `9ad57b3365938c9475a4c322d2d028a3576f126b2c5870d72878175d21c0f27b`
  Verify the hashes after copying to the guest, before installing.
- **Run (SSH, R2 boot):** collect the R2 evidence first, then
  ```powershell
  pnputil /enum-drivers | Select-String -Context 0,6 AppleSmc     # note oemNN for 0.1.0.3
  pnputil /delete-driver oemNN.inf /uninstall /force
  Get-FileHash C:\stage\PWR-SMC-0.1.0.4\* -Algorithm SHA256
  pnputil /add-driver C:\stage\PWR-SMC-0.1.0.4\AppleSmc.inf /install
  Get-PnpDevice -InstanceId 'ACPI\APPL0008*' | Format-List Status,Problem,DriverVersion
  ```
  then reboot once on the same profile (MUSMC001), so that the driver starts at boot as in R2,
  and run the R2 collection block again, plus:
  ```powershell
  Get-CimInstance -Namespace root\wmi -ClassName BatteryStatus | Format-List *
  Get-CimInstance -Namespace root\wmi -ClassName BatteryStaticData | Format-List *
  Add-Type -AssemblyName System.Windows.Forms; [System.Windows.Forms.SystemInformation]::PowerStatus
  ```
- **Expected checkpoint (all must hold):**
  - device Status OK, DriverVersion 0.1.0.4; telemetry as in R2 (READY, LIVE, not WOKEN);
  - **percentage**: `Win32_Battery.EstimatedChargeRemaining` and
    `PowerStatus.BatteryLifePercent × 100` = telemetry `Percent` (BUIC) ± 1;
  - **rate**: `root\wmi BatteryStatus.DischargeRate` (mW) = |telemetry `Rate`| ± 5 %,
    `Discharging` = 1 with `ChargeRate` = 0 on battery, and the converse on AC while charging;
  - **AC state**: `PowerStatus.PowerLineStatus` = `Online` exactly when telemetry PowerState
    bit 0 (CHIS) is set; `BatteryStatus.PowerOnline` agrees;
  - `BatteryStaticData.DesignedCapacity` ≈ 49 932 mWh (B0DC × 3 × 3.8 V),
    `DefaultAlert1` < `DefaultAlert2`;
  - `powercfg /batteryreport` lists one battery with design/full capacity.
- **Failure criteria.** Code 10/31, any bugcheck, the root\wmi classes empty while telemetry is
  READY (WMI wiring defect: roll back to 0.1.0.3), a percentage mismatch > 1, an AC state that
  disagrees with CHIS.
- **Recovery.** As in R2 (remove devnode + `delete-driver`, bench FD). 0.1.0.3 stays in the
  handoff directory as the previous package.
- **Evidence.** The R2 block, the three WMI/PowerStatus dumps, the battery report, telemetry hex.

## PWR-S1 — sleep step 1: CPU `_LPI` with one WFI state (Mu MULPI001, 1 boot, operator: none)

WHY THIS HYPOTHESIS:
1. The bench DSDT defines `PLPI`/`CLPI` but every `_LPI` method is commented out, and its WFI
   entry method is a null SystemMemory register. Windows therefore gets no ACPI idle-state
   description for any CPU (PWR5 §3).
2. Linux `drivers/acpi/processor_idle.c` accepts only `ACPI_CSTATE_FFH` entry methods for LPI
   states on Arm (`acpi_idle_lpi_enter` returns `-EINVAL` otherwise). MULPI001 uses
   `Register (FFixedHW, 0x20, 0, 0xFFFFFFFF, 3)`: WFI in the Arm FFH convention. That convention
   is from memory of Arm DEN0048; the spec page was not reachable tonight. As a plain WFI it
   causes no PSCI call and needs no m1n1 change.

- **Hypothesis.** With `_LPI` returning a single enabled WFI state, Windows' processor driver
  takes ACPI LPI as its idle-state source for all 8 CPUs. Behaviour is otherwise unchanged:
  same WFI trapped by m1n1, same residency.
- **Single variable.** Mu FD MUCPC001 → MULPI001 (= MUCPC001 + `LPC1` package + 8 `_LPI`
  methods, behind `J313_LPI_C1`). m1n1 stays the bench 6a9c2435; no driver package changes.
  Independent of the SMC line (no SMC0 device in this FD).
- **Baseline (now, any normal bench boot, read-only):**
  ```powershell
  Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-Processor-Power';Id=55} -MaxEvents 8 | Format-List Message
  typeperf "\Processor Information(*)\% C1 Time" "\Processor Information(*)\C1 Transitions/sec" "\Processor Information(*)\% C2 Time" -si 1 -sc 30 -o C:\stage\pwr-s1-base.csv
  ```
- **Run.** Boot MULPI001 through the normal launcher, then run the same two commands into
  `pwr-s1-lpi.csv`, followed by the standard post-exp perf gate.
- **Measurable criterion (all must hold):**
  1. Event 55 for each CPU names an LPI/ACPI idle-state source with 1 state. Baseline: whatever
     the bench prints today, recorded verbatim.
  2. `C1 Transitions/sec` > 0 on every CPU at idle, and `% C1 Time` at idle ≥ the baseline − 5
     points.
  3. All 8 CPUs online, no bugcheck, perf gate within 2 % of the baseline.
  A pass falsifies "Windows ignores ACPI `_LPI` on this platform". It enables S2 (deep WFI as a
  second state, which needs m1n1 power-down `CPU_SUSPEND`).
- **Failure criteria.** Any bugcheck (`ACPI_BIOS_ERROR`, processor driver) or a boot hang, so
  the `_LPI` package is rejected. Event 55 unchanged, so Windows does not use `_LPI` here (that
  is a result, not a failure: S2 would then need another mechanism, e.g. a PEP).
- **Recovery.** Normal launcher with the MUCPC001 FD (BENCH-M1N1.json `standard_mu`).
  MULPI001 changes no persistent state.
- **Artifacts.** See `.local/handoff/night-20261117/drv-power.md` (MULPI001 FD + DSDT AML
  hashes, build info).
- **Readiness (re-checked 2026-11-18, unattended slot):**
  - Pair: m1n1 **6a9c2435** + Mu **MULPI001**
    `6107715b2cea96c71b1ab5d71b6ae023506efef3911d9b4d4cb7e3b6dab2593c` (re-hashed). DSDT AML
    `7bf3b075464c76369980cfdbe7471b02bcacc7e934c997e3636b3d3ec21a2397`.
  - MULPI001 = MUCPC001 + `LPC1` + 8 `_LPI`. No SMC0, so AppleSmc stays without a device, and
    no Wi-Fi function.
  - The **baseline must come from the same pair with MUCPC001** (6a9c2435 + MUCPC001), not
    from the Wi-Fi pair. The Wi-Fi pair has a different hypervisor and different PCIe exposure,
    so event 55 and the C-state counters are not comparable across pairs. So, two unattended
    boots: (a) GPU pair + MUCPC001, baseline commands; (b) GPU pair + MULPI001, S1 commands +
    perf gate.
  - **Conflict with tonight's bench state:** none in the artifacts. The bench is on the Wi-Fi
    pair after the soak, and both S1 boots relaunch the GPU pair (ordinary launcher change).
    The Wi-Fi checks of W0-prep apply (no `PCI\VEN_14E4` device on the GPU pair).
  - S1 and W0 must not share a boot: each has its own single variable. S1 uses MULPI001, not
    MUSMC001.
  - Stop conditions as above: any bugcheck, a boot hang (no SSH within the usual launch
    window), fewer than 8 CPUs, or perf gate > 2 % slower. Recovery: relaunch with MUCPC001.

### PWR-S1 complete run card (rev 2, 2026-11-19; unattended; operator: nothing)

- **Owner:** nothing to do and nothing to approve. Scope: a Mu FD swap only (ACPI tables). No m1n1
  change, no driver package, no SMC access (MULPI001 has no SMC0), no NVRAM/SPI/boot-policy write.
- **m1n1:** the bench's accepted GPU-pair image at the time of the slot, the **same image for
  both boots**: 6a9c2435 (contract v1, budget 59/12) today; c75cb1c7 (81c450e2 GPU flags,
  contract v2, budget 59/12) once the bench has validated v2 on the GPU pair. The ACPI change
  adds no stage-2 map and no route, so the budget gate stays 59/12.
- **One variable:** boot (a) Mu MUCPC001 → boot (b) Mu MULPI001. Nothing else differs.
- **Pre-check (both boots):** FD hash (MUCPC001 `d9fe3a34…` as in BENCH-M1N1.json; MULPI001
  `6107715b2cea96c71b1ab5d71b6ae023506efef3911d9b4d4cb7e3b6dab2593c`, or its archived copy in
  `.local/experiments/MU-ARCHIVE-20261118/`). No `ACPI\APPL0008` devnode in (b). AppleSmc may
  stay installed: without SMC0 it has no device.
- **Boot (a), baseline:** launch, SSH, quiet-guest gate, then the two baseline commands into
  `C:\stage\pwr-s1-base.csv`, plus:
  ```powershell
  Get-CimInstance Win32_Processor | Select NumberOfLogicalProcessors
  powercfg /a > C:\stage\pwr-s1-base-sleepstates.txt
  ```
  Host: there is no per-call PSCI counter in the bench m1n1 (calls are deliberately not
  logged). If the m1n1 line has provided one (PWR8 §0 request), read it before and after the
  30 s sample. Otherwise note "PSCI calls not measured".
- **Boot (b), S1:** the same commands into `pwr-s1-lpi.csv` / `pwr-s1-lpi-sleepstates.txt`,
  the same PSCI counter reads if available, then the standard post-exp perf gate.
- **PASS:** criteria 1–3 above. If a PSCI counter is available, CPU_SUSPEND calls must not
  rise against boot (a). A rise means Windows turned the FFH WFI state into PSCI calls. That is
  a result: S1 then depends on m1n1 `fix/psci-affinity-init`. Record it and stop the S-line until
  that fix is hardware-checked (PWR8 §0).
- **Stop:** bugcheck, boot hang (no SSH in the launch window), fewer than 8 CPUs, perf gate
  > 2 % slower.
- **Recovery:** relaunch the same m1n1 with MUCPC001. MULPI001 leaves no persistent state. If
  SSH does not come back, use the usual AT_PROXY recovery to the GPU pair.
- **Evidence:** both CSVs, event 55 text (8 CPUs × 2 boots), `powercfg /a` both boots, host
  PSCI counters (if available), perf-gate output, FD hashes.


## PWR-E1 — SMC mailbox interrupt + lid / power key (B3 plumbing, NTAP not written)

WHY THIS HYPOTHESIS:
1. Microsoft Learn ("Modern Standby wake sources"): "All Modern Standby PCs must ensure the
   power button can always send a wake interrupt to the SoC". The SMC mailbox recv-not-empty
   line (AIC 403, level) is the only SMC interrupt, and today it does not reach the guest: the
   bench m1n1 has no route, and SMC0 `_CRS` has no Interrupt.
2. The bench m1n1 already forwards level lines with the right semantics (`hv_irq_route_register`:
   mask on inject, unmask at guest EOI). ANS 960 and Apple input use it on the bench, so one
   more route (403 → 962) is the smallest change.
3. Asahi reads the lid/power-key state from `MSLD`/`bHLD` (macsmc-input). Those are reads, so
   lid and key reporting can be proven without the NTAP write (W1). NTAP only makes the same
   events arrive without polling.

**SMC messages added (all steps): none in E1-1…E1-3.** Before its first command, 0.1.0.9 sweeps up to 64 messages already waiting (RTKit management messages are only counted, never answered; a crash report faults the session and stops it before any send):
- stale SMC-endpoint replies are dropped and counted, so they cannot match a reused id;
- SMC notifications are kept;
- RTKit system requests are acked exactly as by 0.1.0.4's pump (an echo of SYSLOG_LOG / IOREPORT 0x8/0xc on their own endpoint). E1-4 adds `READ_KEY MSLD`/1 and
`READ_KEY bHLD`/4 per 100 ms tick (20 reads/s), only with `ButtonsEnabled=1`. Never a write,
NTAP, a management message or INITIALIZE.

**Rev 2 (2026-11-19): re-pinned to the launch-contract v2 line and 0.1.0.10.**
- **m1n1:** `HV_SMC_IRQ_ROUTE` is integrated on `integration/contract-v2` (eef16288, budget
  owner SMC: 0 maps, 1 route). The E1 image is built from 81c450e2 with the GPU-pair flags:
  - flag off = `c75cb1c76c078a06c20454dc5b81cc69e358102e16c4531d04b668e040dc5b2f`,
    bit-identical to the integration line's "gpu" build;
  - flag on = `489337563de8260f9b399d1028a3d8aa47ad9863e1258935bca7f339ae1eb1ed`;
  - path `.local/experiments/m1n1-power-v2-81c450e2/artifact/`.
- **Declared budget:** 59 maps / 13 routes (GPU pair 59/12 + the SMC route). Gate:
  `CONTRACT_BUDGET cp2 maps<=59 routes<=13`. The proxy client must be the 81c450e2 copy
  (`proxyclient` + `tools`, contract v2).
- **Starting state:** c75cb1c7 + MUSMC001 validated on the GPU pair (the v2 baseline; not yet
  run). The E1-1 variable becomes c75cb1c7 → 48933756. The b251bc15 images below are the v1
  line and are kept only as history.
- **Driver:** 0.1.0.10 replaces 0.1.0.9 in E1-2 (telemetry v4: the per-key report).
- **SMC wake:** every E1 boot needs a live SMC. W0/EXP2607 showed that live attach does not
  answer without a wake, so each boot needs the one-shot arm, and **E1 waits for the owner's
  answer to PWR8 Q-A** (wake at every boot), or for one attended yes per boot.

Artifacts (all hash-recorded, none run):

| Item | Path | SHA-256 |
|---|---|---|
| m1n1 flag on (`HV_SMC_IRQ_ROUTE=1`, branch `power/smc-irq-route` b251bc15) | `.local/experiments/m1n1-smcirq-b251bc15/m1n1-smcirq-on.macho` | `7d32800d2ba408d5594370fabc8ffed1a5904e4f1575975fc30b3e32e99511f2` |
| m1n1 flag off (control) | `…/m1n1-smcirq-off.macho` | `6a9c2435…209f` = bench image, bit-identical |
| Mu MUSMCIRQ001 (MUSMC001 + SMC0 `Interrupt (…, Level, ActiveHigh, ExclusiveAndWake) { 962 }`) | `pwdev-offload/MUSMCIRQ001/J313_EFI-musmcirq001.fd` | `ea496dc31b4fcb1551c4db7141e3458005839cdeb250008d499216bd04206c62` |
| AppleSmc **0.1.0.9** sys / inf / cat | `.local/handoff/night-20261117/drv-power-pkg-PWR-SMC-0.1.0.9/` | `82189237e5ac9821d72d294126d4a650366e48e9dabe20c246317b7e5c77449d` / `7206bbd20cb2fc38de5c6d90933a295d3f1e598569764345bf815c66c14318fe` / `32e848534aa68d9e0e1edf4bc954a000066e9c8eefd746f9c657c59120412b02` |
| ~~AppleSmc 0.1.0.8~~ | **do not stage** (wake-path review: superseded by 0.1.0.9; default-mode behaviour identical except that the servicing also continues after a non-crash fault) | `b53985ff…` |
| ~~AppleSmc 0.1.0.7~~ | **do not stage** (re-review N1a: a crash report or a stale MGMT message waiting before a session could fault it, and the fault was masked; fixed in 0.1.0.8) | `a24381cf…` |
| ~~AppleSmc 0.1.0.6~~ | **do not stage** (re-review N1/N2: the pre-command discard and the ring resets could drop RTKit requests that must be acked; fixed in 0.1.0.7) | `f56c41cd…` |
| ~~AppleSmc 0.1.0.5~~ | **do not stage** (cross-review review-applesmc-0105: interrupt lock before enable, interrupt attributes, stale handle after rebalance, stale ring, string I/O out of D0; all fixed in 0.1.0.6) | `f0c0423c…` |

Starting state: PWR-R2b passed (bench m1n1 6a9c2435 + MUSMC001 + AppleSmc 0.1.0.4). One variable per step.
Each step's recovery is the previous step's state.

| Step | Single variable | Pass criteria | Failure → |
|---|---|---|---|
| **E1-1** | m1n1 `6a9c2435` → `7d32800d` (flag on) | 1. host log has `HV: SMC mailbox IRQ 403 -> vINTID 962`. If it shows `route refused stage=3 … irq3=<v>`, the live ADT differs from 403: record it and stop the line. 2. Nothing else changes: the R2b block passes, perf gate within 2 %. The guest does not enable 962 yet, so the line stays masked | bench m1n1 |
| **E1-2** | AppleSmc 0.1.0.4 → 0.1.0.9 (`ButtonsEnabled` absent) | telemetry Version 3, `InterruptPresent 0`, `IsrCalls 0`, battery identical to R2b (same SMC message set; `discarded` = stale SMC replies waiting at attach, normally 0) | 0.1.0.4 package |
| **E1-3** | Mu MUSMC001 → MUSMCIRQ001 | 1. SMC0 resources list IRQ 962 and the device is OK. 2. `InterruptPresent 1`, `IsrCalls > 0`, `IsrMessages` within a few of `Commands`, `IsrSpurious` < 1 % of `IsrCalls`, `RingDropped 0`. 3. No interrupt storm: `IsrCalls` grows at most with the command rate (≈ 5 reads/s average) over 60 s idle. 4. The host m1n1 log shows no `dropping AIC IRQ`. 5. The R2b battery block passes and the perf gate is within 2 % | MUSMC001 |
| **E1-4** | device key `ButtonsEnabled=1` + `pnputil /restart-device` | 1. `pnputil /enum-interfaces /class {4AFA3D52-74A7-11d0-be5e-00A0C9062857}` (lid) and `{4AFA3D53-…}` (sys button) each list one enabled AppleSmc interface. 2. Telemetry `LidPresent 1`, `PwrPresent 1`, `ButtonReadErrors 0`. 3. **Operator:** close the lid ~5 s, open, then a short power-key press. Expect `LidChanges` +2, `PwrPresses` +1, `LidReported` +2 and `PwrReported` +1, i.e. Windows consumed every report | remove `ButtonsEnabled`, restart device |
| E1-5 | NTAP=1 (W1) | events without polling; wake from low-power idle | **not prepared: user decision W1** |

- **E1-4 guest power-plan precondition** (reversible, recorded before and after): with the
  default lid/power actions, a close or press would start sleep or shutdown. Sleep (S0 idle)
  is not ready (PWR5), and shutdown reboots to the proxy. Before E1-4:
  ```powershell
  powercfg /q SCHEME_CURRENT SUB_BUTTONS > C:\stage\pwr-e1-buttons-before.txt
  powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
  powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
  powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 0
  powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 0
  powercfg /setactive SCHEME_CURRENT
  ```
  Restore the recorded values afterwards. This is a guest power-plan change: it needs the
  bench owner's OK, like the WU pause.
- **Stage** (E1-2): replace 0.1.0.4 with 0.1.0.9 as in R2b (hash check, `delete-driver`,
  `add-driver /install`).
  **E1-4:** `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0008\0\Device Parameters" /v ButtonsEnabled /t REG_DWORD /d 1 /f`
  then `pnputil /restart-device "ACPI\APPL0008\0"`.
- **Evidence.** Host m1n1 log (route line, `dropping AIC IRQ` count), `SmcTelemetry` hex (v3
  layout `windows/include/applesmc_ioctl.h`), `pnputil /enum-interfaces` output, the powercfg
  before/after files, the perf gate.
- **What E1 does not show:** wake from low-power idle. That needs NTAP (W1) and PWR5 S0
  idle, and arming the device for wake is not implemented yet.

## PWR-W0 — first SMC RTKit wake from Windows (one-shot arm, AppleSmc 0.1.0.9) — rev 2

**APPROVED BY PAVEL (2026-11-18, relayed by the architect): "Разрешаю". For the next ATTENDED
session only, with Pavel at the machine.** The yes covers RTKit management messages, i.e. a
volatile session-state change of the SMC co-processor. It does **not** cover any key write,
NTAP, power-off, charge limit or clock (W1–W4 stay closed).

WHY THIS HYPOTHESIS:
1. EXP2607 (PWR-R1 rev 2): endpoint 0x20 was **not** live without a handshake (1 message sent,
   0 received). The battery path therefore needs the RTKit wake that Asahi (`apple_rtkit_wake`
   + macsmc probe) and m1n1 (`rtkit_boot` + `smc_init`) perform.
2. The independent wake-path review (`.local/handoff/night-20261117/review-applesmc-rtkit-wake.md`)
   found the handshake equal to both references message for message, with no key write and no
   persistent-state message. Its exit-path findings are fixed and RED/GREEN-tested in 0.1.0.9:
   - D1: servicing and quiesce do not depend on READY;
   - D2: no live probe before the wake;
   - D3: NO_HELLO aborts;
   - D4: per-stage budgets as Asahi;
   - D5: one-shot arm.

**Result and correction (2026-11-19).** W0 = EXP2734 PASS: wake, battery 100 %, online.
Open points:
- **Capacity was relative.** 17 of 27 keys were usable: 2 absent, 8 refused by the driver's key
  gate. Fixed in 0.1.0.10 (PWR7).
- **The T0+15 step did not quiesce.** `pnputil /disable-device` was refused ("Cannot disable
  critical system device"), so `RtkPhase 7` on hardware is still unproven. Any later wake run
  uses `pnputil /disable-device "ACPI\APPL0008\0" /force` or `/remove-device` +
  `/scan-devices` (PWR7 §4).
- **The W0 sheet's "KeysUsable ≥ 20" was an estimate, not a reference.**

### Profile (re-pinned 2026-11-18)

- **Runs on the GPU bench pair**, not on the Wi-Fi pair:
  - m1n1 **6a9c2435** (`BENCH-M1N1.json` accepted, built from 54c329a4);
  - Mu **MUSMC001** `9eb5958b289898536f8ee47dd51b59fe4c4477cc784207982207241bc7ae62ae` (unchanged,
    re-hashed 2026-11-18);
  - AppleSmc **0.1.0.9**: sys `82189237e5ac9821d72d294126d4a650366e48e9dabe20c246317b7e5c77449d`,
    inf `7206bbd20cb2fc38de5c6d90933a295d3f1e598569764345bf815c66c14318fe`,
    cat `32e848534aa68d9e0e1edf4bc954a000066e9c8eefd746f9c657c59120412b02` (re-hashed 2026-11-18).
- **Why not the Wi-Fi pair** (fab4356f + fd94b781):
  - The single variable must be the arm. MUSMC001 differs from the GPU-bench Mu MUCPC001 by
    exactly SMC0. No Wi-Fi-profile Mu carries SMC0.
  - The Wi-Fi pair's re-scan hazard does not exist on 6a9c2435: the `WIFI_PCIE_LINK` /
    `APCIE_ECAM_FN_SET` code is not in 54c329a4 (no symbol in its Makefile or src). The GPU
    pair neither trains the BCM4378 PCIe link nor exposes the chip's ECAM to the guest, so a
    `pnputil` re-scan (the AppleSmc install, `/restart-device`, `/disable-device`) cannot reach
    the Wi-Fi/Bluetooth firmware there.
  - INT-0b (EXP2613) hung at the ordered restart on an unrelated Wi-Fi BAR abort, so the
    integration image is not used either.
- **What the bench must check about Wi-Fi/Bluetooth in the W0 boot** (read-only, before the
  arm):
  - `Get-PnpDevice -PresentOnly | ? { $_.InstanceId -like 'PCI\VEN_14E4*' }` → **empty**: no
    BCM4378 function enumerated;
  - `Get-NetAdapter -Physical` lists no Wi-Fi adapter;
  - the m1n1 log has **no** `APCIE ECAM` line.
  
  If any of these shows the Wi-Fi chip, the wrong pair was launched: stop and relaunch the GPU
  pair.
- **Bench state change from tonight:** after the overnight Wi-Fi soak the bench is on the Wi-Fi
  pair. W0 needs a prior **unattended** relaunch onto the GPU pair with MUSMC001 (the W0-prep
  boot, below).

### W0-prep (unattended, before the session; operator none)

1. Launch the GPU pair with `AGX_MU_FD=J313_EFI-musmc001.fd` (`AGX_M1N1` = 6a9c2435, as
   `BENCH-M1N1.json`).
2. Copy the 0.1.0.9 package to `C:\stage\PWR-SMC-0.1.0.9\` and verify `Get-FileHash` against
   the three hashes.
3. `pnputil /add-driver C:\stage\PWR-SMC-0.1.0.9\AppleSmc.inf /install`. The device starts
   **unarmed**: one live probe `READ_KEY #KEY`, no answer expected (EXP2607).
4. Baseline receipt:
   - telemetry `Version 3`, `LastStartStatus 0xC000009D` (STATUS_DEVICE_NOT_CONNECTED),
     `RtkPhase 0`, `RtkFault 0`, `AllowRtkitWake 0`;
   - registry: no `RtkitWakeReceipt`.
   If the probe **is** answered (`LastStartStatus 0`, battery visible), the SMC is live without
   a wake. W0 is then unnecessary: report and stop.
5. Wi-Fi/BT checks above. SSH pinned. The bench stays in this boot for the session.

### Operator card (times are announced by the bench at the session; each step gets a one-minute notice in chat)

Pavel's part is to watch the screen, and only in the recovery case to use the power button. All
other steps are done by the bench over SSH.

| Clock | Who | Action | What Pavel sees |
|---|---|---|---|
| T−10 min | bench | checks: SSH alive, GPU pair + MUSMC001, 0.1.0.9 unarmed baseline, Wi-Fi/BT absent; host m1n1 log tail open | Windows desktop, no battery icon (or "no battery") |
| T−1 min | bench → Pavel | "Через минуту — пробуждение контроллера питания" | — |
| **T0** | bench | `reg add …\Device Parameters /v AllowRtkitWake /t REG_DWORD /d 1 /f`, then `pnputil /restart-device "ACPI\APPL0008\0"` | nothing changes on screen for ≤ 5 s |
| T0+0:30 | bench | read `AllowRtkitWake` (must be 0), `RtkitWakeStatus`, `RtkitWakeReceipt`, `SmcTelemetry` | **PASS:** a battery icon with a percentage appears in the taskbar |
| T0+1 … +10 | bench | R2/R2b battery checks in the same boot (below) | battery icon; the percentage matches the menu-bar value macOS last showed (±1 %) |
| T0+12 (optional R3) | bench → Pavel, 1-min notice | "В 12:00 выдерни зарядку; в 12:30 вставь обратно" | the battery icon switches to "on battery" and back within ≤ 10 s |
| T0+15 | bench | `pnputil /disable-device "ACPI\APPL0008\0"` (ReleaseHardware → quiesce: `SET_AP_PWR(0x10)`, `SET_IOP_PWR(0x10)`); read telemetry `RtkPhase 7` | battery icon disappears |
| T0+17 | bench | ordered Windows restart (watchdog reset, ≈ 17 s to the proxy), then the normal relaunch of the same pair | screen goes dark, the Mac restarts, Windows comes back. **The next boot does not wake again** (arm consumed): no battery icon, as before W0 |

**Stop criteria** (any one: the bench stops, does not re-arm, collects evidence, and runs the
recovery below if needed):
- `RtkitWakeStatus ≠ 0` or receipt `RtkFault ≠ 0`;
- `pnputil` hangs for more than 30 s;
- SSH is lost;
- the Mac resets without a Windows-initiated PSCI line in the host log.

### Recovery if the SMC stops answering — what Pavel does with his hands

The worst case, plainly:
- The SMC co-processor hangs or crashes during or after the wake.
- The Mac then either restarts by itself within seconds (firmware-controlled reboot) or freezes
  with a dark or frozen screen.
- **No setting is changed in the SMC or anywhere persistent:** the yes covers no write, and the
  arm is already consumed. So it cannot repeat on the next boot, and the next boot runs exactly
  as before W0.

1. **The Mac restarts by itself.** Pavel does nothing.
   - The bench sees: SSH drops with no Windows shutdown; no `PSCI SYSTEM_RESET` / `HV BUGCHECK`
     line in the m1n1 log; the proxy USB endpoints vanish and come back; the machine sits at
     `Running proxy`.
   - The bench relaunches the GPU pair with **MUCPC001** (no SMC0 device: no SMC access at all)
     and reports.
2. **Frozen** (no reboot, SSH gone, screen frozen or dark, and the bench reports no proxy within
   2 minutes; the bench announces this):
   - Pavel **presses and holds the power button (Touch ID key, top right) for 10 seconds**
     without letting go, until the screen is off and the keyboard backlight goes dark.
   - He releases, waits 5 seconds, then presses the power button **once, briefly** (≤ 1 s).
   - The Mac boots: Apple logo / iBoot → our m1n1 → `Running proxy`. The bench confirms in
     chat and relaunches with MUCPC001.
3. **The 10 s hold does nothing** (not expected; not verified for a hung SMC):
   - Pavel unplugs the charger and tells the bench.
   - He does not open the machine and does not try other key combinations.
   - The Mac will power off on its own when its protection or watchdog acts, or when the battery
     is empty. The bench and the architect decide the next step; nothing is lost on disk
     (Windows was idle).

**How we know the SMC is healthy again:**
1. The Mac boots to `Running proxy` after the power button (iBoot itself needs a working SMC).
2. The read-only census at the proxy answers: `endpoint_live: false` as in EXP2607 (as found)
   or `true`, plus the PMU cells `error_counts` / `boot_error_stage` for the record. Use rev 3
   (gated echo; its ack gate was confirmed by the cross-review), if the architect has accepted
   rev 3 by then; otherwise skip this step and rely on 1 and 3.
3. The next Windows boot with MUSMC001 + 0.1.0.9 unarmed shows `SmcTelemetry` `RtkFault 0`.
4. Charging works (charger LED / battery percentage rising in a later armed boot).

### PASS receipts (all must hold)

- Registry `Device Parameters`:
  - `AllowRtkitWake = 0` (consumed);
  - `RtkitWakeStatus = 0`;
  - `RtkitWakeReceipt` (APPLESMC_TELEMETRY v3): `RtkPhase 4` (READY), `RtkFault 0`;
    `RtkFlags` ⊇ `0x01|0x02|0x400` (HELLO, EPMAP, WOKEN) and contains neither `0x04` (NO_HELLO)
    nor `0x800` (STALE_PROBE); `RtkVersion` 11 or 12; `Shmem` in `0x23FE00000–0x23FEFFFFF`;
    `LastStartStatus 0`.
- Live `SmcTelemetry` at T0+5 min: `RtkFault 0`, `Timeouts 0`, `KeysUsable ≥ 20`,
  `BatteryTag ≠ 0`.
- At T0+15: after `/disable-device`, `RtkPhase 7` (QUIESCED) and `RtkFault 0`.
- No unexpected reset in the host log.

### Follow-ups that need nobody (same boot, right after PASS)

The session stays READY until T0+15. During T0+1…+10 the bench runs, unattended:
- **R2** collection block (device status, `SmcTelemetry`, `Win32_Battery`,
  `powercfg /batteryreport`, `powercfg /a`);
- **R2b** criteria, since 0.1.0.9 contains 0.1.0.4's WMI and alert fixes:
  - `Win32_Battery.EstimatedChargeRemaining` and `PowerStatus.BatteryLifePercent` = telemetry
    `Percent` ± 1;
  - `root\wmi BatteryStatus` populated, `DischargeRate` = |telemetry Rate| ± 5 %;
  - `PowerLineStatus` = CHIS;
  - `BatteryStaticData.DesignedCapacity` ≈ 49 932 mWh, `DefaultAlert1 < DefaultAlert2`;
  - battery strings (`BatteryDeviceName` via `powercfg /batteryreport`) now readable, thanks to
    the shared buffer.

Arm rules:
- These need no re-arm: same boot, same READY session.
- **A later boot needs a new arm** (one-shot), i.e. a second wake. W0's yes covers W0. Repeating
  the wake in later boots, attended or not, needs the architect's call after W0 PASS. The
  recommendation, if W0 passes cleanly, is yes for one armed boot per scheduled battery run,
  still one-shot and still with the receipt.
- An automatic wake on every boot is a separate decision (see the Pavel page) and is not
  implemented.

---

## PWR-B0 — battery in every launch on the standing profile (AppleSmc 0.1.0.11 + Mu with SMC0) — rev 1

**Authority:** owner decision 2026-11-19 ("сейчас займись power management … чтобы он работал
во всех запусках"), relayed by the architect as **Q-A = yes**: the SMC is brought up at every
boot. It does **not** cover Q-B…Q-F: no SMC key write (NTAP, charge limit), no real power-off,
no RTC, no PSCI_OFF_HOLD change.

WHY THIS HYPOTHESIS:
1. The standing m1n1 boots the SMC itself before guest entry. `pcie_wlan.c` calls `smc_init()`
   to write the Wi-Fi rail key and never quiesces it. EXP2753 log: `rtkit(smc): booting with
   version 12`, `pcie-wlan: rail on (SMC key 0x67503064 = 0x800001)`. So endpoint 0x20 is
   live at guest entry, and AppleSmc's live attach (one `READ_KEY #KEY`, no RTKit message)
   should answer. On the GPU pair (W0) m1n1 never touched the SMC; there the probe got no
   answer (EXP2607, EXP2727).
2. W0 (EXP2734) showed that this driver's key/battery path and Windows' battery class work once
   the SMC answers: battery 100 %, online. 0.1.0.10/0.1.0.11 remove the read defect that made
   capacity relative (PWR7). Live mode reads by size, so BNCB/B0RM/BCF0 are readable.
3. EXP2414 identified the RTKit quiesce as the cause of the EXP2410 SoC reset. 0.1.0.11 never
   sends it in standing mode. W0's restart sent no SMC message and was clean.

**Profile (single variable against the standing profile: the Mu FD, plus the package that its new
device needs):**

| Item | Value |
|---|---|
| m1n1 | standing **68993d14** `68993d140c8fe68b24470f9c920698ca955dae1acdb6e6f40bd10919c6be2920` (81c450e2, contract v2), proxy client `LCV2-pc-81c450e2`, launcher v2 (`launch-wifi-hr.sh`), every STANDING.json token unchanged |
| Mu | **MUINT001** `40a8d7fdbf4d9d5503a8d1e90c2722e9cc90fb0360c8596885433b549c22838d` (`.local/experiments/MUINT001/J313_EFI-muint001.fd`) = MUCPCWIFI001 fd94b781 + Device SMC0 only (iasl diff: SMC0 alone; Wi-Fi and AGX SSDTs byte-identical). **Name/hash pending the m1n1/Mu line's confirmation.** If that line rebuilds the image under another name, its hash replaces this row before the run |
| Package | AppleSmc **0.1.0.11**: sys `b26689f5ae4453851f9581c740b57a2da842188e9e4d7a8bb46d8d385911bf94`, inf `6f7cc41d48026453548d8cdafe2d644038c8687bea1243122769039792d4f013`, cat `06de487030f69a0b54ab6a07fbc942390b9d704c0eb88d53bb671f8d53732332` (`<power worktree>/.local/handoff/night-20261119/drv-power-pkg-PWR-SMC-0.1.0.11/`) |
| Budget gate | `CONTRACT_BUDGET cp2 maps<=61 routes<=13` (standing; SMC0 adds no map and no route) |
| Wi-Fi / Bluetooth | unchanged and gated as in STANDING.json (`mask 0x03 learned`, BT radio On, Wi-Fi profile 1, AGX_GUARD ACCEPT pre/post) |
| Recovery artifact | standing Mu fd94b781 (STANDING.json), unchanged on disk |

**Expected SMC messages:** one `READ_KEY #KEY` (id 15), then battery reads of ≤ 4 bytes every
5 s. No RTKit management message, no INITIALIZE, no write. A wake (`SET_IOP_PWR 0x220`) is
possible only if the probe gets no answer. Step B0-1a below excludes it on the first run.

### Boot 1 (operator: none)

1. **B0-1 launch:** the standing launcher with `AGX_MU_FD=J313_EFI-muint001.fd`.
   - Pre-check: FD sha256 = the Mu row.
   - Gates: the standing gate lines, the budget gate, `rtkit(smc): booting` and `pcie-wlan: rail
     on` present in the host log.
   - Guest: `pnputil /enum-devices /instanceid "ACPI\APPL0008\0"` shows the device with no
     driver (Code 28).
2. **B0-1a, live only (the wake is excluded):**
   - Before the install, set the kill switch:
     `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0008\0\Device Parameters" /v SmcStartMode /t REG_DWORD /d 0 /f`.
   - Stage: hash-check the three files, then `pnputil /add-driver C:\stage\PWR-SMC-0.1.0.11\AppleSmc.inf /install`.
   - Read `SmcTelemetry` (v5). **PASS a:** `LastStartStatus 0`, `RtkPhase 4`,
     `RtkFlags & 0x200` (LIVE), `RtkFlags & 0x400 == 0` (not woken), `StartMode 0`.
   - **If a fails** (`0xC000009D`, no answer): stop B0 here. The device stays loaded and inert,
     and **standing mode is not enabled**: on this profile it would attempt a wake of an IOP
     that m1n1 booted, which no run has validated. Report the receipt.
3. **B0-1b, standing mode:**
   - `reg delete "…\Device Parameters" /v SmcStartMode /f`, then `pnputil /restart-device "ACPI\APPL0008\0"`.
   - `StartReceipt`: `Mode 1`, `Path 1` (LIVE), `ClientStatus 0`, `NtStatus 0`, `RtkFlags & 0x400 == 0`.
   - `QuiesceReceipt 1` (the restart found no owned session: nothing sent).
4. **Battery block (same boot, read-only):**
   - `Win32_Battery`: one instance, `EstimatedChargeRemaining` = `Percent`.
   - `[System.Windows.Forms.SystemInformation]::PowerStatus`: line Online/Offline as `CHIS`.
   - WMI `BatteryStaticData.DesignedCapacity` and `BatteryFullChargedCapacity.FullChargedCapacity`.
   - `powercfg /batteryreport`: the battery name is present.
   - **PASS:**
     - capabilities without RELATIVE;
     - **DesignedCapacity = B0DC × 3 × 3800 / 1000** mWh, i.e. **49954 mWh for the firmware's
       own B0DC = 4382 mAh (EXP2734)**. B0DC is the design charge and should not change;
     - FullChargedCapacity = B0FC × 11.4 within ± 3 % of **40481 mWh** (B0FC 3551 mAh in
       EXP2734; it drifts with cycles);
     - Percent 0–100 and equal to `BUIC`;
     - charge state consistent with `CHIS` (on AC: charging, full or not charging; off AC:
       discharging with a negative mW rate).
   - Per-key report: `KeyInfo[]` verdicts 6/7 (live): the list of keys `LIVE_FAIL` is recorded,
     and BNCB, B0FC, B0DC are `LIVE_OK`.
5. **HV log clean** for the whole boot: no SError line, no `IRQ PACED` / `IRQ STORM` /
   `UNHANDLED`, `BUGCHECK code=0` at the end.
6. **Stop test (deliberate, development route):** `pnputil /disable-device "ACPI\APPL0008\0" /force`, then
   `pnputil /enable-device "ACPI\APPL0008\0"`.
   - **What `/force` skips:** PnPUtil's own "critical system functionality" refusal (Win11
     22H2+; that is the whole documented text). It is not evidence that the disable was
     orderly. The proof is the driver's own receipt: `QuiesceReceipt` written by
     ReleaseHardware (expected **1**, not owned: live session, nothing sent), and the next
     `StartReceipt` with `PrevQuiesce 1` and `Path 1`.
   - A disable that leaves no new `QuiesceReceipt` value is a FAIL of this step, whatever
     pnputil printed.
7. **Ordered restart:** `shutdown /r /t 0`.
   - By design no SMC message is sent at shutdown: D0Exit is message-free, as in W0. The
     "shutdown receipt" is the telemetry D0Exit writes (`InD0 0`) plus the next boot's
     `StartReceipt.PrevQuiesce`.
   - Host: the reset returns to the proxy (USB gone ≈ 19 s, proxy answers ≈ 27 s, as EXP2734)
     and `BUGCHECK code=0`.

### Boot 2 (operator: none)

- Same launcher, same FD, package untouched.
- **PASS:**
  - `StartReceipt.StartCount` = boot 1's + 1, `Mode 1`, `Path 1`, `NtStatus 0`;
  - battery block 4 identical within the drift bounds, **without any action in the guest**;
  - HV log clean;
  - all standing gates (Wi-Fi, Bluetooth, AGX guard).
- Then an ordered restart again and the same host checks.
- **Verdict B0 = PASS only if both boots pass.** After that, by the architect's order, the
  package and MUINT001 join the standing profile.

### Stop rules (any one ends B0 and starts recovery)

- `LastStartStatus ≠ 0` in B0-1a. Standing mode is not enabled.
- `Path ≠ 1` in standing mode. A wake happened or was attempted: `Path 2/4`, or `RtkFlags & 0x400`.
- Any `RtkFault ≠ 0`, `Timeouts > 0` growing over 60 s, or `Errors > 0`.
- An SError, PACED/STORM/UNH line, `BUGCHECK code ≠ 0`, or a standing gate failing.
- SSH lost (bounded 20 s timeout) without a host-side reset.

### Recovery

- **Kill switch (no reinstall):** `reg add …\Device Parameters /v SmcStartMode /t REG_DWORD /d 0 /f` +
  `pnputil /restart-device "ACPI\APPL0008\0"`. That is 0.1.0.10 behaviour: live only, and no
  wake without a one-shot arm.
- **Package off:** `pnputil /delete-driver <oem>.inf /uninstall`. Then the standing Mu fd94b781
  at the next launch: no SMC0, no device. The fd94b781 FD is unchanged on disk.
- **Guest unreachable, host alive:** the usual standing recovery (AT_PROXY), back to
  68993d14 + fd94b781.

### If the machine freezes (worst case) — stated plainly

- In this sheet the driver sends no RTKit message at all (B0-1a excludes the wake). The only SMC
  traffic is reads, as m1n1 itself does.
- A freeze would therefore come from the SMC session that m1n1 opened. If one still happens:
  - **SoC reset:** the USB endpoints disappear and come back within ≈ 20 s at `Running proxy`.
    The bench recovers by itself: collect the log, relaunch the standing pair.
  - **Hard freeze:** SSH fails, **and** the HV tick (`HV: EXITS … dt_ms=10000`, printed every
    10 s) stops in the host log for > 60 s, **and** the proxy does not answer on its USB
    endpoint, which is still enumerated.
    - That machine cannot be recovered from the host. **An unattended freeze stops the bench
      until the owner presses the power button:** hold 10 s, wait 5 s, one short press. Whether
      a hung SMC still honours the 10 s force-off is unverified (W0 note).
    - The bench then records the state (last host-log line, time of the last tick, endpoint
      list) and stops all queued runs.
- **Guest hang with a live HV tick:** not a freeze of the machine. Use the normal AT_PROXY recovery.

### Evidence

Collect:
- host `full.log`;
- `SmcTelemetry`, `StartReceipt`, `StartCount`, `QuiesceReceipt` (hex), boot 1 and boot 2;
- the battery block output;
- `pnputil /enum-devices` for APPL0008;
- the gate lines and the budget gate;
- FD and package hashes.

## Later — need the user's explicit yes (not prepared to run)

| ID | What | Why it needs a yes |
|---|---|---|
| PWR-W1 | `NTAP=1` at start, `NTAP=0` at quiesce → AC, lid, power-button, critical events without polling | SMC key write (benign in Asahi, but a write) |
| PWR-W2 | Real power-off: Windows → PSCI SYSTEM_OFF → m1n1 (guest stopped) → PMU `shutdown_flag`, `boot_stage=0` → `MBSE=off1` | SMC write + PMU NVMEM (SPMI) write; changes what the Mac does after shutdown (stays off, needs a power-key press, bench cannot return by itself) |
| PWR-W3 | Charge limit 80 % (`CHWA`) from a driver setting | changes charging behaviour |
| PWR-W4 | RTC set (`rtc_offset` PMU write) and wake alarms | PMU NVMEM write |
