# Per-machine Wi-Fi/BT data: firmware → Windows (design note, not implemented)

Status: design only.  Bench stopgap until this exists: `tools/wifi_bt/wlan_mac_stage.py`
(host reads the ADT through the proxy, stages `Services\AppleBcmProbe\Parameters\MacAddress`).

## Why

EXP2513 (proxy, no OS): firmware 18.90.5.0.7.8.177 boots only when the NVRAM image ends
with `macaddr=` (V6: shared area at 282 ms).  Without it (V1/V2/V3/V4) it stops at
~83 ms with "RO overwritten".  The MAC is therefore a **boot input of the dongle**, not
a convenience.  A production driver cannot depend on a host script.  It needs:

- the MAC;
- the antenna SKU, which selects the firmware/NVRAM/CLM/txcap variant;
- the `wifi-calibration-msf` blob (`calload`);
- the BT address and the BT Taurus calibration (later).

## Sources inspected

| Source | Contract |
|---|---|
| m1n1 `src/kboot.c` `dt_set_mac_addresses` | `/chosen mac-address-wifi0` → DT alias `wifi0` `local-mac-address` (6 bytes, as stored); `mac-address-bluetooth0` → `local-bd-address`, **byte-reversed** |
| m1n1 `src/kboot.c` (wlan) | `/arm-io/wlan wifi-antenna-sku-info` bytes 8..15 = antenna SKU; `wifi-calibration-msf` copied as `brcm,cal-blob` |
| Asahi brcmfmac `of.c` / `firmware.c` | `local-mac-address` from the DT → `brcmf_fw_add_macaddr` appends `macaddr=%pM` to the NVRAM, after stripping any file `macaddr` |
| Local ADT dump (`.local/wbt000/adt.bin`) | `/chosen mac-address-wifi0` and `/arm-io/wlan local-mac-address` are both 6 bytes and equal on this J313 |
| Mu `AppleSiliconPkg/Library/AppleDTLib` | `dt_get_prop(device, prop, &size)` over the ADT that m1n1 hands to Mu; already used by SmbiosInfoDxe |
| Mu wireless ACPI (`tools/wifi_bt/generate_pci1_acpi.py`) | PCI1 (segment 1) with RP00 (`_ADR` root port); no child node for the wireless function yet |
| ACPI 6.x `_DSD` + Device Properties UUID `daffd814-6eba-4d8c-8a91-bc9bbf4aa301` | named properties; integers / strings / packages |
| Windows | ACPI.sys is a filter on PCI devices that have an ACPI namespace companion.  A KMDF driver can evaluate a method of its companion via `IOCTL_ACPI_EVAL_METHOD(_EX)` on its own stack: `_DSD`, or `_DSM` for buffers |

## Ownership

| Data | Owner of the truth | Publisher | Consumer |
|---|---|---|---|
| Wi-Fi MAC | iBoot ADT (`/chosen mac-address-wifi0`) | Mu: `_DSD` of `PCI1.RP00.WLAN` (bus 1 dev 0 fn 0) | Wi-Fi driver: NVRAM `macaddr=`, later `cur_etheraddr` |
| Antenna SKU | ADT `/arm-io/wlan wifi-antenna-sku-info[8..15]` | Mu: `_DSD` string `apple,antenna-sku` | firmware file selection |
| Module instance | ADT `/arm-io/wlan module-instance` | Mu: `_DSD` string `apple,module-instance` | file selection (`shikoku`) |
| Calibration | ADT `wifi-calibration-msf` | Mu: `_DSM` function returning a Buffer (too large for a `_DSD` integer package) | `calload` iovar after boot |
| BT address | ADT `/chosen mac-address-bluetooth0` (byte-reversed for HCI) | Mu: `_DSD` on `PCI1.RP00.BLTH` (fn 1) | BT driver `HCI_VS_Write_BD_ADDR` |
| BT calibration | ADT `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}` | Mu: `_DSM` Buffer | BT driver |
| Module / vendor / version (`M-`/`V-`/`m-` of the NVRAM name) | **chip OTP** (GCI record 0x15), not the ADT | none: the driver reads OTP itself (`bcm_otp_parse`, brcmfmac `brcmf_pcie_read_otp`) | firmware/NVRAM file selection |
| DMA window (the IOVA range the HV maps for the device) | m1n1 G3c window (`WOM1_WIFI_PCIE_DMA_WINDOW`) = the guest low-memory alias | Mu: `_DMA` on PCI1 (ACPI DMA range of the bridge) or a `_DSD` property; must equal what m1n1 installs | the driver's DMA bound (probe rev 16 refuses outside it) |
| Firmware set (trx, NVRAM, clmb, txcb) | Apple's files, licence-bound, never redistributed | **not** firmware: installed from the user's own macOS partition by a setup step (as asahi-installer does) into the driver's directory | the driver loads them by the selected names |

**Not owned by m1n1.**
- m1n1 passes the ADT through unchanged and has no Windows-facing interface for it.
- An m1n1 proxy op or a guest-memory window for this data would conceal a missing
  firmware contract.

## Bench values and their production source

Tonight the bench stages these as `Services\AppleBcmProbe\Parameters` values
(`tools/wifi_bt/wlan_mac_stage.py`).  Each one has a production owner:

