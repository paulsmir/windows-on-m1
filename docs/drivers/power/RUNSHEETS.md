# PWR run sheets — first hardware checkpoints (preregistration drafts)

Order is the safest first. PWR-R1 and PWR-R2/R3 never write an SMC key, never change
charging, never touch NVRAM / PMU NVMEM. Each run gets an `investigation/EXPERIMENTS.md`
BEFORE entry (ID, UTC, hashes) from the bench owner at run time; these sheets carry the
hypothesis, single variable, checkpoint, failure criterion and recovery.

Package: `.local/handoff/night-20261117/drv-power-pkg-PWR-SMC-0.1.0.2/` in this worktree, built
from branch `claude/driver-power-934be9` (CHANGES row PWR1-APPLESMC-V1.2):
AppleSmc.sys `6ab09454bffc4844cbe5112d83c418f864128ab3578597809f99b36b3326ec56`,
AppleSmc.inf `23530f3228b7727c2d17fe7f2c38202426d3cedab5631a4d2423eeb2f9d1c635`,
applesmc.cat `a6ab528a4632840690c96179762672c0102a6fbc4e8de4d0e356e09b9b69e18a`,
signer 35F48BAE, DriverVer 0.1.0.2.

Images: m1n1 = the bench standard 6a9c2435 (`54c329a4`) **unchanged** for R1-R3 (SMC mailbox and
SRAM are inside the `/arm-io` pass-through, `add_tracer(..., TraceMode.OFF)` / `map_arm_io_ranges`;
v1 needs no IRQ route). Mu for R2/R3 = **MUSMC001** `J313_EFI-musmc001.fd`
`9eb5958b289898536f8ee47dd51b59fe4c4477cc784207982207241bc7ae62ae` (= MUCPC001 + Device SMC0 only;
DSDT disassembly diff adds SMC0 and removes nothing; build record
`MUSMC001/BUILD-INFO.txt` in the Mac offload directory (path in the night report)). R1 uses the bench
MUCPC001. Recovery for everything: bench pair 6a9c2435 + MUCPC001. 0.1.0.0 and 0.1.0.1 are superseded (review findings:
battc IRP handed over behind KMDF, id leak, voltage-based CRITICAL, unstable tag).

---

## PWR-R1 — read-only SMC census at Running proxy (0 extra boots, operator: none)

WHY THIS HYPOTHESIS:
1. Asahi `macsmc.c` wakes the SMC RTKit endpoint from an OS started by m1n1 after iBoot, and
   m1n1 on J313 never touches the SMC (`dcp.c` HDMI rail is desktop-only), so the SMC should be
   in the same inherited state for us.
2. The battery driver's byte order (B0RM) and key availability (AC-n/AC-i, CHWA vs CHLS) depend on
   the SMC firmware layout, which only a live key-info census can tell (Asahi selects by BCF0 size).

- **Hypothesis.** From the m1n1 proxy, an RTKit management wake (IOP INIT) gets HELLO/EPMAP/ACK,
  `STARTEP 0x20` + `INITIALIZE` returns a shared buffer inside SRAM `0x23fe00000+0x100000`, and every
  key of PWR1 §1.3 exists with the size the driver table expects.
- **Single variable.** One read-only proxy script before the normal standard launch. No image,
  Mu, m1n1 or package change.
- **Preconditions.** Bench free and released to this line; machine at `Running proxy`
  (check the proxy/vUART endpoints first, AGENTS rule); no guest running; Mac on charger
  (record), disk gate ≥ 6 GiB.
- **Command** (bench env from `~/.config/agx-bench.env`, never written into tracked files):
  ```bash
  M1N1DEVICE="$AGX_PROXY_PORT_A" python3 tools/smc_census.py --out .local/experiments/PWR-R1/smc-census.json
  ```
  then `shasum -a 256` of the receipt into the ledger. Then the normal standard launch
  (bench standard m1n1 + Mu FD, no AppleSmc package) to SSH, as a control that the census left
  nothing behind.
