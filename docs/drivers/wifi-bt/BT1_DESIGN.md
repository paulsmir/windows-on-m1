# BT1 — Bluetooth on the J313 BCM4378 (PCIe function 1): design

Status 2026-11-17 (night, offline).  Nothing here has run on hardware yet.  Commit
references are on branch `claude/driver-bluetooth-6b4bd6`.  Run sheets:
[BT_RUNSHEETS.md](BT_RUNSHEETS.md).

## 1. Sources inspected

| Layer | Source | What it settled |
|---|---|---|
| Hardware protocol | Asahi `drivers/bluetooth/hci_bcm4377.c` (linux@6ba0637d, `.local/reference/asahi-wireless/linux`, "GPL-2.0-only OR MIT", used under MIT) | BAR0/BAR2 registers, config-space windows, OTP, firmware DMA boot, RTI handshake, IPC context, 9/6 rings, doorbells, message ids, calibration/PTB/BD-address vendor commands, chip quirks, FLR + 100 ms, MSI-only |
| Device tree | `arch/arm64/boot/dts/apple/t8103-jxxx.dtsi` (`bluetooth@0,1`, `pci14e4,5f69`, `local-bd-address`), `t8103-j313.dts` (`brcm,board-type = "apple,shikoku"`), `t8103.dtsi` (pcie0 `msi-ranges` AIC 704..735) | function 1 of bus 1 dev 0; board name; Linux gets MSI from the AIC |
| Firmware naming | asahi-installer `asahi_firmware/bluetooth.py` (MIT) | macOS name grammar, vendor tokens MUR/USI/AMKOR, `ES2` strip, `_DEV` skip, PTB optional only for listed chips |
| m1n1 (kboot) | `src/kboot.c` `dt_set_mac_addresses` (`/chosen mac-address-bluetooth0`, swapped), `dt_set_bluetooth` (`/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}`) | ADT sources of the per-machine data |
| m1n1 (HV, Wi-Fi line, read only) | `.claude/worktrees/driver-wifi-bt-08a668/.local/m1n1-wt-barro` `src/apcie_ecam_policy.c`, `hv_apcie_ecam.c`, `hv_apcie_dma.c`, `proxyclient/m1n1/hv/__init__.py` | bus-1 config writes of any function pass (BME masked until the DMA window, MPS clamped); BAR window posted path covers both functions; RID2SID for 0x101; INTx level, never acked at the port |
| Mu / ACPI | `tools/wifi_bt/generate_pci1_acpi.py`, `config/wireless-machines.json`, docs `GUEST_PLAN.md`, `G3C_DMA_DESIGN.md`, `MAC_ADDRESS_PATH.md`, `G4_FIRMWARE_AND_BT.md` | `PCI1` segment 1, `RP00._PRT` INTA+INTB → GSIV 695; `BLTH` node reserved in the data design |
| Windows | `winsdk26100/km/bthxddi.h` (read fully), `wdm.h` (`DEVICE_RESET_INTERFACE_STANDARD`), `wdmguid.h`; learn.microsoft.com: BthX IOCTL pages, `bluetooth-host-radio-support`, `serial-bus-driver-layer`, `bluetooth-radio-error-recovery`, modern-standby Bluetooth power page; Windows-driver-samples `bluetooth/serialhcibus` (README, INX, pdo.c, Fdo.c, io.c, device.c) | transport bus driver + child PDO `MS_BTHX_BTHMINI`; BthX contract; power/radio-off/reset-recovery expectations |
| Bench records | `FORK6-STATUS.md` (RID2SID[1]=0x80010101, MPS root/fn0/fn1 = 0, BME released), `config/wireless-machines.json` (EXP2431 BAR sizes), `GUEST_PLAN.md` (EXP2426 fn1 pin INTB) | what is measured |

## 2. Observed contract

