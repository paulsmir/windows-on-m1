# W1: WiFiCx skeleton on the shared bus/firmware layer (design note)

Status: design.  The code follows this note in two reviewable parts, W1a and W1b.

Decisions this rests on (architect, 2026-11-16):
- the country gate;
- the probe stays the regression tool;
- the common layer is shared between probe and miniport, never forked;
- the external-SAE capability is checked in W1.

## 1. Sources inspected

**Microsoft documentation** (learn.microsoft.com):
- `netcx/writing-a-wificx-client-driver`
- `netcx/wifi-wdf-class-extension-wificx`
- `netcx/wificx-message-structure`
- `netcx/oid-wdi-set-adapter-configuration`
- `netcx/oid-wdi-task-set-radio-state`
- `netcx/wificx-wpa3-sae-authentication`
- `netcx/wdi-tlv-country-region-list`
- `netcx/device-and-adapter-initialization`
- `ddi/wificx/` (WifiDeviceSet*Capabilities, WIFI_*_CAPABILITIES, WIFI_DEVICE_CONFIG)

**WDK 10.0.26100 headers and libraries on the builder.**  They are the authoritative ABI
and were read locally; nothing was copied into the repository.
- `km/wificx/1.2/wificx.h`: device config; capability structures; send-command,
  create-adapter, receive-indication and request APIs.
- `km/dot11wificxintf.h`: `WDI_MESSAGE_HEADER {PortId, Reserved, Status, TransactionId,
  IhvSpecificId}`; message numbers `WDI_TASK_*` / `WDI_SET_*` / `WDI_GET_*` /
  `WDI_INDICATION_*`; `WDI_VERSION_*`.
- `km/dot11wificxtypes.hpp`: TLV IDs.
- `km/wlan/2.0/TlvGeneratorParser.hpp` + `TlvGenerated_.hpp` with
  `lib/km/arm64/wlan/2.0/WificxTLVGenParse.lib`.  This is **Microsoft's own WDI TLV
  parser/generator** (C++): `ParseWdiTaskSetRadioStateToIhv`,
  `GenerateWdiIndicationSetRadioStateCompleteFromIhv`, and so on.
- `km/netcx/kmdf/adapter/2.5/netadapter*.h` + `netadaptercxstub.lib`;
  `km/wificx/1.2/wificxstub.lib`.

**Our hardware-proven layer:**
- `drivers/wireless/common`: chip, download, msgbuf, iovar, escan.
- The probe's KMDF bus code in `drivers/wireless/windows/probe/AppleBcmProbe.c`: R3–R6,
  EXP2514–2519.

**Behaviour references:** Asahi brcmfmac `cfg80211.c`, `common.c`, `pcie.c`, `msgbuf.c`
(local copy).

### What the missing WDK sample blocks

The fetch of `Windows-driver-samples/network/wlan/wificx` is pending the user's answer.
The headers and libraries cover the ABI and the TLV encoding.  The sample is needed only
to confirm:
1. **The INF.** The docs show `*IfType 71`, `*MediaType 16`, `*PhysicalMediaType 9`,
   `Characteristics 0x84`, `BusType 5`, `KmdfService`; the page on NetAdapter INF
   directives returns 404.  The question is whether a NetAdapterCx/WiFiCx client needs
   any extra `Include`/`Needs`.  The class extension binds through the stub libraries at
   load, so plain KMDF directives are expected.  The W1b checkpoint shows it either way: a
   wrong INF gives Code 31/39 at install, not a crash.
2. **The minimum capability field set** that WiFiCx accepts without failing
   `WifiAdapterInitialize`.  The docs mark no fields mandatory.
3. **Which messages WiFiCx sends after `NetAdapterStart`** and in what order.  W1b
   records every message ID it receives as receipts, so the run answers it.

Without the sample, W1b is built from the headers and these three items are verified on
hardware.  If the user approves the fetch, the sample replaces the guesses before the run.

## 2. Observed hardware/software contract

**Bus and firmware** (proven: EXP2514–2519, probe revs 14–17):
- download with the platform MAC;
- shared area v7 with DMA indices (4-byte slots);
- legacy mailboxes at 0x140/0x144 (DAR clear); MAILBOXINT/MASK at 0xC30/0xC34;
- one shared INTx (GSIV 695);
- DMA inside the G3c window [0x100000, 0x40000000), explicitly bounded (MsgbufStatus
  7/8).

