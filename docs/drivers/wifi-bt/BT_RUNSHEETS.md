# Bluetooth run sheets B1–B4 (preregistered 2026-11-17, not run)

Design: [BT1_DESIGN.md](BT1_DESIGN.md).  Each sheet becomes one `investigation/EXPERIMENTS.md`
entry (ID assigned by the bench owner when it runs), written before and after the run.

## Common contract

**Profile.**  The live Wi-Fi bench guest, unchanged: m1n1 with `WOM1_WIFI_PCIE=1`,
`_INTX=1`, `_DMA=1` and the posted BAR path (`_BAR_RO=1`, image 886307c6, or `_BAR_TRAP=1`,
609a98bc), Mu **MUCPCWIFI001** (FD fd94b781…), AppleBcmWlan as the Wi-Fi line left it.
No new m1n1 or Mu image.  BT steps run only when the Wi-Fi line yields the guest.

**Package.**  `AppleBcmBt 0.0.2.0`, commit 2a677cbbb, builder
`APPLE AGX\active\wifibt-build\btbt-20261116T234626Z-r7`, local copy
`.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.2.0-2a677cbbb/` (unsigned):

| File | SHA-256 |
|---|---|
| AppleBcmBt.sys | 9148e0282bfb6d2281ea2aa2670522989d41c18a7437cb25a4abb33c5dc5dab2 |
| AppleBcmBt.inf | 31b5f918b0de08bd7e44e6cb99df5b1ccfb6e966922bfe5bae9456af161dbb19 |
| applebcmbt.cat | 97723b56a8fcaa371585fc8e93054e1513af748266ad596d208a5b18f5f63786 |

Sign with the bench test certificate 35F48BAE (same procedure as the Wi-Fi packages,
re-run inf2cat first); record the signed hashes in the experiment entry.

**Stages of 0.0.2.0** (`Parameters\Stage`): 1 = B1, 2 = B2, 3 = B3, 4 = B4 (rings + one HCI
command), 5 = B4b vendor setup (not tonight), 6 = Windows stack (B5, not tonight).  The
bench sets at most Stage 4 tonight.

**Commands (guest, elevated SSH).**
```
pnputil /enum-devices /deviceid "PCI\VEN_14E4&DEV_5F69" /drivers        # instance id + bound driver
pnputil /add-driver C:\bt\AppleBcmBt.inf /install
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\<instance>\Device Parameters"   # receipts
pnputil /restart-device "<instance>"                                    # after a Stage change
```
Stage and data: `tools/bt/bt_param_stage.py extract --adt <dump>` once on the Mac,
then `bt_param_stage.py stage --stage N` (ssh stdin only).  After every run:
`bt_param_stage.py check <evidence dir>` must exit 0 before anything is committed.

**Bench conditions (architect, 2026-11-17).**  Runs after the current Wi-Fi series, with
Wi-Fi **disconnected** (AppleBcmWlan loaded, not associated).  AppleBcmProbe is **not**
staged together with AppleBcmBt, so nothing else matches `DEV_5F69`.

**Wi-Fi function check (every sheet, before and after).**  fn0 devnode Code 0 with the same
driver and package; AppleBcmWlan receipts unchanged apart from counters; m1n1 log with no
new SError, DART error or APCIE link/PERST lines; `RID2SID` and the DMA-window line unchanged.

**RISK — what must NOT happen to the Wi-Fi function (shared chip, port and DART).**
- No reset of the common PCIe port: no PERST#, no secondary-bus reset, no link retrain, no
  root-port config write.  AppleBcmBt writes only fn1's own config space; its only reset is
  an FLR of fn1 (Stage ≥ 2), requested from pci.sys.
- No shared-DART teardown or remap: AppleBcmBt never touches the DART, RID2SID, the DMA
  window or the APCIE port registers (all m1n1-owned).
- No interrupt on the shared line: fn1 INTx stays disabled (Command bit 10) in every stage,
  so GSIV 695 carries fn0 only.
- Abort criterion: if fn0 changes state (Code ≠ 0, a Wi-Fi receipt reports a bus error) or
  m1n1 logs any of the lines above, stop at once, collect evidence, roll back AppleBcmBt and
  return the bench to the launch-wifi boot.

**No transmission in any stage.**  B1–B3 send no HCI at all.  B4 is the first and only HCI
exchange tonight; nothing in B1–B4 sends inquiry, page, LE scan (passive or active),
advertising or a connection command, and the Windows Bluetooth stack is not started
(Stage ≤ 4 creates no child device).  See B4 for its exact command list.

**Precondition for B1.**  `pnputil /enum-devices /deviceid "PCI\VEN_14E4&DEV_5F69" /drivers`
must show no driver other than AppleBcmBt for fn1.  If AppleBcmProbe is bound, stop and
record it (BT1_DESIGN §12); do not edit the Wi-Fi package here.

**Rollback (every sheet).**  `pnputil /remove-device "<instance>"` (release turns bus
mastering off and FLRs fn1 when DMA was ever enabled), `pnputil /delete-driver
oemNN.inf /uninstall`, `bt_param_stage.py clear`, rescan.  fn1 returns to Code 28.  Nothing persistent outside the BT service key.  Bugcheck → collect the dump first,
then one bounded reboot of the same profile (AGENTS R60 rule for the series).

---

## B1 — function visible (Stage 1, no BAR access)

WHY THIS HYPOTHESIS:
1. EXP2426/2431 enumerated fn1 with INTB and 32 KiB + 4 MiB BARs under the same port.
2. MUWIFI004's `RP00._PRT` (in MUCPCWIFI001) routes INTB → 695; MUWIFI003 had no route.
3. No driver has bound fn1 with resources yet, so its resource assignment is unmeasured.

- **Single variable:** AppleBcmBt installed and bound to fn1 (`Stage` = 1, the INF default).
- **Expected:** fn1 Code 0, driver AppleBcmBt.  Receipts: `BtStatus` 2, `BtFailStep` 0,
  `BusInterfaceStatus` 0, `PciVenDev` 0x5f6914e4, `PciClassRev` 0x0280xxxx, `PciIntPin` 2,
  `MemResources` 2, `Bar0Length` 0x8000, `Bar2Length` 0x400000, `IntVector` ≠ 0,
  `IntFlags` bit 0 clear (level), `IntShare` 3 (shared), `PciCommand` bit 10 set (INTx
  off), `PcieDevCap` (record bit 28 = FLR capable), `ResetInterfaceStatus`.  Wi-Fi unchanged.
- **Failure:** Code 12 (resources), 28/10, `MemResources` ≠ 2 or wrong lengths, no interrupt
  resource, probe still bound.
- **Evidence:** pnputil output, the Device Parameters export, `setupapi.dev.log` tail.
- **Next if pass:** B2 in the same guest.  If bit 28 of `PcieDevCap` is 0, B2 runs with
  `FlrMode` 0 (decided now, so no extra run).

## B2 — BAR, config windows, OTP (Stage 2)

WHY THIS HYPOTHESIS:
1. The m1n1 ECAM policy passes every aligned config write to bus 1 dev 0 of any function
   (`apcie_ecam_policy.c`), so the vendor windows 0x70–0x88 and DevCtl FLR reach fn1.
2. The posted BAR window (option D / trap) spans the whole 16 MiB bus-1 window, fn1 included.
3. The Wi-Fi OTP read through the same chip gave module vendor `u` (G4-0 plan; BT file 3932
   = USI ran under macOS).

- **Single variable:** `Stage` 1 → 2 (`bt_param_stage.py stage --stage 2`), restart fn1.
- **Expected:** `BtStatus` 7, `FlrStatus` 0 (or skipped with `FlrMode` 0), `CfgWindowWrites`
  1, `CfgBar0Window1` 0x18002000, `CfgSubsysCtrl` bit 16 set, `OtpStatus` 0, `OtpStepping`
  0x3162 ("b1"), `OtpVendor` 0x75 ("u"), `Bootstage0` 0, `Rti0` 0.  Wi-Fi unchanged.
- **Failure:** SError / bugcheck at the first BAR read (posted path), `OtpStatus` < 0,
  reads 0xffffffff, `Bootstage0` ≠ 0, Wi-Fi association lost after FLR.
- **Recovery:** Stage 1 + restart; bugcheck → dump, one reboot.
- **Next if pass:** B3.  If OTP vendor ≠ `u` → stop (firmware set D-1 is USI).

## B3 — firmware load over DMA (Stage 3)

WHY THIS HYPOTHESIS:
1. RID2SID[1] = 0x80010101 was written and read back and the identity window is live
   (FORK6-STATUS); fn0 DMA through it works (Wi-Fi rings).
2. B2 shows `Bootstage0` 0 / `Rti0` 0: the chip waits in ROM for an image.
3. Asahi boots this chip with exactly this write list (host-tested `bcmbt_fw_load_writes`).

