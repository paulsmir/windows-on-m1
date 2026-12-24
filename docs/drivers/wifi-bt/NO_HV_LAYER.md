# Wi-Fi without the m1n1 layer: what the layer does, what can move, what to do

Written 2026-12-24, offline. Standing images: m1n1 750619fa (source c8caa0c4), Mu 170a91b4,
AppleBcmWlan 0.1.72.0 (EXP3164), AppleBcmBt 0.0.20.0 (EXP2729).

## Answer

- **All of EL2 cannot go, and Wi-Fi is not the reason.** M1 has no interrupt controller that Windows
  can drive. m1n1 supplies the GIC, PSCI and the CPU start at EL2. We found no public project that runs
  Windows on Apple Silicon without an EL2 layer.
- **The part that costs something at run time can go:** the trap on every access to the Wi-Fi BARs.
  Windows maps the BARs write-combining (Normal-NC), stage 2 maps the window Device-nGnRE. The two
  combine to exactly the posted type the Apple PCIe window needs. No m1n1 image change.
- **Self-boot does not depend on it.** A machine that boots by itself has m1n1 as its boot object, so
  every service below is still there. What self-boot needs from Wi-Fi is the MAC address from the
  platform, not from our Mac.

## B1. What m1n1 does for Wi-Fi today

| Service | Where | Why it exists | Evidence | Active at run time? |
|---|---|---|---|---|
| Rail, clock, PERST#, link training | `src/pcie_wlan.c` | nothing else powers the module or trains the port | EXP2426 | no, once before the guest |
| BAR trap: every access faults and EL2 repeats it | `src/hv_apcie_ecam.c`, `WOM1_WIFI_PCIE_BAR_TRAP` | Windows writes are nGnRnE = non-posted; the window answers with an SError | EXP2499-2501 (crash), EXP2502/2503 (trap works) | **yes, every access**: about 0.4 M reads and 0.5 M writes per boot, mostly the firmware download |
| Completion fixup (failed read becomes all ones) | same file | a PCIe error on a read would crash the guest | `R=0 W=0` in all 89 boot logs since EXP3164 | armed, never used |
| ECAM filter: function set, bus numbers, root-port writes, MPS | same file | config reads of a missing function trapped the chip firmware | EXP2689/2693/2694, fixed by fab4356f | yes, config access only |
| Bus-master gate and DART window (identity map, SID, RID2SID) | `src/hv_apcie_dma.c` | Windows has no driver for this DART | G3C_DMA_DESIGN.md | once at start; the hardware translates |
| INTx: AIC 695 to a level vSPI 695 | `hv_apcie_ecam.c`, `hv_irq_routes.h` | Windows only knows a GIC | standing since G3b | yes, per interrupt |
| INTx pacing / storm guard | same | interrupt storm of old drivers | no PACED or STORM line for 695 in 89 boots; causes fixed in 0.1.51.0 / 0.1.52.0 | armed, never used |
| MAC, calibration, module identity | ADT, staged by our Mac over SSH | the values live in the ADT, Windows cannot read it | MAC_ADDRESS_PATH.md | no |

The fault counters print at certain config accesses only. A fault late in a boot, after the last
print, would not show in those 89 logs.

## B2. Can it move?

| Service | Target | Possible? |
|---|---|---|
| BAR trap | driver (write-combining map) + stage-2 attribute | **yes**, below |
| MAC, calibration, identity | Mu ACPI `_DSD` + driver | **yes**, code exists: Mu 5954b73fa, driver 639f0e21a; neither is in a standing image |
| Completion fixup, pacing | nowhere, keep as counters | not needed today; goes away with the trap for reads |
| ECAM filter | Mu can set the static part before Windows starts | partly. The missing-function rule and the bus-master gate act on Windows' own config writes, so they stay in EL2 |
| DART window | m1n1 or Mu before Windows starts | yes, it is static. A gain only if EL2 ever goes |
| Link and power | m1n1 stage 1 or Mu | same: before the guest in both cases |
| INTx | EL2 | **no**, part of the virtual GIC |

### Posted writes from a Windows driver

Windows' own table holds only three types: Normal WB, Device-nGnRnE, Normal-NC (MAIR_EL1
`0x444400FF444400FF`, measured, EXP2514). So no `MmMapIoSpaceEx` flag, `_CCA` value or ACPI resource
attribute can ask for Device-nGnRE. The result is decided by both stages together:

| Stage 1 (Windows) | Stage 2 (m1n1) | FWB | Result | Use |
|---|---|---|---|---|
| nGnRnE (`PAGE_NOCACHE`) | Normal WB (plain pass-through) | 0 | nGnRnE | SError on write |
| Normal-NC (`PAGE_WRITECOMBINE`) | Normal WB | 0 | Normal-NC | posted, but merges and speculates: not for registers |
| nGnRnE | Device-nGnRE | 0 | nGnRnE | SError: stage 2 cannot relax |
| **Normal-NC** | **Device-nGnRE** | 0 | **Device-nGnRE** | **posted, no merging, no speculation** |
| any | Device-nGnRE | 1 | Device-nGnRE | also works, but every stage-2 entry of the guest must be re-encoded |

Without FWB, Device wins over Normal and the stricter Device type wins. With FWB, stage 2 can force
the Device type. Sources read: Linux `arch/arm64/include/asm/memory.h` (`MT_S2_DEVICE_nGnRE`,
`MT_S2_FWB_DEVICE_nGnRE` and the Arm ARM rules it names), QEMU `target/arm/ptw.c`
(`combined_attrs_nofwb`, `combined_attrs_fwb`). The Arm ARM text itself was not available offline.
J313 has FWB (EXP2528); it is not needed for this.

Ordering is kept: ARM64 `WRITE_REGISTER_*` issues a DSB before the store, so ring data in RAM is
visible before the doorbell. Both drivers touch their BARs only through these macros.

**With no EL2 at all** the driver would be left with plain Normal-NC. That is not a safe register type.

### Public projects

| Project | EL2 layer? | M1 with BCM4378? |
|---|---|---|
| AsiWin (MIT) | yes, m1n1 | listed, marked experimental and not booted; live on M2 and M4. Its driver maps the BARs write-combining and relies on stage-2 nGnRE, the same rule as above |
| Glass / Aura (MIT) | yes, Aura | no J313 BCM4378 binding when compared on 2026-12-16; maps `PAGE_NOCACHE` |
| win11-m1pro (no clear licence) | yes, Aura | no: M1 Pro, BCM4387 |
| HackWinDos and its forks (MIT) | yes, m1n1 | no driver of their own for it; m1n1 owns the BCM4387 and Windows sees a bridge device |
| NT-for-ASi Project Mu (BSD) | firmware only | no Wi-Fi files |

No code was copied. The behaviour of others was used as a hint; the rule was checked in QEMU and Linux.

## B3. Verdict

| | Trap (today) | Direct window |
|---|---|---|
| Firmware download | baseline | faster. EXP2529 with only the reads direct: verify 762 to 465 ms |
| Traffic | an EL2 exit per doorbell and per interrupt acknowledge; earlier estimate 1.5-3 % of one core at 200 Mbit/s | none |
| Stability | a failed read is completed in EL2 | a failed read reaches Windows as an error. 89 boots had none |
| Self-boot | works | works, no difference |

**Better, worth doing, not urgent.** The gain is small CPU time and less EL2 code in the data path. It
does not make Wi-Fi usable without the cable; the MAC address does (CABLE_FREE.md).

### Steps

1. **Driver only, in-boot swap, no restart of the machine.** AppleBcmWlan 0.1.73.0 (branch
   wifi/bar-direct-0173, 854c4c40e) maps both BARs write-combining and measures the type with
   `AT S1E1R`. The trap still performs every access, so a wrong type cannot crash.
   - Expected: `Bar0Stage1Attr` 68 (0x44), `TcmStage1Attr` 68, `BarMapPostedOk` 1, Wi-Fi as before.
   - If a value is 0, Windows did not give write-combining. Then this route is rejected; option D of
     BAR_POSTED_MAPPING.md (reads direct, writes trapped) is what remains.
   - Back: service `Parameters\BarMapWc` = 0 and a device restart. No uninstall.
2. **Bluetooth driver, the same two lines.** The 16 MiB window holds the BARs of both functions.
   AppleBcmBt 0.0.20.0 maps `PAGE_NOCACHE`: on a direct window its first write raises an SError.
   Not written yet, and pointless if step 1 fails.
3. **One boot with `WOM1_WIFI_PCIE_BAR_DIRECT=1` in place of `WOM1_WIFI_PCIE_BAR_TRAP=1`** (m1n1 branch
   wifi/bar-direct, 64faec13, launcher Python only, same m1n1 image).
   - Expected: no SError, Wi-Fi and Bluetooth up, no trapped accesses, shorter `DlWriteMs` / `DlVerifyMs`.
   - Stop: any SError or bugcheck, or a BAR receipt other than step 1's.
   - Back: the next boot with the trap token. Nothing persistent changes.
4. After a soak, the trap code stays in m1n1 as the recovery switch.