**Firmware services:**
- ioctl (GET/SET var and dcmd);
- blob upload (CLM, txcap, calibration);
- revinfo: chip 0x4378 rev 3, core 84, board 0x8C2 / 0x1600, phy 11 / 48;
- escan v1 (scan_ver unsupported → 1);
- events through `event_msgs_ext` (27-byte WCC mask).
- **Country:** with the built-in CLM it is "#n"; after the Apple CLM upload it is US.
  The host has set nothing (gate).

**Windows WiFiCx:**
- `EvtWifiDeviceSendCommand(Device, WIFIREQUEST)` at ≤ DISPATCH.
  `WifiRequestGetMessageId` returns the WDI message number (UINT16).
  `WifiRequestGetInOutBuffer` returns `WDI_MESSAGE_HEADER` + TLVs, input and output in
  one buffer.
  `WifiRequestComplete(Request, NTSTATUS, BytesWritten)` is the M3.
- Tasks complete later with `WifiDeviceReceiveIndication(Device, MessageId, WDFMEMORY)`:
  an M4 with the same TransactionId, or 0 for unsolicited indications.
- **Country (decision gate):** the WDK headers have **no set/task/get that carries a
  country**.  The full `OID_WDI_*` list in `dot11wificxintf.h` was checked.
  `WDI_TLV_COUNTRY_REGION_LIST` (0x12) is defined but used by no message.  The only
  regulatory-adjacent input is the optional `WDI_TLV_BAND_ID_LIST` in
  `SET_ADAPTER_CONFIGURATION` ("bands that are not allowed").
  **So Windows hands no country to a Wi-Fi driver; regulatory is the IHV's.**  The
  options are in §5.

## 3. Ownership

