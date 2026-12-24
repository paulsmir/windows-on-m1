# D17 from the Mu/ACPI side: the Wi-Fi MAC address from the platform (MUCPCWIFI002)

> **Current candidate (2026-12-24): MUWLANMAC01, on the standing Mu 170a91b4.** Not built, not run.
> The rest of this file describes MUCPCWIFI002, the same design on the older Mu fd94b781.
>
> - Source: `drivers/wifi-bt/mu-wireless/muwlanmac01.patch` (10 files). The same change is the local Mu
>   branch `wifi/mac-acpi-standing`, one commit on `standing/mucpcwifismcirq01`. `mucpcwifi002.patch` is
>   superseded.
> - Flag: `J313_WIFI_MAC_ACPI`, default FALSE, on top of the three flags of the standing image.
> - New against MUCPCWIFI002: the **calibration**. The DXE wraps `/arm-io/wlan wifi-calibration-msf` in its
>   own data-only SSDT (OEM id `J313WCAL`): `Scope (\_SB.PCI1.RP00.WLAN) { Method (WCAL, 0) { Return (Buffer) } }`.
>   A plain method replaces the `_DSM` of section 6: absent blob, absent method, nothing static to keep in step.
> - The calibration table refers to `WLAN`. It is installed only when the wireless SSDT is found
>   installed, after the address step, so it always comes later in the XSDT.
> - m1n1 needs no change: the guest already gets the ADT with both properties.
> - Driver: AppleBcmWlan 0.1.74.0. Order for both values: ACPI, then the staged Parameters, then none.
>   None means: no address, the firmware download is refused as today; no calibration, `calload` is skipped as
>   in brcmfmac. Receipts `MacSource` and `CalSource`: 1 ACPI, 2 staged, 0 none.
> - Mu log on a good boot: `WLAN MAC present len 6`, `SSDT patch rc=0`, `wireless SSDT replaced: Success`,
>   `WLAN cal present len N table N+76`, `WLAN cal: SSDT installed: Success`.
> - Recipe: `.local/experiments/MUWLANMAC01-prep/repro-wlanmac.sh <work> [MUAUDHP001-prep]`. With the second
>   argument it also builds the image that carries the audio device. The two changes touch different files.
> - Windows keeps a copy of the ACPI tables in the volatile registry key `HKLM\HARDWARE\ACPI`. An
>   administrator of the guest can read both values there, as in macOS and Linux. Do not export that key.

2026-11-18, m1n1/Mu integration line. Offline only: no hardware run.

**Builds on:**
- `docs/drivers/wifi-bt/MAC_ADDRESS_PATH.md` (design);
- the Wi-Fi line's `WIFI-D17-MAC-DESIGN.md`.

