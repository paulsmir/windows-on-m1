# After EXP2519: country gate, WiFiCx driver, Bluetooth, open decisions (plan, offline)

The probe ladder ended at the last rung that transmits nothing:
- EXP2517 (R5a) and EXP2518 (R5b): identity and regulatory data;
- EXP2519 (R6): a passive scan found 8 BSS.

This note answers what comes next.  It is a plan: nothing here is built or run.

## 1. The three deviations, from sources

**Observed:**
- R5a: Country "#n" / "#n" / 0 and EventMsgsRespLen 43.
- R5b: after `clmload` the country is US / US / 0.  The host set nothing.

### Evidence

- **NVRAM:** `ccode=XZ`, `regrev=0`.
- **The firmware's built-in CLM** is `Generic.Min` (R5a ClmVer).  The `.trx` holds the
  "Generic.Min" CLM DATA block and many "#n" / "#a" strings.  The "#x" codes are Broadcom
  aggregate / internal locales, not ISO countries.
- **The uploaded CLM** is `Oly.Shikoku, v4 Final 240607` (R5b ClmVer).  A local string
  search of `shikoku-X3.clmb` finds a table of ISO codes that **contains FR and US but no
  XZ**.  This was a string search only, nothing was copied.

### Reading

The firmware is closed, so this is a hypothesis consistent with all three readings:
- `XZ` is not a locale in either CLM.  The firmware falls back to the active CLM's
  default:
  - with the built-in minimal CLM that is the internal locale "#n";
  - after the Apple CLM is loaded it re-resolves the NVRAM code, does not find XZ, and
    uses that CLM's default, US.
- Nothing in our host sequence asked for US.
- **EventMsgsRespLen 43:** we asked for 32 bytes.  43 is the firmware's own `event_msgs`
  reply length.  The WCC event map has 213 codes, which needs a 27-byte mask; the firmware
  mask is evidently wider.  It is harmless, because R6 used `event_msgs_ext`
  (EventMsgsExt 1), which carries its own length.

### What brcmfmac/Asahi does (local tree, `cfg80211.c`)

- The wiphy registers `REGULATORY_CUSTOM_REG` with a conservative custom regdomain
  (`brcmf_regdom`) and `brcmf_cfg80211_reg_notifier`.
- The country iovar is changed only in that notifier, when cfg80211's regulatory domain
  changes.  The sources are:
  - the user or distribution setting (`iw reg set`);
  - cfg80211's own country-IE hints.
  The firmware's 802.11d is not used by the host.
- Even then it is changed only if `brcmf_translate_country_code` succeeds:
  - with a DT `brcm,ccode-map` table;
  - or `brcm,ccode-map-trivial` (ISO code, rev 0);
  - or a chip in the built-in ISO fallback list: 43430, 4345, 4356, 43602.
    **The 4378 is not in that list.**
- Whether Asahi's Apple device trees set `brcm,ccode-map-trivial` is **not in the local
  tree**, which has drivers only.  Checking it needs one read of the Asahi DTS, and that
  is a download.
- **Consequence:** without that property an Asahi 4378 stays at the CLM default (US) no
  matter what the user sets.  With it, it follows the Linux regdomain as `XX/0`.

### macOS

macOS derives the locale from its own location and 802.11d logic.  There is no source for
that here; it is behaviour reference only.

### Why US must not be used to transmit in France

- The US locale enables channels and power limits the French/ETSI rules do not, for
  example UNII-3 149–165 and different DFS and power limits.
- Passive reception (R6) is legal under any locale.
- Active scanning and association are transmissions.

### Gate (agreed)

- **No transmit-capable rung until the driver sets the country from Windows.**
- The policy:
  1. The real driver takes the country only from the Windows regulatory/country
     interface.
  2. It translates ISO alpha-2 to `{abbrev = XX, ccode = XX, rev = 0}`.  This is
     brcmfmac's trivial map.  It is valid for Apple's CLM, which is keyed by ISO codes and
     contains FR.
  3. It reads the result back with GET `country` and records it in a receipt.
  4. It refuses active scan and connect while the country is "#n", the CLM default it was
     never told, or a mismatch.
