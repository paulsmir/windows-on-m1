# PWR9 — leftovers after power joined the standing profile (EXP2789–EXP2793), analysis only

Written 2026-11-19, offline. No package and no bench step follow from this note. The fixes go
into the next AppleSmc package.

## Sources

- **Bench receipts:** EXP2793 `evidence/b0/bf-start.txt`, `bf-t100.txt`, `bf-restart.txt`,
  decoded with `tools/smc_receipt_decode.py`.
- **AppleSmc 0.1.0.14 source:** `windows/src/battery.c` (QueryInformation, AppleSmcFillTelemetry)
  and `common/smc_rtkit.c`, `common/smc_client.c` (mbox_send classes).
- **m1n1 81c450e2:** `src/smc.c`, `src/rtkit.c`, `src/pcie_wlan.c`.
- **Asahi** `drivers/soc/apple/rtkit.c` (syslog / ioreport handling) and m1n1 `rtkit.c`.
- **Microsoft Learn:**
  - [MS-BS] BATTERY_STATUS;
  - [MS-SPS] SYSTEM_POWER_STATUS (`BatteryLifePercent`, "The percentage of full battery charge
    remaining"; it says nothing about rounding).

## 0. A correction to my own claim (EXP2790)

I wrote that 0.1.0.12 writes no new StartReceipt after `pnputil /restart-device` over a kept
live session. That is wrong, and EXP2790 shows a new StartReceipt.
- `/restart-device` removes the device: SelfManagedIoCleanup → ReleaseHardware → remove. The
  next start is a new AddDevice with a new device context, so D0Entry takes the full live-attach
  path. EXP2793 shows the same after restart: Polls 1, Commands 52, StartCount 8 → 9.
- The "kept session" D0Entry branch is only for a stop/start without removal (a resource
  rebalance). 0.1.0.14's receipt in that branch is still right, but was not needed for the stop
  test.
- The sheet sentence is corrected.

## 1. root\wmi BatteryStaticData: 0 instances while Win32_Battery has 1

- **Facts:**
  - EXP2734 (W0, shared buffer, every string key readable): BatteryStaticData n=1, and
    Win32_Battery n=1.
  - EXP2787 (0.1.0.12, live; UniqueID, SerialNumber and ManufactureDate all failing):
    Win32_Battery 0, BatteryStaticData 0, BatteryFullChargedCapacity 1.
  - EXP2793 (0.1.0.14, live; UniqueID by fallback, SerialNumber empty, ManufactureDate failing):
    Win32_Battery 1, BatteryStaticData 0.
- **So it is ours, not the query.** The same session's query reads BatteryFullChargedCapacity,
  and BatteryStaticData had an instance in W0.
- **The live-mode difference from W0 that remains is the identity strings:**
  - ManufactureDate: `BMDT`, 6+ bytes, needs the shared buffer; we return
    STATUS_INVALID_DEVICE_REQUEST (`battery.c`, case BatteryManufactureDate);
  - SerialNumber: empty string;
  - DeviceName: the fallback "Apple Internal Battery" instead of `BMDN`.
- **Hypothesis (to falsify, not a fact):** battc builds the BatteryStaticData block from all the
  string and date levels, and fails the block when one of them fails. ManufactureDate is the
  only level still failing, so it is the strongest candidate. MS documents a failing level as
  allowed for IOCTL queries ([MS-BQ]: "ERROR_INVALID_FUNCTION is returned"), but not what battc
  does with it in the WMI block.
- **Smallest distinguishing check (read-only, any boot):** a user-mode
  `IOCTL_BATTERY_QUERY_INFORMATION` for each level (DeviceName, ManufactureName,
  ManufactureDate, SerialNumber, UniqueID, Granularity) on the battery interface, plus the
  error text of `Get-CimInstance -Namespace root\wmi -ClassName BatteryStaticData`. If only
  ManufactureDate fails, the fix below is the next package's.
- **Fix options, the owner of the data decides:**
  - (a) **The real data, recommended.** Read BMDT/BMDN/BMSN in live mode. That needs the SMC
    shared-buffer address, which m1n1 obtained from its own INITIALIZE (`smc.c`, `smc->shmem`)
    and does not pass on. One m1n1 change, publishing that address to the guest (for example in
    a hypervisor-provided device property), gives live mode the shared buffer. That also brings
    back key info, the per-key types and CHNC (8 bytes). It is an m1n1-line item; it sends
    nothing to the SMC.
  - (b) A date fallback (e.g. 1992-01-01, the BMDT epoch) is invented data. **Not
    recommended.**

## 2. 98 vs 99: who truncates, who rounds

- **EXP2793:** Capacity 39979, Full 40390, ratio 98.98 %.
- **Ours.** `CapacityPct = Capacity * 100 / Full` (`battery.c`, AppleSmcFillTelemetry) is
  integer division, so it truncates: 98.
- **Win32_Battery.EstimatedChargeRemaining = 98:** also truncation. It is consistent with
  floor(98.98), and not with nearest or ceiling.
- **PowerStatus.BatteryLifePercent = 99.** It comes from `GetSystemPowerStatus` (composite
  battery). [MS-SPS] does not say how it rounds. One sample at 98.98 cannot tell
  round-to-nearest from ceiling.
- **The flyout** shows what the composite battery reports. That is PowerStatus' 99 in this
  sample (an observation, not a documented rule).
- **Recommendation:** do not make CapacityPct imitate an undocumented rounding.
  - Add **CapacityPermille** (`Capacity * 1000 / Full`, 989 here) to the telemetry, so every
    check can see the exact ratio.
  - The cross-check rule:
    - `Win32_Battery == floor(ratio)`;
    - `|PowerStatus - ratio| < 1`;
    - `CapacityPct == floor(ratio)`.
  - A second sample with a fraction near .3 (e.g. 98.3 %) separates round-to-nearest (98) from
    ceiling (99) for PowerStatus. That needs only a later read, no step.

## 3. SyslogAcks 4 → 14: what the SMC logs, what we acknowledge, which class it is

- **What the counters say.** In EXP2793, SyslogAcks = SentSystem at every read: 4/4 at start,
  14/14 at +100 s, 0/0 after restart. IoreportAcks 0, SentMgmt 0. SentSmc 52 → 196 → 676: the
  polls.
- **What they are:**
  - m1n1 booted the SMC's RTKit before guest entry: `pcie_wlan.c` → `smc_init` → `rtkit_boot`.
  - In that boot it answered the SMC's syslog buffer request with a buffer in **m1n1's own
    memory**, which the guest cannot map.
  - The SMC writes each log entry into that buffer and sends `SYSLOG_LOG` (type 5) on
    endpoint 2 with the entry index.
  - The receiver must echo the message unchanged. Asahi `rtkit.c`
    `apple_rtkit_syslog_rx_log`: "must be ACKed or the co-processor will hang". m1n1 `rtkit.c`
    does the same echo while it services.
- **What it logs.** Not readable by us: the text is in m1n1's buffer. The rate is about one entry
  per 10 s, the same order as our 5 s poll, so it may be SMC housekeeping or per-command
  logging. That is unknown, and nothing depends on it.
- **Is acknowledging required?**
  - Yes, by the RTKit contract above. After guest entry nobody else services the mailbox:
    m1n1 only receives inside its own SMC calls (`smc.c` `smc_work`), and has made none since
    `pcie_init`.
  - Without the echo, the SMC's syslog sender waits for the ack, and Asahi documents a hang.
  - Every 0.1.0.12+ boot acked, and the SMC answered every one of our reads (Timeouts 0).
  - Not tested: what happens without acks. On the plain standing profile, before AppleSmc, the
    SMC ran unserviced for whole boots without a visible machine problem. Its own battery
    management may have stalled unseen. That is a hypothesis and no reason to stop acking.
- **Against our promises.** The B0 promise was **no RTKit management message** (endpoint 0)
  and no SMC write.
  - The syslog ack is neither. It is a system-endpoint echo of a message the SMC sent to us,
    counted in **SentSystem** and never in SentMgmt (`mbox_send` classes; host test
    `test_send_counters`).
  - SentSmc is our SMC-endpoint reads only.
  - **What the B0 sheet did not list:** I wrote "one READ_KEY, then battery reads" and left out
    these echoes. The sheet now names them.
  - A gate can assert `SentSystem == SyslogAcks + IoreportAcks`. That holds in every EXP2793
    read.

## PORTABILITY

The syslog ack contract is the same on all RTKit coprocessors. The shared-buffer hand-over
(§1 a) is m1n1-side and the same on every SoC. The percentage rule is Windows-generic.