Measured on hardware (Wi-Fi line experiments):
- fn1 = `14e4:5f69`, enumerates behind the trained APCIE port with fn0 (EXP2426).
- fn1 BARs: 32 KiB (BAR0) + 4 MiB (BAR2), non-prefetchable (EXP2431).  Windows'
  window for the root port is `0xC0000000-0xC0CFFFFF` (EXP2436).  Actual fn1
  addresses: not recorded yet (B1 receipt).
- fn1 interrupt pin = INTB (EXP2426); `RP00._PRT` routes INTB to GSIV 695 (MUWIFI004 SSDT,
  in MUCPCWIFI001), level, **shared with fn0's INTA**.
- DART `dart-apcie0` SID 1 serves both functions; RID2SID[1] = 0x80010101 written and read
  back; identity window IOVA = IPA `0x100000..0x40000000` (FORK6-STATUS).
- One power rail and one PERST# for both functions, owned by m1n1 `pcie_wlan.c`; at
  guest entry: link up, chip powered, firmware not running.

From source, not yet measured for fn1:
- Asahi boots the BT function by: FLR → 100 ms → config windows (`0x70/0x74/0x78/0x80/0x84`,
  subsystem control `0x88` bit 16) → BAR map → OTP (BAR0 + 0x4120) → firmware image in
  host memory, address/size in BAR2, doorbell → bootstage 2 → RTI 1 → RTI window +
  context address → RTI 2 → control ring live → 4 completion + 6 transfer rings →
  calibration (21 × `0xfd97`), PTB (3 × `0xfe0d`), `Read_BD_ADDR`, optional `0xfc01`.
- The device DMA window is 32 bit: every address + length ≤ `0xfffffe00`.
- **Linux uses MSI only: "Legacy interrupts result in an IRQ storm because we don't know
  where the interrupt mask and status registers for these chips are."**

## 3. Windows architecture (supported model)

```
PCI\VEN_14E4&DEV_5F69  (pci.sys PDO)
   └─ AppleBcmBt.sys  FDO, Class=System, transport bus driver (KMDF 1.33)
        └─ child PDO  "AppleBcmBt\BthxTransport", compatible ID MS_BTHX_BTHMINI,
                      ContainerID = internally connected
              └─ BthMini (in-box bth.inf) under BthPort
                    BthX IOCTLs (GET/SET_VERSION, QUERY_CAPABILITIES, WRITE_HCI, READ_HCI)
                    forwarded child → parent queue
```

- This is the documented model for non-USB radios (`MS_BTHX_BTHMINI`, Bluetooth host
  radio support page; serialhcibus sample).  A single-driver model is not documented.
- Capabilities: `MaxAclTransferInSize` 1024, `ScoSupportHCIBypass` with 1 channel
  (required, or the stack does not load; the transport carries no SCO), idle/wake
  capable FALSE (polled transport, §5).
- Vendor initialisation (firmware, calibration, PTB, BD address) completes **before the
  child exists**, as the sample's `DeviceInitialize` and the reset-recovery page require.
- `READ_HCI` requests pend in two manual queues (event, ACL) and are completed from the
  poll; packets that arrive with no read pending wait in a 64-entry FIFO per type
  (drops counted).  `WRITE_HCI` completes after the ring enqueue (Linux semantics).

## 4. Layer ownership

| Concern | Owner | Notes |
|---|---|---|
| Rail, PERST#, link training | m1n1 (`pcie_wlan.c`) | shared with Wi-Fi; never touched from Windows |
| Config filter, MPS clamp, BME gate | m1n1 (`apcie_ecam_policy.c`) | passes fn1 vendor config writes and FLR (DevCtl) |
| Posted BAR writes | m1n1 (`WOM1_WIFI_PCIE_BAR_RO` / `_BAR_TRAP`) | one 16 MiB window holds fn0 and fn1 BARs |
| DART, RID2SID, identity window | m1n1 (`hv_apcie_dma.c`, `WOM1_WIFI_PCIE_DMA`) | already includes RID 0x101 |
| INTx routing | m1n1 (vSPI 695, port mask INTA+INTB) + Mu (`_PRT`) | AppleBcmBt keeps fn1 INTx **disabled** |
| PCI enumeration, BAR assignment, FLR | Windows pci.sys | FLR through `GUID_DEVICE_RESET_INTERFACE_STANDARD` |
| Firmware boot, rings, HCI transport, vendor setup | AppleBcmBt | `drivers/apple-bcm-bt` |
| Per-machine data (BD address, Taurus blobs, board) | truth: iBoot ADT; publisher: Mu (production) / bench stager (now) | §8 |
| Firmware files | the user's own macOS (decision D-1) | installed to `C:\ProgramData\AppleBcm\firmware\bluetooth` |
| HCI host stack, radio on/off, pairing | Windows BthPort/BthMini | |
| Recovery (stuck firmware) | AppleBcmBt: FLR + full re-boot on restart; later the reset interface for BthPort reset recovery | §7 |