- **Open item:** the Microsoft docs read so far document `WDI_TLV_COUNTRY_REGION_LIST` (a
  list of 3-byte codes, Windows 11).  They do not say which message carries the OS
  country to the driver.
  - The next offline read is the WiFiCx property/task OID index (linked from
    `wificx-message-structure`).
  - The rung W3 below depends on it.
  - If Windows offers no country to the driver, the fallback is an explicit,
    user-visible device setting.  It must not be a guess, and it is your decision then.

## 2. The real driver: a WiFiCx miniport on the proven bus/firmware layer

### Reused unchanged (host-tested, hardware-proven)

`drivers/wireless/common`:
- chip/EROM/reset;
- download with the platform MAC;
- msgbuf with DMA indices;
- iovar/dload;
- escan/events.

### Microsoft model

This is WiFiCx (Windows 11, NetAdapterCx-based).  The docs mark WDI as maintenance mode.

**Sources read:**
- learn.microsoft.com `netcx/writing-a-wificx-client-driver`,
  `wifi-wdf-class-extension-wificx`, `ddi/wificx/`, `wificx-wpa3-sae-authentication`,
  `wificx-message-structure`, `wdi-tlv-country-region-list`;
- the WDK sample `Windows-driver-samples/network/wlan/wificx` (named in the docs; not
  read yet).

**Skeleton (from the docs):**
- `EvtDriverDeviceAdd`: `NetDeviceInitConfig` → `WifiDeviceInitConfig` → `WdfDeviceCreate`
  → `WifiDeviceInitialize(WIFI_DEVICE_CONFIG{WDI_VERSION_LATEST, EvtWifiDeviceSendCommand,
  EvtWifiDeviceCreateAdapter, …})`.