- **Prerequisite:** the USI `.bin` and `.ptb` (decision D-1, J313's own macOS 15.7.8 set) in
  `C:\ProgramData\AppleBcm\firmware\bluetooth\`, hashes as in `bt_param_stage.py`.
- **Single variable:** `Stage` 2 → 3, restart fn1.
- **Expected:** `FirmwareVerdict` 3, `CommonBufferStatus` 0, `CommonBufferLa` +
  `CommonBufferLength` inside `0x100000..0x40000000`, `BtStatus` ≥ 13, `BootMs` < 5000,
  `Bootstage1` 2, `Rti1Ms` and `Rti2Ms` < 1000, `PeripheralInfoBytesWritten` > 0 (device
  DMA write proven), no DART error in the m1n1 log.  Wi-Fi unchanged.
- **Failure:** `BtFailStep` 9 (files/hash), 10 (buffer outside the window), 11 (boot timeout
  or wrong stage), 12/13 (RTI), DART fault.
- **Recovery:** Stage 2 + restart (release does bus-master off + FLR).
- **Next if pass:** B4.

## B4 — rings and one HCI command (Stage 4)

WHY THIS HYPOTHESIS:
1. B3's RTI 2 means the control ring is live (Asahi: "control ring is ready").
2. Ring layouts equal Asahi's packed structs byte for byte (host test with a packed mirror)
   and the open order is Asahi's (4 completion rings, then 6 transfer rings).
3. Read_Local_Version_Information needs no patch or calibration: a firmware that has
   booted answers it, so the reply isolates the transport from the vendor setup.

- **Single variable:** `Stage` 3 → 4, restart fn1.
- **Exactly what is sent:** 10 control-ring messages (create ring; not HCI), then **one** HCI
  command, `Read_Local_Version_Information` (opcode 0x1001, no parameters), and its Command
  Complete event.  No calibration, PTB, address, reset, scan, inquiry, page, advertising or
  connection command; the Windows Bluetooth stack is not started.
- **Expected:** `RingsOpened` 10, `HciCommandsSent` 1, `VersionHciStatus` 0, `HciVersion`,
  `LmpVersion`, `LmpSubversion` recorded, `Manufacturer` 15 (Broadcom), `BtStatus` 17,
  `BtFailStep` 0, `UnexpectedEventsB4` recorded.  Wi-Fi function check passes.
- **Failure:** `BtFailStep` 14 (a control ack timed out: record `RingsOpened`), 17 (no
  Command Complete within 5 s or status ≠ 0), `BadEntries` > 0, any RISK line.
- **Recovery:** Stage 3 + restart, or the rollback.
- **Next if pass:** B4b (Stage 5: calibration 21 commands, PTB 3, Read_BD_ADDR, address) —
  a later session; still no transmission.

## Boot and operator estimate

B1→B4: one guest session, four `restart-device` cycles, ~20 min, **0 extra boots** and no
operator action if the Wi-Fi guest is up with pinned SSH.  Stages 1–4 use only the BT
firmware files (B3) and no ADT data: stage them with
`bt_param_stage.py stage --stage N --no-secrets --board shikoku` (no ADT extract, no
address or calibration enters the guest tonight).  Worst case one bugcheck reboot
per failing step (B2 posted path, B3 DMA are the plausible ones).

---

## After EXP2579 (B3 FAIL, 0.0.2.0): analysis and preregistered follow-up (0.0.3.0, not built)

Observed: restart-device never returned; receipts frozen at `BtStatus` 11, `PciCommand`
0x406, no `BootMs`; two guest CPUs at 100 %; m1n1 no SError, no DART change.

Offline analysis of the path `BTS_BOOT → BtCommand → BtApply → BtWait`:
- No unbounded software loop: `BtApply` = 7 single writes; `BtWait` is bounded by
  `KeQueryInterruptTime` (5 s) with 1 ms sleeps; an all-ones read gives `E_PROTO` at once,
  a zero read times out at 5 s — both write `BootMs`.  Its absence means **one MMIO access
  did not return** (a stalled read or write), which no driver timeout can bound.
- fn1's BARs are inside the m1n1 trap window: the hook covers guest `0xC0000000` + 16 MiB
  (`APCIE_GUEST_BAR_SIZE = 0x1000000`, proxyclient `map_apcie_ecam`; `hv_apcie_bar_hook`),
  and Mu's `PCI1._CRS` gives Windows only that window; B2's OTP reads went through it.  So
  writes were forwarded posted by EL2 — no trap-range extension is indicated by the source.
- The one behavioural difference from Asahi: after the firmware doorbell Linux touches
  BAR2 only in its MSI handler; 0.0.2.0 reads BAR2 bootstage immediately, while the chip is
  fetching and starting firmware.

0.0.3.0 (commit below, not built until the guest PC evidence is read):
- Diagnostics, always on: `FwLoadAccess` receipt before every firmware-load access
  (index | bar << 8 | offset << 12; 0xff = all writes returned; 0x100 = first BAR2 read
  next), `StatusBeforeDoorbell`, `Bar0Start/Bar2Start` (window coverage, measured).
- Variant `Parameters\BootPoll` = 1: after the doorbell wait (≤ 5 s, 1 ms config reads
  through the ECAM filter) for config Status bit 3 (Interrupt Status — set by the device
  even with INTx disabled, PCI spec) before the first BAR2 read; receipts
  `BootIrqStatusMs`, `StatusAfterDoorbell`.  `BootPoll` 0 = 0.0.2.0 behaviour.

Preregistered order (one variable each), only after the PC samples say which access hung:
- **B3-D** (0.0.3.0, `BootPoll` 0): diagnostics only.  Expected: the last `FwLoadAccess`
  names the stalled access (≤ 7 = a write, 0x100 = the bootstage read).
- **B3-I** (0.0.3.0, `BootPoll` 1): if B3-D (or the PCs) point at the bootstage read.
  Expected: `StatusAfterDoorbell` bit 3 within 5 s, then `Bootstage1` 2.  Failure: bit 3
  never sets (`BtFailStep` 11, no BAR read issued — the guest stays alive).
- If the PCs point at one of the 7 writes: stop; m1n1 question (below), no driver run.

Ask to the Wi-Fi/m1n1 line (no change requested yet): with `WOM1_WIFI_PCIE_BAR_TRAP`, what
does `hv_pa_rw` do when the device does not complete a read (completion timeout): does the
vCPU stall in EL2, and is there a CTO/abort counter to print?  The bench PC sample showing
the vCPU in EL2 inside `hv_apcie_bar_hook` would answer it.

---

## EXP2579 evidence round 2 (architect, 2026-11-17) — B3 BLOCKED on m1n1

Bench evidence: no guest PC samples; m1n1 printed no BAR line for fn1 (only "APCIE guest
marker fn1 0x00"), no SError, no DART or link change, HV abort/IRQ rates normal; CPU 4 at
86–100 %, CPU 5 at 100 % until the end; `pnputil /remove-device` hung too → guest restart.

### Driver fix (commit below, 0.0.3.0, not built)

1. **Posted-write gate (fail closed).**  `bcmbt_bar_posted_ok` (host-tested): AppleBcmBt
   issues **no BAR write** unless the service Parameters `PostedBarWindowBase/Length`
   declare the window m1n1 forwards posted AND both fn1 BARs lie entirely inside it.
   Otherwise Stage ≥ 3 fails at once with `BtFailStep` 5 and receipt `PostedBarGate`
   (−7 no window, −4 BAR outside) — no hang.  `BtWr` itself refuses while the gate is
   closed.  `bt_param_stage.py` stages the window only from `BT_POSTED_BAR_WINDOW`
   (no default) and removes it otherwise.
2. **Real defect found while proving the bound:** the wait verdict used 0 for both "keep
   waiting" and "reached" (`BCMBT_OK` == 0), so `BtWait` would have ignored a successful
   boot and failed every B3 at 5 s.  Now `BCMBT_WAIT_MORE` 0 / `BCMBT_WAIT_REACHED` 1; a
   host test models the driver's wait loop (chip boots at 7 ms → reached at 7 ms) and the
   old semantics fail it.
3. **Every software wait is bounded** (host test `test_waits_bounded`: every register value,
   including all-ones, ends the boot and RTI waits by their deadline).  Inventory of the
   D0Entry path: `BtWait` (5 s / 1 s by interrupt time, 1 ms sleeps), `BtControl` (1 s),
   `BtHciSync` (5 s), `BootPoll=1` Status wait (5 s), `BtFindCap` (48 steps), file and
   registry reads (sized).  No spin under the spinlock, no WDF wait, no retry on a fixed
   read value, no DPC or timer before Stage 6 — the driver had **no second thread** in B3.
4. **Why two CPUs and why remove hung (not fixable in software).**  The missing `BootMs`
   receipt and the bounded waits mean one BAR access never completed: the vCPU issuing it
   is stalled in the bus access (in hardware, or in EL2 if the access was trapped), which
   shows as 100 %.  The second busy CPU is outside the driver (no second driver thread
   existed): most likely a Windows thread waiting for the stalled CPU (IPI / TLB
   shootdown), unconfirmed without PCs.  PnP serialises remove behind the unfinished
   D0Entry, so remove cannot complete while the start is stuck in a bus access — the only
   safe fix is never to issue the access without the posted contract (item 1).

### Ask to the Wi-Fi/m1n1 line (owner of the posted-write path)

Source facts: in m1n1 257d408e (image 609a98bc) and 06208733, `map_apcie_ecam` sets up the
BAR handling over guest `bus` .. `bus + APCIE_GUEST_BAR_SIZE` (0x1000000), with
`WOM1_WIFI_PCIE_BAR_TRAP=1` as one `hv_map_hook` over that whole window; the hook does not
print per access (only 06208733 prints totals at reset), so "no BAR line for fn1" does not
by itself show fn1 was outside.  Mu `PCI1._CRS` hands Windows guest 0xC0000000–0xC0FFFFFF.

Requested:
1. From the EXP2579 launch log: the line `HV: APCIE BAR window trap-forwarded guest 0x… ->
   phys 0x… size 0x…` (or the read-only variant), and the launch env values
   `WOM1_WIFI_PCIE_BAR_TRAP` / `_BAR_RO`.  If the line says guest 0xC0000000 size 0x1000000,
   fn1 was covered and the stall is a trapped access (→ item 3); if the line is missing,
   fn1 (and fn0) ran on plain `map_hw` non-posted (→ item 2).
2. If not covered: extend the posted path (trap or option-D read-only stage 2, same as fn0)
   to fn1's BARs.  Exact guest-physical ranges: fn1 BAR0 (0x8000 = 32 KiB) and BAR2
   (0x400000 = 4 MiB) as assigned by Windows — all inside guest 0xC0000000–0xC0FFFFFF.  The
   addresses are not measured yet: read them now from the bench guest (Device Manager
   resources, or `Get-PnpDeviceProperty -InstanceId <fn1> DEVPKEY_Device_…` / the
   0.0.3.0 receipts `Bar0Start`/`Bar2Start`).  Simplest contract: the whole 16 MiB window
   (it holds fn0 and fn1).
3. If covered: what `hv_pa_rw` does when the device never completes a read
   (completion timeout): stall in EL2?  A per-window counter of started/finished accesses,
   printed by the proxy on demand, would turn the next hang into a measurement.

Expected fn1 access counts for the B3 retry (0.0.3.0): writes — 7 firmware-load
(3 BAR0, 3 BAR2, 1 BAR0 doorbell) + 1 RTI1 + 6 RTI2 = **14 writes**; reads — with
`BootPoll` 1, **0 BAR reads** until config Status bit 3 is set, then ≤ 1 per ms for the
bootstage/RTI waits (≤ 2 per ms during RTI, bounded by 5 s + 2 × 1 s); B2 adds 224 OTP byte
reads + 2 dword reads.

**Status: B3 BLOCKED** until (1) is answered and, if needed, (2) exists.  The retry then
runs 0.0.3.0 with `BT_POSTED_BAR_WINDOW` set to the window m1n1 reports, `BootPoll` 1.

---

## B3-D — preregistered (0.0.3.0, commit 0be2aba8a, package r8)

Package `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.3.0-0be2aba8a/` (unsigned):
sys `d63c3cbc8251a9d240d6e9c85ef933969e2a650969abd740c88d0f0f6ae03559`,
inf `05dc0b9916da035a04b496bb9026f3372255c52333ef059c4f6dcb9301b1bbe4`,
cat `e2cbc292a403246d696be3cb07a1fd545c09a23bc45b0d7b7b28e532cf0ed96e`.
Builder `APPLE AGX\active\wifibt-build\btbt-20261117T000752Z-r8`.

m1n1 fact (source of 609a98bc = 257d408e): fn1 BARs are inside the 16 MiB BAR_TRAP window;
a trapped access runs `hv_exc_entry` → `spin_lock(&bhl)` → `hv_apcie_bar_hook` →
`hv_pa_rw` (plain load/store + `dsb sy`, no timeout, SError skipped by `GUARD_SKIP`, read
exceptions only `dprintf`).  A device access that never completes holds that vCPU in EL2
**with `bhl` held**; every other vCPU then spins on `bhl` at its next exit → the EXP2579
picture.  The 16 MiB window is therefore declared posted for B3-D.

WHY THIS HYPOTHESIS: (1) EXP2579 stopped between the PCI Command receipt and `BootMs`, so one
of 7 writes or the first BAR2 read stalled; (2) Linux does no BAR2 access between the
doorbell and the MSI; (3) the source shows a stalled trapped access freezes the guest with
no log.  B3-D only names the access; it changes nothing else (`BootPoll` 0 = EXP2579 path).

- **Staging:** `BT_POSTED_BAR_WINDOW=0xC0000000:0x1000000 bt_param_stage.py stage --stage 3
  --no-secrets --board shikoku --arm`; B1–B2 values unchanged.  `BootPoll` absent (0).
- **Single variable vs EXP2579:** flushed breadcrumbs + wait-verdict fix + gate; same access
  sequence.
- **Breadcrumbs** (Device Parameters, flushed before each access): `ArmConsumed` 1,
  `BtStatus` 11, `StatusBeforeDoorbell`, `FwLoadAccess` = `n | bar<<8 | offset<<12` for
  write n = 1..7, 0xff after the 7th, 0x100 before the first BAR2 read, 0x101 after the boot
  wait, 0x200 / 0x300 before RTI 1 / RTI 2.
- **Expected:** either B3 passes (`FwLoadAccess` reaches 0x300, `Bootstage1` 2, `Rti2Ms`)
  or the guest freezes again and, after the forced restart, the last `FwLoadAccess` names
  the access; `Arm` reads 0, so the reboot does not re-run B3 (Stage 3 without arm fails
  closed at `BtFailStep` 22 with no chip write).
- **Failure / abort:** any Wi-Fi fn0 change; `ArmConsumed` missing (arm not durable → stop).
- **Recovery:** forced guest restart (one), then rollback.  The next step is chosen by the
  named access: 0x100 → B3-I (`BootPoll` 1, new arm); a write 1..7 → m1n1 question, no run.

---

## Ask for the m1n1 owner (not for tonight's bench): bounded, reported forwarded accesses

Measured (EXP2579 launch log): `APCIE BAR window trap-forwarded guest 0xc0000000 -> phys
0x6c0000000 size 0x1000000 (EL2 posted mapping, map_hook=0)`; env `WOM1_WIFI_PCIE=1 _INTX=1
_DMA=1 _BAR_TRAP=1 HV_SERROR_INJECT=1`.  fn1 was covered; one forwarded fn1 access never
returned and held its vCPU at EL2 under `bhl`.

Requested in `hv_apcie_bar_hook` / `hv_pa_rw` for the PCIe BAR window (m1n1 257d408e
lineage, `src/hv_apcie_ecam.c`, `src/hv_vm.c`):
1. **In-flight marker:** before the access record {cpu, guest IPA, phys, width, R/W,
   CNTPCT} in a per-CPU slot; clear it after.  A proxy command (or the reset-time stats
   line) prints any slot still set — names the stuck access without guest PCs.
2. **Completion counters:** `started` and `finished` per direction (today only `reads` /
   `writes` incremented before the access).
3. **Bounded wait / release:** an access that cannot complete within a bound (the PCIe
   completion timeout of the port, or a fixed 50 ms) is abandoned: reads return
   all-ones, writes are dropped, the vCPU resumes, and one log line is printed
   (`HV: APCIE BAR access timeout cpu N ipa 0x… R/W width`).  If the hardware cannot
   abandon a load, at least release `bhl` before the device access so the other vCPUs
   and the proxy keep running and the watchdog can report.
4. **Guest-visible signal (optional):** a counter readable by the guest (e.g. a config
   register on the root port's emulated space) so a driver can detect a lost access.
Layer: m1n1 owns the posted path; the driver side already fails closed and leaves flushed
breadcrumbs.

---

## Results so far (bench, reported by the architect)

| Step | EXP | Package | Result |
|---|---|---|---|
| B1 | EXP2577 | 0.0.2.0 | PASS — fn1 started, 0x5f6914e4, BAR0 32 KiB, BAR2 4 MiB, FLR capable |
| B2 | EXP2578 | 0.0.2.0 | PASS — FLR 0, windows programmed, OTP b1 / u |
| B3 | EXP2579 | 0.0.2.0 | FAIL — guest froze (one forwarded fn1 BAR access never returned, vCPU held at EL2 under `bhl`); **did not reproduce, cause UNEXPLAINED** — candidate differences: breadcrumb flush timing, wait-verdict fix, boot age, DART state, fn0 firmware set.  No fix is claimed. |
| B3-D | EXP2583 | 0.0.3.0 | PASS — all 7 writes returned, BootMs 457, Bootstage1 2, Rti1Ms 15, Rti2Ms 16, PeripheralInfoBytesWritten 16 (device DMA write) |
| B4 | EXP2584 | 0.0.3.0 | PASS — RingsOpened 10, 1 HCI command, status 0, HCI version 0x09 (5.0) rev 0x4f5c (receipt 0x004f5c09), LMP 9 sub 0x821b, Manufacturer 15 |

Measured fn1 BARs: BAR0 0xC0CE8000 (32 KiB), BAR2 0xC0800000 (4 MiB) — inside the posted
window 0xC0000000 + 16 MiB.  The EXP2579 freeze stays a known open risk on every
chip-writing stage: each keeps the flushed breadcrumbs and the one-shot arm.

## Package for B4b / B5: AppleBcmBt 0.0.4.0 (commit 8ccef66dd, r9)

`.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.4.0-8ccef66dd/` (unsigned), builder
`wifibt-build\btbt-20261117T002659Z-r9`, RC 0, 0 errors:
sys `71e0e03d49dbcff9d91358584a9e7f17618685cc459419fe725a3d05e4b4ac7f`,
inf `2fdf631b9ed96bcf4c0668a7f0d4fb2619b5b63f3dff2aaac2384d9adaedda0c`,
cat `857ebfaecc81e1d6a563f5978b126d8b15e34718a148892f4f197c527bc22363`.
Only change against the validated 0.0.3.0 for stages ≤ 4: none on the chip path; new
for Stage 6: the radio policy on host commands (`RadioPolicy` INF default 1 =
receive-only).

**Per-machine data (Stage 5 only).**  On the Mac, from an ADT dump of THIS machine:
`bt_param_stage.py extract --adt <dump>` (stores address + both Taurus blobs in 0600
files under `~/.config/agx-bench`, prints lengths only).  Staging sends them on ssh stdin.
No address in any tracked file or receipt: receipts carry `BdAddrDecision` (0 kept the
controller's own, 1 set the platform's, < 0 refused) and `BdAddrMatchesPlatform` (0/1)
only.  After every run `bt_param_stage.py check <evidence>` must exit 0 (both byte orders,
text forms, calibration slices).

## B4b — vendor setup (Stage 5)

WHY THIS HYPOTHESIS: (1) EXP2584 proved the transport (rings, one HCI round trip);
(2) the setup sequence and chunking equal Asahi's (host tests: 21 calibration + 3 PTB
commands); (3) the blobs are this machine's own ADT data and the USI PTB it ran under macOS.

- **Staging:** `BT_POSTED_BAR_WINDOW=0xC0000000:0x1000000 bt_param_stage.py stage --stage 5 --arm`
  (with secrets; `RadioPolicy` written 1).
- **Single variable:** Stage 4 → 5 (adds calibration, PTB, Read_BD_ADDR, optional address set).
  No command in it transmits; the Windows stack is not started.
- **Expected:** B4 receipts again, then `CalBlobLength` 4688, `CalBfBlobLength` 4688,
  `SetupCalBf` 1, `PtbVerdict` 3, `SetupPlanStatus` 0, `SetupSteps` 25, `SetupStep` 24,
  `SetupLastHciStatus` 0, `BdAddrDecision` 0 or 1 (+ `BdAddrSetHciStatus` 0 when 1),
  `BtStatus` 18, `BadEntries` 0, `HciCommandsSent` 26 or 27.  Wi-Fi fn0 untouched.
- **Failure:** `BtFailStep` 15 (`SetupStep` / `SetupLastOpcode` / `SetupLastHciStatus` name the
  rejected command), 16 (address refused: controller default and no valid platform address),
  any freeze (breadcrumbs, arm already consumed).
- **Recovery:** rollback (remove devnode + package, `bt_param_stage.py clear`).

## B5 — Windows Bluetooth stack, radio off (Stage 6)

WHY THIS HYPOTHESIS: (1) B4b leaves a configured controller; (2) the child PDO
(`AppleBcmBt\BthxTransport`, compatible `MS_BTHX_BTHMINI`) is the Microsoft-documented
binding for non-USB radios; (3) the receive-only policy refuses every command that would
transmit or answer, so starting the stack cannot transmit.

- **Staging:** `BT_POSTED_BAR_WINDOW=0xC0000000:0x1000000 bt_param_stage.py stage --stage 6 --arm`
  (`RadioPolicy` 1).  Note: the arm is one-shot, so every later restart/reboot of fn1 fails
  closed (no radio) until re-armed — intended for the bench.
- **Single variable:** Stage 5 → 6 (child device + BthX + 2 ms poll).
- **Expected:** a child device under fn1 bound by the in-box `bth.inf` (BthMini) with Code 0,
  class Bluetooth; Windows shows a Bluetooth radio; receipts `ChildStatus` 0, `BtStatus` 20,
  then at disable/D0Exit: `PollTicks` > 0, `CmdTx` / `EventsRx` > 0, `BadEntries` 0,
  `ReadTooSmall` 0, `ReadEventMaxLength` ≥ 260, `ReadAclMaxLength` (the BthX sizing check),
  `RadioPolicy` 1, `PolicyRefused` ≥ 1 if BthPort tries page/inquiry scan (expected
  `PolicyFirstRefusedOpcode` 0x0c1a), `NotReadyWrites` 0.  Nothing transmitted.
- **Failure:** child Code 28 (no bth.inf match for `MS_BTHX_BTHMINI`) or Code 10; BthPort
  initialisation failure because a refused command was mandatory for it (then
  `PolicyFirstRefusedOpcode` names it → user decision whether to allow that one command);
  `ReadTooSmall` > 0 (MaxAclTransferInSize mismatch); `BadEntries` > 0; a freeze.
- **Recovery:** disable the radio device, rollback.
- **Known gap:** the three Linux 4378 quirks (MWS transport, LE Coded, LE extended
  advertising report PHY) are not applied (source not local, DOWNLOADS WANTED); they matter
  for scanning (B6), not for B5 initialisation.

## B6 — receive tests (gated)

- **B6a LE passive scan** (`RadioPolicy` 1 allows it: passive scanning sends nothing).
  Windows `BluetoothLEAdvertisementWatcher` with `ScanningMode = Passive` (or the BthPort
  default only if it is passive).  Expected: `EventsRx` grows, advertisement count > 0.
  Still **gated on the user's yes** as the first scan.  Count only; no device names or
  addresses recorded.
- **B6b inquiry / LE active scan / pairing (B7)**: **transmit** (inquiry ID packets, scan
  requests, connection setup) → `RadioPolicy` 0 via `--allow-transmit`, **only after the
  user's explicit yes**.

---

## 0.0.5.0 supersedes 0.0.4.0 for B4b/B5 (bench review: deny-list refused)

Package `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.5.0-3a02a42f8/` (unsigned),
commit 3a02a42f8, builder `wifibt-build\btbt-20261117T003356Z-r10`, RC 0, 0 errors:
sys `a159de48a910d23e4ac38bd43127848c34f0df8aa2c051da9c1d4ee4f241144a`,
inf `e52888f7dfa0a8d3316d986d7da1ba5eab67d1c295f527cd3007e862403df04d`,
cat `61aedd45cbc61c2c0a925c21d5ecf2c4e4efa532ed6544d38a1ea5f4adfc1653`.

**Radio policy = DEFAULT DENY** (`bcmbt_policy.c`).  In `RadioPolicy` 1 (INF default) a
stack command reaches the chip only if it is one of 97 local-only opcodes: controller
reads, Reset, event masks / filter, local parameters used only by refused air procedures,
local link-key store, local LE lists / keys / crypto, the inquiry cancels.  Conditional:
`Write_Scan_Enable` value 0 only; LE scan enable (legacy and extended) only to disable,
or for a passive scan when `PassiveScanAllowed` = 1 (B6a yes, default 0).  Everything
else — every connection-addressed, inquiry, paging, connection, advertising, periodic,
CIS/BIG, Status, Testing command and the whole vendor range 0xFC00–0xFFFF from the stack
— is answered locally with Command Disallowed, counted, first opcode recorded.  The
driver's own B4b vendor commands (0xFD97, 0xFE0D, 0xFC01) use the internal setup path,
not the stack filter.

Evidence: opcode numbers and names from Apple's IOBluetooth SDK header on the build host
(`MacOSX15.5.sdk/.../IOBluetooth.framework/Headers/Bluetooth.h`), every allowed entry
cross-checked against it by `tests/test_bt_bcmbt.py::test_allow_list_matches_sdk`; the
air semantics of each command are the Core specification's, **not on this host**
(DOWNLOADS WANTED) — the list stays limited to commands that are local by their
definition.  Host test: exhaustive 0x0000–0xFFFF — every unlisted opcode refused with any
parameters; mutation to default-allow is caught.

B4b and B5 run sheets above apply unchanged with this package, with these updates:
- B5 expected: `RadioPolicy` 1, `PassiveScanAllowed` 0, `PolicyRefused` ≥ 1 is normal (the
  stack will try commands outside the list); `PolicyFirstRefusedOpcode` recorded.  If
  BthPort refuses to initialise, the first refused opcode names the command it needed →
  user/architect decision to add that one opcode, with its source.
- B6a: `--passive-scan` sets `PassiveScanAllowed` 1 (user's yes); B6b/B7: `--allow-transmit`
  (`RadioPolicy` 0, user's explicit yes).

---

## B4b PASS (EXP2586), B5 STOP (EXP2587) on 0.0.5.0 → 0.0.6.0 for the B5 retry

- EXP2586 B4b PASS: SetupSteps 25, SetupLastHciStatus 0, PtbVerdict 3, calibration 4688,
  BtStatus 18, BdAddrDecision 1 (0xFC01 status 0; the controller reported the chip
  default, BdAddrMatchesPlatform 0 before the set).
- EXP2587 B5 STOP: child bound by the in-box stack ("Bluetooth Radio"), then BthMini events
  18 ×2 and 17 ("adapter failed … will not be used"), FAILED_POST_START.  PolicyRefused 2,
  first refused 0x100C (Read Local Simple Pairing Options); CmdTx 39 (27 setup + 12 stack),
  EventsRx 12, BadEntries 0, ReadTooSmall 0, ReadEventMaxLength 262, ReadAclMaxLength 1029
  (= 5 + 1024: MaxAclTransferInSize honoured).  Nothing transmitted.

Event IDs: no Microsoft documentation found for BthMini 17/18.  The same IDs under BTHUSB
(non-primary: community threads, EventTracker) read 17 = "local adapter failed in an
undetermined manner … will not be used" (details cite a command timeout / unresponsive
adapter) and 18 = "cannot store link keys on the local adapter".  Unverified for BthMini.

**0.0.6.0** (commit 84c126ca2, r11), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.6.0-84c126ca2/`:
sys `1764ff90ff68a144536f8f04916cbb5281274c9cc832018631088f2a33c3cee6`,
inf `949537a62901121c9bdd8281c9ecbbd0eb48bdce4243188fbcc2e428b47a0d90`,
cat `cafd49cf4d580ec2e868579bbcf4d8fe862ecda21e4f2f951aa4a0ef90a0bda7`.
- Allow-list +0x100C (architect classification, EXP2587; absent from the SDK header —
  documented exception, test-enforced) and +0x1007 Read Country Code (Informational,
  local, SDK-named).  Status group audited: all connection-addressed, AMP-obsolete, or the
  MWS query Linux marks broken on 4378 → nothing added.  Linux hci_sync is not local, so it
  is not cited as evidence; the full log below replaces guessing.
- Stack command log receipts (opcodes/status only): `PolicyRefused00..15` = op | count<<16,
  `PolicyRefusedLast`, `PolicyRefusedTotal`, `PolicyRefusedDistinct`; `StackCmd00..31` =
  op | HCI status<<16 | refused<<24 | bit 31 valid (status 0xFF = no reply yet),
  `StackCmdCount`.  Written at D0Exit and every ~2 s while the stack runs.
- B5 retry: same staging as B5 (`--stage 6 --arm`, RadioPolicy 1, PassiveScanAllowed 0);
  expected: radio stays up, or the log names every refused opcode and any command the chip
  answered with an error (e.g. a link-key store command → event 18).

---

## 0.0.6.0 validated (EXP2593 B4b, EXP2594 B5, EXP2595 B6a) → 0.0.7.0

Bench results (architect): B4b PASS (EXP2593), B5 PASS (EXP2594), B6a passive LE scan PASS
(EXP2595: 944 advertising reports from 26 sources, refusals unchanged).  One BthMini 18
(link keys) at every stack start; its source lies among stack commands 32-55, beyond the
0.0.6.0 32-entry log.

**0.0.7.0** (commit e2a25a9c3, builder r12 `btbt-20261117T080130Z-r12`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.7.0-e2a25a9c3/`:
sys `7813ddfdcb4ba90ac8653008bbd10019493e5435978e39f7d8a493d9079e756c`,
inf `184463a791a6a708bb3cd2b9e9c051e7ea089adccb953e7f6cf6f88f6b36136e`,
cat `25ed8155eb2397f42f4d401e1e4a1565552ceceecede1128588849b8b78a6371`.

- **Scan type from the controller.**  An admitted LE Set Scan Parameters (0x200B) or LE Set
  Extended Scan Parameters (0x2041) is only *pending*; the type (passive/active) is recorded
  when the controller answers it with Command Complete status 0.  A non-zero status (Command
  Complete or Command Status) ends the pending command and keeps the previous type; a
  refused or malformed parameter command never reaches the chip and changes nothing.  Two
  outstanding parameter commands record the conservative OR (active wins).  A completion
  nobody admitted makes the type unknown.  An admitted Reset (0x0C03) makes both types
  unknown.
- **Enable without a confirmed type is refused.**  Source search for the controller's
  default LE scan type on this host: the IOBluetooth SDK header `Bluetooth.h` defines
  `BluetoothLEScanTypePassive = 0x00` / `Active = 0x01` but states no default; the Asahi
  tree in `.local/reference/asahi-wireless/linux` has no `net/bluetooth` or
  `include/net/bluetooth` scan code; the Core specification is not on this host
  (DOWNLOADS WANTED).  No local source cites the default as passive → LE Set (Extended)
  Scan Enable with enable=1 is refused until a parameter command with the passive type has
  been confirmed.  Disable is always allowed.  Expected effect on B6a: none if the Windows
  stack sends parameters before every enable (EXP2595 suggests it does: refusals were
  unchanged); otherwise PolicyRefused names 0x200C/0x2042 and no scan runs (fail-closed).
- **Stack command log 64 entries** (`StackCmd00..63`, same encoding) and a **failure log**:
  `StackFailTotal`, `StackFail00..15` = op | status << 16 | sequence index << 24 (index
  0xFF = beyond the 64-entry sequence or no matching pending command), every controller
  Command Complete/Status with a non-zero status in arrival order.  Policy refusals never
  enter it.  The B5 run names the BthMini 18 source wherever it lies.
- **`bt_param_stage.py clear`** now also writes PassiveScanAllowed 0 and RadioPolicy 1 and
  echoes them (`BT_CLEARED addr=False passive=0 radio=1`).

Host tests: `test_policy` (exhaustive default deny unchanged; confirmation contract: not
confirmed → refused, confirmed passive → allowed, failed active keeps passive, Command
Status failure, refused parameters, stray completion, two outstanding, completion without
a status byte, Reset, extended path, determinism), `test_cmdlog` (entries 32-63, failure
log with index, beyond-sequence failure, 16-entry cap), `tests/test_bt_bcmbt.py` 12 passed.

**Re-run for 0.0.7.0** (single variable: package 0.0.6.0 → 0.0.7.0, stage and parameters
as EXP2594/EXP2595): B5 receipts `StackFailTotal`, `StackFail00..15`, `StackCmd32..63`; B6a
expected unchanged (adverts > 0, PolicyRefused as EXP2595).  Failure criterion: B6a with
PolicyRefused containing 0x200C/0x2042 → the stack enables without a confirmed passive
parameter command; report and stop, no policy relaxation without the Core spec source.
RISK and rollback as B5/B6a.  No transmit; B6b/B7 remain gated on the user's yes.

---

## 0.0.7.0 regression PASS (EXP2596) → 0.0.8.0: radio tiers, capability receipts

EXP2596 (architect): B4b, B5, B6a PASS on 0.0.7.0 (835 adverts, 15 sources); StackFailTotal 0;
no stored-link-key command issued, yet one BthMini 18 per stack start.  B6b (transmit, user
yes) is preregistered as EXP2597 on **0.0.7.0 RadioPolicy 0**; 0.0.8.0 does not change it.

**0.0.8.0** (commit 75b2c1b2a, builder r13 `btbt-20261117T092927Z-r13`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.8.0-75b2c1b2a/`:
sys `26a97e1316df86c3d58d49ae84cb6f13b9680010b71f827f7f3a8a148bcfc98b`,
inf `ce3fdc21dfe925b17e54ddf5efd1cbbe2fb812fc3c46e6595b0a903e773c2c1f`,
cat `16c3b9a11ef3c63d6d765bfa748ef988563f39b8b9a1f5c94a200dc8b687714a`.

### Radio tiers (`Parameters\RadioPolicy`; stager `--radio-tier discovery|pairing`)

| Value | Tier | Passes (cumulative) | Still refused |
|---|---|---|---|
| 1 (default, any unknown value) | receive-only | allow-list (99 local commands), passive LE scan only with B6a yes and a confirmed passive type | everything else |
| 2 | discovery | + Inquiry 0x0401; LE scan enable for any scan type (active scan), confirmed or not | advertising (legacy/extended/periodic), Write_Scan_Enable ≠ 0, every connection command, SCO/eSCO, test modes, Status/Testing groups, vendor 0xFC00–0xFFFF |
| 3 | pairing | + 45 entries: BR/EDR Create/Cancel/Accept/Reject Connection, Disconnect, packet type, Authentication Requested, Set Connection Encryption, Link Key / PIN / IO Capability / User Confirmation / Passkey / OOB replies and negative replies, Remote Name Request (+cancel), remote features/version/clock offset, Role Discovery, Read/Write Link Policy; LE Create Connection (+cancel, extended), Connection Update, Remote Used Features, Start Encryption, LTK replies, remote connection parameter replies, Set Data Length, Read Local P-256 Public Key, Generate DHKey, Read/Set PHY; Write_Scan_Enable 0 or **2 (page scan: connectable, not discoverable)** | advertising, inquiry scan (Write_Scan_Enable 1/3), SCO/eSCO, sniff/hold/park, Switch Role, test modes, Status/Testing groups, vendor range |
| 0 | open | everything, vendor range and advertising included | — |

Names: every tier entry is `kBluetoothHCICommand<name>` of the IOBluetooth SDK header (checked
by `test_allow_list_matches_sdk`).  Host test: exhaustive 0x0000–0xFFFF per tier — a tier passes
exactly the union of its own and the lower tiers' unconditional entries; vendor range,
advertising, SCO, sniff/park, test, Status/Testing refused in tiers 2 and 3; Write_Scan_Enable
and LE scan-enable rules per tier; registry mapping (unknown → 1).  Decision recorded here:
page scan (value 2) is in the pairing tier because Accept Connection Request answers an
incoming page, which needs it; inquiry scan (discoverable) stays out of every tier but 0.

### Capability receipts (BthMini 18 lead)

The controller's Command Complete (status 0) replies the stack received are kept verbatim
and written with the command log (every ~2 s and at D0Exit): `CapsLocalCommands` (0x1002, 64
octets), `CapsLocalFeatures` (0x1003, 8), `CapsExtFeatures0..3` (0x1004 pages, 8 each) with
`CapsExtValid` (bit mask) and `CapsExtMaxPage`, `CapsLeFeatures` (0x2003, 8), `CapsUpdates`.
REG_BINARY, chip capabilities only.  Decode on the Mac:

    reg query <device key> > caps.txt   (on the guest; copy back)
    python3 tools/bt/bt_caps_decode.py caps.txt

Feature bits are named from the SDK header's `BluetoothFeatureBits` (page 0 bytes 0–7, page 1
byte 0, page 2 byte 0) and `BluetoothLEFeatureBits`.  **Gap:** the SDK header has no octet/bit
names for the supported-commands bitmap (`uint8_t data[64]` only), so the decoder prints set
positions and states "NOT DECODED" for link-key commands.  With `--command-map CSV` (octet,
bit, name from the Core specification, Vol 4 Part E, Read Local Supported Commands — DOWNLOADS
WANTED) it lists every unsupported command whose name contains "LinkKey".  No bit position is
guessed.  Expected use: B5 on 0.0.8.0 at tier 1 records the bitmap; with the map, the BthMini
18 hypothesis "the controller reports Read/Write/Delete Stored Link Key unsupported" is
confirmed or excluded from the receipt alone.

### Re-run for 0.0.8.0 (tier 1, regression + capability receipts)

Single variable 0.0.7.0 → 0.0.8.0, RadioPolicy 1, stage and parameters as EXP2596 (B4b, B5,
B6a).  Expect: as EXP2596; new receipts `CapsUpdates` ≥ 3, `CapsLocalCommands`,
`CapsLocalFeatures`, `CapsLeFeatures` present.  Failure: any difference from EXP2596 in
PolicyRefused or adverts > 0.  RISK/rollback as B5/B6a.

---

## B7 — pairing (RadioPolicy 3) — GATED on Pavel's explicit yes for pairing

Preconditions: 0.0.8.0 tier-1 regression PASS (above); B6b result (EXP2597) known; Pavel
names the peer device he owns and agrees to pair it.  Single variable versus the 0.0.8.0
tier-1 run: RadioPolicy 1 → 3 (`bt_param_stage.py stage --stage 6 --radio-tier pairing`).
Not tier 0: the vendor range and advertising stay refused, so the run also proves that
pairing needs nothing outside tier 3 (any refusal is named by the log).

Steps (operator or Codex drives the guest screen; **the pairing confirmation is Pavel's
click**, on the guest and on the peer):
1. Stage tier 3, boot, verify receipts `RadioPolicy 3`, `BtStatus` as B5, BthMini 17 absent.
2. Peer in pairing mode (Pavel).
3. Guest: Settings → Bluetooth & devices → Add device → Bluetooth; wait for the peer in the
   list (count of listed devices may be recorded; no names in any tracked file or log).
4. Select the peer; when the numeric-comparison / passkey dialog appears, **Pavel** compares
   and clicks Connect/Pair on both sides.  Operator never confirms.
5. Wait for "Connected"/"Paired" (≤ 60 s).  Optionally exercise the device (e.g. audio is
   out of scope: SCO is refused; HID/LE peripherals only).
6. Collect receipts, then roll back (below).

Receipts (counts and status only): PolicyRefusedTotal/Distinct/table (expected: no refusal of
a tier-3 opcode; any refused opcode named), StackFailTotal + StackFail00..15, StackCmdCount,
CmdTx/EventsRx/AclRx/AclTx counters, BthMini event IDs with counts, number of paired
Bluetooth devices before/after (`Get-PnpDevice` count of `BTHENUM\*`/`BTHLE\*`/`BTHLEDevice\*`
instances — count only, no instance id printed), Caps* receipts.  Screenshots, if taken,
stay out of tracked files (they show device names).

Failure criteria: bugcheck or guest hang; BthMini 17 (adapter failed); pairing dialog never
appears within 60 s; pairing fails with a refused opcode (name it, stop — no tier change in
the same run); StackFail with a security-related status; Wi-Fi link lost.

Rollback (in this order): (a) guest: Settings → Bluetooth & devices → the peer → Remove
device (removes the bond and its stored keys); verify the paired-device count is back to the
pre-run value; (b) peer: forget the guest (Pavel); (c) `bt_param_stage.py clear` (RadioPolicy 1,
PassiveScanAllowed 0, secrets removed); (d) package rollback as B5 if the run failed.  If the
Settings removal fails: `pnputil /remove-device` on the counted BTHENUM/BTHLE instances
(ids handled in the shell only, not logged), then reboot and recount.

No transmit outside tier 3; no advertising; no tier 0.

---

## 4378 quirks — what is missing, what local evidence exists (no implementation)

Linux sets three HCI quirks for BCM4378 in `hci_bcm4377.c` (`broken_mws_transport_config`,
`broken_le_coded`, `broken_le_ext_adv_report_phy` → `HCI_QUIRK_BROKEN_MWS_TRANSPORT_CONFIG`,
`HCI_QUIRK_BROKEN_LE_CODED`, `HCI_QUIRK_FIXUP_LE_EXT_ADV_REPORT_PHY`); 4377 has
`broken_ext_scan` instead.  The driver comment states only the symptom.  What each quirk
*does* lives in Linux `net/bluetooth/hci_sync.c` / `hci_event.c` (not on this host; GPL,
behaviour reference only).

| Quirk | Linux comment (local) | Missing for an implementation | Local evidence (behaviour only) | Our exposure now |
|---|---|---|---|---|
| MWS transport config | chip "erroneously claims to support MWS Transport Configuration" | which command the core then skips and how it detects support (hci_sync.c); its opcode and the supported-commands bit (Core spec) | `bluetoothd` strings: `OI_DHCI_CMD_ID_MWS_SET_TRANSPORT_LAYER_OPCODE`, `..._MWS_SET_CHANNEL_PARAMETERS_OPCODE`, `..._MWS_SIGNALING_OPCODE`, "Received MWS …" — macOS *sets* MWS coexistence state; no string for reading the transport configuration | No MWS command is in any tier 1–3 list, so the stack cannot reach the chip with it (answered 0x0C locally); tier 0 passes it.  The command log names it if Windows sends one. |
| LE Coded PHY | (no comment; flag `broken_le_coded`) | which commands/parameters the core stops using (coded PHY in scan/connect/PHY commands) | `bluetoothd`: "LELR is not enabled, disable coded PHY", "Enable coded PHY from first approach", coded-PHY scan parameter keys — macOS gates coded PHY behind its own LE-long-range switch | LE Set Extended Scan Parameters passes in every tier with any PHY mask; tier 3 passes Set PHY / Extended Create Connection with coded PHY.  Candidate filter: refuse a coded-PHY bit — needs the parameter layout and bit from the Core spec. |
| Ext adv report PHY | "stuffs flags inside reserved bits of Primary/Secondary_PHY inside LE Extended Advertising Report events which have to be ignored" | the event layout offsets and the exact mask Linux applies (hci_event.c); Core spec event definition | `bluetoothd`: "Could not get the primary PHY of the LE extended advertising report event", "Overriding primaryPHY:%d instance:%d", report format with primaryPHY/secondaryPHY — macOS validates and overrides the primary PHY | Windows receives the raw event; possible effect: wrong PHY values in reports (EXP2595/2596 scanning worked).  Fix site: event path before the FIFO, mask the reserved bits — needs the layout + mask. |

The kernel side (`BootKernelCollection.kc`: `ACIPCChip4378`, "4378B1/B3 detected") carries only
the transport; the HCI-level handling is in `/usr/sbin/bluetoothd`.  Disassembling
`bluetoothd` around these strings could give the macOS masks (behaviour only, no copying) —
not done tonight; the Core spec + Linux hci_event.c/hci_sync.c (DOWNLOADS WANTED) are the
cleaner source.  No quirk is implemented without one of them.

---

## Pre-B7 review of the pairing tier → 0.0.9.0

Inputs: EXP2598 (B6b, 0.0.7.0 open policy: stack start 50 commands incl. its own LE
advertising 2006/2008/200A/2005/200A; inquiry preceded by **0C59**; LE active scan
200B/200C), EXP2596/EXP2599 (tier 1: refused set 2006 ×1, 2008 ×2, 200A ×3, 0C1A ×1, stack
healthy), SDK names.  No pairing has run yet, so "what pairing sends" below is derived from
the SDK command names and their documented purpose, not from a log — the B7 log is the
check.

**Finding 1 (fixed in 0.0.9.0).**  Every Inquiry in EXP2598 was preceded by 0x0C59
`WriteInquiryResponseTransmitPower` — refused in tiers 2/3 of 0.0.8.0, so discovery would
have started with a refusal.  Added to the discovery tier (it only sets the inquiry-procedure
transmit power).
**Finding 2 (fixed, hypothesis).**  `ReadEncryptionKeySize` 0x1408 (Status group) is the
host's check of a connection's key size after encryption is switched on (key-size downgrade
defence); a refusal could make the stack drop the link it just paired.  Added to the pairing
tier; the B7 log keeps or removes it.

### Why each pairing-tier entry is needed (46)

| Opcode | SDK name | Needed for |
|---|---|---|
| 0405 / 0408 | CreateConnection / CreateConnectionCancel | BR/EDR: Windows (initiator) opens the ACL link to the peer; cancel on user abort |
| 0406 | Disconnect | end the link after pairing / on failure / on Remove device |
| 0409 / 040A | AcceptConnectionRequest / RejectConnectionRequest | the peer reconnects to Windows (typical after pairing for HID/audio); reject for unknown peers |
| 040B / 040C | LinkKeyRequestReply / NegativeReply | controller asks the host for a stored key at authentication; negative reply on first pairing starts SSP |
| 040D / 040E | PINCodeRequestReply / NegativeReply | legacy (pre-2.1) peers; negative reply refuses legacy pairing cleanly |
| 040F | ChangeConnectionPacketType | Windows sets the allowed packet types of a new ACL link |
| 0411 | AuthenticationRequested | starts authentication (SSP) on the link |
| 0413 | SetConnectionEncryption | encrypts the link after authentication |
| 0419 / 041A | RemoteNameRequest / Cancel | device name in the Add-device list and after connection |
| 041B / 041C / 041D | ReadRemoteSupportedFeatures / ExtendedFeatures / VersionInformation | SSP and Secure Connections support of the peer are read from its features before pairing |
| 041F | ReadClockOffset | faster reconnection paging; issued after connection |
| 042B / 0434 | IOCapabilityRequestReply / NegativeReply | SSP step 1: exchange of IO capabilities (numeric comparison needs DisplayYesNo) |
| 042C / 042D | UserConfirmationRequestReply / NegativeReply | SSP numeric comparison: the user's Yes/No (Pavel's click) |
| 042E / 042F | UserPasskeyRequestReply / NegativeReply | SSP passkey entry (keyboards) |
| 0430 / 0433 / 0445 | RemoteOOBDataRequestReply / NegativeReply / RemoteOOBExtendedDataRequestReply | OOB association: negative reply is what Windows sends when no OOB data exist; the extended reply is the Secure Connections form |
| 0809 | RoleDiscovery | Windows reads master/slave role of the new link |
| 080C / 080D | Read/WriteLinkPolicySettings | per-link policy (role switch, sniff permission) set after connection |
| 1408 | ReadEncryptionKeySize | Finding 2 |
| 200D / 200E / 2043 | LECreateConnection / Cancel / LEExtendedCreateConnection | LE central connection (legacy or extended form, Windows picks by LE features) |
| 2013 | LEConnectionUpdate | connection-interval change after pairing (service discovery uses a fast interval) |
| 2016 | LEReadRemoteUsedFeatures | LE features of the peer (encryption, data length) |
| 2019 | LEStartEncryption | LE pairing phase 3 and every reconnection |
| 201A / 201B | LELongTermKeyRequestReply / NegativeReply | peripheral-role key request (Windows as peripheral, e.g. a phone connecting); negative reply when no key |
| 2020 / 2021 | LERemoteConnectionParameterRequestReply / NegativeReply | the peer asks for new connection parameters (common with HID/LE devices) |
| 2022 | LESetDataLength | data-length extension for the new link |
| 2025 / 2026 | LEReadLocalP256PublicKey / LEGenerateDHKey | LE Secure Connections: ECDH key pair and DHKey if the host uses the controller for them |
| 2030 / 2032 | LEReadPhy / LESetPhy | 2M PHY upgrade after connection (coded PHY see quirk table) |