## 5. Interrupts — decision: polled, INTx disabled

Evidence: (1) Asahi uses MSI only because INTx storms (status/mask registers unknown);
(2) the J313 vGIC has no ITS/v2m, so no MSI exists for the guest; (3) fn1's INTB shares
level GSIV 695 with fn0's INTA — a stuck fn1 line would storm the Wi-Fi ISR too, and the
port never acknowledges INTx.

Therefore AppleBcmBt writes Command = Memory | (BusMaster from B3) | **INTxDisable** in
every stage, creates no WDF interrupt, and polls: synchronously (1 ms sleeps) during
boot/setup, then a 2 ms high-resolution WDF timer (`PollMs`, 1..100) at run time.

Cost and debt: 500 timer DPCs/s while the radio is on, no wake from D2.  The production
path is an interrupt: (a) m1n1 MSI virtualisation (a v2m-style frame mapped to the AIC
MSI range 704..735, as Linux uses), owned by m1n1 + Mu; or (b) find the BT function's
INTx status/clear register (macOS `AppleConvergedPCI`/`AppleBluetoothPCIe` behaviour,
allowed for reading).  Until then: adaptive polling (B5 follow-up).  The Wi-Fi line
measured INTx working for fn0 only.

## 6. DMA and posted writes

- One WDF common buffer (32-bit scatter-gather enabler, as AppleBcmWlan) holds the ring
  state, context, peripheral-info page and all rings: **462 080 B (451 KiB)**
  (`bcmbt_mem_plan_make`, host-tested), plus a temporary buffer for the firmware image
  (356 412 B) freed after bootstage 2.
- The driver refuses (receipt, no DMA) unless both lie inside `DmaWindowBase/Length`
  (bench-staged = `WOM1_WIFI_PCIE_DMA_WINDOW`) and below `0xfffffe00`.
- Bus master is enabled only after the memory is in place; disabled again before FLR.
- Doorbells (one MMIO write per enqueue/receive credit) go through m1n1's posted path:
  with option D (`BAR_RO`) each write traps once; reads are direct.  BT traffic is low.

## 7. Power, reset, recovery

- Start: FLR (`FlrMode` 1 = reset interface, 0 = none), 100 ms, then the Asahi sequence.
  A stuck chip that did not FLR shows `Bootstage0 != 0` → precheck fails closed.
- D0 → Dx (BthPort idle is off, so only radio-off / system sleep): poll stops, sleep
  control = QUIESCE (Linux suspend).  Dx → D0: UNQUIESCE (Linux resume).
- Remove / restart: bus master off, FLR → the next start boots from ROM.
- Radio off (Windows): HCI_Reset from BthPort, then D3.  Asahi's order (setup, set
  address, then the stack's HCI_Reset) shows vendor state survives HCI_Reset.
- Not done yet: `GUID_DEVICE_RESET_INTERFACE_STANDARD` exposed on the child for BthPort
  reset recovery (driver-implemented PLDR = our FLR + re-boot).  Planned with B5.

## 8. Per-machine data and firmware