- `EvtDevicePrepareHardware`:
  - bus bring-up and firmware boot (the probe's R3/R4/R5 path);
  - `WifiDeviceSetDeviceCapabilities` / `SetBandCapabilities` / `SetPhyCapabilities` /
    `SetStationCapabilities`.
  - The firmware capability query may need interrupts, so use
    `EvtWdfDeviceD0EntryPostInterruptsEnabled`, as the probe already does.
- `EvtWifiDeviceCreateAdapter`: `NetAdapterInitSetDatapathCallbacks(TxQueue, RxQueue)` →
  `NetAdapterCreate` → `WifiAdapterInitialize` → `NetAdapterStart`.
- **Commands:** `EvtWifiDeviceSendCommand` → `WifiRequestGetMessageId` /
  `GetInOutBuffer` → firmware iovars → `WifiRequestComplete` (M3).
- **Task completions and unsolicited events:** `WifiDeviceReceiveIndication`.
- **First messages after start:** `SET_ADAPTER_CONFIGURATION` and `TASK_SET_RADIO_STATE`.
  The docs drop OPEN/CLOSE/CREATE_PORT/GET_ADAPTER_CAPABILITIES.

### Mapping to the firmware (brcmfmac as the protocol reference)

| Windows (WiFiCx) | Firmware | Notes |
|---|---|---|
| SET_RADIO_STATE | `C_UP` / `C_DOWN`, mpc | R6 proved `C_UP` |
| TASK_SCAN → BSS list + scan complete | `escan` (scan_ver 1 on this firmware), ESCAN_RESULT events | R6 proved passive; **active only after the country gate** |
| country (message TBD, see §1) | `country` iovar, trivial map | gate |
| TASK_CONNECT / ROAM → ASSOCIATION_RESULT, CONNECT_COMPLETE | `wsec`, `wpa_auth`, `join` with assoc params, SET_SSID / link events | brcmfmac `brcmf_cfg80211_connect` |
| TASK_DISCONNECT | `C_DISASSOC` | |
| SET_ADD_CIPHER_KEYS / DELETE | `wsec_key` | the host plumbs keys |
| WPA2-PSK | Windows runs the 4-way handshake in the host; EAPOL travels on the data path with the WiFiCx exemption action | Firmware keeps `sup_wpa` 0, brcmfmac's default |
| WPA3-SAE | **Windows generates and parses SAE in the host**; the driver sends and receives the authentication frames and owns timeouts/retries (`OID_WDI_SET_SAE_AUTH_PARAMS`, `NDIS_STATUS_WDI_INDICATION_SAE_AUTH_PARAMS_NEEDED`) | Needs the firmware's external-auth path (brcmfmac capability token "sae_ext" in feature.c, management frame TX/RX).  Asahi's WCC path uses **firmware** SAE (`set_sae_password`), which Windows' model does not use.  **Check the `cap` string for external SAE on hardware first.**  If it is absent, WPA3 waits |
| Data TX | NetAdapter TX queues (WMM demux 4 ACs, peer demux) → msgbuf **flowrings** (FLOW_RING_CREATE per peer/TID) | flowring index slots already exist in the DMA index block |
| Data RX | RXPOST ring, up to `max_rxbufpost` (575) host buffers → NetAdapter RX queue | buffers from a WDF common-buffer pool inside the G3c window; logical-address fragment extension |
| DMA | WDF DMA enabler, 32-bit profile, explicit window bound (probe rev 16) | production window via Mu `_DMA` (platform note) |
| Power | D0 entry = firmware boot; Dx = H2D_HOST_D3_INFORM, then reset (brcmfmac suspend) | see below |

**Credentials.** Passphrases exist only in Windows' own UI and its supplicant/SAE code.
The driver sees derived keys (`wsec_key`) and SAE frames, never a passphrase.  No test code
handles credentials; test networks are joined by the operator through Windows settings.

### Power

- **D0/D3:** D0 entry = full bus bring-up and firmware boot (a few hundred ms, measured
  282 ms to the shared area).  D3 = brcmfmac's D3 inform, then reset; no state retention
  at first.
- **S0 idle:** the docs use `WdfDeviceAssignS0IdleSettings(IdleCanWakeFromS0,
  SystemManagedIdleTimeoutWithHint)`.  Wake needs a wake path (PME or the INTx line while
  in Dx), and the guest has neither proven.  So **phase 1 declares no wake**: the adapter
  stays D0 while the radio is on and goes D3 when the radio is off.
- **Modern standby:** disconnected standby in phase 1.
- **WoWLAN** (`WifiAdapterSetWakeCapabilities`) and RSN rekey offload are a later rung.
  They need a measured wake path through m1n1's vGIC.

### Package

- **INF:** Class Net; `*IfType 71`, `*MediaType 16`, `*PhysicalMediaType 9`,
  `Characteristics 0x84`, `BusType 5`; `[ndi.NT.Wdf] KmdfService`; KMDF library version
  from the WDK.  These values come from the docs' sample INF.
- **NetAdapterCx / WiFiCx include lines:** not stated in the pages read.  Copy the shape
  from the WDK sample after reading it.
- **Firmware files:** installed from the user's macOS by a setup step (platform note).
  Never in the package.
- Signing as today (35F48BAE) until a production signer exists.

### Rungs, with hardware checkpoints and honest sizes

Each rung is one package, one variable, with receipts and a stop rule, like tonight.

| Rung | Content | Checkpoint | Size |
|---|---|---|---|
| W1 | WiFiCx skeleton on fn0 + common bring-up; capabilities reported | adapter visible: `netsh wlan show drivers` lists it; firmware ver receipt | 4–5 days (first NetAdapterCx/WiFiCx driver; sample reading included) |
| W2 | RADIO_STATE + TASK_SCAN, **passive** | networks listed in Windows' UI | 3–4 days |
| W3 | country from Windows (message per §1), trivial map, read-back | receipt country = FR / rev 0 from the OS setting; active scan unlocked only then | 1–2 days after the doc read; **gate** |
| W4 | flowrings + TX/RX data path + RX buffer pool; EAPOL exemption | association to an open test AP plus DHCP, or the EAPOL frames seen in W5 | 6–8 days (the largest unknown: flowring lifecycle, buffer accounting) |
| W5 | CONNECT/DISCONNECT, WPA2-PSK (host 4-way, `wsec_key`) | the operator joins a WPA2 network through Windows; ping and throughput receipt | 3–5 days |
| W6 | WPA3-SAE via external auth frames | the operator joins WPA3; requires the firmware external-SAE capability (checked in W1) | 3–5 days, or blocked |
| W7 | power: D3/D0 cycles, radio off/on, disconnected standby | 50 suspend/resume cycles without loss; no DART/SError | 4–6 days |
| W8 | production: Mu platform data (`_DSD`/`_DSM`/`_DMA`), read-only BAR mapping (m1n1), install step, stress | no bench Parameters left; 24 h traffic soak | 5–8 days |

**Total:** about 6–8 weeks of driver work, assuming no new platform defect.  W4 and W6
carry the risk.

## 3. Bluetooth (fn1, 14e4:5f69)

### Where it stands

- fn1 binds to the probe for receipts only (no BAR access).
- MUWIFI004 gives it INTB → GSIV 695, shared level with fn0.
- It shares DMA SID 1, so the G3c window covers it.

**Firmware, from the local 15.7.8 set:**
- `BCM4378B1_22.5.539.3932_PCIE_macOS_Shikoku_OS_USI_20241009.bin` (356412 B): the USI
  file, which macOS ran on this machine (radio-info).
- `BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_*_K_R_20200902.ptb` (520 B): the MUR and USI
  PTB files are **byte-identical**.

**macOS 13.5 vs 15.7.8:** the 13.5 set is **not local**.  Fetching it is deferred and
needs your permission, so this comparison cannot be made.  Against the host Mac's 27.0.1
set (D-1 note): the BT patch (PTB) and NVRAM are identical and the BT `.bin` differs.  So
the PTB has been stable across these generations, and the `.bin` must match the
generation of the Wi-Fi set.

### Protocol reference: Asahi `drivers/bluetooth/hci_bcm4377.c` (local copy)

Licence: `SPDX GPL-2.0-only OR MIT`, so the MIT option falls under the standing
permission for Asahi permissive code with attribution.  It is still used as behaviour
reference first.  4378 variant: `has_bar0_core2_window2`, `send_calibration` (Taurus, HCI vendor
0xFD97 chunks), `send_ptb` (HCI vendor 0xFE0D chunks), broken LE coded / ext-adv quirks.

**Boot:**
1. The firmware image goes into a host DMA buffer.
2. BAR0 host window LO/HI/size and the firmware address are programmed, then the doorbell
   is rung.
3. Wait for the boot interrupt.
4. RTI context, then the control, HCI, ACL and SCO transfer rings plus completion rings,
   128 entries each.

The interrupt is the legacy INTx line (`pci_irq_vector(pdev, 0)`); no MSI is required.

### Ladder (same discipline)

| Rung | Content | Checkpoint | Size |
|---|---|---|---|
| B1 | map BAR0/BAR2, read BOOTSTAGE / RTI_STATUS (read-only) | values as the Asahi driver expects before boot | 1 day |
| B2 | firmware download through the host DMA window + doorbell | boot interrupt on 695 (shared with fn0); DART unchanged | 2 days |
| B3 | RTI context + rings | control ring completions | 3 days |
| B4 | HCI Reset, Taurus calibration (ADT `bluetooth-taurus-calibration{,-bf}`, device-unique, staged like the Wi-Fi blob), PTB, READ_BD_ADDR | BdAddrMatches 1 against the ADT (byte-reversed, as m1n1); receipts boolean only | 2 days |
| B5 | Windows Bluetooth transport: a driver that hands HCI packets to the Microsoft stack | the device appears in Windows Bluetooth settings | 5–8 days.  **Open:** the Windows transport model for a non-USB, non-UART controller still needs a documentation read (the extensible-transport HCI DDI) |
| B6 | coexistence with Wi-Fi (shared antenna), power | A2DP while Wi-Fi traffic runs | 3–5 days |

**Total:** about 3–4 weeks, after or interleaved with W1–W3.

## 4. The two production notes, and the one decision each needs

1. **`docs/drivers/wifi-bt/BAR_POSTED_MAPPING.md`.** The guest MAIR has no Device-nGnRE,
   so no Windows-side fix exists.
   - **Decision:** approve option D (stage-2 read-only BAR window with a write trap, in
     m1n1) as the production direction.  Together with that, approve one zero-risk read
     of ID_AA64MMFR2_EL1.FWB at the next proxy session, to decide whether FWB is worth an
     audit at all.
2. **`docs/drivers/wifi-bt/MAC_ADDRESS_PATH.md`** (platform data: MAC, calibration,
   antenna SKU, module instance, DMA window, firmware set).
   - **Decision:** approve ACPI as the channel and Mu as its owner:
     - `PCI1.RP00.WLAN`/`BLTH` `_DSD` (`local-mac-address`, `apple,antenna-sku`,
       `apple,module-instance`);
     - `_DSM` buffers for the calibration blobs;
     - `_DMA` for the window;
     - all built from the ADT by Mu (AppleDTLib), only in the J313_WIFI_PCIE profile.
   - This decision also accepts the firmware-install-step model: copied from the user's
     own macOS, as asahi-installer does.