- **Expected checkpoint.** Receipt with `shmem` in SRAM; `key_count` in the hundreds-to-thousands;
  key-info for B0AV B0AC B0AP BUIC B0RM B0FC B0DC B0AT B0CT B0TE B0TF BNCB BITV BBAD BSFC BCF0 CHCE
  CHCC CHIS CHNC CH0R ACSt ACPW CHWA/CHLS; values for BUIC (≈ menu-bar %), NTAP, MSLD, bHLD, CLKM;
  `asc_cpu_control_before == after`; normal launch reaches SSH.
- **Failure criteria.** `wait_boot(3)` timeout (record, no retry); any crashlog (SMC crash ⇒ the
  Mac reboots by itself within seconds, Asahi); a key of the table missing or with another size
  (not a failure of the run: it changes the driver table before PWR-R2).
- **Recovery.** SMC crash: the machine reboots to the m1n1 proxy on its own; otherwise
  `p.reboot()` from the proxyclient. If the launcher refuses because of proxy marker state:
  proxy reboot, then launch (memory: re-chainload needs a proxy reboot).
- **Evidence.** `.local/experiments/PWR-R1/smc-census.json` (+ sha256), proxy log, launch log.
- **Optional R1-bis (same sitting, 0 extra boots).** After the normal launch reaches SSH, do the
  usual Windows restart (watchdog path) and run the census again at the proxy: the delta of PMU
  `error_counts` says whether a watchdog restart is logged as a panic (PWR2 §1.2).
- **Decides.** Key table / sizes for v1 (edit `smc_bkey_table` only if the census disagrees, with a
  RED test first), whether NTAP is already 1 (events may already flow), BCF0 layout.

---

## PWR-R2 — Windows battery visible (1 boot, operator: none)

WHY THIS HYPOTHESIS:
1. PWR-R1 shows the SMC answers a fresh AP wake and the key table matches (prerequisite; do not
   run R2 before R1 passes).
2. `/arm-io` is passed through wholesale by m1n1 (`hv_autonomous_runtime.c map_arm_io_ranges`,
   proxyclient `map_hw` of `/arm-io` ranges), so the mailbox page and SRAM in SMC0 `_CRS` are
   guest-accessible without any m1n1 change.

- **Hypothesis.** With `ACPI\APPL0008` in the DSDT and AppleSmc 0.1.0.2 bound, the driver reaches
  `RTK_READY`, probes the battery keys, and Windows shows a battery whose percentage matches BUIC.
- **Single variable.** The Mu FD: MUSMC001 instead of MUCPC001 (built, hash above). The package
  is staged in the previous boot and is inert without the devnode (checked).
- **Stage (previous normal boot, SSH):**
  ```powershell
  pnputil /add-driver C:\stage\PWR-SMC-0.1.0.2\AppleSmc.inf /install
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
- **Expected checkpoint.** Status OK, Class Battery; telemetry Magic `SMC1`, RtkPhase 4 (READY),
  RtkFault 0, KeysUsable ≥ 20, BatteryTag ≠ 0; `EstimatedChargeRemaining` = BUIC ± 1; BatteryStatus
  2 (AC) / 1 (discharging) matching the charger; design capacity ≈ 49.9 Wh (B0DC × 3 × 3.8 V);
  `powercfg /a` output recorded (S0 low-power idle question, PWR1 §9.6).
- **Failure criteria.** Code 10 / 31 (INF or resources), RtkFault ≠ 0 (telemetry names the step:
  1 version, 2 crashed, 4 shmem, 5 no SMC endpoint, 6 unexpected, 7 timeout), Win32_Battery empty while telemetry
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

---

## Later — need the user's explicit yes (not prepared to run)

| ID | What | Why it needs a yes |
|---|---|---|
| PWR-W1 | `NTAP=1` at start, `NTAP=0` at quiesce → AC, lid, power-button, critical events without polling | SMC key write (benign in Asahi, but a write) |
| PWR-W2 | Real power-off: Windows → PSCI SYSTEM_OFF → m1n1 (guest stopped) → PMU `shutdown_flag`, `boot_stage=0` → `MBSE=off1` | SMC write + PMU NVMEM (SPMI) write; changes what the Mac does after shutdown (stays off, needs a power-key press, bench cannot return by itself) |
| PWR-W3 | Charge limit 80 % (`CHWA`) from a driver setting | changes charging behaviour |
| PWR-W4 | RTC set (`rtc_offset` PMU write) and wake alarms | PMU NVMEM write |