| Value | Truth | Bench (now) | Production |
|---|---|---|---|
| BD address | ADT `/chosen mac-address-bluetooth0` (display order; must equal `/arm-io/bluetooth local-mac-address`) | `Parameters\BdAddr` via `tools/bt/bt_param_stage.py` | Mu `_DSD local-mac-address` on `PCI1.RP00.BLTH` |
| Taurus calibration (plain, beamforming) | ADT `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}` (4688 B each on this machine) | `CalBlob`, `CalBfBlob` | Mu `_DSM` buffers |
| Board | ADT `/arm-io/wlan module-instance` | `Board` | Mu `_DSD apple,module-instance` |
| Stepping, module vendor | chip OTP (BAR0 + 0x4120) | read by the driver (B2) | same |
| Firmware/PTB | user's macOS 15.7.8 set, USI: `BCM4378B1_22.5.539.3932_..._USI_20241009.bin` (356 412 B, `dedccf08…`), `BCM4378B1_FinalV0_..._USI_K_R_20200902.ptb` (520 B, `01f059c6…`) | `FirmwarePath/PtbPath` + SHA-256 | install step (same as Wi-Fi) |

Rules: the driver checks the file name against OTP stepping/vendor and the board, and the
SHA-256 against the staged manifest, before any byte reaches the chip.  The calibration
blob is chosen by stepping (B1/B3 → beamforming).  BD address: kept if the controller
reports a non-default address; set with `0xfc01` (bytes reversed) if it reports the
Broadcom default `93:76:00:xx:78:43`; **refused** (no radio) if it reports the default
and no valid platform address exists — every J313 would otherwise share one address.
Receipts carry decisions and lengths only; `bt_param_stage.py check` scans evidence for
the address in both byte orders and for calibration slices.

## 9. Shared with Wi-Fi, and coexistence rules

Shared: link, rail, PERST#, ECAM filter, posted BAR window, DART SID 1 and its identity
window, GSIV 695, the macOS firmware install step, the bench guest.

Rules:
1. AppleBcmBt never touches fn0, the root port, PERST#, the rail or the DART.
2. FLR only on fn1 (pci.sys reset interface; Asahi does this with brcmfmac running).
3. fn1 INTx stays disabled, so GSIV 695 carries fn0 only.
4. Each B-step verifies Wi-Fi unchanged (association + one ping, Wi-Fi receipts).
5. On the bench, a BT step runs only when the Wi-Fi line yields the guest; BT is added to
   the running Wi-Fi profile (no new m1n1 or Mu image).
6. Radio coexistence on the chip (shared antenna, ADT `coex = 2`) is firmware-owned; no
   host action in Asahi either.  B6/B7 check Wi-Fi throughput with BT scanning.

Code merge points (later, no edits to the Wi-Fi tree tonight):
- `bcmbt_wire.h` integer shim = `drivers/wireless/common/bcm_types.h`.
- `bcmbt_fw_name_matches` duplicates part of `bcm_fw.c` (`bcm_fw_select_bt`); merge when
  both drivers ship (one grammar, one test).
- `bt_param_stage.py` reuses `wlan_mac_stage.py` helpers; both become the Mu `_DSD/_DSM`
  consumer.
- `AppleBcmProbe.inf` also lists `DEV_5F69` (BT-1 receipts).  AppleBcmBt matches
  `PCI\VEN_14E4&DEV_5F69&CC_0280`, a hardware ID that should outrank the probe's plain
  VEN&DEV match (UNVERIFIED on this build of Windows, §12); the clean fix is for the probe
  INF to drop 5F69 when AppleBcmBt is staged (Wi-Fi line decision).

## 10. Driver (AppleBcmBt 0.0.1.0) and probe ladder

`Parameters\Stage` selects how far the driver goes; each stage is one checkpoint.  A
failed step leaves the device started with receipts (`BtStatus`, `BtFailStep`,
`BtFailCode`) instead of Code 10, so evidence survives.