**Branch:** `mu/wlan-mac-dsd` (public_windows, from the Wi-Fi line's 61d7b5770). The Mu tree is `$MU_OFFLOAD/MUCPCWIFI002/work`, where `$MU_OFFLOAD` is the bench host's Mu build directory outside the repository (the MUCPC*/MUINT* trees live there). The privacy test scans the candidate tree when `MUCPCWIFI002_TREE` names it.

## 0. Result
- **Candidate:** **MUCPCWIFI002** = MUCPCWIFI001 (fd94b781) + one change: `\_SB.PCI1.RP00.WLAN` with `local-mac-address` from `/chosen mac-address-wifi0`.
  - The change sits behind a new Mu build flag `J313_WIFI_MAC_ACPI`. With the flag off, the same tree still builds fd94b781 bit for bit.
  - FD sha256: see §3.
- **Sources inspected:**
  - Mu: `AppleDTLib` (`dt_get`, `dt_node_prop`, `PcdAdtPointer`), `AispCameraAcpiDxe` (the same ReadyToBoot SSDT-patch pattern), the PCI1 SSDT and its generator (`tools/wifi_bt/generate_pci1_acpi.py`), `DeviceAcpiTables*Wifi.inf`, the dsc/fdf.
  - m1n1: the proxyclient `HV.setup_adt` / `HV.start` (guest ADT).
  - Launcher: `run_uefi.py` (Mu FD pin).
  - Bench tools: `tools/wifi_bt/wlan_mac_stage.py`, `tools/bt/bt_param_stage.py`.

## 1. Review answers (Mu/ACPI side)

### 1.1 Does AppleDTLib expose `/chosen mac-address-wifi0` where the SSDT is patched? Yes.
- **AppleDTLib** reads the ADT at `PcdAdtPointer`, a fixed PCD of 0x851000000 (`J313GuestLayout.dsc.inc`). That is the guest ADT region of the launch contract (golden region ADT 0x851000000).
- **The launcher** uploads that ADT before guest entry (`HV.start`: `iface.writemem(adt_base, adt.build())`).
- **`HV.setup_adt`** edits only the product strings and removes USB/ACIO/CPU nodes. `/chosen` is untouched, so `mac-address-wifi0` is in the guest copy, the same one `wlan_mac_stage.py read` reads through the proxy.
- **In a DXE:** `dt_get("chosen")` + `dt_node_prop(node, "mac-address-wifi0", &len)` works. `AispCameraAcpiDxe` reads `/chosen firmware-version` the same way at the same point (ReadyToBoot).
- **Where the patch runs:** a new DXE, `AppleWirelessDataDxe`, at ReadyToBoot. AcpiPlatformDxe has installed the SSDT from the table file by then, and Windows reads the tables only after ExitBootServices.
- **Not verified on hardware:** that the property survives to Mu. The first boot's Mu log line `WLAN MAC present len 6` proves it (§5).

### 1.2 Is `Device (WLAN)` under the root port acceptable? Yes, as data only.
- **Addressing:** `_ADR 0x00000000` under `RP00` = bus 1, device 0, function 0 (the Wi-Fi function). Bluetooth (fn 1) gets no companion in this change.
- **Contents of WLAN:** only `_ADR` and the property object.
  - It has none of `_PRW, _PS0-3, _PR0-3, _RST, _STA, _S0W, _S0D, _DSM, _DEP, _CRS` (the test pins the list).
  - So: no wake, no power-resource or D-state methods, no ACPI reset, no resources, no dependency.
- **ACPI.sys** becomes a filter on the Wi-Fi stack, as the Wi-Fi line says. With none of the above it adds no behaviour.
- **Reset interface:** without `_RST` (or a `_PRR` power resource) the only reset type offered stays the PCI function-level reset. So the driver's reset-interface query should still read `ResetTypesSupported` 1. That is the bench check the Wi-Fi line set, with staging still in place.
- **Two more checks for the same bench step**, because the companion changes how Windows describes the device:
  - **The device instance ID must not change.** PCI instance IDs come from the bus location, so it should not, but the Wi-Fi profile is tied to the interface (memory note: a changed interface GUID orphans the saved network).
  - **LocationPaths** gains `#ACPI(WLAN)`. That is expected and harmless.

### 1.3 What happens when the property is absent? No `_DSD` at all.
- **How the template works:**
  - The property object is named **`XDSD`**, a non-predefined name nothing evaluates. It holds six **placeholder** bytes `A5 5A C3 3C 96 69`, which are multicast (bit 0 of the first byte set), so they can never pass the unicast rule or be mistaken for an address.
  - Only after reading a **valid** address (6 bytes, unicast, non-zero: the driver's rule) does the DXE write the six bytes and rename `XDSD` to `_DSD` (one NameSeg byte), then fix the checksum and replace the table.
- **On any failure the table stays as installed: no `_DSD`.** The failures:
  - property missing or invalid;
  - SSDT not found;
  - placeholder or name not found exactly once;
  - stated length mismatch;
  - allocation failure;
  - install failure, in which case the original table is reinstalled. The wireless SSDT also defines PCI1, so it must never be left uninstalled.
- **Never written:** zeros, the placeholder as a `_DSD`, a generated address.
- The driver then falls back to the bench override or refuses the firmware download (its design).

## 2. Privacy (hard rule) and what pins it
- **Template:** placeholders only (generator variant `g3-mac`, `WLAN_MAC_PLACEHOLDER`).
- **Mu debug output:**
  - `WLAN MAC absent: no _DSD published`;
  - `WLAN MAC present len N, not a valid unicast address: no _DSD published`;
  - `WLAN MAC present len 6`;
  - `SSDT patch rc=…`;
  - `wireless SSDT replaced: …`.

  Never the bytes. The DXE zeroes its working copy before freeing it.
- **Where the address necessarily exists:** the installed SSDT in guest memory (the same exposure as macOS/Linux). An `acpidump` taken on the bench is checked only with `wlan_mac_stage.py check`, on the Mac.
- **`tests/test_mu_wlan_mac.py`:**
  - the template text and the compiled template fixture (`tests/fixtures/wlan_pci1_mac_ssdt.aml`, the MUCPCWIFI002 build output) carry exactly the placeholder slot and no `_DSD`;
  - all other tests use only fake, locally administered addresses (`02:00:5e:10:00:01`, `02:00:01:00:01:00`).
- **On a bench host** (private file `~/.config/agx-bench/wlan-mac.bin` present), the real address is searched in every form (raw, text in either case and any separator, UTF-16, the AML BytePrefix-interleaved form) across:
  - the D17 repository files;
  - the Mu candidate tree's new sources, ACPI tables, build outputs, logs and disassembly.

  It must appear nowhere, and only file names are printed. This ran here: no hits.
- **The detector itself is tested:** a fake address planted in a filled table and in a text file is found; a clean template is not.

## 3. The candidate MUCPCWIFI002

### 3.1 Recipe (reproducible)
- **Base tree:** `$MU_OFFLOAD/MUINT001/work` with its SMC0 patch reverted (`DSDT.asl.orig`, `DSDTAnsDirectKbd.asl.orig`, no `J313AppleSmc.asl.inc`). MUINT001's `repro.sh` proved this tree rebuilds fd94b781, and this line's first build of the clone did again: `build-base.log` -> fd94b781.
- **Change:** `drivers/wifi-bt/mu-wireless/mucpcwifi002.patch` (8 files, `patch -p1` in `work/mu`):

  | File | Change |
  |---|---|
  | `MacBookAirMid2020.dsc` | define `J313_WIFI_MAC_ACPI = FALSE`; with the flag, select the Mac INF + the DXE |
  | `MacBookAirMid2020.fdf` | same selection |
  | `AcpiTables/DeviceAcpiTablesAgxAbiAdmissionAnsDirectKbdWifiMac.inf` | copy of the Wifi INF: same storage-file GUID (AcpiPlatformDxe reads exactly one), `J313WifiPci1MacSsdt.asl` instead of `J313WifiPci1Ssdt.asl` |
  | `AcpiTables/J313WifiPci1MacSsdt.asl` | generated (`generate_pci1_acpi.py --variant g3-mac`); `J313WifiPci1Ssdt.asl` unchanged |
  | `Drivers/AppleWirelessDataDxe/{.inf,.c}` | the DXE |
  | `Drivers/AppleWirelessDataDxe/WlanAcpiMac/wlan_acpi_mac.{c,h}` | byte copy of `drivers/wifi-bt/mu-wireless/` (shared, host-tested) |
- **Build:** the MUCPCWIFI001 command plus one flag:
  ```bash
  docker run --rm --pull never --network none -v $W:/work -e 'KBD_FLAG=BLD_*_J313_KBD_BACKLIGHT=TRUE BLD_*_J313_WIFI_PCIE=TRUE BLD_*_J313_WIFI_MAC_ACPI=TRUE' windows-on-m1-build:local sh /work/build-in-container.sh build gpu-direct
  ```
  Image 67ba6e1fea2d, as for every MUCPC/MUCPCWIFI build.
- **`MUCPCWIFI002/repro.sh <patch>`** does all of the above from scratch in a fresh clone. It builds both with and without the flag.

### 3.2 Hashes
- **MUCPCWIFI002 FD:** `8220d43a089facff76752c9903d9e1c7f552fe0e5a715912fbbe4c625a84c4e4` (`$MU_OFFLOAD/MUCPCWIFI002/mac-acpi/J313_EFI-mucpcwifi002.fd`, SHA256SUMS beside it).
- **Same tree, flag off:** `fd94b781b9f674e4bb06c71b25560bb0d75a1f3f9aaa37a06bdf6c5807cd9fa8`, i.e. MUCPCWIFI001 exactly.
- **`repro.sh` from a fresh clone + the committed patch:** `FLAG_OFF fd94b781…`, `FLAG_ON 8220d43a…`.
- **Patch:** `drivers/wifi-bt/mu-wireless/mucpcwifi002.patch`.
- **AppleWirelessDataDxe.efi:** `d97349fcc95018c1fcf8240360011262a9a7870034efcdd3242a7498cf6ed5cd`.
- **Wireless SSDT:** template `887e7b58fcdd17f6656690d74116a9ff3a6fffafdceb574f8f088ce375956f28`.

### 3.3 ACPI diff against fd94b781, table by table (build outputs of the selected table INF)
| Table | fd94b781 | MUCPCWIFI002 | |
|---|---|---|---|
| DBG2 | `4265c90e…` | `4265c90e…` | identical |
| DSDT (`DSDTAnsDirectKbd.aml`) | `b554d708…` | `b554d708…` | identical |
| SSDT AGX admission | `3c6e8a9c…` | `3c6e8a9c…` | identical |
| MCFG (`MCFGWifi`) | `c30567ec…` | `c30567ec…` | identical |
| **SSDT wireless "J313WPC1"** | `44a069da…` (364 bytes) | `887e7b58…` (447 bytes) | **+ `Device (WLAN)` under `RP00`** |

- The tables AcpiPlatformDxe builds at runtime (FADT, MADT, GTDT, …) come from unchanged code.
- **The firmware volume** adds one module: `AppleWirelessDataDxe` (FILE_GUID 2b7c1f5e-4d1a-4f0e-9a83-6e5d3c1b7a17, efi `d97349fc…`).
- **Disassembly diff of the wireless SSDT** (`iasl -d`), the whole of it:
  ```
  Device (WLAN) {
      Name (_ADR, Zero)
      Name (XDSD, Package (0x02) {
          ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
          Package (0x01) { Package (0x02) { "local-mac-address", Package (0x06) { 0xA5, 0x5A, 0xC3, 0x3C, 0x96, 0x69 } } } })
  }
  ```
  This is the template as installed. At boot, with a valid address, it becomes `Name (_DSD, …)` holding the machine's bytes.

### 3.4 Table order (cross-review M4)
- The replaced wireless SSDT is installed again at ReadyToBoot, so it moves to the end of the XSDT.
- **That matters only if another table refers into `\_SB.PCI1`, and none does:**
  - DSDT `b554d708`, AGX SSDT `3c6e8a9c`, DBG2 and MCFG, disassembled: no `PCI1`, no `External`;
  - no other ASL, ASL include, `.aslc` or C source of this Mu tree names `PCI1`, apart from the two wireless SSDT sources and a comment in the DXE. That includes AcpiPlatformDxe, which builds the runtime tables.
- MCFG reaches segment 1 by address, not by namespace.

### 3.5 Accepted residual (cross-review M1)
If the uninstall succeeds and both the patched install and the reinstall of the original fail, `PCI1` is absent for that boot. Wi-Fi and Bluetooth are then missing; nothing crashes. The order (uninstall, install, reinstall on failure) stays as it is.

### 3.6 Atomic pair, launch contract, m1n1
- **The pair stays atomic with m1n1 fab4356f:** MUCPCWIFI002 replaces fd94b781 in the standing pair, and recovery is fab4356f + fd94b781.
- **Nothing changes on the m1n1 side.** The ADT is passed through as before; no proxy op, no stage-2 map, no IRQ route.
- **Nothing changes in the launch contract.** It records regions, stage-2 operations, routes and CPU state, not ACPI tables. The ADT region and digest are the same.
- **The launcher's Mu pin changes:** `--ans-production-fd-sha256` must be the new FD hash, and STANDING.json's Mu entry follows.

## 4. Tests (repository, branch `mu/wlan-mac-dsd`)
`tests/test_mu_wlan_mac.py`, 11 tests, all pass:
- **Template:** `g3` unchanged and WLAN-free; `g3-mac` differs only by the WLAN node; WLAN is data only (forbidden-name list); the placeholder is multicast; the fixture is the compiled template (length, OEM id `J313WPC1`, checksum, one slot, one `XDSD`, no `_DSD`).
- **Patch** (shared C built with the host compiler):
  - valid fake addresses: slot filled, `XDSD` renamed to `_DSD`, checksum 0, nothing else changed; bytes 0x00/0x01 stay BytePrefix-encoded;
  - invalid addresses (zero, multicast, broadcast, 5 or 7 bytes, none): refused, table unchanged;
  - malformed tables (length mismatch, missing or duplicated slot, missing name): refused, unchanged;
  - `iasl -d` of a patched table shows `_DSD` with `local-mac-address`.
- **Privacy:** placeholder-only template and fixture; the detector finds a planted fake address; the real address (bench host) is in none of the D17 files.
- **Regression:** the existing `tests/test_wifi_bt_pci1_acpi.py` passes (5 tests, 1 skipped as before).

## 5. Bench gate for the new Mu (architect, 2026-11-18) and the D17 checkpoint
- **Order of checks:**
  1. Mu log `WLAN MAC present len 6`.
  2. The Wi-Fi device instance ID is unchanged and the profile count is 1.
  3. The driver's `ResetIfaceFound` 1 / `ResetTypesSupported` 1.
  4. The regressions: Wi-Fi, Bluetooth, keyboard/trackpad, GPU start + CS.
- **Only on PASS:** the launcher's Mu pin and STANDING.json change to the new FD hash.
- **Recovery:** fab4356f + fd94b781.

- **Shared gates** (Mu is shared by all lines): Wi-Fi gate, Bluetooth gate, keyboard/trackpad present, GPU start + CS gate.
- **D17 step 1 checkpoint**, with the address still staged:
  - Mu log `WLAN MAC present len 6`, `SSDT patch rc=0`, `wireless SSDT replaced: Success`;
  - guest `acpidump` shows `PCI1.RP00.WLAN._DSD` with a 6-element `local-mac-address`, and `wlan_mac_stage.py check` on the dump (on the Mac) confirms it equals the bench value, without printing it;
  - the Wi-Fi device starts as before;
  - `ResetTypesSupported` 1;
  - the device instance ID is unchanged;
  - L1-a passes.
- **Stop:** any shared gate failing; a missing `WLAN` node; a `_DSD` whose value disagrees; an instance ID change.
- **Recovery:** fab4356f + fd94b781, byte-identical, with the old pin.

## 6. Bluetooth: address and calibration (design only, no code)

**What the bench stages by hand today** (`tools/bt/bt_param_stage.py` -> `Services\AppleBcmBt\Parameters`):

| Value | ADT source | Size |
|---|---|---|
| `BdAddr` | `/chosen mac-address-bluetooth0` (must equal `/arm-io/bluetooth local-mac-address` when present), display order; the HCI byte reversal stays in the driver | 6 B |
| `CalBlob` | `/arm-io/bluetooth bluetooth-taurus-calibration` | 4 688 B here |
| `CalBfBlob` | `/arm-io/bluetooth bluetooth-taurus-calibration-bf` | 4 688 B here |
| `Board` | `/arm-io/wlan module-instance` | short string |
| (Wi-Fi) `CalBlob` | `/arm-io/wlan wifi-calibration-msf` | 2 112 B here |

**What would go into ACPI**, on `\_SB.PCI1.RP00.BLTH` (`_ADR 0x00000001`, bus 1 dev 0 fn 1), data only, with the same forbidden-name rule as WLAN:
- **Address:** the WLAN mechanism unchanged.
  - Property name **`local-mac-address`**, value as stored in the ADT (display order), the same as `bt_param_stage` stages today. The HCI byte reversal stays in the driver (as in m1n1/Linux, where `local-bd-address` is the reversed DT form).
  - A placeholder slot, renamed to `_DSD` only for a valid unicast address.
- **Board:** a `_DSD` string property `apple,module-instance` (8-byte string slot, renamed with the same rule). It is not secret, but it is per machine, so it comes from the ADT.
- **Calibration does not fit a fixed slot:** two 4.7 kB blobs whose sizes vary per unit and SoC. Design:
  - The static SSDT carries `Method (_DSM, 4)` on BLTH with a dedicated UUID.
    - Function 0 returns the supported mask.
    - Functions 1/2 return `\_SB.PCI1.RP00.BLTH.BCAL` / `BCBF` if `CondRefOf` finds them, else an empty `Buffer (0)`.
    - The method is static and contains no data.
  - The DXE builds at ReadyToBoot a **second, data-only SSDT** (OEM id `J313WCAL`):
    - `Scope (\_SB.PCI1.RP00.BLTH) { Name (BCAL, Buffer (n) {…}) Name (BCBF, Buffer (m) {…}) }`;
    - built as AML bytes in memory (header, ScopeOp, two NameOp/BufferOp with PkgLength) by shared, host-tested code (`drivers/wifi-bt/mu-wireless/`);
    - installed with `EFI_ACPI_TABLE_PROTOCOL` only when both properties are present and within the driver's size bound (`CAL_MAX`).
  - **Absent:** the table is not installed, `_DSM` returns an empty buffer, and the driver treats that as "no platform calibration" (its current refusal rule).
  - Wi-Fi's `wifi-calibration-msf` uses the same pattern later (`WLAN._DSM`, `BWCL` in the same data table).
- **Why a second table instead of growing the template:** blob sizes are per unit; a template sized for the worst case would need a length field and padding the driver must trust. A generated table carries exact sizes, and the static methods stay constant.
- **Driver side** (the BT line, later): `IOCTL_ACPI_EVAL_METHOD_EX` for `_DSD` (address, board) and `_DSM` (calibration) in PrepareHardware. The source order is the same as Wi-Fi: ACPI, then the bench Parameters override, else refuse.
- **Must never leave the machine** (same rule as the Wi-Fi address):
  - the BT address in any form;
  - **both calibration blobs, or any slice of them** (per-unit factory data; `wlan_mac_stage.cal_slices` already defines the 32-byte-window check);
  - the Wi-Fi calibration.

  Debug output prints presence and lengths only. Tests use synthetic blobs. The privacy test extends to `bt-bdaddr.bin`, `bt-cal*.bin` and `wlan-cal.bin` on a bench host.
- **Steps:**
  1. BT address (`BLTH` + `_DSD`) as its own Mu revision, with BD staging still present and the same checks (instance ID, reset types, B-gates);
  2. calibration table + `_DSM`;
  3. driver reads; staging removed after two boots.

  Each is one Mu revision with one addition.

## 7. PORTABILITY
- **ADT names** are per property, not per SoC (Asahi m1n1 kboot table): `/chosen mac-address-wifi0`, `mac-address-bluetooth0`, `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}`, `/arm-io/wlan wifi-calibration-msf`, `module-instance`. They are the same on M1/M2/M3 machines. Machines whose node names differ need only the lookup table in the DXE (a node is looked up by name, as `dt_get` already does).
- **ACPI location** (`PCI1` segment, `RP00`, function numbers) is generated per machine from `config/wireless-machines.json`.
  - On machines with a different root-port layout, `_ADR` and the parent path change there.
  - The DXE finds the table by OEM table id and the slot by its placeholder, not by offsets, so it needs no per-board constants.
- **`PcdAdtPointer`** is a per-board guest-layout PCD (`J313GuestLayout.dsc.inc`).
- **Chips:** BCM4387 (M2) and BCM4388 (M3) take the MAC through NVRAM `macaddr=` too; the ACPI interface is chip-independent. Calibration blob formats are per chip generation, but the transport (`_DSM` buffer) is not.

## NOT VERIFIED
- No hardware run.
- That `mac-address-wifi0` reaches Mu (the Mu log line on the first boot proves it).
- That `ResetTypesSupported` stays 1 and the instance ID is unchanged with the companion (bench step 1).
- That AispCameraAcpiDxe's identical ReadyToBoot replace pattern has run on hardware (not checked here).
