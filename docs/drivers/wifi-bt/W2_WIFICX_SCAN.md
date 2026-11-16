# W2: WiFiCx scan on the passive escan (design note)

Status: built (ac3c6ae8a), not yet run on hardware.  It follows EXP2521: W1 rev 2 created
the adapter, and in 3 minutes Windows sent TASK_SCAN ×5, TASK_DOT11_RESET ×2,
GET_STATISTICS ×1 and SET_ADAPTER_CONFIGURATION ×1, with no SET_RADIO_STATE.

## 1. Sources inspected

**WDK 10.0.26100 on the builder** (authoritative ABI; read, not copied):
- `km/wlan/2.0/TlvGenerated_.hpp`:
  - `WDI_SCAN_PARAMETERS` (BSSID, SSIDList, ScanModeParameters = `WDI_SCAN_MODE`
    {ScanRepeatCount, AllowedScanType, LiveUpdatesNeeded, ScanTrigger}, DwellTime,
    BandChannelList, 6 GHz list);
  - `WDI_TASK_DOT11_RESET_PARAMETERS` (SetDefaultMIB, optional reset MAC);
  - `WDI_GET_STATISTICS_PARAMETERS` (PeerMACStatistics[], PhyStatistics[]);
  - `WDI_INDICATION_BSS_ENTRY_LIST_PARAMETERS` → `WDI_BSS_ENTRY_CONTAINER` (BSSID,
    optional Beacon/ProbeResponse frame blobs, SignalInfo {RSSI dBm, LinkQuality 0–100},
    ChannelInfo {ChannelNumber, BandId}, optional age info);
  - empty `SCAN_COMPLETE` / `DOT11_RESET_COMPLETE`.
- `km/wlan/2.0/arrayofelements.hpp`: `ArrayOfElements` (SimpleAssign, delete[]).
- `km/wditypes.hpp`: `WDI_SCAN_TYPE` = ACTIVE_ONLY 1, PASSIVE_ONLY 2, AUTO 3.
- `km/dot11wificxintf.h`: message IDs 4, 7, 34, 85; indications 60, 62, 63.

**Microsoft Learn (netcx):**
- oid-wdi-task-scan, ndis-status-wdi-indication-bss-entry-list,
  ndis-status-wdi-indication-scan-complete;
- oid-wdi-task-dot11-reset, ndis-status-wdi-indication-dot11-reset-complete;
- oid-wdi-get-statistics, oid-wdi-task-set-radio-state, oid-wdi-get-bss-entry-list;
- wdi-tlv-scan-mode, wdi-tlv-bss-entry, wdi-tlv-beacon-frame, wdi-tlv-bss-entry-signal-info,
  wdi-tlv-bss-entry-channel-info, wdi-tlv-bss-entry-age-info;
- wificx-wpa3-sae-authentication.

**Proven firmware path:** the R6 passive escan (EXP2519/2520), brcmfmac's
`brcmf_cfg80211_escan_handler` checks, `fwil_types.h` `brcmf_bss_info_le`
(ie_offset / ie_length).

## 2. Observed contract

| WDI message | Docs | Implementation |
|---|---|---|
| TASK_SCAN (4) | "A task started message containing a WDI_TLV_STATUS is indicated once the port has started the scan"; incremental BSS updates are **unsolicited** BSS_ENTRY_LIST indications, sent at 3 or more entries or after 500 ms; then the task-complete indication.  "The adapter must not violate regulatory restrictions when performing a scan."  Without adapter BSS caching, the host keeps the list | M3 success at once (task started); the passive worker runs the shared escan; a DPC hook copies every accepted result into a queue; the 20 ms pump flushes it as BSS_ENTRY_LIST (TransactionId 0, at most 16 entries each); final flush; then SCAN_COMPLETE with the firmware's final status (0 → SUCCESS).  No adapter cache (`BSSListCachemanagement` stays 0) |
| TASK_DOT11_RESET (7) | reset the port MAC to INIT, MIB defaults if requested, flush queues; then DOT11_RESET_COMPLETE | M3, then DOT11_RESET_COMPLETE.  Nothing to undo in W2: no association, no data path, and scans are serialized on the same worker |
| GET_STATISTICS (34) | property; MAC statistics per peer, PHY statistics per port | M3 with no peers (not associated) and one zero PHY entry, built by the WDK generator |
| SET_RADIO_STATE (11) | sent by the host to change the radio; must complete after any disconnect | **Windows sends it only on a host toggle**; the radio is assumed in the state we report (`SoftwareRadioState` on).  W2 brings the radio up at D0 with the R6 sequence (scan_ver, event mask, C_UP, SET_INFRA 1).  On a toggle: up = the same sequence; down = C_DOWN; then SET_RADIO_STATE_COMPLETE |
| SET_ADAPTER_CONFIGURATION (85) | — | accepted |