| Concern | Owner | Where |
|---|---|---|
| chip reset, download, shared area, msgbuf host side, ioctl/iovar, blob upload, events, escan | **shared KMDF bus layer** (new `drivers/wireless/windows/bcmbus/`, C) on top of `drivers/wireless/common` (C, host-tested) | both drivers link the same sources; no copy |
| receipts / diagnostics | each driver, through a report callback the bus layer calls (`BcmBusReport(name, value)`); the MAC/calibration redaction stays in the sink | probe: registry receipts as today; miniport: registry receipts in W1, ETW later |
| WDI message dispatch, TLV parse/generate, capabilities, adapter and queues | miniport (`drivers/wireless/windows/miniport/`, C++ for the WDK TLV library) | new |
| interrupts | bus layer ISR/DPC (as the probe's); the miniport registers the WDF interrupt and forwards it | |
| DMA | bus layer: one WDF common buffer (rings, index block, control buffers) + the explicit window bound; W4 adds RX/TX buffer pools | |
| power | miniport: D0 entry = bus bring-up + firmware boot; D0 exit = D3 inform + reset; **no S0 idle in W1** | |
| recovery | release path resets the chip before freeing DMA (as the probe); package removal = rollback | |
| country | miniport, from the policy chosen in §5; refuses active scan/connect until set (gate) | W3 |
| platform data (MAC, calibration) | bench Parameters values now; Mu ACPI later (approved direction) | |

**W1a, the refactor:**
- Move the probe's bus code into `bcmbus/`: BAR/TCM accessors; reset and download
  (`ProbeDownload` minus receipts); DMA allocation; msgbuf up; ISR/DPC core; ioctl and
  buffer re-post; blob; preinit; escan.
- The probe becomes a thin client: receipts and StageMask stay in the probe.
- Single variable: none.
- **Regression proof:** probe rev 18 with StageMask 0x1DFF in one boot must reproduce
  EXP2519's receipts, field for field, modulo addresses and timings.

**W1b, the miniport** on `bcmbus/`.

## 4. Differences: Asahi, m1n1, Mu, Windows

| Topic | Asahi/brcmfmac | m1n1 / Mu (ours) | Windows WiFiCx |
|---|---|---|---|
| bus bring-up | `brcmf_pcie_setup` | m1n1 trains the link; posted writes via the BAR trap | the driver does it in PrepareHardware/D0 |
| MSI vs INTx | MSI if available | INTx only (GSIV 695, shared with BT fn1) | WDF interrupt, level, shared |
| DMA | coherent DMA API | G3c identity window, DART; explicit bound | WDF DMA enabler/common buffer; the bound comes from Parameters (later `_DMA`) |
| MAC | DT `local-mac-address` | ADT → bench Parameters (later `_DSD`) | the driver reports the permanent address via `NetAdapterSetPermanentLinkLayerAddress` |
| country | cfg80211 regdomain → `country` only with a ccode map | none | **no OS input**: IHV-owned (§5) |
| scan | cfg80211 → escan | — | `WDI_TASK_SCAN` → escan; results as BSS entries (W2) |
| SAE | firmware SAE on WCC chips (`set_sae_password`) | — | host SAE frames (`OID_WDI_SET_SAE_AUTH_PARAMS`): needs the firmware's external auth; **W1 records the `cap` string** |
| power | runtime PM, D3 inform | no wake path proven | NetAdapterCx power; S0 idle only with a wake path; W1 none |

## 5. Country: what Windows offers, and the options (decision needed)

Windows offers no country message to Wi-Fi drivers (§2).  Options, none implemented:

1. **Factory region from the ADT.**
   - The ADT root `region-info` reads `FN/A`, Apple's sales-region code for France.  Mu
     publishes it with the other platform data, and the driver maps Apple region codes to
     ISO alpha-2 (FN → FR).
   - Pro: deterministic, firmware-owned, no user step.
   - Con: it is where the machine was sold, not where it is; a travelling laptop would be
     wrong.
2. **802.11d by the driver.** A passive scan collects the country IEs of the APs heard; a
   consistent country seen by several APs is applied.  This is like cfg80211's
   country-IE hints on Linux and macOS's locale logic.
   - Pro: follows the real location.
   - Con: no country until APs are heard (passive-only meanwhile); spoofable by a single
     AP, which is mitigated by requiring several APs to agree.
3. **A user-visible adapter setting.** An INF advanced property "Country/Region" whose
   default is "not set" (passive-only).  **This one is the user's decision.**
4. **A companion user-mode service** passes the Windows region (GeoID) through a private
   IOCTL.
   - Con: the Windows region is a format/locale preference, not a regulatory statement,
     and the service is an extra component.

**Proposed default, if accepted:** (1) as the starting country, (2) allowed to replace it
only on strong AP agreement, (3) as an explicit override.  Until a policy is decided:
passive scans only, active scan and connect refused (the gate).  W3 is sized after the
decision.

## 6. W1b design

### Driver

New `AppleBcmWlan` (KMDF, NetAdapterCx 2.5, WiFiCx 1.2, C++), binding the same hardware
ID as the probe.  The two packages are mutually exclusive on the bench: one is installed
at a time.

- **DriverEntry / EvtDriverDeviceAdd:** `NetDeviceInitConfig` → `WifiDeviceInitConfig` →
  `WdfDeviceCreate` → `WifiDeviceInitialize(WIFI_DEVICE_CONFIG_INIT(&c, WDI_VERSION_LATEST,
  EvtSendCommand, EvtCreateAdapter, NULL /*no Wi-Fi Direct*/))`.
- **EvtDevicePrepareHardware:**
  - bcmbus: BARs, chip, reset, download (MAC from Parameters, refuse without it), msgbuf
    up, `ver`, preinit with blobs.
  - Then capabilities from firmware queries, all recorded as receipts:
    - `txchain`/`rxchain` → stream counts;
    - `chanspecs` → channel lists per band;
    - `cap` → feature string, plus **WlanCapSaeExt** 0/1 (brcmfmac token `sae_ext`; `sae ` = firmware SAE as WlanCapSae) (decision 4: if 0, WPA3 is reported
      to the user before W6).
- **Capability setters, conservative:**
  - device: radio states, streams, `ActionFramesSupported` 0, `NumRadios` 1,
    `SAEAuthenticationSupported` FALSE in W1 (set from WlanCapSaeExt in W6);
  - band: 2.4 and 5 GHz only, channels from `chanspecs`;
  - PHY: 11b/g/a/n/ac rate tables; 11ax later;
  - station: open and WPA2-PSK CCMP pairs only, list sizes from brcmfmac's limits.
- **EvtCreateAdapter:**
  1. `NetAdapterInitSetDatapathCallbacks(TxQueue, RxQueue)`.
  2. `NetAdapterCreate`.
  3. Link-layer address = the platform MAC, MTU 1500, data-path capabilities (one TX and
     one RX queue).
  4. `WifiAdapterInitialize`.
  5. `NetAdapterStart`.
  - **Queues in W1:** TX completes every packet as dropped; RX never indicates.  No
    flowrings yet (W4).
- **EvtSendCommand:** dispatch on message ID.
  - `WDI_SET_ADAPTER_CONFIGURATION` → store and M3 success.
  - `WDI_TASK_SET_RADIO_STATE` → `C_UP`/`C_DOWN` → M3, then the M4
    `WDI_INDICATION_SET_RADIO_STATE_COMPLETE`, built with
    `GenerateWdiIndicationSetRadioStateCompleteFromIhv`.
  - **Every other ID:** complete with `STATUS_NOT_SUPPORTED` and count it per ID in
    receipts.  This is the run's list of what W2 must implement.  The status for
    unsupported commands is not documented; `NOT_SUPPORTED` is the measured choice, and
    the checkpoint shows whether WiFiCx tolerates it.
- **Release:** C_DOWN, D3 inform, chip reset, then free (as the probe).
- **No credentials, no scan task, no transmit in W1.** C_UP alone is no transmission;
  the firmware does not scan or associate on its own (R6 showed it scans only on request).

### Checkpoint sheet (W1b; W1a first)

| Step | Pass | Stop / recovery |
|---|---|---|
| W1a probe rev 18, StageMask 0x1DFF, same boot as a fresh launch | every EXP2519 receipt reproduced: DownloadStatus 1, MacMatches 1, Clm/Txcap/Cal 0, ScanFinalStatus 0, BssUnique > 0; DART unchanged | any difference → the refactor is wrong; remove; probe rev 17 is the known-good |
| W1b install | the device binds AppleBcmWlan, no Code 31/39/10; DownloadStatus 1; `ver` receipt; WlanCapSaeExt recorded; capability receipts | a Code → INF or capability set (then the sample is needed); remove the package, reinstall the probe |
| W1b adapter | `netsh wlan show drivers` lists the adapter (WiFiCx/WDI driver, radio types); `netsh wlan show interfaces` shows it disconnected | adapter missing → the message-ID receipts show which command failed |
| W1b radio | toggling Wi-Fi in Settings sends SET_RADIO_STATE; receipts count the M3/M4; firmware C_UP/C_DOWN status 0 | — |
| all | no SError, DART unchanged, StormGuard 0, redaction gate OK | DART stop rule as always |

**Shared lines:**
- RISK shared-domain teardown: none (chip-internal reset only).
- SSD untouched.
- Shared tables: none added.
- No transmission in W1.

**Size:** W1a 2 days, W1b 4–5 days (as planned: W1 4–5 days, plus the refactor that
the shared-layer rule requires).

## 7. As built (2026-11-16)

- **W1a** `82a041353`: shared `drivers/wireless/windows/bcmbus` (BcmBus.c/.h).
  - Probe rev 18 is a thin client.
  - A rename-normalised diff against rev 17 shows only the wrapper, static,
    StageMaskFixed and ClientVersion changes.
  - Guard test: `tests/test_wifi_bt_bcmbus_shared.py`.
- **W1b** `289cb2d18`: `drivers/wireless/windows/miniport` (AppleBcmWlan.cpp/.inf/.vcxproj).
  - **Build facts** found on the builder's WDK:
    - `NetAdapterDriver` and `WifiDriver` must be set in the Globals group, before
      `Microsoft.Cpp.Default.props`; CX.Default.props evaluates the NetAdapter group
      before the WiFi group.
    - `ndis.h` needs no manual NDIS macros under `NETCX_ADAPTER_2`.
    - The TLV library (`wlan\2.0\WificxTLVGenParse.lib`) is linked by hand and needs the
      client's `operator new(size_t, size_t)` / `operator delete(void*)`.
  - **Receipts the run must read** (same registry key as the probe):
    - ProbeVersion 0x10001;
    - the bus receipts as in R5b;
    - WlanDevCaps / Sta / Band / PhyCapsStatus;
    - WlanAdapterCreate / Init / Start;
    - WlanMacPresent;
    - WlanFwCap, WlanCapSae, WlanCapSaeExt, WlanTxChain / RxChain;
    - WlanRadioParse / Requested / Fw;
    - WlanCommands, WlanUnsupported, WlanCmdIds (pairs {WDI id, count}).
