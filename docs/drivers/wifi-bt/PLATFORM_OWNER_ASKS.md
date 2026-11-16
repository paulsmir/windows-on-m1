# Wi-Fi asks for the m1n1 and Mu owners (2026-11-17)

**Purpose.** Three platform items the Wi-Fi driver needs from the layers that own them. Each item states the contract, the current state, the smallest checkpoint and the recovery.

**Sources:**
- `MAC_ADDRESS_PATH.md` (per-machine data design);
- `BAR_POSTED_MAPPING.md` (option D, EXP2528/2529);
- `tools/wifi_bt/generate_pci1_acpi.py` (the `PCI1` SSDT);
- the Mu `MacBookAirMid2020Pkg` DSDT;
- Learn: "Platform-level device reset" (NetAdapterCx) and "Working with the GUID_DEVICE_RESET_INTERFACE_STANDARD interface".

## 1. Per-machine Wi-Fi data from Mu, not from probe-time reads

**Contract** (designed in `MAC_ADDRESS_PATH.md`):
- Mu reads the ADT that m1n1 hands over (`AppleDTLib`) and publishes these on a new `PCI1.RP00.WLAN` node (`_ADR` 0, bus 1 device 0 function 0):
  - `_DSD` MAC (`/chosen mac-address-wifi0`);
  - antenna SKU (`/arm-io/wlan wifi-antenna-sku-info[8..15]`);
  - module instance;
  - `_DSM` function 1 = the `wifi-calibration-msf` Buffer;
  - `_DMA` (or `_DSD`) = the DMA window m1n1 installs (G3c).
- A missing source means the property is absent, never zero.
- Bluetooth gets the same on `PCI1.RP00.BLTH` (function 1).

**State.**
- The driver still takes the MAC from a host-staged registry value (`wlan_mac_stage.py`) and the calibration from probe-time reads.
- The `PCI1` SSDT has `RP00` but **no child node** for the wireless functions.

**Owner:** Mu (`AcpiPlatformDxe` / the `PCI1` SSDT generator). m1n1 passes the ADT unchanged.

**Smallest checkpoint.**
- Boot with the new SSDT.
- The driver reads `_DSD` MAC (receipt: present, length 6; never the value).
- The firmware's `cur_etheraddr` matches it (compared in the driver, not logged).

**Recovery:** the old SSDT and the registry path stay as fallback.

## 2. Option D (read-only BAR window, write trap) as the Wi-Fi launch default

**Contract.**
- m1n1 maps the 16 MiB wireless BAR window read-only at stage 2 (`WOM1_WIFI_PCIE_BAR_RO=1`, branch `wifi/bar-ro`, bb05566f).
- Reads go direct; writes trap and are replayed by EL2 through m1n1's Device-nGnRE mapping.
- The full trap (`WOM1_WIFI_PCIE_BAR_TRAP`) stays the recovery path.

**State.**
- Hardware-confirmed in EXP2529: reads 0 trapped, writes match, no SError.
- `BAR_POSTED_MAPPING.md` asks for one more confirming boot with the miniport and scans before it becomes the default.

**Owner:** m1n1 (launch profile / build flag). The bench owns the boot.

**Smallest checkpoint.**
- One boot of the current miniport package with `WOM1_WIFI_PCIE_BAR_RO=1`: scans and an association.
- Trap counters: reads 0, writes non-zero, unexpected 0.
- No SError.

**Recovery:** the full-trap m1n1 artifact.

## 3. Platform-level reset for the wireless function (new)

**Contract (Learn).**
- NetAdapterCx recovers a device only by platform-level reset (PLDR), triggered by the OS (for example, a packet stuck in the driver) or by `NetDeviceRequestReset`.
- PLDR exists only if the device's ACPI node has:
  - `_PRR` → a `PowerResource` with `_RST`; or
  - `_PR3` (a D3cold power cycle).

  Otherwise "the device doesn't support a platform-level reset".

**State.**
- AppleBcmWlan 0.1.35.0 registers the diagnostics callback and asks for the reset behind key `ResetOnFwFault` (default 0).
- There is no ACPI node for the wireless function, so no `_PRR` and no `_PR3`. Today a request cannot reset anything; a stuck firmware ends in a PnP restart without power-cycling the chip.
- **Correction** to CHANGES row `CHG-20261117-f57f08ac-WIFI-PLDR`: the wireless function is under `PCI1.RP00` (segment 1, generated SSDT), not under `PCI0`. The conclusion is unchanged.

**What is needed:**
- A `PCI1.RP00.WLAN` node (shared with item 1).
- `_PRR` pointing to a `PowerResource` whose `_RST` makes m1n1 re-run the wireless power and link bring-up: the sequence of `wbt000b_wlan_power.py` and m1n1's APCIE port setup.

**Interface (HYP):** an HVC or a trapped MMIO doorbell from AML to m1n1. The owner chooses it; the AML only signals it.

**Ownership:**
- the power sequence and PERST#: m1n1;
- the AML: Mu;
- the trigger and diagnostics: the driver (done).

**Smallest checkpoint.**
- With `ResetOnFwFault` 1 and an induced firmware halt (a host-side test hook), Windows power-cycles the function.
- The driver comes back through PrepareHardware/D0Entry, and the firmware downloads again.
- The diagnostics record (`BWRD` layout 1) appears in the reset dump.

**Recovery:** the key at 0; the old SSDT.

## Portability

- All three are per-SoC data:
  - the ADT paths;
  - the BAR window size;
  - the APCIE port and its power sequence.
- They belong in `config/wireless-machines.json` (already the source of the `PCI1` SSDT) and in m1n1's per-SoC tables, not in driver code.
- The driver reads only `_DSD`, `_DSM` and `_DMA` contents and the NetAdapterCx reset callbacks, which are SoC-independent.