**BSS entry contents** (from the firmware's escan `bss_info`, `bcm_escan.c`):
- BSSID;
- RSSI and link quality = clamp(2 × (RSSI + 100));
- channel = `ctl_ch`, else the chanspec channel; band from the D11AC bits;
- the beacon frame.

**Beacon frame.** The docs do not say whether the blob starts at the 802.11 header (Learn
WDI_TLV_BEACON_FRAME: only "specifies the beacon frame").  **Measured: the frame BODY.**
- EXP2537 (0.1.13.0, form 1 = 24-byte header + body): 13-23 BSS per scan reported with 0
  indication errors, yet the Windows flyout listed only two "Hidden Network" entries.
- EXP2538 (same boot, Parameters `WlanBeaconHeader` = 0, restart-device): named networks
  (9-10 entries, one hidden left, which is a genuinely hidden network).
- So Windows parses the blob as timestamp, beacon interval, capability, then IEs.  The same
  form is what Windows hands back in TASK_CONNECT and what the association result carries.
- Default 0 from 0.1.15.0; the switch stays: 0 body, 1 full frame, 2 IEs only (0.1.14.0
  contingency, parked: not needed after EXP2538).
- Location Deny does not hide the flyout list on this guest (it restricts netsh/API reads).

**Scan type while the country gate is closed:**
- Every performed scan is passive: the shared escan sends no probe requests.
- The documented basis is TASK_SCAN's "must not violate regulatory restrictions".  With no
  known country, passive reception is the only operation that is compliant everywhere
  (802.11d practice).
- Results are reported exactly as for any scan.  No status pretends the scan was active.
  No capability claims or denies active scanning (WiFiCx has no such capability field).
- Receipts make it visible: WlanScanReqActive / Passive / Auto count what Windows asked;
  WlanScanPerformedPassive counts what ran.
- When W3 opens the gate, AUTO and ACTIVE requests get active escans: escan v1 with SSIDs →
  `BRCMF_SCANTYPE_ACTIVE`.

## 3. Ownership

- **WDI framing, tasks, indications, live-update batching, the scan-type policy:**
  miniport (`AppleBcmWlan.cpp`).
- **Firmware sequence** (prepare: scan_ver, event mask, C_UP, SET_INFRA; run: mpc 0,
  escan, buffer re-post, mpc 1): **shared bcmbus** (`BcmBusScanPrepare`,
  `BcmBusEscanRun`).  These are extracted from probe rev 17 unchanged; the probe's
  `BcmScan` now calls them (probe rev 19).
- **Per-result data path:** bcmbus DPC → `ScanHook` (NULL in the probe) → miniport queue.
- **escan result parsing, beacon frame building, link-quality mapping:** common
  (`bcm_escan.c`, host-tested).  An invalid IE range no longer fails the parse, so the
  probe's counting stays as in rev 17.
- **IRQL:** `EvtWifiDeviceSendCommand` runs at ≤ DISPATCH and never calls the firmware.
  Every firmware task goes to one passive work item, serialized.  This fixes a W1 defect:
  rev 1/2 called `BcmIoctl` (a blocking wait) inside SendCommand for SET_RADIO_STATE.  No
  run exercised it, because no SET_RADIO_STATE arrived.

## 4. Differences

| Topic | brcmfmac/Asahi | Windows WiFiCx (W2) |
|---|---|---|
| scan results | cfg80211 `cfg80211_inform_bss` per result | unsolicited BSS_ENTRY_LIST batches; the host caches |
| active vs passive | cfg80211 regdomain flags per channel | passive only until W3 |
| radio state | ifup → `brcmf_config_dongle` | at D0 (reported on) and on host toggles |
| reset | — (no equivalent) | DOT11_RESET → INIT |

## 5. WPA3 on this firmware (decision 4)

**Facts:**
- EXP2521 `cap`: `sae` advertised (firmware SAE), `sae_ext` not (no host-driven SAE frames).
- WiFiCx, from the WPA3-SAE page: "Frame content generation and parsing for SAE … is done
  within Windows, but the OS requires driver support for sending and receiving WPA3-SAE
  authentication frames."
- The WDK headers and TLVs have **no password or passphrase field**.  There is no
  firmware-SAE offload capability in `WIFI_DEVICE_CAPABILITIES` or
  `WIFI_STATION_CAPABILITIES` (`SAEAuthenticationSupported` means the host-SAE frame path).

**Answer: no documented WiFiCx model hands an SAE password to the driver or firmware.**
- WPA3-SAE (personal) therefore needs the firmware's external-SAE path, which this firmware
  (18.90.5.0.7.8.177) does not advertise.
- **WPA3-SAE is blocked on this firmware.**
- Any workaround that obtained the passphrase another way would be an undocumented
  credential path.  It is not proposed.

**Scope:**
- WPA2-PSK (CCMP), plus open networks.
- **WPA3 transition-mode networks** (WPA2-PSK + SAE in one BSS): they advertise the PSK
  AKM, so a WPA2-only station can join them with WPA2-PSK.  This follows from 802.11
  RSN AKM selection; the WiFiCx page has no section on transition mode.  We advertise only
  RSNA_PSK + CCMP, so Windows will select PSK.
- **WPA3-only networks:** not joinable.

**Possible future unlock:** another Apple firmware generation that advertises `sae_ext`.
That is a firmware-set decision for the user.

## 6. Country (W3 gate): finished read

- **The WDK headers define no OS → driver country message.**
  - The full `OID_WDI_*` list (`dot11wificxintf.h`) was checked.
  - `WDI_TLV_COUNTRY_REGION_LIST` / `WDI_COUNTRY_REGION_LIST` (3-byte codes) appear only
    in (a) legacy WDI `GET_ADAPTER_CAPABILITIES` results, driver → OS, a message WiFiCx
    dropped in favour of `WifiDevice*Capabilities`, which have no country field; and (b)
    Wi-Fi Direct channel structures (`WDI_P2P_CHANNEL`).
  - The only regulatory-adjacent OS input is the optional `WDI_TLV_BAND_ID_LIST` in
    SET_ADAPTER_CONFIGURATION ("bands that are not allowed").
- The docs say the adapter "must not violate regulatory restrictions", so **regulatory is
  the IHV's.**
- The options stay as in W1 §5:
  1. factory region from the ADT `region-info` "FN/A" via Mu;
  2. 802.11d consensus from passive scans;
  3. a user-visible adapter setting (the user's decision);
  4. a GeoID service.
- **W3 is sized after the decision:** 1–2 days for (1) or (3); 3–4 days for (2).

## 7. Location privacy (message 138, EXP2523)

**Sources:** Microsoft Learn netcx `oid-wdi-set-location-privacy` and `wdi-tlv-location-privacy`
(read 2026-11-16; the legacy `network/` variants are 404).  TLV 0x171, one UINT8, minimum
Windows 11.

**What the docs define:**
- Purpose: the setting "allows the device to control privacy-sensitive location operations
  such as those in 802.11mc", and its primary purpose is "to disable such features, revoking
  consent".
- The only restriction: when false, the adapter is "not permitted to perform
  privacy-sensitive location operations, such as sharing the device's precise location".
- Two "should" statements: true is not unconditional consent; with other location settings
  the most privacy-conscious outcome applies.
- **Nothing** about scanning, BSS entry reporting, caching, or logging BSSIDs.  No M3 or
  completion rule beyond the normal set/property framing.

**Consequence for AppleBcmWlan:**
- The obligation covers 802.11mc-class operations (FTM / round-trip-time ranging, sharing
  precise location).  The driver implements none and advertises none, so EXP2523's
  `WlanLocationPrivacy 0` requires **no behaviour change**.  Scans and BSS reporting
  continue as documented for TASK_SCAN.
- Recorded as a contract: if FTM/RTT or any location offload is ever added, it must be
  gated on the last received value (default: not permitted until a 1 arrives).
- The value stays recorded (receipt `WlanLocationPrivacy`).

**The Windows-side list under Deny:** the driver is not expected to behave differently, so
an empty `netsh wlan show networks` while the driver reports BSS entries is the OS's own
filtering of what apps and tools may see.  Hypothesis, not read in a primary source in this
pass: Windows 11 24H2 requires Location permission for the WLAN APIs that list networks.
The checkpoint therefore needs Location allowed for the reading tool, or a read that does
not go through those APIs.

## 8. Checkpoint sheet

See WIFI-W2-RUNSHEET.md (shared notes).