### What a pairing will send that tier 3 still refuses (expected; each is named by the log)

Classic device, SSP numeric comparison: Write_Scan_Enable **3** (inquiry + page scan) while
the Settings "Add device" page is open — Windows makes itself discoverable (EXP2596/EXP2599
already refused one 0C1A non-zero value at tier 1; the stack continued); sniff/sniff-subrating
0803/0804/0811 and link-supervision/flush timeouts 0C37/0C28 for HID links (power/robustness,
not needed for pairing); SCO/eSCO 0428/043D for audio devices (out of scope); Read RSSI 1405
(Settings signal display).  LE device, LE Secure Connections: no further command expected
beyond the table — SMP runs over ACL (L2CAP), its crypto uses LE Encrypt/LE Rand (tier 1) or
P-256/DHKey (tier 3); resolving-list and address-resolution commands are tier 1.
**Advertising:** central-role pairing needs none.  Tier 3 refuses 2006/2008/2009/200A and
the extended/periodic advertising set (host test "never" list, every tier but 0); EXP2596/2599
show the stack tolerates the refusal (it retries 200A three times, then carries on).

### B7 uses tier 3 — never tier 0

EXP2598 showed that under RadioPolicy 0 the Windows stack starts **LE advertising by itself**
(2006/2008/200A status 0) with no user action.  B7's run sheet above is therefore fixed to
`--radio-tier pairing` (RadioPolicy 3); `--allow-transmit` (0) is not a fallback for B7.  A
pairing failure caused by a tier-3 refusal is reported with the refused opcode and stops the
run; widening the tier is a separate, reviewed change.  Package for B7: **0.0.9.0**, preceded
by a tier-1 regression of 0.0.9.0 (B4b/B5 only) that also records the new BD-address
receipts.