| Step | Stage | Hypothesis (falsifiable) | Single variable | Expected checkpoint | Failure | Recovery |
|---|---|---|---|---|---|---|
| B1 function visible | 1 | MUCPCWIFI001 gives fn1 two memory resources (32 KiB, 4 MiB) and a GSIV-695 line; config reads work | AppleBcmBt installed on fn1 (no BAR access) | `BtStatus` 2, `MemResources` 2, `Bar0Length` 0x8000, `Bar2Length` 0x400000, `PciVenDev` 0x5f6914e4, `PciIntPin` 2, `IntVector` = 695's vector, Wi-Fi unchanged | Code 12/28/10, wrong lengths, no interrupt resource | `pnputil /remove-device` + `/delete-driver`; no reboot |
| B2 BAR + config | 2 | FLR, vendor config windows and posted BAR reads work for fn1; OTP reads `s=B1`, `V=u` | Stage 1 → 2 | `FlrStatus` 0, `CfgWindowWrites` 1, `OtpStatus` 0, `OtpStepping` 'b1', `OtpVendor` 'u', `Bootstage0` 0, `Rti0` 0, Wi-Fi unchanged | SError/bugcheck, all-ones reads, OTP malformed, Wi-Fi drop | Stage 1 + restart device; bugcheck → one reboot of the same profile |
| B3 firmware load | 3 | fn1 DMA through SID 1 works: the chip fetches the image and boots, then reads the context | Stage 2 → 3 (+ firmware files staged) | `FirmwareVerdict` 3, `BootMs` < 5000, `Rti1Ms`, `Rti2Ms` < 1000, `PeripheralInfoBytesWritten` > 0, DART error 0 | timeout, bootstage ≠ 2, DART fault, buffer outside window | Stage 2 + restart (FLR on release) |
| B4 first HCI | 4 | rings open and the booted firmware answers one HCI command | Stage 3 → 4 | `RingsOpened` 10, `HciCommandsSent` 1, `VersionHciStatus` 0, `Manufacturer` 15 | control ack timeout, no Command Complete | Stage 3 + restart |
| B4b vendor setup | 5 | the chip accepts calibration, PTB and the platform address | Stage 4 → 5 (+ ptb, calibration, address staged) | `SetupSteps` 25, `SetupLastHciStatus` 0, `BdAddrDecision` 0/1 | HCI status ≠ 0, address refused | Stage 4 + restart |
| B5 radio visible | 6 | BthPort/BthMini load on the child and see a radio | Stage 5 → 6 | child Code 0 (bth.inf), Settings shows Bluetooth, `ChildStatus` 0, `PollTicks` grows, `BadEntries` 0 | child Code 28/10, BthPort fails init (HCI errors in receipts) | Stage 5 + restart |
| B6 receive | 6 | LE passive scan receives advertisements | Windows LE passive watcher (no transmit) | `EventsRx` grows, advertisement count > 0 | no reports | none needed |
| B7 pairing | 6 | a paired LE device exchanges ACL | user decision (first transmit) | pairing completes, `AclRx/AclTx` grow | | |

B1–B4 run in one guest session with `pnputil /restart-device` between stages: **0 extra
boots** if done in the Wi-Fi bench guest; a bugcheck costs one bounded reboot.
B5 transmits nothing by itself, but once BthPort owns the radio it may enable page scan
(responses only when paged).  B6 is receive-only (LE passive).  BR/EDR inquiry, LE active
scan, advertising, paging and pairing transmit → B7 needs the user's yes.

## 11. PORTABILITY

- Chip data lives in one table (`bcmbt_hci.c chips[]`: PCI id, OTP offset, BAR0
  windows, BAR2 offset, subsystem bit 19, PTB opcode/chunking, calibration rule, quirks);
  rows exist for BCM4377/4378/4387/4388 (M1 → M2/M3 family Macs).  The INF lists the
  Apple-silicon rows.
- The ring set is a versioned layout (`bcmbt_layout_v1`, validated by
  `bcmbt_layout_validate`); a firmware generation that changes it gets `_v2`, never an
  edit of v1.
- Per-machine data has no machine constants in code: address, calibration, board come
  from ADT → (bench registry | Mu ACPI); files are chosen by OTP + board.
