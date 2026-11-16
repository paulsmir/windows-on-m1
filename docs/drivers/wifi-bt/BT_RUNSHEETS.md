# Bluetooth run sheets B1–B4 (preregistered 2026-11-17, not run)

Design: [BT1_DESIGN.md](BT1_DESIGN.md).  Each sheet becomes one `investigation/EXPERIMENTS.md`
entry (ID assigned by the bench owner when it runs), written before and after the run.

## Common contract

**Profile.**  The live Wi-Fi bench guest, unchanged: m1n1 with `WOM1_WIFI_PCIE=1`,
`_INTX=1`, `_DMA=1` and the posted BAR path (`_BAR_RO=1`, image 886307c6, or `_BAR_TRAP=1`,
609a98bc), Mu **MUCPCWIFI001** (FD fd94b781…), AppleBcmWlan as the Wi-Fi line left it.
No new m1n1 or Mu image.  BT steps run only when the Wi-Fi line yields the guest.

**Package.**  `AppleBcmBt 0.0.1.0`, commit 2b383c25a, builder
`APPLE AGX\active\wifibt-build\btbt-20261116T233721Z-r6`, local copy
`.local/handoff/night-20261117/bt-pkg-AppleBcmBt-0.0.1.0-2b383c25a/` (unsigned):

| File | SHA-256 |
|---|---|
| AppleBcmBt.sys | fae28dcf2cf576b1a3846ebfc91c47aa27f4b403272166c8520a1890d5b29c37 |
| AppleBcmBt.inf | cc8e95cdd3bab17e1c5f5beab4f8bd3a2c361661d90470609d4c063c128af607 |
| applebcmbt.cat | eb93860d8d28ef1429faf938b5ca5bf179cd00da7b803a9b5a53d1a0c3a38aab |

Sign with the bench test certificate 35F48BAE (same procedure as the Wi-Fi packages,
re-run inf2cat first); record the signed hashes in the experiment entry.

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

**Wi-Fi unchanged check (every sheet).**  The Wi-Fi line's standard post-step check:
association state and one ping to the gateway, Wi-Fi receipts unchanged, m1n1 log with no
new SError / DART error lines.

**Precondition for B1.**  If `pnputil /enum-devices` shows AppleBcmProbe bound to fn1
after AppleBcmBt is added, AppleBcmBt's `CC_0280` hardware ID did not outrank it
(BT1_DESIGN §12): stop, record it, and ask the Wi-Fi line to stage a probe INF without
`DEV_5F69` (do not edit their package here).

**Rollback (every sheet).**  `pnputil /remove-device "<instance>"`, `pnputil /delete-driver
oemNN.inf /uninstall`, `bt_param_stage.py clear`, rescan.  fn1 returns to Code 28 /
probe.  Nothing persistent outside the BT service key.  Bugcheck → collect the dump first,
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

## B4 — rings and first HCI (Stage 4)

WHY THIS HYPOTHESIS:
1. B3's RTI 2 means the control ring is live (Asahi: "control ring is ready").
2. Ring layouts equal Asahi's packed structs byte for byte (host test with a packed mirror)
   and the open order is Asahi's.
3. The calibration blobs and PTB are the ones this chip ran under macOS.

- **Prerequisite:** `bt_param_stage.py stage --stage 4` (adds BdAddr, CalBlob, CalBfBlob).
- **Single variable:** `Stage` 3 → 4, restart fn1.
- **Expected:** `RingsOpened` 10, `SetupPlanStatus` 0, `SetupCalBf` 1, `SetupSteps` 25,
  `SetupLastHciStatus` 0, `BdAddrDecision` 0 or 1 (+ `BdAddrMatchesPlatform`),
  `HciVersion`, `LmpSubversion`, `Manufacturer` 15, `BtStatus` 18, `BadEntries` 0.  No
  radio transmission: setup, address and version commands do not transmit.
- **Failure:** `BtFailStep` 14 (a control ack timed out: record `RingsOpened`), 15 (vendor
  command rejected: `SetupStep`, `SetupLastOpcode`, `SetupLastHciStatus`), 16 (address
  refused), 17.
- **Recovery:** Stage 3 + restart.
- **Next if pass:** B5 (Stage 5, Windows stack) — needs the decision on page scan (report,
  USER DECISIONS).

## Boot and operator estimate

B1→B4: one guest session, four `restart-device` cycles, ~20 min, **0 extra boots** and no
operator action if the Wi-Fi guest is up with pinned SSH.  Worst case one bugcheck reboot
per failing step (B2 posted path, B3 DMA are the plausible ones).