**0.0.9.0** (commit a83da6953, builder r14 `btbt-20261117T100444Z-r14`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.9.0-a83da6953/`:
sys `d1655c5166db6eea2d95e446b16b1d566211c1a5deef8d5d3e7751ddef3c5575`,
inf `258b7117e3ff8cbb4128feb5a38140e1a6c98fdcb39abf56f4b8751ef657235b`,
cat `5c5188a0602fc4ce1c44c73efad1ab6e8dae46f4a0eb1d3f8a7b422a61366c24`.

### BthMini 18 — non-HCI causes visible locally

Facts: one event per stack start (EXP2594/2596/2599, also under open policy EXP2598); no
command failed (StackFailTotal 0 at tier 1); 0C0D/0C11/0C12 never sent; CapsLocalCommands
octet 6 = 0xEF, octet 7 = 0xFF.

1. **Message meaning (non-primary sources).**  Under BTHUSB the same ID is the warning that
   Windows cannot store link keys *on the adapter*, so keyboards may not work before the OS
   starts (pre-boot HID).  If BthMini uses it the same way, it is informational for a
   built-in radio with no firmware-side HID proxy and does not affect pairing (keys are
   kept by the host in the registry).  B7 confirms: a pairing that survives a stack restart
   proves host-side key storage works.
2. **Supported-commands bits.**  Octet 6 has exactly one clear bit (bit 4).  Which command it
   is needs the Core-spec table (not local; recall, unverified: octet 6 bits 5–7 are the three
   stored-link-key commands and bit 4 a deprecated unit-key command — if so, the stored-key
   commands are reported supported and bit 4 is irrelevant).  `bt_caps_decode.py
   --command-map` settles it once the table is available.
3. **Host key store.**  BthPort keeps paired-device keys under
   `HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Keys\<local address>`.  A local
   address that changed between starts would orphan keys under the old subkey.  Check on the
   guest (SYSTEM context; counts only): number of subkeys under `Keys` before/after B7 and
   after a stack restart — expected 1 radio subkey, stable.
4. **Address volatility.**  0xFC01 sets a volatile address; the driver re-sets the same
   platform (ADT) address at every setup before the child PDO exists (BdAddrDecision 1 and
   set status 0 in EXP2593/2596/2599).  New 0.0.9.0 receipts `StackBdAddrReads`,
   `StackBdAddrSame`, `StackBdAddrDiff` compare every Read_BD_ADDR reply the stack receives with
   the address left at setup (counts only; the address lives in driver memory only).  Expected
   Reads ≥ 1, Same = Reads, Diff = 0 at every start ⇒ the stack sees the same address across
   starts, which excludes cause 3.
5. **Transport capabilities.**  BthX QUERY_CAPABILITIES carries no key-storage field (ACL size,
   SCO support/channels only), so the transport cannot advertise or deny controller key
   storage — excluded.

---

## 0.0.9.0 tier-1 PASS (EXP2602) → 0.0.10.0: cross-review fixes

EXP2602 (architect): 0.0.9.0 tier-1 regression PASS; StackBdAddrSame 1, StackBdAddrDiff 0 — the
stack reads back the address set at setup (BthMini 18 cause 4 excluded for that start).

Cross-review `.local/handoff/night-20261117/review-applebcmbt-0090.md` (7 findings), each checked
against the code:

| # | Finding | Verdict | 0.0.10.0 |
|---|---|---|---|
| 1 | synthesized refusal always grants Num_HCI_Command_Packets = 1 | confirmed in code (`synth`) | refusal echoes the controller's remaining credit: last ncmd from any Command Complete/Status (NOP included) minus commands admitted since (`bcmbt_policy_credit`); never more than the controller gave; host test |
| 2 | policy checks the METHOD_NEITHER buffer, BtSend re-reads it | confirmed | WRITE_HCI copies the command once (≤ 258 B) into `cmdCopy`; policy and BtSend use only the copy; source test |
| 3 | SCO through AcceptConnectionRequest / Set_Event_Filter auto-accept | confirmed (no link-type or flag check) | Set_Event_Filter type 0x02 only with Auto_Accept_Flag 0x01 and exact length, every tier below 0; Accept_Connection_Request only for a remembered ACL Connection Request (event 0x04, 4-entry table, address in memory only, consumed on accept; unknown/SCO/eSCO refused); Reject unchanged; exhaustive test unchanged + new cases |
| 4 | ~110 registry writes every 2 s | confirmed | work-item writer hashes the log/caps/counters and skips unchanged state; heartbeat every 30 runs (~60 s); D0Exit always writes; receipts LogWrites/LogSkips |
| 5 | refusal counted though not delivered (FIFO full) | confirmed | cmdlog and first-refused only when queued; new `PolicyRefusalDropped`; `PolicyRefused` stays the count of refusal decisions |
| 6 | Write/Delete Stored Link Key in tier 1 | accepted (persistent key material) | moved to tier 3; EXP2596/EXP2599 logs show the stack never sent 0C11/0C12 at tier 1; Read Stored Link Key stays tier 1 |
| 7 | Send Keypress Notification "0x0460" missing | accepted with a correction: the SDK places it in the HostController group (0x03, 0x0060) → **0x0C60**, refused with Command Complete (not Command Status as the review states) | 0x0C60 in tier 3 |

Rejected: nothing.  Corrected: finding 7's opcode and refusal-event type.  Not changed: deferring a
refusal until the next credit (finding 1 alternative) — echoing the remaining credit gives the
same flow control without holding the stack's write.

Auto-accept flag values (0x01 = do not auto-accept) and the Connection Request layout
(BD_ADDR 6, Class of Device 3, Link_Type 1: 0 SCO, 1 ACL, 2 eSCO) are from the Core
specification as recalled (not on this host); the tests fix the behaviour, the B7 log checks it.

**0.0.10.0** (commit f7f5132f8, builder r15 `btbt-20261117T103427Z-r15`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.10.0-f7f5132f8/`:
sys `8f3fc9e19e967d6e4146b232d779beea982aa9a98d3f70cb7c6065cb82dbc935`,
inf `7a1fd8332955c9f1d3505d2c0b7db6658924294c49b737fc0decb67611407635`,
cat `79daa47f4a4a93e92ab2b24036d99b076f2fdc0df0daf71248d4f503201dbf43`.
Tier sizes: tier 1 97, discovery +2, pairing +49.  B7 package: 0.0.10.0 at tier 3, preceded by a
tier-1 regression of 0.0.10.0 (B4b/B5).

---

## Re-review of 0.0.10.0 → 0.0.11.0

Re-review (`review-applebcmbt-0090.md`, "RE-REVIEW 0.0.10.0"): 5 FIXED, 2 FIXED BUT NEW DEFECT; both
new defects reproduced first against the 0.0.10.0 code (RED: ACL→reject→SCO→accept admitted;
SCO→ACL accept refused; credit 0 after an admitted, unsent command).

- **1a credit after a failed send.**  An admitted command takes a credit epoch (number of
  Command Complete/Status events so far) under the lock; when `BtSend` fails, the driver takes the
  lock again and `bcmbt_policy_send_failed` un-counts exactly that command if no controller credit
  event arrived in between (an intervening event already reset the count without it; commands
  admitted after the event stay counted).  D0Exit resets the credit to the post-setup 1 and empties
  the connection table (`bcmbt_policy_power_reset`).  Receipt `CmdSendFailed`.
- **3a pending connections** — `bcmbt_conn`, a state table with one entry per peer address (the
  newest request):

  | input | entry of that address |
  |---|---|
  | Connection Request (event 0x04), Link_Type T | replaced by T |
  | Accept_Connection_Request | passes only while the entry is ACL; entry unchanged |
  | Reject_Connection_Request admitted | cleared |
  | Connection Complete (0x03) — success, failure, accept timeout | cleared |
  | Synchronous Connection Complete (0x2C) | cleared |
  | Reset admitted, D0Exit | all cleared |
  | table full (4) | oldest entry of any address evicted → its Accept refused |

  Host test: a reference model (per address: none / newest request type) checked over every
  sequence of 5 inputs from {request A ACL/SCO/eSCO, request B ACL/SCO, accept A/B, reject A/B,
  complete A/B, sync complete A/B, reset, D0Exit} — 759 375 sequences, each followed by an Accept
  for both addresses — plus reject-then-SCO, timeout-then-SCO, stale-SCO-then-ACL, overflow and
  malformed-event cases.  Event layouts as recalled from the Core spec (labelled in `bcmbt_conn.h`).
- **Cosmetic, kept:** `PolicyRefused` counts refusal decisions (D0Exit); `PolicyRefusalDropped`
  counts the subset whose synthesized event could not be queued (WRITE_HCI failed, not in the
  command log).  Delivered refusals = PolicyRefused − PolicyRefusalDropped = PolicyRefusedTotal.

**0.0.11.0** (commit 885be0a37, builder r16 `btbt-20261117T104440Z-r16`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.11.0-885be0a37/`:
sys `dfe14d0e22ba5b97d99d6ecb58122dc40d28dee744f8f9532abaa559788d805f`,
inf `f0b7bec691ee96e059d08577b2887a819e6bef9a47bc531cd49d474bf01fe4c9`,
cat `8fe5e879d1b1f8814a960d03ce11dd81c6d6ede0e25aee672948b97bba5d48c0`.
B7 package: 0.0.11.0 at tier 3.  The tier-1 regression of 0.0.10.0 stays valid for tier 1 (the
0.0.11.0 changes touch only tier-3 accept logic, the failed-send path and D0Exit).

---

## B7 preparation — two pairings walked through tier 3, ACL path, final run sheet (0.0.12.0)

Sources: **LOG** = the bench's EXP2598 open-policy stack log (`.local/experiments/EXP2585-wifirest/evidence/w2/t7-*-stk.txt`: 62 stack commands at start, inquiry, LE active scan) and the tier-1 runs EXP2596/2599/2602/2605 (same refused set, adapter healthy).  **SDK** = IOBluetooth `Bluetooth.h` names.  Everything else is the Bluetooth Core specification's sequence as recalled and is marked **UNVERIFIED**; the B7 command log (StackCmd00..63, StackFail, PolicyRefused) checks it.

### Stack start at tier 3 (LOG, 62 commands)

`0C03 1009 1002 1005 1001 1003 100C 0C56 0C20 0C7A 0C01 0C58 0C18 0C1C 0C47 0C1E 0C43 0C45 0C24 0C52 0C33 0C13 2003 201C 2002 200F 202F 2024 0C6D 2007 2001 100B 0C1A … 0C52/0C24 … 2006 2008 200A 2005 200A … 0C59 0401 200B 200C 200C … 200A 2008 … 0C03`.
At tier 3 every one passes except **2006, 2008, 200A** (the stack's own LE advertising) and a **non-zero 0C1A** if it asks for inquiry scan.  The same set was refused at tier 1 in EXP2596/2599/2602/2605 and the stack carried on (BthMini 17 absent, scans worked) — observed, not inferred.

### Walk 1 — classic device, Secure Simple Pairing numeric comparison, Windows initiates

| # | Step | Command (dir) / event | Tier 3 | Basis |
|---|---|---|---|---|
| 1 | Add device: discovery | 0C59 Write Inquiry Response Tx Power, 0401 Inquiry (CS) → Inquiry Result / Extended Inquiry Result events, Inquiry Complete; 0402 cancel | admitted | LOG (0C59→0401), cancel UNVERIFIED |
| 2 | Windows discoverable while the page is open | 0C1A value 3 (or 1) | **refused**, Command Complete 0x0C | tier-1 runs refused one non-zero 0C1A, stack continued; value receipted now (ScanEnableReq*) |
| 3 | Name in the list | 0419 Remote Name Request (CS) → Remote Name Request Complete; 041A cancel | admitted | UNVERIFIED (EXP2598 inquiry issued none) |
| 4 | Connect | 0405 Create Connection (CS) → Connection Complete (ev 0x03) | admitted; pending table untouched (outgoing) | UNVERIFIED |
| 5 | Link setup | 041B/041C remote features, 041D version, 041F clock offset, 040F packet type, 0809 role discovery, 080D Write Link Policy | admitted | UNVERIFIED |
| 6 | Link maintenance | 0C37 Write Link Supervision Timeout, 0C28 Write Automatic Flush Timeout, 0803/0811 sniff, 1405 RSSI | **refused** (CC for 0C37/0C28/0811/1405, CS for 0803 since 0.0.12.0) | UNVERIFIED that Windows sends them; failure only of that setting |
| 7 | Authenticate | 0411 Authentication Requested (CS) → Link Key Request ev → **040C** Link Key Request Negative Reply (CC) | admitted | UNVERIFIED |
| 8 | SSP IO capabilities | IO Capability Request ev → **042B** IO Capability Request Reply (CC) → IO Capability Response ev | admitted | UNVERIFIED |
| 9 | Numeric comparison | User Confirmation Request ev → **Pavel clicks on both sides** → **042C** User Confirmation Request Reply (CC); a "No" → 042D | admitted | UNVERIFIED |
| 10 | Keys | Simple Pairing Complete ev, Link Key Notification ev (host stores the key in BTHPORT\…\Keys), Authentication Complete ev | events only | UNVERIFIED |
| 11 | Encrypt | 0413 Set Connection Encryption (CS) → Encryption Change ev → **1408** Read Encryption Key Size (CC) | admitted | 1408 hypothesis (0.0.9.0) |
| 12 | Services | L2CAP signalling, SDP, then HID (PSM 0x11/0x13) or A2DP/AVDTP (PSM 0x19) — all ACL data | ACL is not filtered | — |
| 13 | Audio (HFP/HSP only) | 0428/0429/043D/043E (e)SCO setup | **refused** (CS) | by design; the profile fails, pairing does not |
| 14 | Reconnection by the device | Connection Request ev (ACL) → 0409 Accept (CS) → Connection Complete clears the entry | admitted only for the newest ACL request (bcmbt_conn); needs page scan = 0C1A value 2 | UNVERIFIED whether Windows asks for 2 or only 3 — ScanEnableReq2/3 answer it |
| 15 | Remove device | 0406 Disconnect (CS); 0C12 Delete Stored Link Key if the stack uses controller storage | admitted (tier 3) | UNVERIFIED (never seen) |

### Walk 2 — LE device, LE Secure Connections, Windows central

| # | Step | Command / event | Tier 3 | Basis |
|---|---|---|---|---|
| 1 | Scan | 200B Set Scan Parameters (active or passive) → CC, 200C enable / disable | admitted (tier ≥ 2: any type) | LOG (200B/200C, legacy form — Windows did not use 2041/2042) |
| 2 | Connect | 200D LE Create Connection or 2043 Extended (CS) → LE (Enhanced) Connection Complete meta ev; 200E cancel | admitted | UNVERIFIED which form |
| 3 | Link setup | 2016 Read Remote Used Features (CS), 2022 Set Data Length (CC), 2030/2032 PHY, 2013 Connection Update (CS), 2020/2021 remote parameter replies | admitted | UNVERIFIED |
| 4 | SMP pairing | Pairing Request/Response, public keys, confirm/random, DHKey check — all over ACL (L2CAP CID 0x0006); crypto via 2017 LE Encrypt / 2018 LE Rand (tier 1) and, if the host uses the controller for ECDH, 2025 Read Local P-256 Public Key / 2026 Generate DHKey (CS, tier 3) | admitted / ACL | UNVERIFIED |
| 5 | Numeric comparison | displayed by both sides, Pavel confirms — no HCI command (host-side SMP) | — | UNVERIFIED |
| 6 | Encrypt | 2019 LE Start Encryption (CS) → Encryption Change ev | admitted | UNVERIFIED |
| 7 | Key distribution, privacy | IRK/LTK over ACL; 2027 Add Device To Resolving List, 202D/202E address resolution, 2011 white list, 204E privacy mode | admitted (tier 1) | UNVERIFIED |
| 8 | GATT | ATT over ACL | not filtered | — |
| 9 | Advertising (peripheral role) | 2006/2008/2009/200A, 2036–2039 | **refused** | not needed for central pairing; tolerated (tier-1 runs) |

**4378 quirk exposure (LE):** the controller reports LE Coded PHY (CapsLeFeatures `ff79…`, byte 1 = 0x79 → bit 11 set) and Linux marks the 4378 `broken_le_coded`.  If Windows initiates with 2043 including the coded PHY, the connection may fail — LE is therefore the second target.

### Expected lists (tier 3, both walks)

**Admitted (pairing-relevant):** 0401 0402 0C59 0419 041A 0405 0408 0406 0409 040A 040B 040C 040D 040E 040F 0411 0413 041B 041C 041D 041F 042B 042C 042D 042E 042F 0430 0433 0434 0445 0809 080C 080D 0C0D 0C11 0C12 0C35 0C60 1408 200B 200C 2041 2042 200D 200E 2043 2013 2016 2017 2018 2019 201A 201B 2020 2021 2022 2025 2026 2027 2028 2029 202D 202E 2030 2031 2032 2011 2012 2010 204E, plus every tier-1 command of the stack start (LOG).

**Refused (expected, each named by the log):**

| Opcode(s) | What | Event | What Windows does (basis) |
|---|---|---|---|
| 2006 2008 2009 200A, 2036–2040 | LE advertising (stack-initiated) | CC 0x0C | retries 200A, carries on — observed EXP2596/2599/2602/2605 |
| 0C1A = 1 or 3 | inquiry scan (discoverable) | CC 0x0C | carries on — observed (one refusal per start at tier 1) |
| 0803 0804 0811 0805 0801 | sniff / park / hold | CS 0x0C (0.0.12.0) | link stays in active mode — UNVERIFIED |
| 0C37 0C28 | link supervision / flush timeout | CC 0x0C | defaults stay — UNVERIFIED |
| 0428 0429 043D 043E 042A | SCO/eSCO | CS 0x0C (accept/setup) | HFP/HSP audio fails; pairing unaffected — by design |
| 1405 | Read RSSI | CC 0x0C | no signal value in the UI — UNVERIFIED |
| 080B | Switch Role | CS 0x0C | role stays as created — UNVERIFIED |
| 0xFC00–0xFFFF | vendor | CC 0x0C | none sent by the stack so far (LOG) |

**Findings of the walk-through (fixed in 0.0.12.0, host-tested):**
1. Refusal event type — 0.0.11.0 refused every Link Policy command (Sniff Mode, Hold, Park, QoS, Switch Role, Flow Specification) and Refresh Encryption Key with a Command Complete, although they are Command-Status commands; a stack that waits for the Command Status could time out (→ adapter failed).  Now a per-opcode Command-Status list; Link Control cancels/replies (040B/040C/042B/042C/041A…) are Command Complete.
2. Host_Number_Of_Completed_Packets 0x0C35 — tier 1 admits Set_Controller_To_Host_Flow_Control (0x0C31); if the stack ever enabled it, every received ACL packet must be acknowledged with 0x0C35 or the controller stops sending data.  LOG shows no 0C31, so it is a precaution; 0x0C35 is in tier 3 and holds no command credit (it gets no Command Complete).
3. Oversize D2H ACL — BthMini reads ACL with 5 + 1024 bytes (ReadAclMaxLength 1029, EXP2587); a controller packet of 1025–1032 bytes passed validation but could never be read and blocked the ACL FIFO for good.  Now rejected at validation, counted (`AclRxOversize`), dropped.  Expected 0: the stack's Host_Buffer_Size (now receipted, `HostAclLen`) bounds the controller.
**Refusing is right (no change):** 0C1A 1/3 (discoverable = transmits inquiry responses to anyone; outgoing pairing does not need it), SCO (audio is out of B7's scope), advertising (central pairing does not need it), sniff/LSTO/RSSI (link parameters, not pairing).  Open risk: if Windows asks only for 0C1A = 3 and never 2, device-initiated reconnection (step 14) cannot work at tier 3 — B7 measures it (ScanEnableReq2/3) before any change.

### ACL data path

- WRITE_HCI: only `BTHX_TYPE_COMMAND` goes through `bcmbt_policy_check`; ACL goes straight to the ACL H2D ring (`bthx_write_parse`: length consistent, ≤ 1032).  Nothing in an ACL payload is inspected or logged.
- D2H: ACL from the ACL D2H ring is validated (header length matches, whole packet ≤ 1024) and queued to the ACL FIFO; backpressure leaves it on the ring.
- Receipts: `AclTx`, `AclRx` (packet counts; also written live since 0.0.12.0 when they move), `AclRxOversize`, `CtlAclLen/Pkts` (Read_Buffer_Size), `CtlLeAclLen/Pkts` (LE_Read_Buffer_Size), `HostAclLen/Pkts` (the stack's Host_Buffer_Size).  No payload, handle or address is written anywhere.
- Source test: `bcmbt_policy_check` appears once in WRITE_HCI, inside the command branch; no binary receipt is fed from the FIFOs.

### Final B7 run sheet

**First target: a classic BR/EDR phone (Pavel's own), Secure Simple Pairing numeric comparison, initiated from Windows.**  Why the safer first target: the whole pairing is outgoing (no dependency on page scan or the pending-connection table), every step in walk 1 is admitted, numeric comparison makes Pavel's click the consent step, audio (SCO) is not needed to pair, and it avoids the LE-coded-PHY quirk.  LE (walk 2) is the second run.

- Package **0.0.12.0**, single variable versus the 0.0.10.0 tier-1 run EXP2605: RadioPolicy 1 → 3 (`bt_param_stage.py stage --stage 6 --radio-tier pairing`), package 0.0.10.0 → 0.0.12.0 (tier-1-relevant change: refusal event types and two receipts only).  If the architect wants strict single variable, first a tier-1 run of 0.0.12.0 (B4b/B5, ~5 min).
- Gate: Pavel's explicit yes for pairing given in the bench session; Wi-Fi fn0 untouched; country unchanged.
- Steps:
  1. Stage tier 3, boot; check `RadioPolicy 3`, `BtStatus 20`, BthMini 17 absent, PolicyRefused set = {2006, 2008, 200A, non-zero 0C1A}.
  2. Snapshot counts: paired Bluetooth devices (`Get-PnpDevice` BTHENUM/BTHLE count, no instance ids), BTHPORT\Parameters\Keys subkey count (SYSTEM context, count only).
  3. Phone: Bluetooth settings open (discoverable).
  4. Guest: Settings → Bluetooth & devices → Add device → Bluetooth; wait for the phone (≤ 30 s).
  5. Select it; both screens show the same 6-digit number; **Pavel** confirms on the phone and clicks Connect on the guest.  Operator never confirms.
  6. Wait ≤ 60 s for "Paired"/"Connected".  Then 60 s idle; then Bluetooth off/on in the guest's quick settings (stack restart) and check the phone is still listed as paired.
- PASS: paired and the link encrypted (step 10/11 receipts: StackCmd has 0411/042B/042C/0413/1408 with status 0, StackFailTotal 0 for those), no refusal outside the expected list, no BthMini 17, Keys subkey count +1, AclTx/AclRx > 0, AclRxOversize 0, PolicyRefusalDropped 0, CmdSendFailed 0, Wi-Fi link unchanged, no bugcheck.
- FAIL (stop, collect, roll back): a pairing-relevant refusal (name it from PolicyRefused/StackCmd; no tier change in the same run); BthMini 17; pairing dialog absent after 60 s; bugcheck/hang; Wi-Fi link lost.
- Receipts to collect: everything of B5 plus ScanEnableReq0..3, CtlAclLen/Pkts, CtlLeAclLen/Pkts, HostAclLen/Pkts, AclTx, AclRx, AclRxOversize, CmdSendFailed, StackBdAddr*, LogWrites/LogSkips.  Counts and status only; screenshots stay out of tracked files.
- Rollback, in order: (a) guest Settings → Bluetooth & devices → phone → **Remove device**; recount devices and Keys subkeys (back to the step-2 values); (b) phone: forget the guest (Pavel); (c) `bt_param_stage.py clear` (RadioPolicy 1, PassiveScanAllowed 0, secrets removed) and read back; (d) on failure, package rollback as B5.  If Remove device fails: `pnputil /remove-device` on the counted BTHENUM instances (ids only in the shell), reboot, recount.

**0.0.12.0** (commit f18d875a8, builder r17 `btbt-20261117T105611Z-r17`, RC 0, 0 errors, C6385 ×2
unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.12.0-f18d875a8/`:
sys `1570296ef032d3861be37b69d5e10693c25e54cf6674e58769023c36fab932d2`,
inf `1eb2c45dc90b0fd42ba39f6cc44a5825af4416899babafe2d63a94be988fa6d1`,
cat `ad8a11d9fdbad9d91a6a24eacaec2e7d45e1a72b5e3f9cc0a1ad0b2988634082`.
0.0.11.0 (885be0a37, sys `dfe14d0e22ba5b97d99d6ecb58122dc40d28dee744f8f9532abaa559788d805f`) is
superseded for B7 by 0.0.12.0; tier sizes 97 / +2 / +50.

---

## Third review of 0.0.12.0, ACL size path → 0.0.13.0

Bench: 0.0.12.0 tier-1 PASS (EXP2611 reference m1n1; EXP2612/2613 integration image); all new counters 0; Write_Scan_Enable asked 0 once and 2 once (ScanEnableReq0/2 = 1, 1/3 = 0) — the stack asks for page scan only, so device-initiated reconnection is possible at tier 3.  Buffer receipts (EXP2611): controller ACL 1021 × 8, LE ACL 251 × 15, host (0x0C33) 1020 × 65535.

**(1) Controller → host.**  `bcmbt_d2h_validate` bounds the **whole** HCI ACL packet (4-byte header + payload) at `BCMBT_MAX_ACL_IN` = 1024 (`len <= BCMBT_MAX_ACL_IN`, len = header + payload).  The stack told the controller 1020 (Host_Buffer_Size), so a legal packet is at most 4 + 1020 = 1024 bytes and is always delivered; the oversize drop (1025–1032, `AclRxOversize`) can only hit a packet that violates the host buffer size.  BthMini reads with 5 + 1024 (EXP2587), so every delivered packet fits.

**(2) Host → controller: a 1025-byte ACL packet is sent intact.**  Path: IOCTL_BTHX_WRITE_HCI (METHOD_NEITHER, no IOCTL size limit) → `bthx_write_parse` (ACL: header length must match, packet ≤ `BCMBT_HCI_MAX_ACL` = 1032) → `BtSend` → `bcmbt_xfer_enqueue` on the ACL H2D ring (`payload_size` 0, `mapped_payload_size` 1032 → every ACL packet goes in a 1032-byte mapped buffer, `len <= mapped_payload_size`).  No 1024 cap exists on the write side (`BCMBT_MAX_ACL_IN` is used only for reads and the capability).  Host test (0.0.13.0, `test_bcmbt.c`): 1024, 1025 (= 4 + 1021), 1026, 1032 bytes pass parse and enqueue and arrive byte for byte at the simulated device; 1033 is refused by both (beyond any packet the controller accepts: 4 + 1021 = 1025).  No pairing data loss on the write side; no code change was needed for (2).

**(3) Low items (review), noted:**
- Credit reset on every D0Exit (`bcmbt_policy_power_reset` → credit 1): after a suspend without power loss a command still in the controller would be over-granted once; HCI flow control only, the controller queues or rejects; accepted.
- 0x0C35 refused at tiers 1/2 with a Command Complete (status 0x0C): the command normally has no event; a Command Complete is the specification's error answer (UNVERIFIED recall) and the stack never sent it (no 0x0C31 in any log); accepted.
- Accept/Reject Sniff Request (0x0831/0x0832) were missing from the Command Status list — a peer that requests sniff (HID) would get the refusal as a Command Complete.  Fixed in 0.0.13.0 (trivial, tested).

**0.0.13.0** (commit 4d2145d71, builder r18 `btbt-20261117T112715Z-r18`, RC 0, 0 errors, C6385 ×2 unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.13.0-4d2145d71/`:
sys `f065b4a0fdde16cce590f6c02f926f58d10d164ea871305d67dba392b5cc9d07`,
inf `8d50ff2d307615db757897b78173e5178db2c45ced573eefc59c521e2c5bc73d`,
cat `6579172074dfd7e38d3d1ba53c98ed3a0c9cf88e3a3598adf4619764b616a6f9`.
Difference to 0.0.12.0 (tier-1 validated): the two opcodes' refusal event type and a host test — nothing on the tier-1 path.  B7 package: 0.0.13.0 (0.0.12.0 remains valid for B7 if the bench prefers the validated binary: only a sniff request from the peer would differ).

---

## B7-mouse — mouse pairing through tier 3 → 0.0.14.0

Bench: 0.0.13.0 tier-1 PASS (EXP2616) and unchanged in every later Wi-Fi/BT regression; bench m1n1 for the Wi-Fi profile f22f2186, Wi-Fi driver 0.1.53.0.  **OBSERVED** = in the EXP2598 open-policy log or the tier-1 runs EXP2596–2616; everything else is Core-specification / HID-profile recall, **UNVERIFIED**.

### (a) Bluetooth LE mouse (HID over GATT), Windows central

| # | Step | HCI command / event | Tier 3 | Basis |
|---|---|---|---|---|
| 1 | Add device lists LE devices | 200B Set Scan Parameters → CC, 200C enable/disable; LE Advertising Report events (legacy) | admitted | OBSERVED (EXP2598 used legacy 200B/200C, not 2041/2042) |
| 2 | Connect | 200D LE Create Connection (CS) or 2043 Extended → LE (Enhanced) Connection Complete | admitted | UNVERIFIED which form; receipt LeExtCmds says |
| 3 | Link setup | 2016 Read Remote Features (CS), 2022 Set Data Length, 2030/2032 PHY, controller-initiated Data Length / PHY Update events | admitted | UNVERIFIED |
| 4 | Pairing (mouse has no display): Just Works, legacy or LE Secure Connections | SMP over ACL (CID 6); host crypto via 2017 LE Encrypt / 2018 LE Rand (tier 1) or 2025/2026 P-256/DHKey (tier 3) | admitted / ACL | UNVERIFIED |
| 5 | Encrypt | 2019 LE Start Encryption (CS) → Encryption Change | admitted | UNVERIFIED |
| 6 | Keys, privacy | LTK/IRK/CSRK over ACL; 2027 resolving list, 202D/202E, 2011 accept list, 204E privacy mode | admitted (tier 1) | UNVERIFIED |
| 7 | HID service | GATT discovery, Report Map, CCCD writes, HID notifications = ATT over ACL | not filtered | — |
| 8 | Mouse asks for other connection parameters | LE Remote Connection Parameter Request event → 2020 reply / 2021 negative reply (CC); or L2CAP Connection Parameter Update over ACL → host 2013 LE Connection Update (CS) | admitted | UNVERIFIED |
| 9 | Reconnection (after stack/guest restart) | Windows: 2010/2011 accept list, 200D with filter policy (background connect) or scan + 200D; 2019 with the stored LTK | admitted | UNVERIFIED |

### (b) Classic BR/EDR mouse (HID profile)

| # | Step | HCI command / event | Tier 3 | Basis |
|---|---|---|---|---|
| 1 | Discovery | 0C59, 0401 Inquiry → Inquiry Result events | admitted | OBSERVED (0C59→0401, status 0) |
| 2 | Windows discoverable? | 0C1A value 0 or 2 | admitted (2 only at tier 3) | OBSERVED: EXP2611 asked 0 and 2, never 1/3 |
| 3 | Name | 0419 Remote Name Request (CS) | admitted | UNVERIFIED |
| 4 | Connect | 0405 Create Connection (CS) → Connection Complete | admitted | UNVERIFIED |
| 5 | Link setup | 041B/041C/041D features/version, 040F packet type, 0809 role discovery, 080D link policy | admitted | UNVERIFIED |
| 6 | Pairing: SSP Just Works (mouse NoInputNoOutput) | 0411 Authentication Requested → Link Key Request → 040C negative reply → IO Capability Request → 042B → User Confirmation Request → host auto-accepts with 042C → Simple Pairing Complete, Link Key Notification | admitted | UNVERIFIED |
| 6' | Pre-2.1 mouse (PIN "0000") | PIN Code Request → 040D reply | admitted | UNVERIFIED |
| 7 | Encrypt | 0413 (CS) → Encryption Change → 1408 key size | admitted | UNVERIFIED |
| 8 | HID channels | L2CAP PSM 0x11 control + 0x13 interrupt, SDP — ACL data | not filtered | — |
| 9 | Host-initiated power mode | 0803 Sniff Mode (CS) / 0804 Exit / 0811 Sniff Subrating (CC) → Mode Change event | **admitted since 0.0.14.0** (was refused) | UNVERIFIED that Windows sends them |
| 10 | Mouse-initiated sniff (LMP) | no HCI command: the controller accepts per Link Policy Settings (080D/080F, admitted) and reports Mode Change | event only | UNVERIFIED; receipt ModeSniff counts it |
| 11 | Link timeouts | 0C37 Write Link Supervision Timeout, 0C28 Write Automatic Flush Timeout (CC) | **admitted since 0.0.14.0** | UNVERIFIED |
| 12 | Role-switch attempts | mouse-initiated: LMP, allowed by Link Policy (no HCI command) → Role Change event; host-initiated: 080B Switch Role (CS) | 080B **admitted since 0.0.14.0** | UNVERIFIED |
| 13 | Reconnection | mouse pages (HIDReconnectInitiate) → Connection Request (ACL) → 0409 Accept (CS, ACL-only rule) → Link Key Request → 040B reply with the stored key → 0413 | admitted (needs page scan = 0C1A 2, OBSERVED asked) | UNVERIFIED |

0x0831/0x0832 (Accept/Reject Sniff Request, SDK names, not standard HCI as recalled) stay refused, with Command Status since 0.0.13.0; a refusal answers only that command, the link stays usable in active mode.

### Lists (tier 3, 0.0.14.0)

**Admitted, mouse-relevant:** 0401 0402 0C59 0C1A(0/2) 0419 041A 0405 0408 0406 0409(ACL) 040A 040B 040C 040D 040E 040F 0411 0413 041B 041C 041D 041F 042B–042F 0430 0433 0434 0445 0803 0804 0809 080B 080C 080D 0811 0C27 0C28 0C36 0C37 1408 200B 200C 2041 2042 200D 200E 2043 2010 2011 2012 2013 2016 2017 2018 2019 201A 201B 2020 2021 2022 2025 2026 2027–2029 202D 202E 2030–2032 204E, plus the 62 stack-start commands except the refused ones below (OBSERVED).

**Refused, expected:**

| Opcode(s) | What | Windows does | Basis |
|---|---|---|---|
| 2006 2008 2009 200A 2036–2040 | its own LE advertising | carries on | OBSERVED (every tier-1 run) |
| 0C1A 1/3 | discoverable | not asked (EXP2611) | OBSERVED |
| 0801 0805 0806 0807 0810 | hold / park / QoS / flow spec | not used by HID | UNVERIFIED |
| 0428 0429 043D 043E 042A | SCO/eSCO | not used by a mouse | by design |
| 0831 0832 | Accept/Reject Sniff Request | link stays active | UNVERIFIED |
| 1405 | Read RSSI | no signal value in UI | UNVERIFIED |
| 0xFC00–0xFFFF | vendor | none sent so far | OBSERVED |
| 0C53 | Refresh Encryption Key | rare; link stays encrypted with the current key — record, not a failure | UNVERIFIED |
| 0C2D | Read Transmit Power Level | read only; no value in UI — record, not a failure | UNVERIFIED |
| 1403 | Read Link Quality | read only — record, not a failure | UNVERIFIED |
| 0C08 | Flush | rare; pending ACL data is sent instead of discarded — record, not a failure | UNVERIFIED |
| 2015 | LE Read Channel Map | read only — record, not a failure | UNVERIFIED |

Every refusal in this table (and 1405, 0831/0832, hold/park/QoS) is **recorded, not a failure**.  The pairing and reconnection path (walks (a)/(b)) contains none of them.

Later package, not tonight: whether the pure reads 1403, 0C2D, 1405 should be admitted at tier 3 (they read state of an existing link and transmit nothing extra).

**Finding fixed in 0.0.14.0:** a connected HID link is where Windows would send sniff (0803/0804/0811), timeouts (0C37/0C28) and possibly 080B; 0.0.13.0 refused them.  Nothing in pairing needs them, but a mouse stays connected, so the refusal paths of BthPort would be exercised for the whole session — never observed, and a stack that treats a failed Sniff Mode / Write LSTO as a link error could drop the mouse.  They act only on a link the user created and start no new air procedure, so tier 3 now admits them (exhaustive per-tier test updated; tiers 1/2 still refuse them).

### LE quirk exposure (question 2)

- **Coded PHY** (Linux `broken_le_coded` on 4378; the controller reports the LE Coded feature, CapsLeFeatures byte 1 = 0x79 → bit 11, UNVERIFIED bit map): tier 3 admits 2041/2043/2031/2032 with any PHY mask today.  A mouse pairing hits it only if Windows asks for Coded (extended scan/create connection with bit 2, or default PHY preferences including Coded).  EXP2598 shows Windows used the **legacy** scan commands, so legacy 200D is the likely connect path, which has no PHY parameter (1M only).  New receipt **LeCodedAsked** counts every admitted command that asks for Coded; **LeExtCmds** counts 2041/2042/2043.  If a pairing fails with LeCodedAsked > 0, that is the first suspect (fix candidate: strip/refuse Coded — not done without evidence).
- **Extended advertising report PHY** (Linux fixup: reserved bits in Primary/Secondary_PHY of LE Extended Advertising Report): only reachable if Windows scans with 2041/2042; legacy scanning produces legacy reports, unaffected.  New receipt **LeExtAdvReports** — counts LE Extended Advertising Report **events**; one event can carry several reports, so it is a lower bound on reports.  A mouse found via legacy scan cannot hit it.

### Reconnection (question 3)

- Classic mouse: **the mouse initiates** (pages the host); tier 3 admits it because Windows asks 0C1A = 2 (page scan, OBSERVED EXP2611) and the pending-connection table admits 0409 for the ACL request.  Then 040B Link Key Request Reply with the host-stored key, 0413 encryption.
- LE mouse: **Windows initiates** (background connect to the bonded address via the accept list / resolving list, 200D or 2043) when the mouse advertises.
- The bond lives on the host: BTHPORT\Parameters\Keys\<radio address>\<device> (registry, SYSTEM).  BthMini 18 says Windows does not store keys in the controller; StackBdAddrSame = reads (EXP2602+) shows the radio address — the key path — is the same every start, so the bond is found after a restart.
- Receipts proving "reconnected by itself" (counts since the last stack start): classic — **ConnReqAcl ≥ 1, AcceptAdmitted ≥ 1, ConnCompleteOk ≥ 1** with no user action and no 0405 in StackCmd; LE — **LeConnCompleteOk ≥ 1** after the stack restart with no Add-device step.  Plus AclRx > 0 when the pointer moves.

### Operator card (tonight)

1. Bench stages 0.0.14.0 with `--radio-tier pairing` and confirms "Bluetooth" is on in Windows.
2. **Pavel:** put the mouse in pairing mode (mouse's own button/switch).
3. **Pavel, in Windows:** Settings → Bluetooth & devices → **Add device** → **Bluetooth** → click the mouse when it appears.  If Windows shows a "Connect"/"Allow" button, click it.
4. **Works means:** the mouse shows "Connected" and the pointer moves; receipts show AclRx rising, LeConnCompleteOk or ConnCompleteOk ≥ 1, PolicyRefusalDropped 0, CmdSendFailed 0, AclRxOversize 0.  A refusal is a record, not a failure, unless one of the failure outcomes below follows it.
5. **Reconnect check:** Bluetooth off → on in Quick settings; move the mouse (classic: click a button) — pointer moves again within ~10 s.  Then restart the guest once and repeat.
6. **Undo:** Settings → Bluetooth & devices → the mouse → **Remove device**.  If the mouse keeps a list of hosts, clear it the mouse's own way.  The bench then resets the radio settings.
Records: counts and status only — no device name, no address, no screenshot in tracked files.

### Run sheet B7-mouse

- Package **0.0.14.0**; single variable against the tier-1 baseline EXP2616 (0.0.13.0, tier 1): **RadioPolicy 1 → 3**.  The package step 0.0.13.0 → 0.0.14.0 changes only tier-3 admission and receipts (the tier-1 path is identical: no new tier-1 entries, receipts only); if the bench wants it strictly isolated, one tier-1 run of 0.0.14.0 first (~5 min).
- Gate: Pavel's explicit yes for pairing in the bench session; Wi-Fi profile m1n1 f22f2186 and Wi-Fi 0.1.53.0 untouched; country unchanged.
- Before: BtStatus 20, RadioPolicy 3, BthMini 17 absent; counts of BTHENUM/BTHLE devices and Keys subkeys.
- PASS: pairing completes; pointer moves (AclRx rising); no BthMini 17; reconnection after the Bluetooth toggle and after one guest restart (receipts above); Keys subkey count +1; Wi-Fi LinkState unchanged; no bugcheck.
- FAILURE is an outcome, not a refusal count:
  1. pairing does not complete within 60 s;
  2. the pointer does not move within 30 s after "Connected";
  3. the link drops right after a refusal (Disconnection / no AclRx growth right after a PolicyRefused entry);
  4. a command on the pairing / reconnection path (walks (a)/(b)) is refused — name it from PolicyRefused/StackCmd, no tier change in the same run.
  Also stop on BthMini 17, bugcheck/hang, Wi-Fi link lost, or LeCodedAsked > 0 together with a failed LE connection (collect, roll back).
  Any other refusal (the table above or an opcode not yet listed) is recorded with its count and is not a failure by itself.
- Collect: B5 set + StackCmd00..63, StackFail, PolicyRefused, ScanEnableReq0..3, ConnReqSco/Acl/Esco/Other, ConnCompleteOk, LeConnCompleteOk, AcceptAdmitted, ModeActive/Hold/Sniff/Other, LeCodedAsked, LeExtCmds, LeExtAdvReports, AclTx, AclRx, AclRxOversize, CmdSendFailed, Ctl/Le/HostAcl sizes.
- Rollback: Remove device + recount (devices, Keys subkeys back to before); mouse host list (Pavel); `bt_param_stage.py clear` (RadioPolicy 1, PassiveScanAllowed 0) and read back; package rollback to 0.0.13.0 on failure.

**0.0.14.0** (commit 7346aa5cf, builder r19 `btbt-20261117T143722Z-r19`, RC 0, 0 errors, C6385 ×2 unchanged), `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.14.0-7346aa5cf/`:
sys `56724a9b149a68d6344e7257735a4ed23823459af72befce0f2e107c8c3e3dc2`,
inf `10a7baebea7b0536291ae65251caddea37ec769e76108920bdb6a086649fa68c`,
cat `5f5044b85ea8343c906c0d72c6ba6640ee1b8ddd70d528623da1640f59e48023`.
Tier sizes 97 / +2 / +58.

---

## B7-mouse EXP2664 FAIL → 0.0.15.0

**EXP2664** (0.0.14.0, tier 3, LE mouse; architect report, counts/codes only): legacy scan, legacy 200D status 0, LeConnCompleteOk 2 (one per attempt), 041D ok; LeCodedAsked 0, LeExtCmds 0, CmdSendFailed 0, StackFail 0, AclRxOversize 0, PolicyRefusalDropped 0.  Right after each connection Windows sent **2015 LE Read Channel Map**, refused at tier 3 (PolicyRefused 2015 ×2; also 0C1A ×3, 2006/2008/200A as usual).  Windows: BthMini 5 ("expected an HCI event with a certain size") once per attempt, then BthMini 29 (SMP time-out) 29–30 s later.  AclTx 1 / AclRx 2 per attempt; no BTHLE devnode.  **Correction of the B7-mouse sheet:** walk (a) does contain a refused command — 2015 right after the LE connection; the statement "the pairing path contains none of them" was wrong.  The 0.0.14.0 refusal of 2015 was a 6-byte Command Complete (Status only) although 2015 returns Status + Connection_Handle + Channel_Map (8 bytes).

**Leading hypothesis (architect, a hypothesis):** BthPort dropped the short completion, 2015 never completed for it, and the next HCI step of SMP (2017/2018/2019) waited until the SMP timer fired.  Not excluded: an ACL receive defect (first ACL this driver carried) or event/ACL ordering (below).

**0.0.15.0** (commit 165867b83, builder r20 `btbt-20261117T191454Z-r20`, RC 0, 0 errors, C6385 ×2):
- unsigned `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.15.0-165867b83/`: sys `5ed9a4afc3ce0ddadacdfc94d1c8335177215c8fbb388ae3b87e0ebd085469c3`, inf `088fbab3d2a115ac1419a842882a04a0b051232ac0e09f420691d9314735a2e8`, cat `4d77b0e925c0a7dc5f19782f0b5ea25830d9c19cac87f92124844061b7865375`
- signed with the trusted test certificate 35F48BAE (builder signtool, sys + cat) `.local/experiments/BTBCM-B0F0-165867b83-signed/`: sys `0b3e276e732312f961cc8a5b430193e2421a512f7a5ec301899b089e55c25953`, inf `088fbab3d2a115ac1419a842882a04a0b051232ac0e09f420691d9314735a2e8`, cat `6a362d281c6721d8a2e15d788ef10bed89b2331f3acf23e6913f847950353b5e` (builder verify: root not trusted there; check Valid on the guest).

1. **Tested variable:** tier 3 admits the pure link reads 2015 LE Read Channel Map, 1405 Read RSSI, 1403 Get Link Quality, 0C2D Read Transmit Power Level (state of an existing link, no air procedure).  Tiers 1/2 unchanged (still refused).  Tier sizes 97 / +2 / +62; exhaustive per-tier test updated.
2. **Contract fix:** a Command-Complete refusal carries the opcode's full return-parameter length: Status, then the command's Connection_Handle or BD_ADDR when the opcode returns one right after Status, zeros after.  Per-opcode table in `bcmbt_policy.c` (`ret_tab`, ~50 opcodes incl. 0C08 Flush, 1406 AFH map, 2030 Read PHY); status-only where the opcode returns only Status; Command-Status refusals unchanged.  Sizes from the Core specification as recalled — **UNVERIFIED**.  Test: every refusal of every tier with a parameter pattern (392 537 checked).  **Inert on the 2015 path at tier 3** (2015 is admitted there); it matters for the remaining tier-3 refusals and at tiers 1/2 (2015 at tier 1/2 is now `0e 0b ncmd 15 20 0c hh hh 00×5`).
3. **Receipts only:** `StackTail00..15` + `StackTailCount` (last 16 stack commands, StackCmd encoding); `DiscTotal`, `DiscReason00..07` (reason | count << 16); `LeMetaNN` (LE meta subevent counts, non-zero only); `AclRxCh0..5` / `AclTxCh0..5` (0 = CID 0004 ATT, 1 = 0005 LE signalling, 2 = 0006 SMP, 3 = other CID, 4 = continuation, 5 = short); `AclReadsDone` / `EvReadsDone` (packets handed to BthMini reads).  **Live read:** `reg add HKLM\SYSTEM\CurrentControlSet\Services\AppleBcmBt\Parameters /v ReceiptNow /t REG_DWORD /d <new n> /f` → within ~2 s all counters and logs are written (no device stop, the stage-6 arm is kept); echoed as `ReceiptNowSeen`.
4. **ACL receive path (read once):** pass-through — each D2H ACL entry is validated (header length matches, packet ≤ 1024) and queued whole to the ACL FIFO as BthX type 2; no reassembly, no flag rewrite; H2D credits come from the controller's Number Of Completed Packets events, passed through.  What could make BthPort ignore the two received packets: (a) events and ACL use separate FIFOs and read queues, so the LE Connection Complete and the first ACL of the link can reach BthPort in either order (unknown handle → dropped); (b) BthPort stalled behind the unanswered 2015 (hypothesis); (c) a packet received but never handed to a read.  Counters: `AclRxCh2` (SMP received) vs `AclReadsDone` separates (c); `StackTail` shows whether 2017/2018/2019 were issued; `DiscReason` shows how each attempt ended.

**B7-mouse retry** — one variable against EXP2664: tier-3 admission of the four reads (refusal shape: inert on that path; receipts: no behaviour).  Same operator card and failure outcomes.  Hypothesis (1) confirmed if 2015 now completes (StackTail status 0) and 2019 LE Start Encryption follows within seconds with no BthMini 5/29; if BthMini 29 recurs with 2015 completed, (1) is excluded and the ACL path (AclRxCh2, AclReadsDone, LeMeta, DiscReason) is next.  Rollback as before (Remove device, clear, package rollback to 0.0.13.0 tier-1 baseline).

### Follow-up for the next package (no rebuild now): refusal-layout gaps

Walk of every SDK-named opcode through the 0.0.15.0 policy (tier 3 and tier 1, zero-length parameters, `bcmbt_policy_refusal_layout`):

- **203A / 203B are not in the refused set**: both are tier-1 allow-list entries (`LEReadMaximumAdvertisingDataLength`, `LEReadNumberofSupportedAdvertisingSets`); they are refused only when malformed.  Add them to the table anyway (Status + 2, Status + 1) so even that refusal has full length.
- Refused today with a status-only Command Complete although the opcode returns more (Core specification as recalled, UNVERIFIED):

| Opcode | SDK name | Return after Status (recall) | Echo |
|---|---|---|---|
| 0441 | SetConnectionlessPeripheralBroadcast | LT_ADDR 1, Interval 2 → +3 | — |
| 0442 | SetConnectionlessPeripheralBroadcastReceive | BD_ADDR 6, LT_ADDR 1 → +7 | BD_ADDR |
| 0C21 | ReadEncryptionMode (deprecated) | +1 | — |
| 0C29 | ReadNumberOfBroadcastRetransmissions | +1 | — |
| 0C2B | ReadHoldModeActivity | +1 | — |
| 0C2E | ReadSCOFlowControlEnable | +1 | — |
| 0C3B / 0C3D | ReadPageScanPeriodMode / ReadPageScanMode (deprecated) | +1 | — |
| 0C48 | ReadAFHChannelAssessmentMode | +1 | — |
| 0C61 | ReadLogicalLinkAcceptTimeout | +2 | — |
| 0C64 | ReadLocationData | +5 | — |
| 0C66 | ReadFlowControlMode | +1 | — |
| 0C68 | ReadEnhancedTransmitPowerLevel | handle 2 + 3 power bytes → +5 | handle |
| 0C69 | ReadBestEffortFlushTimeout | +4 | — |
| 0C74 / 0C75 / 0C76 | Set/DeleteReservedLTADDR, SetConnectionlessPeripheralBroadcastData | LT_ADDR → +1 | — |
| 0C77 | ReadSynchronizationTrainParameters | +7 | — |
| 0C78 | WriteSynchronizationTrainParameters | +2 | — |
| 0C7B | ReadAuthenticatedPayloadTimeout | handle 2, timeout 2 → +4 | handle |
| 0C7C | WriteAuthenticatedPayloadTimeout | handle → +2 | handle |
| 0C7E / 0C80 | ReadExtendedPageTimeout / ReadExtendedInquiryLength | +2 | — |
| 140B | WriteRemoteAMPASSOC | physical link handle → +1 | — |
| 1801 | ReadLoopbackMode | +1 | — |
| 201F | LETestEnd | packet count → +2 | — |
| 202B / 202C | LEReadPeer/LocalResolvableAddress | address → +6 (zeros; not an echo) | — |

- **Could not size from local sources** (variable or AMP-era, no local definition): 1409 ReadLocalAMPInfo, 140A ReadLocalAMPASSOC (variable fragment), 140C GetMWSTransportLayerConfiguration (variable).  They stay status-only; none has been sent by the stack in any log.
- Correctly status-only (checked): the advertising set 2006 2008 2009 200A 2035 2037–2040, periodic 2045–2049, 204D, 0403, 0C05, 0C0B, 0C1A, 0C22/0C2A/0C2C/0C2F/0C3A/0C3C/0C3E/0C3F/0C49/0C62/0C65/0C67/0C6A/0C6B/0C6E–0C73/0C79/0C7F/0C81 (writes and sets), 140D, 1802–1809, 201D/201E/2033/2034, and at tier 1 additionally 0C35, 0C59, 200E.

---

## EXP2670 PASS / EXP2676 reconnect FAIL → 0.0.16.0 (receipts)

**EXP2670** (0.0.15.0, tier 3): the LE mouse paired and works; hypothesis 1 of the 0.0.15.0 sheet confirmed (2015 admitted, status 0; 2016, 2019, 2013 ×3 follow; 2017/2018 never sent; AclRx 415 = AclReadsDone 415).  A Quick-settings radio toggle disconnected it (DiscReason 0x16, local host) and it came back by itself about 30 s after the on, with no Add-device step.
**EXP2676** (same pair, after three other boots; bench re-armed tier 3 and restarted fn1, BtStatus 20): in 4+ minutes no LE connection.  The scan ran (LeMeta02 +61 in 20 s: legacy reports), no 0x0B and no extended reports.  The stack sent no command in a 20 s window, and none of 200D/2010/2011/2027/202D in its 54 start commands.  PolicyRefused 4 (advertising side).  Pavel's mouse observation is missing.

### Why no reconnect after a restart (ranked; labels: **E** evidence, **R** recall UNVERIFIED, **H** hypothesis)

Correction first: **the absence of LeMeta0B says nothing about directed advertising.**  (R) A legacy ADV_DIRECT_IND addressed to our identity address arrives as an ordinary LE Advertising Report (subevent 0x02) with Event_Type 1.  Subevent 0x0B only appears when the scan uses an extended filter policy (2/3) and the target is an unresolved RPA.  0.0.16.0 counts Event_Type 1 (`LesEvt1`).

1. **(a) The mouse was not advertising** — strongest.
   - **E:** the toggle reconnect came ~30 s after the link was lost.  EXP2676 came after three boots, i.e. minutes or more after the last link.
   - **R:** a HOGP mouse that loses its link advertises for reconnection for a limited time, possibly a short directed burst then undirected, connectable and *not* discoverable.  After that it sleeps and advertises again only on a click or move.  A dual-mode Logitech may also have gone back to its own receiver mode.
   - **E:** the stack's behaviour is consistent with host-side matching.  No 2011 means no controller white list, so the stack can only connect after it hears and recognises an advert, as in EXP2670's pairing 200D.  The 61 reports in 20 s can all be other devices.
   - **Split:** `LesConnNondisc`, `LesHidConnNondisc`, `LesDistinctNondisc` and `LesConnAddr*`, read before and 20–30 s after the operator clicks or moves the mouse.
     - A new connectable, non-discoverable advertiser (HID-shaped or not) appears on the click, and the stack still sends no 200D within ~10 s → (a) excluded, go to (b)/(e)/(c).
     - Nothing new appears → the mouse is not advertising to us (asleep or in receiver mode): (a) confirmed, and its own behaviour is the cause.
2. **(e) The bond is not visible to the stack in this start** — new, cheap to exclude with existing receipts.
   - **R:** BthPort keys bonds by the local radio address (registry `BTHPORT\Parameters\Keys\<local address>\<peer>`).  The local address is the one the driver sets at setup from `Parameters\BdAddr`.
   - **E:** `bt_param_stage.py clear` removes `BdAddr`.
   - **Split:**
     - Existing receipts, EXP2670 vs EXP2676: `BdAddrDecision` (must be 1 both times), `BdAddrMatchesPlatform`, `StackBdAddrSame`/`StackBdAddrDiff`.
     - Bench, counts only (no address printed): the number of peer subkeys under the current radio's Keys subkey; the BTHLE devnodes of the mouse present and started (`Get-PnpDevice -InstanceId 'BTHLE*'`, count by Status).
     - Any difference → (e) is the cause; fix it in staging (BdAddr must survive `clear` for a paired setup).
3. **(b) The mouse uses a resolvable private address that the stack does not resolve in this boot.**
   - **R:** Windows resolves RPAs in the host with the bond's IRK.  No 2027/202D means the controller's resolving list is unused, which is normal for host resolution.
   - **Split:** `LesConnPeerMask` at pairing gives the identity class.  Bit 1 = static random means a static address: (b) excluded.  Bit 0 = public also excludes it.
   - `LesConnAddr2` rising on the click (connectable resolvable reports) with no 200D, while (e) is excluded → (b) is live.
4. **(c) The stack's reconnect logic was not armed because of how the radio appeared.**
   - **E:** the radio appears minutes after boot through a device restart of fn1, and the BTHLE devnodes come from the bond.
   - **H:** that path is the same as plugging a USB radio in after boot, which reconnects paired devices normally, so it ranks below (a)/(e)/(b).
   - **Split:**
     - Same instance: after the toggle, `LesCreate`/`LesCreateLast` (filter policy, peer class) and `LesFromPeer` show which command reconnected and whether the last peer was heard.
     - Cold start: `StackLastCmdMs` and `ScanOnFirstMs` show when the stack went quiet.  Devnode state is a bench read.
     - If (a)/(e)/(b) are excluded (the advert is heard on the click, the bond is visible, a static address) and the stack still sends no 200D, (c) is the remaining cause.
5. **(d) Something the driver reports differently at a cold start** — least likely.
   - **E:** the start sequence equals EXP2664's up to the scan, and PolicyRefused holds advertising opcodes only.
   - **Split:** `LesScanPrm` (scan type, filter policy, own address type) and `LesScanIntWin`, cold start vs. after the toggle; `CapsValid`; the refused set.  A difference in filter policy or own address type between the two starts would point here.

### Smallest discriminating run (one variable: the operator's click, timed)

Proposed for the architect, not ordered.  Package 0.0.16.0, same tier 3, same pair, cold start as in EXP2676.

| Step | Action | What to read |
|---|---|---|
| T0 | Bench arm + fn1 restart | — |
| T0+60 s | `ReceiptNow` n=1 | Baseline |
| T0+70 s | Pavel clicks the mouse once and moves it; says whether its light shows Bluetooth | — |
| T0+100 s | `ReceiptNow` n=2 | — |
| T0+110 s | If still not connected: radio off, then on after 10 s | — |
| T0+180 s | `ReceiptNow` n=3 | — |

Read, per snapshot:
- `ReceiptGen`, and `LogGen` = `ReceiptGen`
- `Les*`, `StackTail*`, `StackLastCmdMs`, `ScanOnFirstMs`, `DiscReason*`
- `BdAddrDecision` / `BdAddrMatchesPlatform`
- The two bench counts from (e)

Outcomes:

| n=1 → n=2 | Verdict |
|---|---|
| New connectable non-discoverable advertiser and `LesCreate` +1 | Reconnect works on wake: (a) confirmed (mouse asleep) |
| New advertiser, no `LesCreate` | (a) excluded.  `LesConnAddr2`/`LesConnPeerMask` decide (b) vs. (e)/(c) |
| Nothing new | Mouse not advertising to us: (a) confirmed, or it is in receiver mode (Pavel's light observation) |

n=3 tells how the toggle path reconnects: `LesCreateLast` filter policy, `LesWlAdd`, `LesFromPeer`.

### 0.0.16.0 (commit 3f4378936, builder r21 `btbt-20261117T203731Z-r21`, RC 0, 0 errors, C6385 ×2)

- unsigned `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.16.0-3f4378936/`:
  - sys `e1edfb5ffceac9294721dc97209331b52f7b578d8084542314aaec7dc7d73b37`
  - inf `5b34a3571f729644925d0fb9948771d764ba601d04c782ff9b1e285a67bd4803`
  - cat `545e4cc20bd699066afc1b27e9e778e5b49d194e50e41ec0cf23e2c2be3f18e7`
- signed (35F48BAE) `.local/experiments/BTBCM-B100-3f4378936-signed/`:
  - sys `00283a5ae904a7eaeee0d20f0574a9cdbf53fea6ac242390273fdea1da96a565`
  - inf as above
  - cat `beee38e67e872a468b3b8f9d030d7edc46173bacc73fcdfdaed3c1e543385f18`

**No behaviour change on the radio path.**  The policy verdicts are identical to 0.0.15.0.  The only change a stack can see is the refusal lengths below.

1. **Reconnection receipts** (`bcmbt_lescan.c`, counts only).  Addresses are matched by salted 32-bit hashes kept in memory for this instance; no address, hash or advertising data is ever written.  All values are prefixed `Les`.

   | Receipt | Meaning |
   |---|---|
   | `Reports` | Legacy + extended + directed reports |
   | `ExtReports` / `DirectReports` / `BadReports` | Report counts by kind; bad = malformed |
   | `Evt0..5` | ADV_IND, ADV_DIRECT_IND, ADV_SCAN_IND, ADV_NONCONN_IND, SCAN_RSP, other; extended reports are mapped from their bits |
   | `Addr0..6` / `ConnAddr0..6` | All / connectable reports by address class: 0 public, 1 static random, 2 resolvable, 3 non-resolvable, 4 reserved, 5 controller-resolved identity, 6 other |
   | `ConnNondisc` | Connectable report without the LE Limited/General Discoverable flag (the shape of a bonded reconnect) |
   | `HidConnDisc` / `HidConnNondisc` / `HidOther` | Reports with UUID 0x1812 or a HID appearance |
   | `HidAddrMask` | Address classes seen in HID reports |
   | `Distinct`, `DistinctConn`, `DistinctNondisc`, `DistinctHid`, `DistinctOver` | Distinct advertisers (64 slots) |
   | `WlSize`, `WlOver` | White-list size and overflow |
   | `FromWl` / `FromCreate` / `FromPeer` / `FromPeerConn` | Reports from a white-listed peer / from the peer of the last direct create / from the peer of the last LE connection (connectable) |
   | `ScanPrm` | Last 200B/2041: scan type \| filter policy << 8 \| own address type << 16 \| source << 24 (1 legacy, 2 extended); 0 = none |
   | `ScanIntWin` | Interval \| window << 16 |
   | `ScanOn` / `ScanOff` / `ScanDupLast` | Scan enable requests |
   | `Create` / `CreateExt` / `CreateCancel` | 200D/2043 and 200E counts |
   | `CreateLast` | Filter policy \| peer address type << 8 \| own address type << 16 \| peer class << 24 (0xFF with the white list) |
   | `WlClear` / `WlAdd` / `WlRemove` / `WlAddMask` | White-list commands |
   | `RlAdd` / `RlRemove` / `RlClear` / `RlEnableLast` | Resolving-list commands (0xFF = never) |
   | `RpaTimeout`, `PrivacyMode`, `RandAddr` | Privacy-related commands |
   | `ConnOk`, `ConnFail`, `ConnPeerMask`, `ConnRoleMask`, `ConnFromWl` | LE Connection Complete / Enhanced |

   Also `StackFirstCmdMs`, `StackLastCmdMs`, `ScanOnFirstMs` (ms after child creation; 0xFFFFFFFF = never).  Layouts are from the Core specification as recalled, UNVERIFIED; the host test covers every truncation of every shape.
2. **Receipt hygiene:**
   - `ReceiptGen` is incremented at every device start, before any other receipt.
   - Each group ends with its stamp: `LogGen` (command log + Les + caps), `CountersGen` (D0Exit/ReceiptNow counters), `SetupGen`, `FailGen`, `ResumeGen`.  **A group whose stamp ≠ `ReceiptGen` is from an earlier start.**  Old values are kept on purpose, so a hung start's evidence survives the reboot.
   - `LeMeta00..15` are written every time, zeros included.
   - `CapsValid` (bit 0 commands, 1 features, 2 LE features, 3 CtlAcl*, 4 CtlLeAcl*, 5 HostAcl*) says which conditional capability receipts are this start's.
   - Setup's conditional values start as "not reached" in every setup: `BdAddrMatchesPlatform` and `BdAddrSetHciStatus` = 0xFFFFFFFF, `SetupToleratedFailures` = 0.
   - Crumbs (`FwLoadAccess`, `ArmConsumed`, `BootPollMode`, `StatusBeforeDoorbell`) are cross-boot by design and carry no stamp.
3. **Refusal layouts:**
   - The 30 gap opcodes of the walk are added, plus 203A (+2) and 203B (+1), which are refused only when malformed.
   - 1409/140A/140C stay status-only.
   - Sizes are recall, UNVERIFIED.
   - Shape test: 392 537 refusals, 364 of them with return parameters.

---

## 0.0.17.0 persistent start — first run at tier 1, then the tier-3 cold-start mouse run

**0.0.17.0** (commit 48c620549, builder r22 `btbt-20261117T205248Z-r22`, RC 0, 0 errors, C6385 ×2).  It contains 0.0.16.0.

| Package | Path | sys | inf | cat |
|---|---|---|---|---|
| unsigned | `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.17.0-48c620549/` | `99876eda58642794c47fcd5605ff63d51c3eb87ec80e1aba20471423b78c9bef` | `8c72252255c8d64b7a5c9b7994438b74c42b32de1a02ff0e5679d5267343c47e` | `a31a2ef530bbaa43132f78913196a29ded1ab60ed79b3cbcf006f19ff71c1f7c` |
| signed (35F48BAE) | `.local/experiments/BTBCM-B110-48c620549-signed/` | `dade13943656dc24ac5d661e137fb4a03dada7e4e67a531e2c7ca81f45d3ea18` | as above | `983bceefd2fcab346e3f5029577fb80687a43d1665392329a919ab6a3bf8fb70` |

Design: `BT_PERSISTENT_START.md` §12.

**Mode 0 is unchanged.**  Without `persist`, every start needs the one-shot Arm as before; experiment staging (`stage`) writes `StartMode` 0.  An install of 0.0.17.0 with the usual one-shot staging is a plain regression run of 0.0.16.0.

### P1 — persistent start at tier 1 (one variable: StartMode 1 for this version)

**WHY THIS HYPOTHESIS:**
1. The one-shot arm is the only reason Bluetooth needs the bench after a boot (EXP2676 bench note).
2. Every chip step up to `BtStatus` 20 is proven at tier 1 (EXP2593–EXP2616) and on 0.0.15.0/0.0.16.0.
3. The one untested input is file availability at boot-time PnP start (§12 point 4).

**Preconditions:**
- 0.0.17.0 installed and a tier-1 regression PASS on it (one-shot).
- `bt_param_stage.py stage --stage 6` (tier 1, no `--radio-tier`), with address and calibration staged.
- Recovery artifact: 0.0.16.0 signed.

**Steps:**
1. Run `bt_param_stage.py persist --version 0.0.17.0`.
   - Expected: `BT_PERSIST mode=1 version=0.0.17.0 … radio=1 addr=6`.
   - `BT_PERSIST_REFUSED` = staging incomplete; stop.
2. Do an ordinary guest restart, with no arm and no fn1 restart.
3. Read after boot plus 2 min:
   - device key: `BtStatus`, `StartDecision`, `StartWriteOk`, `ReceiptGen`, `StartDecisionGen`, `LogGen`, `ArmConsumed`, `StartLastEvent`;
   - Parameters: `StartPending`, `LiveUnclean`, `FailedStarts`, `UncleanExits`, `QuarantinedSinceGen`, `StartsVersion`, `Arm`.
4. Restart twice more (orderly).  Each boot is one row of the table below.
5. Clean-up for the series end: `persist --off` (StartMode 0, nothing removed).

**Expected per orderly boot** (the §4 table):

| Receipt | Boot 1 | Boots 2 and 3 |
|---|---|---|
| `BtStatus` | 20 | 20 |
| `StartDecision` | `0x2201` (start, persistent, version reset on the first start of this version; `0x2200` flags) | `0x2001` |
| `StartWriteOk` | 1 | 1 |
| `ArmConsumed` | 2 | 2 |
| `StartLastEvent` | 2 (RUNNING) | 2 |
| `StartPending` | 0 | 0 |
| `LiveUnclean` | 1 while running | 1 |
| `FailedStarts` | 0 | 0 |
| `UncleanExits` | 0 | 0 (the previous orderly shutdown cleared it) |
| `QuarantinedSinceGen` | 0 | 0 |
| `StartDecisionGen` | = `ReceiptGen` | = `ReceiptGen` |

- `Arm` untouched in all boots.
- A boot showing `StartDecision` with `0x0800` (unclean) after an orderly restart means D0Exit did not run at shutdown (§11 not-verified item).  That is a finding, not a pass.

**Failure criteria:**
- `BtFailStep` 9 (files not readable at boot): `FailedStarts` 1.  Stop.  Next, staging to a `\SystemRoot` path.
- `BtFailStep` 25 (`BTS_PERSIST`, the hive is not writable).
- Any `BtStatus` other than 20.
- A bugcheck or hang.

**Recovery:**
- `persist --off` from SSH.
- If the guest does not come up: the boot after a hang counts it.  A second hang → quarantine (`BtStatus` 23) by design, so at most two bad boots.
- Then `persist --off` and package rollback to 0.0.16.0.

**Optional P1b**, a separate run, one variable — the loop breaker:
1. Run `persist --skip-next-start`.  Expected `StartDecision` `0x2002`, `BtStatus` 24, no radio, counters unchanged.
2. On the next boot BT starts again.

The hang and quarantine path is not exercised on hardware unless the architect orders a crumb-timed forced reset.

### P2 — the paired mouse after a reboot (tier 3), only with Pavel's yes (R2)

Same as the click-timed cold-start run of the 0.0.16.0 section, but the radio comes up by itself at boot:
- `stage --stage 6 --radio-tier pairing`, then `persist --version 0.0.17.0`;
- an ordinary guest restart;
- **no** fn1 restart and **no** arm.

Read at boot plus 60 s.  Then Pavel clicks; read at plus 100 s.  Then, if needed, toggle the radio; read at plus 180 s.

- **The requirement** (mouse works after a reboot with nobody arming) is met when `LesConnOk` ≥ 1 and the mouse moves the pointer without any action other than the click.
- The `Les*` receipts split (a)/(e)/(b)/(c) as in the 0.0.16.0 section.  With the radio present from boot, (c) "late radio" is removed as a variable.

---

## EXP2676 hypothesis (e) — REJECTED (bench read, architect, 2026-11-17)

The bench read these values in the EXP2670 pairing boot, in EXP2676 and in the current EXP2679 boot:

| Receipt | Value |
|---|---|
| `BdAddrDecision` | 1 |
| `BdAddrMatchesPlatform` | 0 |
| `StackBdAddrReads/Same/Diff` | 1/1/0 (2/2/0 after the toggle) |

- **The driver set the same platform address every start, and Windows read it back.**  `BdAddrMatchesPlatform` 0 is expected with decision 1: it compares the controller's *default* address before the set, not the address after it.
- No `bt_param_stage clear` ran between the pairing and the later boots.  The only one tonight ran before the 0.0.15.0 staging.
- Guest counts:
  - `BTHPORT\Parameters\Devices`: 1 subkey;
  - the mouse's 7 BTHLE devnodes are present and OK, and its HID devnode is OK;
  - `LeConnCompleteOk` 0 in this boot.

**Verdict:** the bond is intact under the same local address.  Windows knows the device and its GATT devnodes are started, but it issues no connect after a restart.

**Remaining, in order:**
- **(a)** the mouse is not advertising;
- **(b)** an unresolved private address;
- **(c)** the late radio.

The present, started BTHLE devnodes weaken (c) a little: the stack's GATT side is up in the cold start too.  It does not exclude (c), because what issues the connect is not observable without the `Les*` receipts.

**Next runs:**
- The click-timed cold-start run on 0.0.16.0 (or 0.0.17.0 one-shot) splits (a) from (b) with `LesConnNondisc` / `LesConnAddr2` / `LesCreate`.
- P2 (0.0.17.0 persistent, radio present from boot) removes (c) as a variable.
- Both need Pavel: the click, and for P2 the tier-3 persistence yes.

---

## EXP2681 (0.0.16.0 tier-1 regression PASS) — reading of the unattended `Les*` values

- **Bench read:** `LesDistinct` 28, `LesDistinctConn` 8, `LesFromPeer` 0, one minute after an unattended start.
- **Correction on the reading:** `LesFromPeer` 0 is **not evidence** that the mouse is asleep.
  - `FromPeer` matches the peer of an LE connection completed in the **same driver instance**.
  - At a cold start there has been none, so `FromPeer` is 0 by construction.  The same holds for `FromCreate`: no direct create yet.
- The 8 connectable advertisers may include the mouse.
- (a) is still the leading hypothesis, but it is not shown.  The split is the click-timed run: a **new** connectable advertiser after the click (`LesDistinctConn` / `LesDistinctNondisc` / `LesConnAddr*` deltas), with or without `LesCreate`.
- To read without Pavel, the deltas at rest over 1–2 min would at least show a stable background set:
  - `LesDistinctNondisc`;
  - `LesConnAddr1` (static random);
  - `LesConnAddr2` (resolvable).

---

## 0.0.18.0 — persistent start after cross-review B1–B6 (supersedes the 0.0.17.0 P1/P2 values; 0.0.17.0 was never staged)

**Package** (driver commit a547d97d0, stager 666a9ad2f, builder r23 `btbt-20261117T212624Z-r23`, RC 0, 0 errors, C6385 ×2):

| | Path | sys | inf | cat |
|---|---|---|---|---|
| unsigned | `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.18.0-a547d97d0/` | `9bf8b0390dac986b2279f667cb70d60a6fd092b24bf928e9f6851b34fffd6fd2` | `11c4c8754c7e1977d583fb6ee0f5dd9798d6f80f5dc2438d1ea0ec8f7a70f438` | `3d13502cee8ac8e100cc8cee8d44427f66d32531ebebb96753c655e13042c310` |
| signed (35F48BAE) | `.local/experiments/BTBCM-B120-a547d97d0-signed/` | `052a9530f4c06e09a786cc8d6bd5138ddcad88c7c5f9b21fda5f4e65766bf508` | as above | `6cb12424d3c8932daa2ec5b670b52f23996fe58a00f0b981eb269cb84f7e4f10` |

**Not to be staged until the re-review passes.**  One-shot staging (`stage`) behaves exactly as 0.0.16.0.  Design: `BT_PERSISTENT_START.md` §13.

### P1 — persistent start at tier 1; step 1 is the B4 measurement

**WHY THIS HYPOTHESIS:**
1. The one-shot arm is the only reason Bluetooth needs the bench after a boot.
2. Chip bring-up to `BtStatus` 20 is proven at tier 1 (EXP2681 on 0.0.16.0).
3. The open inputs are the system-shutdown D0Exit write (B4), the power action in that D0Exit, and file availability at boot.  Each shows in one receipt below.

**Preconditions:**
- A 0.0.18.0 tier-1 regression PASS in one-shot mode.
- `stage --stage 6` (tier 1) with address and calibration.
- Recovery: 0.0.16.0 signed (`BTBCM-B100-3f4378936-signed`), `persist --off`.

**Steps:**
1. Run `bt_param_stage.py persist --version 0.0.18.0` (ClearAtShutdown not set = 0).  Expected echo: `BT_PERSIST mode=1 version=0.0.18.0 … arm=0 bad= live= … radio=1 addr=6`.
2. **Boot A:** an ordinary guest restart, no arm.  Read after 2 min:
   - device key: `BtStatus`, `StartDecision`, `StartWriteOk`, `StartBadBoots`, `StartPrevExit`, `StartLiveSeq`, `ShutdownRegistered`, `ArmConsumed`, `StartModeUnreadable`, `ReceiptGen`, `StartDecisionGen`;
   - Parameters: `StartLive`, `BadBoots`, `LiveSeq`, `ShutdownSeq`, `ExitClearSeq`, `QuarantinedSinceGen`, `Arm`.
3. **Boot B (the B4 measurement):** one ordinary `shutdown /r`.  It cannot quarantine: at worst `BadBoots` becomes 1 < K = 2.  Read the same values.
4. **Boot C** (orderly restart again), only if boot B said orderly.
5. Series end: `persist --off` (nothing removed; Arm 0).

| Boot | `BtStatus` | `StartDecision` | `StartPrevExit` | Other |
|---|---|---|---|---|
| A | 20 | `0x2201` (start, persistent, counters' version new) | 0 (no earlier live period) | `ArmConsumed` 2, `ShutdownRegistered` 1, `StartLive` 1, `BadBoots` 0, `LiveSeq` 1 |
| B, orderly clear reached the disk | 20 | **`0x32001`** | 3 | `BadBoots` 0.  **B4 rejected** |
| B, **B4 confirmed** | 20 (still starts) | **`0x52801`** | 5 | flag `0x0800`, `BadBoots` 1 |
| B, neither write reached the disk, or the power action is not "shutdown" | 20 | `0x42801` | 4 | `BadBoots` 1 |
| C | 20 | `0x32001` | 3 | `BadBoots` 0 |

**If B4 is confirmed (PrevExit 5):**
1. Stop the series.
2. Run `persist --version 0.0.18.0 --reset-failures --clear-at-shutdown 1`.  `ClearAtShutdown` is read at device add, so the next boot uses it.
3. Repeat boots B and C.  Expected PrevExit 3, `BadBoots` 0.

If PrevExit is 4 after an orderly restart: stop.  That is a finding about the shutdown order or the power action (§13 not verified), not a pass.

**Failure criteria:**

| Observation | Meaning |
|---|---|
| `BtFailStep` 9 | firmware file not readable at boot |
| `BtFailStep` 25 | registry write or read-back failed, or StartDecision code 6 (unreadable) |
| `BtStatus` 23 | quarantine |
| `ShutdownRegistered` 0 | the shutdown notification was not registered |
| any `BtStatus` other than 20 | failed start |
| bugcheck or hang | — |

**Recovery:**
- `persist --off`.
- After a hang, the next boot counts it.  Two bad boots → quarantine on the third, by design.
- Then rollback to 0.0.16.0.

### P2 — the paired mouse after a reboot (tier 3), only with Pavel's yes (R2)

As before, with 0.0.18.0 and `persist --version 0.0.18.0` (plus `--clear-at-shutdown 1` if P1 confirmed B4).  The radio comes up by itself at boot, with no fn1 restart and no arm.  Reads, the click and the `Les*` split are as in the 0.0.16.0 click-timed run.

**R2 decided (2026-11-17 ~21:16Z).**
- **Owner's answer:** "Да, когда проверен" ("Yes, once it is checked").
- **P2 (tier-3 persistent mouse run) gate:**
  - 0.0.18.0 re-review passed;
  - P1 PASS on the same package.
- **Guest scripts:** they may toggle the radio and start tests unattended.
- **Unchanged:** the order of work, P1 before P2.
- **Still attended:** the mouse click in P2.  Only the person can wake the mouse.

---

## 0.0.19.0 — re-review GO + N1 fixed (supersedes the 0.0.18.0 package; 0.0.18.0 was never staged)

**Package** (driver commit ef342e038, stager 666a9ad2f, builder r24 `btbt-20261117T213357Z-r24`, RC 0, 0 errors, C6385 ×2):

| | Path | sys | inf | cat |
|---|---|---|---|---|
| unsigned | `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.19.0-ef342e038/` | `caff0a69936ebbe2c9550dd1060ba2588b8d6007c8c2db01290b92f72c64c9a8` | `f172aa46710317b8fb353b462acdefb06fea6d750d473f3a8c872a1d298af720` | `f12039f824061ecd906aaac12d8ad2e24542be81123d3ce662e88df61d87dee5` |
| signed (35F48BAE) | `.local/experiments/BTBCM-B130-ef342e038-signed/` | `11a2dc9f62c896d2a35e305a9b3133551e7fe4242ac408b3fce2dbfeb3f237fe` | as above | `b19cdb2977de41acc4056b45838e866f44fc59c5a138eb90bb849f445fcf8c75` |

The only behaviour change against 0.0.18.0 is N1: D0Exit stops the chip before it writes the orderly exit.  One-shot mode is unchanged.

**P1 / P2:**
- The steps, expected values and failure criteria of the 0.0.18.0 section apply unchanged, with `persist --version 0.0.19.0`.
- **Step 1 runs unattended on 0.0.19.0** (correction, architect decision 2026-11-18): boot A + the B4 restart.  The earlier "attended" came from the 0.0.18.0 re-review verdict, which tied presence to N1 (an uncounted hang at every shutdown).  0.0.19.0 fixes N1, and no owner rule ties tier 1 to presence.
- **Stop rules (architect, for the bench):**
  - a bounded wait after each `shutdown /r`;
  - a hang at shutdown → host-side recovery, relaunch, read the receipts (expected PrevExit 4, `BadBoots` 1), `persist --off`, stop;
  - PrevExit 5 at boot B → the ClearAtShutdown branch, once;
  - PrevExit 4 after an orderly restart, or any failure criterion of the 0.0.18.0 table → `persist --off`, stop;
  - series end → `persist --off`.
- **The rest of the unattended series follows after step 1 says orderly (PrevExit 3).**
- P2 (tier 3, mouse): after P1 PASS on 0.0.19.0, per the owner's R2 decision.

**Notes from the re-review:**
- A `SkipNextStart` set while the system sleeps applies at the resume (a re-decision), not at the next boot.
- A Fast Startup "Shut down" counts one bad boot at the next cold boot.  Use `shutdown /r` on the bench.

---

## 2026-11-18: evidence correction, EXP2676 re-read, M1 counters, Fast Startup

Full text: `bt-reconnect-m1-faststartup.md` in the architect's shared notes folder.

**Evidence correction (architect, bench ledger fc2006ad2 / 46319157c).**
- The Windows Bluetooth radio was Off from ~21:30Z on 2026-11-17 to 07:08Z on 2026-11-18.
- The Bluetooth columns of EXP2693, EXP2694, EXP2699–2701, EXP2706 and EXP2707 are void, including every overnight `Les*` receipt.
- EXP2676 and EXP2681 stand.
- **New gate on every Bluetooth step:** Windows radio On + Microsoft enumerators present + `StackCmdCount` > 0.  `BtStatus` 20 alone is not "running".

**EXP2676 on valid evidence:** no existing receipt separates (a) peer asleep, (b) resolvable-address resolution and (c) radio/stack late at boot.
- EXP2676 excludes "the stack did not run" (54 start commands, scan on).
- The EXP2670 toggle reconnect is confounded (recently connected mouse and radio not late).
- EXP2681's `Les*` cannot attribute an advertiser to the mouse.

**The separating step is the attended click** on 0.0.16.0+ (no new package):

| `Les*` delta after the click | Verdict |
|---|---|
| new connectable advertiser and `LesCreate` / `LesConnOk` +1 | (a) |
| new advertiser, no `LesCreate`, `LesConnAddr2` delta | (b) |
| new advertiser, no `LesCreate`, `LesConnAddr0/1` delta | (c) |
| nothing new | repeat with the mouse on its Bluetooth channel |

P2 (persistent start, radio from boot) settles (c) on its own.

**M1 (Wi-Fi disable/enable with the mouse link moving), Bluetooth side:**
- **Primary link counter:** `AclRxCh0` (ATT, the HID reports) with `AclReadsDone`.
- **Link drop:** `DiscTotal` / `DiscReason` (0x08 supervision timeout), then `LesConnOk` for the reconnect.
- **Also read:** `StackTailCount`; `CmdTx`; `BadEntries`, `RxBackpressure`, `NotReadyWrites`; `ReceiptGen` / `LogGen`.
- `EventsRx` is context only.  `EventsRx` flat while `CmdTx` grows = the controller stopped answering.
- **Reset signatures:**
  - a stack reset shows as 0C03 plus the init burst in `StackTail`;
  - a chip-level loss shows as pending (0xFF) `StackTail` entries while `PollTicks` grows.
- **`ReceiptNow` rule:** write a new value, wait ≥ 4 s, check `ReceiptNowSeen`, then read.
- **Next package:** count HCI Hardware Error (0x10) and Data Buffer Overflow (0x1A).

**Fast Startup:** P1's `shutdown /r` restarts do not cover it.
- A hybrid shutdown is a hibernate.  It resumes the same instance, which re-decides with `same_boot`: not counted, StartDecision `0x2001`.
- It is counted once only if a cold boot follows instead.
- **Check:** first `powercfg /a` / `HiberbootEnabled` (read-only).  Only if hibernate exists on this guest, add step **P1-F**: Start-menu Shut down, power on, then expect:
  - `0x2001`, `ResumeLostFirmware` present, `BadBoots` unchanged;
  - then after one `shutdown /r`: PrevExit 3, `BadBoots` 0.

---

## P1 PASS on 0.0.19.0 (EXP2710–2714, bench ledger 251b3e478); B4 confirmed; next package list

**Result:** four persistent boots at tier 1, with no arm and no fn1 restart.  Bluetooth came up at every boot, there were four orderly shutdowns and no hang.  StartDecision followed `bcmbt_start.c` exactly:

| Boot | StartDecision | Meaning |
|---|---|---|
| A | `0x2201` | first persistent start |
| B | `0x52801` | **B4 confirmed:** `ShutdownSeq` 1 persisted, `ExitClearSeq` 0 |
| C | `0x52901` | reset consumed |
| D | `0x32001` | PrevExit 3, `BadBoots` 0, `ShutdownSeq` 3 = `ExitClearSeq` 3, with ClearAtShutdown 1 |

- **Fast Startup:** hibernate is not enabled on the guest (`HiberbootEnabled` 0).  The case does not exist here, so no P1-F.
- **Function start order:** not readable from Windows (the Kernel-PnP log is empty for boot-time starts).  The next package adds a receipt for it, below.
- **Next run:** P2-u (persistent tier 3 without the mouse part, two restarts) with `persist --version 0.0.19.0 --clear-at-shutdown 1`.  On PASS, persistent tier 3 stays on in the standing profile.  The click step and M1 stay attended.

**Stager default:** `persist` now writes **ClearAtShutdown 1 by default** on this platform, because the D0Exit write at system shutdown is lost (EXP2712) and the shutdown-notification write is kept (EXP2714).  An explicit `--clear-at-shutdown 0` is still possible.  The echo line ends with `clearatshutdown_source=default (…)` or `=explicit`.

**Why the D0Exit write is lost** (one pass; recall of the Windows shutdown order, UNVERIFIED here, but consistent with EXP2712/2714):
1. `NtShutdownSystem` first sends `IRP_MJ_SHUTDOWN` to drivers registered with `IoRegisterShutdownNotification`.  Then the configuration manager flushes and closes the hives (`CmShutdownSystem`).  Only after that does the power manager send the S5 Dx IRPs that run `EvtDeviceD0Exit`.
2. A registry write from D0Exit therefore lands in a hive that is no longer flushed to disk.  The in-memory read-back still succeeds, which is why the driver saw no write failure.

### Next Bluetooth package — list (not built; one reviewed step)

1. **Driver default ClearAtShutdown 1.**
   - `Parameters\ClearAtShutdown` absent → 1; an explicit 0 is honoured.
   - Reason: the D0Exit write at system shutdown is lost (EXP2712), the shutdown-notification write is kept (EXP2714).
   - Persistent mode only: one-shot mode never registers the notification, so it is unchanged.
   - Test: the source test asserts the default.  The walk already covers both values.
2. **Event counters:** HCI Hardware Error (event 0x10, with its hardware code) and Data Buffer Overflow (event 0x1A, with its link type).
   - Counts plus the last code, in `bcmbt_cmdlog`.
   - Receipts `EvHwError`, `EvHwErrorLastCode`, `EvBufOverflow`, `EvBufOverflowLastType`, under `LogGen`.
   - Host test with synthetic events.
   - Reason: the M1 reset signature, and any controller reset, become directly readable.
3. **Start-time receipt:** at the first chip write of each start (in `BtStage3`, after the decision and before the firmware load), record:
   - `KeQuerySystemTimePrecise` → `ChipStartSysTimeLo` / `Hi`;
   - `KeQueryInterruptTime` → `ChipStartIntTimeLo` / `Hi`;
   - stamped with `ChipStartGen` = `ReceiptGen`.
   - Reason: the order of the Bluetooth and Wi-Fi function starts becomes readable without Windows logs.  The Wi-Fi line needs the same pair for the comparison (to be proposed to it; not this line's file).

---

## P2-u PASS (EXP2715–2716): is any tier-3 refusal on the LE reconnect path? (one pass)

**Bench result:**
- Persistent tier 3 is on in the standing profile.
- Second boot: `0x32001`, PrevExit 3, `BadBoots` 0.
- The mouse was untouched: `LesConnOk` 0, `AclRxCh0` 0, `DiscTotal` 0.
- `PolicyRefusedTotal` 4.
- The EXP2716 evidence directory holds no `PolicyRefused*` / `StackCmd*` dump; the opcodes were requested from the bench.

**Policy table, offline** (`bcmbt_policy_check` per tier, plausible parameter lengths):

| Group | Opcodes | Tier 3 |
|---|---|---|
| Reconnect path, capability reads | 2002, 2003, 200F white-list size, 201C, 202A resolving-list size | allowed (from tier 1) |
| Reconnect path, white list | 2010, 2011, 2012 | allowed (from tier 1) |
| Reconnect path, resolving list and privacy | 2027, 2028, 2029, 202D, 202E, 202F, 204E | allowed (from tier 1) |
| Reconnect path, scan | 200B, 200C, 2042 | allowed (from tier 1) |
| Reconnect path, random address | 2005 | allowed (from tier 1) |
| Reconnect path, connect | 200D, 200E, 2043 | allowed |
| Reconnect path, after connect | 2016, 2019 | allowed |
| Refused | advertising set 2006, 2008, 2009, 200A | refused |
| Refused | 202B / 202C (read peer / local RPA) | refused |
| Refused | 0C1A with an inquiry-scan bit (value 1 or 3) | refused |

- The advertising set and 0C1A belong to the peripheral role and BR/EDR discoverability, not to a central reconnecting an LE peripheral.
- 202B / 202C are never seen in any log.

**Evidence that the refused set is not the cause:**
- EXP2670 had the same refused set at tier 3 (2006, 2008, 200A, 0C1A), and there the reconnect after a radio toggle worked.
- EXP2676 refused only advertising-side commands (4).
- EXP2676 did not refuse 2011 / 2027 / 202D / 200D: the stack never sent them (the command log records refused commands too).

**Verdict:** no tier-3 refusal is on, or upstream of, the LE reconnect path.  **A fourth candidate is excluded offline**, provided the four EXP2716 refusals are that same set.  The bench is to confirm with `PolicyRefused00..03` (opcode | count << 16) and the positions of those opcodes in `StackCmd00..63`.  Until then this is not added to the next-package list.

---

## EXP2716 refused commands; PolicyRefusedNN reading; tier 4 "full host" proposal (2026-11-18)

Full text: `bt-refused-counter-full-host-tier.md` in the shared notes folder.

**Bench (`.local/experiments/EXP2716-p2u2/evidence/policy-refused-opcodes.txt`):**
- Start burst #00–#47 all admitted.
- Refused afterwards: #48 2006, #49 2008, #51 and #53 200A, #57 0C1A.
- Nothing of the 200D / 2011 / 2027 / 202D family: Windows never issued any of them, so the reconnect was not attempted rather than blocked.

**PolicyRefusedNN all 0:**
- Replaying the sequence through `bcmbt_cmdlog` (new regression test) gives `PolicyRefused00..03` = 0x00012006 / 0x00012008 / 0x0002200A / 0x00010C1A, Distinct 4, Total 5, and log word 0x810C2006.
- These are written in the same snapshot as the log.
- Likely a reader name mismatch: the names have two digits (`PolicyRefused00`), and the unsuffixed `PolicyRefused` is the policy total.
- A raw `reg query` of `PolicyRefused00` and `PolicyRefusedDistinct` decides driver vs reader.

**Classic paging:** tier 3 admits Write Scan Enable 2 (page scan).  Only 1 and 3 (inquiry scan) are refused.  `ScanEnableReq0..3` show whether Windows ever asks for 2.

**Tier 4 "full host" (proposal, not built; Pavel's decision):**
- **Admits beyond tier 3:**
  - 0C1A any value, 0C3A;
  - LE legacy advertising 2006 / 2008 / 2009 / 200A;
  - extended advertising 2035–2039;
  - RPA reads 202B / 202C.
- **Still refused:**
  - vendor range;
  - test commands;
  - periodic advertising / sync, CSB / sync train, CTE, isochronous;
  - SCO/eSCO (separate audio decision).
- **Checkpoint:** one persistent boot at tier 4.  The advertising commands complete with status 0, no stack reset, no BthMini error, Wi-Fi counters unchanged.  The Mac's 30 s BLE scan counts Microsoft-ID advertisers before and after.

**Closure (bench raw reads, EXP2716):**
- **No driver defect.**  `PolicyRefused00..03` = 0x00022006 / 0x00032008 / 0x0005200A / 0x00010C1A, Distinct 4, Total 11.  The "all 0" came from the bench's filtered reader.
- `ScanEnableReq` 0/1/2/3 = 1/0/1/1: page scan (2) is admitted, so a bonded classic device can page the host; discoverable (3) is refused.
- **Correction:** Windows retries advertising repeatedly over time (200A ×5 so far), not once.

---

## 0.0.20.0 — tier 4 "full host" and three receipt items (four independent items)

**Authority** (architect, 2026-11-18):
- The architect listed the open decisions to Pavel on 2026-11-18.  Item 1 was "Bluetooth: the mode in which the laptop is visible to other devices", with the recommendation yes.
- Pavel answered items 3 and 4 himself and then wrote "Остальное решай сам, как лучше всего" ("decide the rest yourself, as best you can").
- Under that delegation the architect decided item 1: **yes**.
- **The bench may still want Pavel's word typed in its own session before the first tier-4 boot.**  That is the bench's choice and is not waived by this sheet.

**Package** (driver commit 9ccab2936, builder r25 `btbt-20261118T102519Z-r25`, RC 0, 0 errors, C6385 ×2):

| | Path | sys | inf | cat |
|---|---|---|---|---|
| unsigned | `.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.20.0-9ccab2936/` | `633c5717371289258a81153c4a22e680ada3fb978f4a6d6d807c8731c2a68a83` | `79a53287b380ea1e762aa5aba373c361f198f077318af7a32d53f69df16d58c5` | `02ab300b8f38295dcb9019a50400f7657a2894821692d8412d4fe9885277563c` |
| signed (35F48BAE) | `.local/experiments/BTBCM-B140-9ccab2936-signed/` | `2777ddcef97ddce3abf1128b77980364c96383e88a8fc71201b902caa57e1099` | as above | `94669150fcb497a141425b18dd63197e128fa817c38cf4a0d5653e015377726d` |

**Review range:** `git diff ef342e038..9ccab2936 -- drivers/apple-bcm-bt tools/bt tests/test_bt_bcmbt.py` (0.0.19.0 → 0.0.20.0).  The persistent-start module (`bcmbt_start.c/.h`) is byte-identical to 0.0.19.0.

### BEFORE — four independent items (each with its own receipt line and test; not one atomic contract)

**1. RadioPolicy 4 HOST.**
- **Admitted beyond tier 3:**
  - 0x0C1A Write_Scan_Enable, any value 0–3;
  - 0x0C3A Write Current IAC LAP;
  - LE legacy advertising 0x2006 / 0x2008 / 0x2009 / 0x200A;
  - LE extended advertising 0x2035–0x2039;
  - LE Read Peer / Local Resolvable Address 0x202B / 0x202C.
- **Still refused:** vendor range; test commands (0x1802–0x1804, LE test); periodic advertising and sync; CTE; isochronous; connectionless peripheral broadcast / sync train; SCO/eSCO.
- **Stager:** `--radio-tier host`.
- **Receipts:** `RadioPolicy` 4, `PolicyRefused*`, `ScanEnableReq0..3`, `StackCmd` / `StackTail`.
- **Tests:**
  - tiers 1–3 pinned bit for bit by a digest of every decision (65 536 opcodes × 10 parameter shapes) computed on the commit before the change;
  - HOST = PAIRING exactly, except `allow_host` and 0x0C1A (exhaustive);
  - the still-refused list at HOST;
  - Write_Scan_Enable 0–3 pass, 4–5 and bad lengths refused.
- **Tier 3 is unchanged.**

**2. Driver default ClearAtShutdown 1.**
- **Rule:** absent or any value other than 0 → 1; an explicit 0 selects the D0Exit clear.
- **Reason:** the D0Exit registry write at system shutdown is lost (EXP2712); the shutdown-notification write is kept (EXP2714).
- **Scope:** persistent mode only (one-shot never registers the notification).
- **Receipt:** `ClearAtShutdownUsed`.
- **Test:** source test.

**3. HCI Hardware Error (0x10) and Data Buffer Overflow (0x1A) counters.**
- **Receipts:** `EvHwError`, `EvHwErrorLastCode`, `EvBufOverflow`, `EvBufOverflowLastType` (log group, `LogGen`).
- **Test:** host test with synthetic events, malformed lengths ignored.

**4. Chip-start time.**
- **Receipts:** `ChipStartSysTimeLo/Hi` (UTC, 100 ns since 1601), `ChipStartIntTimeLo/Hi` (100 ns since boot), `ChipStartGen` (= that start's `ReceiptGen`).
- **When:** written at each start's chip boot, after the start decision and before bus master on and the firmware-load writes.
- **Test:** source test of the order.

### Checkpoint T4 — one persistent boot at tier 4, no pairing

**WHY THIS HYPOTHESIS:**
1. EXP2716 shows Windows retrying the advertising commands (200A ×5) and asking for Write_Scan_Enable 3, both refused at tier 3.
2. Tier 4 admits exactly those.
3. Every other decision is pinned unchanged by test.

**Preconditions:**
- 0.0.20.0 installed; a tier-1 one-shot regression PASS on it (items 2–4 receipts readable).
- `stage --stage 6 --radio-tier host`, then `persist --version 0.0.20.0` (ClearAtShutdown default 1).
- Pavel's word, if the bench wants it typed.

**Run:** one ordinary restart.  Reads at +120 s and +300 s with the read gate: Windows radio On + Microsoft enumerators present + `StackCmdCount` > 0.

**Pass:**
- `RadioPolicy` 4, `BtStatus` 20, `StartDecision` **`0x32201`** (the first persistent boot of a new version: counters-version reset `0x200`, PrevExit 3 from the last orderly 0.0.19.0 boot); a second boot would give `0x32001`.
- The advertising commands (2006 / 2008 / 200A) and, when requested, 0C1A appear in `StackCmd` / `StackTail` **admitted with status 0** (`0x8000XXXX`).
- `PolicyRefusedTotal` holds only opcodes from the still-refused list (expected 0).
- `StackFailTotal` 0.
- **No stack reset** (no 0C03 after the start burst).
- `EvHwError` 0, `EvBufOverflow` 0.
- **Wi-Fi gate lines before and after unchanged** (advertising adds 2.4 GHz transmissions).

**Also read:** `ChipStartSysTime*` against the Wi-Fi line's start time (order of the starts), and `ClearAtShutdownUsed` 1.

**External confirmation (optional, counts only):** a Mac-side BLE scan counting Microsoft-ID advertisers.  Leave it out unless the bench has the tool.

**Fail:** any of the above not met, a BthMini/BTHPORT error event, or a Wi-Fi disturbance.

**Recovery:** `stage --radio-tier pairing` (RadioPolicy 3), one restart.  Persistence is unaffected.

**On PASS:** tier 4 becomes the standing tier.

**0.0.20.0 review (review-bt-0020.md, shared folder): GO for T4.**

**Next-package list addition (c2, low, pre-existing):**
- **Problem:** a shutdown notification arriving while a start is in flight is not serialized with the start's points.
- **Worst case:** the disk says `StartLive` = 1 and the next boot counts one bad boot.  With K = 2 this cannot quarantine on its own.
- **Reviewer's fix:** a fast mutex around `BtStartPoint` and the shutdown stop.
- **Order of work:**
  1. Extend the boot walk first with that interleaving (shutdown notification between the decision and READY, and between READY and the first D0Exit step).
  2. Then the code.
- Not urgent.

**Recorded in the test header:** the tier-1-to-3 fingerprint pins only the probed shapes.

---

## T4 PASS (EXP2729, bench ledger 91af9fbea): tier 4 is the standing tier on 0.0.20.0

**Result:**
- Tier-1 regression on 0.0.20.0 PASS.
- `persist` read back: mode 1, version 0.0.20.0, radio 4, ClearAtShutdown 1.
- Ordered restart, no hang.
- At +120 s and +300 s: radio On, 2 enumerators, `BtStatus` 20, `RadioPolicy` 4, `PolicyRefusedTotal` 0 (tier 3 had 0x59 by that time).
- 0x2006 / 0x2008 / 0x200A admitted with status 0.
- No 0x0C03 after the burst; `EvHwError` 0, `EvBufOverflow` 0; `ClearAtShutdownUsed` 1.
- No Bluetooth error or warning event; hypervisor deltas 0.
- Wi-Fi brought up under tier 4 was clean (firmware up, 38 BSS, trap/halt/stall 0, `TxStatusNonZero` 0), and Bluetooth was unchanged afterwards.
- **Start order:** Bluetooth's chip start was 2.3 s after kernel start.  On this path Wi-Fi has no firmware until its address is staged, so Bluetooth starts first.

**Standing profile:** AppleBcmBt 0.0.20.0, persistent, `RadioPolicy` 4, ClearAtShutdown 1.

### Correction (a): expected StartDecision of the first persistent boot

The T4 sheet said `0x32201` / PrevExit 3.  **Measured `0x22201` / PrevExit 2, and that is the correct value.**
- The sheet's own precondition (the tier-1 one-shot regression on 0.0.20.0) made the previous live period a one-shot start.
- A one-shot start registers no shutdown notification, so `ShutdownSeq` was not written.
- PrevExit 2 = orderly clear persisted, no notification seen (`bcmbt_start.h`).

**Rule:**
- The first persistent boot after a one-shot boot shows **PrevExit 2**.
- **PrevExit 3 is expected from the next ordered restart of a persistent boot** (`0x32001` on the same version; `0x32201` only if the counters' version also changes).

### Amended gate rule (b): StackFailTotal at tier 4

`StackFailTotal` may grow **only** by this exact per-cycle pattern of the Windows advertising cycle:

`0x2006 → 0x2008 → 0x200C → 0x200A answered 0x0C → 0x2005 (status 0) → 0x200A (status 0)`

That is, every `StackFail` entry is `0x??0C200A` and is followed in `StackCmd` / `StackTail` by 0x2005 and 0x200A, both status 0.  Any other failing opcode or status fails the gate.

**Why it is Windows' own order and not caused by this driver** (EXP2729 command log, `evidence/t4/bt-+120.txt` and `bt-+300.txt`):
- **No 0x2005 before the first enable.**  It appears neither in the start burst #00–#47 nor in the cycle before #51.  The first 0x2005 is #52, right after the controller answered #51 with 0x0C.  It is admitted and answered 0, and #53 0x200A then succeeds.  The second cycle (#58–#63) repeats the same order, and `LesRandAddr` 3 by +300 s matches one 0x2005 per failed enable.
- **The failure is the controller's.**  The 0x0C entries have the refused bit clear (`0x800c200a`), and `PolicyRefusedTotal` is 0.
- **Nothing of ours touches the random address.**
  - The stack itself sends HCI_Reset (#00, 0x0C03), which clears any random address on any controller.
  - The driver's own setup (calibration, PTB, the public BD address vendor command) runs before the stack starts and never sets a random address.
  - Our scan parameters use a public own address (`LesScanPrm` 0x01000000).
  - Controller events are delivered in ring order, and the stack waits for each completion (one credit).
- **Likely mechanism** (recall, UNVERIFIED): the stack's advertising parameters name a random own address, and an advertising enable with an uninitialised random address is rejected (Core spec: Invalid Parameters; this firmware answers 0x0C).  The stack sets the address only after the failure and retries.  A plain controller would see the same sequence after the stack's own reset.

**Verdict: Windows' own order, not caused by us.**  No fix on our side.  An optional receipt of the 0x2006 Own_Address_Type (counts only) would confirm the mechanism; low priority.

---

## Next package 0.0.21.0 (source only, not built): StackFailOther — the tier-4 gate for any run length

**Why:** the T4 gate rule allows `StackFailTotal` to grow only by the advertising-cycle pattern.  But `StackFail00..15` keep opcode and status for the first 16 failures only, and at one failure per advertising cycle the total passes 16 within the first hour of a soak (EXP2750: 6 at 13 min).  After that only sampling of the command tail could check the pattern.

**Receipts only, no behaviour change** (`bcmbt_cmdlog`, unit test in `test_cmdlog.c`):

| Receipt | Meaning |
|---|---|
| `StackFailOther` | controller failures that are **not** opcode 0x200A with status 0x0C, any run length (saturating) |
| `StackFailOtherLastOp`, `StackFailOtherLastStat` | the last such failure |
| `StackFailOtherLastSeq` | its absolute command sequence number; 0xFFFFFFFF = the command had left the 16-entry tail ring before its answer, or none yet |

`StackFailTotal` and `StackFail00..15` are unchanged.

**New tier-4 gate line (from 0.0.21.0):** **`StackFailOther` = 0** for the whole run.  This replaces the pattern check on `StackFail*`.  On 0.0.20.0 the pattern rule of the T4 section still applies.

**Answers (code reading):**
- **`fail_index` saturates; it does not wrap.**  It is recorded only for the first 16 failures.  Each is the command's position in the 64-entry start log, or 0xFF when the command was beyond it.  In a long run every later failure is counted in `StackFailTotal` only, and its position is not kept (0.0.21.0 adds `StackFailOtherLastSeq` for the non-pattern ones).
- **The tail ring cannot show the 0x2005 / 0x200A pair after a failure once more than one ring length (16 commands) has passed.**
  - It holds the last 16 stack commands, oldest first, overwritten in a ring.
  - A tail read within 16 commands of the failure shows the pair; after that the pair is gone.
  - With the advertising cycle at about 6 commands (2006, 2008, 200C, 200A, 2005, 200A), one tail read covers roughly the last two to three cycles.

---

## 2026-11-19 night: candidates 0.0.21.0 / 0.0.22.0 / 0.0.23.0, reconnect derivation, 1 Hz gap analysis

Full report: `bt-night-20261119.md` in the architect's shared notes folder.

| Package | Commit | Builder | Signed sys / cat | Contents |
|---|---|---|---|---|
| 0.0.21.0 | f741e4da6 | r26 | `0eb9e775f6e45c5a9b160da452db60332b7311e2248b5ae7406a34ae26c0a4f1` / `a8f0cc65b333c555493515d1bbc68913cf6ef08d1ce0b6ffe0c1725f4eb1d7a5` | `StackFailOther`; soak gate `StackFailOther` = 0 |
| 0.0.22.0 | 1b680ebb0 | r27 | `9698b62a731068f13049db485805771e8a12083a743ab148a6aa384193092d55` / `749f5b574ea8fcfe34b016b39a9479f3f0ced4b79ee2509cbc115a87393a2887` | + receive-path timing (`AclGap*`, `PollLate*`), radio-activity parameters (`Rad*`); receipts only; **recommended soak candidate** |
| 0.0.23.0 | 047a3f9cb | r28 | `b02646dbc02f59df0fcce26a8eafada76e50b7253b7697e79d5fa2ec097343e7` / `5a2e560ff0eec6874aee866577742800b5cbd718b215d96f9c86b50b13022432` | + c2: wait lock across the chip start, shutdown notification and D0Exit; no chip start after a shutdown is seen (`BtFailStep` 26).  **Behaviour change, needs cross-review** |

**Mouse reconnect** (derived; no driver change):
- The mouse's identity is a static random address, so (b) is excluded.
- Windows reconnects host-side: passive scan from boot, no accept list, then a direct create after it hears the bonded identity.
- The radio was up from boot at the click, so (c) is excluded.
- Nothing on the path is refused or delayed.
- At the click the mouse was not on its Bluetooth channel (no light).
- The 16:00Z connection was a re-pairing (SMP 14 / 9).
- **Test:** after a restart with the new bond, mouse on Bluetooth with the light confirmed, one click.  Expected: `LesCreate` +1 with `LesCreateLast` 0x01000100, `LesConnOk` +1, `AclRxCh2` unchanged.

**1 Hz gaps (EXP2738):**
- **Excluded by existing receipts:**
  - LE scan: `LesReports` frozen, `ScanOn` = `ScanOff`;
  - periodic commands, advertising cycles, connection updates: `CmdTx`, `EventsRx`, `StackFailTotal` and `LeMeta03` flat;
  - our poll: 391.5 ticks/s during the series vs about 392 idle.
- **Open:** classic page/inquiry scan (Write_Scan_Enable 3 at tier 4), continuous advertising, coexistence windows, mouse latency.
- 0.0.22.0's `Rad*` and `AclGap*` separate them.

**Tests:**
- `test_timing`;
- `test_lescan` §4b;
- `test_start_walk` `WALK_EARLY`: RED on the 0.0.22.0 order (`o15 o15`), GREEN with the gate.