- Platform specifics (posted writes, DMA window, no MSI, shared GSIV) are m1n1/Mu
  contracts named in §4; a SoC with MSI can enable an interrupt path without touching
  the protocol code.
- M3+ boards (BCM4388, `bar2_offset` 0x200000, Willamette names) are covered by the table
  and the name grammar; their ADT node names must be re-checked per SoC.

## 12. NOT VERIFIED (each item a reason a run can fail)

- Hardware ID ranking of `...&CC_0280` against the probe's `PCI\VEN_14E4&DEV_5F69`
  (recalled PCI ID list, not read from documentation tonight).
- `GUID_CONTAINERID_INTERNALLY_CONNECTED_DEVICE` value `{00000000-0000-0000-ffff-ffffffffffff}`
  (sample source, not in local headers).
- bth.inf section that matches `MS_BTHX_BTHMINI` on the 26100/26200 ARM64 guest.
- pci.sys FLR on fn1 (needs DevCap.FLR; B1 receipt `PcieDevCap` bit 28 tells).
- WDF common buffer landing inside the 1 GiB identity window (Wi-Fi's did).
- Which bootstage values precede 2 (driver accepts 1 as in-progress).
- BthX read input as UCHAR vs ULONG (both accepted).
- HCI opcode table of `bcmbt_policy.c` (Core spec as recalled; not wired).
- The kernel build was compiled and linked only (r7, 0.0.2.0, commit 2a677cbbb, 0 errors,
  3 analyzer warnings: C6385 ×2 on bounded WCHAR copies, C6101 on a SAL annotation);
  no line of it has executed.  An independent review's findings 1–6 and 8 are fixed in
  0.0.2.0; finding 7 (4378 quirks: filter LE Extended Advertising Report PHY fields,
  suppress MWS Transport Configuration and LE Coded commands, as Linux) is B5 work.

## 13. B5+ design (offline; nothing below is in the 0.0.2.0 package)

**Radio policy (host-tested, not wired).**  `common/bcmbt_policy.c`: in `RECEIVE_ONLY`
mode every HCI command that transmits or makes the controller answer (inquiry, periodic
inquiry, page/inquiry scan via Write_Scan_Enable, BR/EDR and LE connection creation,
remote name request, synchronous connections, legacy/extended/periodic advertising
enable, active legacy/extended LE scanning, CIS/BIG creation) is refused before the ring
and BthPort receives the Core-spec response for a refused command (status 0x0C Command
Disallowed, in Command Status or Command Complete as the command defines).  Disable
commands and passive LE scanning pass.  Wiring point: `BtBthxIoctl` WRITE_HCI → policy;
a refusal completes the write successfully and queues the synthesized event in the event
FIFO.  New `Parameters\RadioPolicy` (default 1 = receive-only until the user's decision
on transmission); B5 then needs no transmit decision, and B6 (LE passive) runs inside it.
The opcode table is from the Core specification as recalled → verify before wiring.

**4378 quirks (review finding 7).**  Linux sets `BROKEN_MWS_TRANSPORT_CONFIG`,
`BROKEN_LE_CODED`, `FIXUP_LE_EXT_ADV_REPORT_PHY` for this chip.  Their exact effect lives in
Linux `net/bluetooth/hci_event.c` / `hci_sync.c`, which are not in the local tree → listed
under DOWNLOADS WANTED; implement as an event/command filter next to the policy, with host
tests built from the Core-spec event layout.

**Adaptive polling.**  `PollMs` 2 fixed now.  Next: 1 ms while any read completed or a
write was queued in the last 100 ms, 8 ms otherwise; receipts: ticks per state.  Production
still wants an interrupt (§5).

**Reset recovery.**  Expose `GUID_DEVICE_RESET_INTERFACE_STANDARD` on the child with
driver-implemented `PlatformLevelDeviceReset` = `BtDeviceStop` (BME off, FLR) + Stage 2–5
again, so BthPort's radio error recovery works without ACPI `_RST/_PRR`.

**Idle/wake.**  Stays `IsDeviceIdleCapable = FALSE` while polled: there is no wake signal.