| Parameters value | Production source |
|---|---|
| MacAddress | `_DSD local-mac-address` |
| CalBlob | `_DSM` Buffer (wifi-calibration-msf) |
| ClmFile / TxcapFile / FirmwareFile / NvramFile | names derived by the driver from module-instance + antenna SKU (`_DSD`) and OTP M/V/m; files from the install step |
| DmaWindowBase / DmaWindowLength | `_DMA` (or `_DSD`) published by Mu from the same layout m1n1 uses |

## Interface

```
Scope (\_SB.PCI1.RP00) {
  Device (WLAN) {
    Name (_ADR, 0x00000000)             // bus 1, device 0, function 0
    Name (_DSD, Package () {
      ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
      Package () {
        Package () { "local-mac-address", Package () { b0, b1, b2, b3, b4, b5 } },
        Package () { "apple,antenna-sku", "X3" },
        Package () { "apple,module-instance", "shikoku" },
      }
    })
    Method (_DSM, 4) { /* UUID TBD: fn 0 = supported mask, fn 1 = wifi-calibration-msf Buffer */ }
  }
  Device (BLTH) { Name (_ADR, 0x00000001) /* same scheme */ }
}
```

**Property name.** `local-mac-address` is the DT/fwnode name.  Linux on ACPI reads the
same property (`fwnode_get_mac_address`), so one name serves every OS.

**Who fills the values.** The values are written by Mu at boot (AcpiPlatformDxe or a
small `AppleWirelessDataDxe`):
- read the ADT with AppleDTLib;
- patch a template SSDT (placeholder bytes, AML `Package` of 6 `BytePrefix` integers)
  and install it with `EFI_ACPI_TABLE_PROTOCOL`.

**If a source is missing**, Mu omits that property entirely; it never writes a zero or
placeholder MAC.

**Driver side (production `AppleBcm` KMDF):**
- in `PrepareHardware`, evaluate `_DSD` on its companion;
- find the UUID and parse `local-mac-address`;
- apply the same validity rule as the probe (6 bytes, unicast, non-zero);
- without a valid MAC, refuse the firmware download with a distinct status (as probe
  rev 14 does with `DlNoMac`);
- the registry `MacAddress` value is a **bench override only**, honoured only when
  `_DSD` has no address, and recorded as `MacSource=2`;
- receipts record `MacSource` (1 = ACPI, 2 = bench override) and `MacPresent`, never the
  bytes.

**Privacy.**
- The ACPI table is in guest memory and readable by the guest's administrators, the
  same exposure as macOS/Linux.
- Mu debug output prints only `WLAN MAC present len 6`.

## Smallest falsifiable checkpoints

1. **Mu build with the SSDT patch.** Checkpoint: the Windows `acpidump` contains
   `PCI1.RP00.WLAN` with a 6-element `local-mac-address` package.
   - Verify only that its length is 6 and that it equals the bench file via
     `wlan_mac_stage.py check`, run on a dump kept on the Mac.
   - Recovery: the default Mu build (byte-identical bench image) does not include the
     SSDT.
2. **Driver reads `_DSD`.** Checkpoint: receipt `MacSource=1` with no registry
   `MacAddress` staged, and firmware up (SharedRamAddr valid).
3. **Remove the bench override path** from the staging scripts once checkpoint 2 has
   passed on two boots.

## PORTABILITY

- The ADT property names are the same on M1, M2 and M3 machines:
  - `/chosen mac-address-wifi0`, `mac-address-bluetooth0`;
  - `/arm-io/wlan wifi-antenna-sku-info`, `wifi-calibration-msf`, `module-instance`.
  They come from the Asahi m1n1 kboot table, which is per-property and not per-SoC.
  The ADT path of the wlan node is looked up by name, not hard-coded per board.
- The ACPI location is the only board-specific part.  It is generated from
  `config/wireless-machines.json`: segment, root-port `_ADR`, and function numbers per
  machine.
- Chips:
  - BCM4387 (M2) uses the same msgbuf path and the same NVRAM `macaddr=` rule.
  - BCM4388 (M3) and later also take the MAC from NVRAM in brcmfmac.
  - Signed-firmware chips additionally need the rTLV signature/memmap.  That is a
    download detail, not part of this channel.
- Byte order is defined at the source.  The BT reversal stays in the driver (HCI is
  little-endian), as in m1n1, so Mu publishes the ADT bytes as stored.
- **Module, vendor and version** come from each chip's OTP, so they port automatically.
  - The OTP record layout (GCI core, record 0x15) is per chip generation.
  - It lives in the common chip table (`bcm_chips.c`), next to the TCM rambase and the
    OTP base/size.
- **DMA window:**
  - The HV's window equals the guest's low-memory alias from
    `config/j313-guest-layout.json`.
  - On another board it is generated from that board's layout file.
  - Mu publishes it from the same source, so the driver never hard-codes it.
- **Firmware files:**
  - The install step selects them by board (module-instance), antenna SKU and the OTP
    M/V/m.
  - This is Apple's own name scheme (`P-<board>[-<ant>]_M-<module>_V-<vendor>__m-<ver>`),
    the same on every Apple Wi-Fi chip with a macOS firmware set.
