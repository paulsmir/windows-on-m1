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

---

## Later — need the user's explicit yes (not prepared to run)

| ID | What | Why it needs a yes |
|---|---|---|
| PWR-W1 | `NTAP=1` at start, `NTAP=0` at quiesce → AC, lid, power-button, critical events without polling | SMC key write (benign in Asahi, but a write) |
| PWR-W2 | Real power-off: Windows → PSCI SYSTEM_OFF → m1n1 (guest stopped) → PMU `shutdown_flag`, `boot_stage=0` → `MBSE=off1` | SMC write + PMU NVMEM (SPMI) write; changes what the Mac does after shutdown (stays off, needs a power-key press, bench cannot return by itself) |
| PWR-W3 | Charge limit 80 % (`CHWA`) from a driver setting | changes charging behaviour |
| PWR-W4 | RTC set (`rtc_offset` PMU write) and wake alarms | PMU NVMEM write |
