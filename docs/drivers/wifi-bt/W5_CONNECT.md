# W5: connect, WPA2-PSK with the host supplicant, keys, disconnect (design note)

**Status:** design only, on top of AppleBcmWlan 0.1.10.0 (W3 manual country).
- Every transmit-capable step in W5 also requires `BcmBusCountryApplied` (W3 gate).
- The passphrase never reaches the driver: the user types it in Windows' own Wi-Fi UI.
  Windows' supplicant derives the keys.

## 1. Sources inspected

**brcmfmac** (Asahi tree, `.local/reference/asahi-wireless/linux`, ISC):
- **Connect sequence:** `cfg80211.c` `brcmf_cfg80211_connect`, in this order:
  1. `wpaie` (the WPA or RSN IE of the request);
  2. vendor association-request IEs;
  3. `brcmf_set_wpa_version` → `wpa_auth`;
  4. `brcmf_set_auth_type` → `auth` (0 open);
  5. `brcmf_set_wsec_mode` → `wsec` (AES_ENABLED 0x4 for CCMP);
  6. `brcmf_set_key_mgmt` → `wpa_auth` (WPA2_AUTH_PSK 0x80), and `mfp` from the RSN
     capabilities (MFPR → required, MFPC → capable);
  7. `sup_wpa` **0** when no firmware-supplicant profile applies (host supplicant);
  8. `join` (versioned ext-join params, `join_param.c` v0/v1 chosen by `join_ver`,
     `feature.c`);
  9. fallback `BRCMF_C_SET_SSID` with the plain join params.
- **Connect events:**
  - `brcmf_is_linkup`: E_SET_SSID status 0; E_PSK_SUP is only for the firmware supplicant.
  - `brcmf_is_linkdown`: E_DEAUTH 5, E_DEAUTH_IND 6, E_DISASSOC_IND 12, and E_LINK 16
    without the LINK flag.
  - `brcmf_is_nonetwork`: E_LINK with NO_NETWORKS, E_SET_SSID with a status other than 0.
  - `brcmf_get_assoc_ies`: `assoc_info` {req_len, resp_len}, then `assoc_req_ies` and
    `assoc_resp_ies`.
- **Keys:** `send_key_to_dongle`:
  - waits for `pend_8021x_cnt` to reach 0 first (EAPOL TX in flight, `core.c`
    `brcmf_netdev_start_xmit`: ETH_P_PAE increments, TX completion decrements);
  - then `wsec_key` (`struct brcmf_wsec_key_le`, fwil_types.h): index, len, data[32],
    algo CRYPTO_ALGO_AES_CCM 4, flags BRCMF_PRIMARY_KEY (1<<1) for pairwise, rxiv,
    ea = peer for pairwise.
- **Disconnect:** `brcmf_cfg80211_disconnect` → `BRCMF_C_DISASSOC` with
  {reason, peer}.

**WDK 10.0.26100** `km/wlan/2.0/TlvGenerated_.hpp` (on the builder):
- `WDI_TASK_CONNECT_PARAMETERS`:
  - `ConnectParameters`: ConnectionSettings {RoamRequest, HiddenNetwork,
    ExcludeUnencrypted, **MFPEnabled**, HostFIPSModeEnabled, …}, SSIDList,
    AuthenticationAlgorithms, Multicast/UnicastCipherAlgorithms, Allowed/DisallowedBSSIDs,
    …;
  - `PreferredBSSEntryList` of `WDI_CONNECT_BSS_ENTRY_CONTAINER` {BSSID,
    Probe/BeaconFrame, SignalInfo, ChannelInfo, PMKID, …}.
- `WDI_INDICATION_ASSOCIATION_RESULT_LIST` of `WDI_ASSOCIATION_RESULT_CONTAINER`:
  - BSSID;
  - `WDI_ASSOCIATION_RESULT_PARAMETERS` {AssociationStatus, StatusCode, AuthAlgorithm,
    Unicast/MulticastData/MulticastMgmt cipher, **PortAuthorized**, WMMQoSEnabled, BandID,
    …};
  - request / response / beacon frames;
  - ActivePhyTypeList.
- `WDI_INDICATION_CONNECT_COMPLETE_PARAMETERS` is empty (header only).
- `WDI_SET_ADD_CIPHER_KEYS_CONTAINER`: PeerMacAddress, CipherKeyID, CipherKeyTypeInfo
  {CipherAlgorithm, Direction, Static, KeyType}, ReceiveSequenceCount, CCMPKey
  (`WDI_PRIVATE_BYTE_BLOB`), …
- `WDI_DISCONNECT_PARAMETERS` {MacAddress, Disassociation80211Reason}.
- `WDI_INDICATION_DISASSOCIATION_PARAMETERS` {MacAddress, DisassociationWABIReason,
  Deauth/Disassociation frame, …}.
- `WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS`.
- Station capabilities have **no** 4-way-handshake offload field. Ours claim OPEN/NONE and
  RSNA_PSK/CCMP, and MFPCapable 0.

**Microsoft Learn** (netcx pages, read 2026-11-16):
- OID_WDI_TASK_CONNECT:
  - "the IHV component must synchronize with, authenticate to, and associate to the BSS";
  - only host-provided BSS entries without the BSS-selection override;
  - one result per attempted BSS;
  - completion indication CONNECT_COMPLETE;
  - "abort must be followed by a dot11 reset";
  - a second connect on the same port must work.
- ASSOCIATION_RESULT: BSSID, ASSOCIATION_RESULT_PARAMETERS and PHY_TYPE_LIST are mandatory;
  the frames are optional and "This does not include the 802.11 MAC header".
- 802.1X: "the host authorizes the port after the association operation has completed
  successfully".
- OID_WDI_SET_ADD_CIPHER_KEYS: a set, serialized with tasks, 1 s; pairwise keys carry
  the peer MAC.
- TASK_DISCONNECT: "must disassociate and deauthenticate … clear the state associated with
  that peer"; complete only after the disconnect activity has finished.
- DISASSOCIATION indication:
  - on OS- or network-triggered loss (deauth/disassoc frames, or the peer gone);
  - the port clears the keys and port authorization first;
  - "must not trigger a roam on its own".
- Not found on the pages read: who performs the PSK handshake, EAPOL routing, and link
  state outside MLO (the connection-flow page returned 404). Treated as the hypothesis in
  §2, checked at T2.

## 2. Observed contract

**Connect (TASK_CONNECT):**
1. Refused with an association failure when `BcmBusCountryApplied` is false, without
   touching the firmware.
2. One BSS from PreferredBSSEntryList at a time, host order.
   - Accepted only: OPEN with no cipher, or RSNA_PSK with CCMP/CCMP.
   - `MFPEnabled` with MFPR set in the BSS RSN IE is refused (MFPCapable 0).
   - Anything else gets an association result "unsupported", and the next entry is tried.
3. Firmware sequence per BSS, as brcmfmac:
   1. `wpaie` (the RSN IE built from the chosen AKM and cipher);
   2. `auth` 0;
   3. `wsec` 0x4;
   4. `wpa_auth` 0x80;
   5. `mfp` 0;
   6. `sup_wpa` 0;
   7. `join` {SSID, BSSID, chanspec of the entry} (version from `join_ver`), with fallback
      `C_SET_SSID`.
4. The event mask gains E_SET_SSID 0, E_AUTH 3, E_DEAUTH 5, E_DEAUTH_IND 6, E_ASSOC 7,
   E_REASSOC 9, E_DISASSOC_IND 12 and E_LINK 16.
5. **Success:** E_SET_SSID status 0, or E_LINK up.
   - Read `assoc_info`, `assoc_req_ies`, `assoc_resp_ies`.
   - ASSOCIATION_RESULT: BSSID; status success; AuthAlgorithm and ciphers as negotiated;
     **PortAuthorized FALSE** (the host still has to run the 4-way); WMM from the response
     IEs; BandID; PHY list.
     - Frame bodies are rebuilt as fixed fields plus the IEs, without the MAC header.
   - Set `Associated` = 1 (the W4 TX gate; W3 still applies), then CONNECT_COMPLETE
     success.
6. **Failure:** E_SET_SSID ≠ 0, E_LINK NO_NETWORKS, or a timeout (10 s) → an
   association result with the failure status, then the next BSS. When all fail:
   CONNECT_COMPLETE failure.

**Port authorization (host supplicant): hypothesis, to be confirmed at T2.**
- Windows' supplicant runs the 4-way over the data path.
  - EAPOL-Key frames arrive as 802.11+SNAP data with EtherType 0x888E, plus the per-packet
    exemption action and/or a privacy exemption list.
  - Our W4 path converts them to 802.3 and posts them on the flowring like any frame; RX
    delivers EAPOL from the AP the same way.
- Evidence for the hypothesis:
  - no handshake-offload capability exists in WDI station capabilities;
  - PortAuthorized is a field the IHV reports;
  - the Learn text "the host authorizes the port".
- T2 confirms it when the receipts show EAPOL TX/RX counts before SET_ADD_CIPHER_KEYS.

**Keys (SET_ADD_CIPHER_KEYS):**
- **Pairwise CCMP:** wait until no EAPOL TX is pending (TX_STATUS of every 0x888E post,
  bounded at 1 s), then `wsec_key` {index 0, len 16, algo 4, flags PRIMARY_KEY, ea = peer}.
- **Group CCMP:** {index = CipherKeyID, len 16, algo 4, flags 0, ea zero, rxiv from the
  ReceiveSequenceCount (48-bit PN)}.
- Key bytes are copied straight from the WDI blob into the ioctl buffer, and both are
  zeroed after the ioctl.
- Never in a receipt, the ledger or a log. Only a count, the key type and the firmware
  status are recorded.
- DELETE_CIPHER_KEYS: `wsec_key` with len 0 for that index/peer.

**Disconnect:**
- **TASK_DISCONNECT:** `C_DISASSOC` {reason, peer}, then wait for E_DEAUTH or E_LINK down
  (bounded at 2 s).
  - Clear the keys and `Associated`.
  - Delete the flowrings: W4 BcmFlowDelete, with LEAKED on timeout.
  - DISCONNECT_COMPLETE.
- **Network-triggered** (E_DEAUTH_IND, E_DISASSOC_IND, E_LINK down):
  1. `Associated` = 0 at once, which stops TX;
  2. clear the keys and flowrings;
  3. DISASSOCIATION indication with the peer and the reason mapped from the event reason.
  - No roam is ever started by the driver.

**DOT11_RESET while connected** runs the disconnect path first (an aborted connect must be
followed by a reset).

**Privacy:**
- SSID, BSSID, MAC and key material never enter receipts.
- Receipts carry counts, status codes, reason codes, the chanspec, band and the cipher and
  AKM enums.

## 3. Ownership

| Concern | Owner |
|---|---|
| Regulatory gate | bus (W3) |
| BSS choice | Windows (preferred list); the driver tries entries in order |
| 802.11 auth/assoc frames, retries, beacon tracking | firmware |
| RSN IE in the association request | driver (built from the chosen AKM and cipher; brcmfmac passes the cfg80211 IE) |
| 4-way handshake, PTK/GTK derivation, replay counters | Windows supplicant (host) |
| EAPOL transport | W4 data path (driver), firmware unencrypted until keys exist |
| Key install | driver → firmware `wsec_key`, after the EAPOL TX drain |
| Encryption/decryption | firmware |
| Link loss detection | firmware events → driver indication |
| Recovery | Windows reconnects; the driver never roams on its own |

**Bus/common split:**
- Host-testable common C (`bcm_join.c`):
  - join params v0/v1 and SET_SSID;
  - `wsec_key` layout;
  - RSN IE builder for PSK/CCMP;
  - event classification (link up / down / no network) with brcmfmac's rules;
  - assoc_info parsing;
  - the EAPOL-pending counter.
- The bus runs the ioctl sequences.
- The miniport owns the WDI parsing/generation and the state machine
  (IDLE → CONNECTING → ASSOCIATED → DISCONNECTING).

## 4. Differences

| Topic | brcmfmac | WDI / ours |
|---|---|---|
| Supplicant | wpa_supplicant (host) or firmware (FWSUP) | Windows' (host); `sup_wpa` 0 as brcmfmac's non-FWSUP path |
| RSN IE source | cfg80211 request IEs | WDI gives the algorithms, and the driver builds the IE |
| Frames to the OS | cfg80211 gets IEs | WDI wants frame bodies without the MAC header: rebuilt from fixed fields + `assoc_*_ies` |
| Key install timing | waits for pend_8021x 0 | same rule; our counter is per EtherType 0x888E post/TX_STATUS |
| Link up | E_SET_SSID / E_LINK | ASSOCIATION_RESULT (PortAuthorized FALSE) + CONNECT_COMPLETE |
| WPA3/SAE | external SAE or FWSUP | not offered: W2 §5, MFPCapable 0, RSNA_PSK only; a transition-mode AP is joined as WPA2-PSK |
| Roaming | cfg80211 roam events | refused: no driver-initiated roam; E_ROAM is not enabled |

## 5. Rungs and host tests (no hardware)

- **5a. common `bcm_join`:**
  - join v0/v1 and SET_SSID layouts (offsetof mirrors of fwil_types);
  - `wsec_key` layout (pairwise / group / delete);
  - RSN IE for PSK-CCMP;
  - event classifier table (brcmfmac link-up/down/no-network rules);
  - assoc_info parse with clamps;
  - EAPOL-pending counter.
  - RED first.
- **5b. bus:**
  - `BcmBusConnect` / `BcmBusDisconnect` / `BcmBusSetKey`, each refusing without the
    country gate;
  - event hook routing of the link events;
  - EAPOL counter in BcmTxPost/TX_STATUS.
- **5c. miniport:**
  - TASK_CONNECT, ASSOCIATION_RESULT, CONNECT_COMPLETE, SET_ADD/DELETE_CIPHER_KEYS,
    SET_PRIVACY_EXEMPTION_LIST (accepted), TASK_DISCONNECT, DISASSOCIATION;
  - DOT11_RESET path;
  - static tests: the gate order, no key bytes or identifiers in receipts, no roam path.

## 6. First association checkpoint (T2): what it needs

**From the user:**
1. A test access point under their control: WPA2-PSK with CCMP, or WPA2/WPA3 transition
   mode. WPA3-only cannot work.
2. The passphrase typed by the user in Windows' own Wi-Fi UI on the guest. It never goes
   through the bench, files or chat.
3. Location allowed for the Wi-Fi list if Windows hides it.

**Optional:** the AP's client list or DHCP lease as outside confirmation.

**Pass:**
- CountryState 1;
- ASSOCIATION_RESULT success with PortAuthorized FALSE;
- EAPOL TX ≥ 2 and RX ≥ 2, before the keys;
- pairwise and group `wsec_key` firmware status 0;
- Windows shows "Connected";
- a DHCP address;
- one ping to the gateway;
- disconnect from the UI gives DISCONNECT_COMPLETE, with flowrings deleted and keys
  cleared.

**Failure / rollback:**
- the property set back to 0 (passive-only), or the 0.1.10.0 package;
- the AP side is untouched by the driver.

**Prediction before code:**
- association succeeds at the first BSS;
- the handshake completes in under 1 s;
- the first data frames (DHCP) flow at once.
- The main risk is the frame-format assumption of W4 (802.11+SNAP in TX, the
  NetPacketLayer2TypeIeee80211 RX rewrite). §7 of W4 already measures it on the first
  data boot.

## PORTABILITY

- Event numbers, `wsec_key` and join layouts come from brcmfmac and are the same on
  4378/4387/4388.
- The join version is read at runtime (`join_ver`), never assumed.
- Nothing here is SoC-specific beyond the bus.

## 7. Security coverage and documented limits (0.1.70.3, 2026-11-19)

- **WPA2-PSK / CCMP:** supported, with **PMF** (802.11w) per BSS since 0.1.70.3:
  - an AP with MFPR and Windows' `MFPEnabled` → `mfp` 2;
  - an AP with MFPC and `MFPEnabled` → `mfp` 1 (PMF is used, as brcmfmac does);
  - MFPR without `MFPEnabled` → refused 0x12;
  - an AP group management cipher other than BIP-CMAC-128 → refused 0x14;
  - the AP's AKM list without PSK (00-0F-AC:2) → refused **0x15** with no firmware attempt (receipt `WlanConnBssAkmMask`).
- **PSK-SHA256 (AKM 6) is not implemented.** What it would need:
  - Under WDI the AKM is chosen by Windows. TASK_CONNECT carries the authentication algorithms (`WDI_AUTH_ALGO_RSNA_PSK` covers both AKM 2 and 6) and, on WDI 2.x, `RsnaAkmSuites` / `RsnaAkmCipherSuites` with the exact suite.
  - 0.1.70.2's `WlanConnAuthMask` shows only the algorithm, not the suite. A receipt of `RsnaAkmSuites` would be needed to see whether Windows ever asks for AKM 6.
  - The driver part: AKM 6 in our RSN IE and `wpa_auth` `WPA2_AUTH_PSK_SHA256` (0x8000, brcmfmac).
  - The 4-way's KDF (SHA-256) and the EAPOL-Key MIC (AES-CMAC, key descriptor version 3) are Windows' supplicant.
  - Decided after the SEC-MATRIX sitting.
- **WPA3-SAE: not supported, a documented limit.**
  - WiFiCx runs SAE in the host (`WDI_INDICATION_SAE_AUTH_PARAMS_NEEDED` / `WDI_SET_SAE_AUTH_PARAMS`), so the driver must send the host's SAE authentication frames, and the password never reaches the driver.
  - The firmware runs SAE itself with the password (`cap` "sae ", "sae_h2e"; brcmfmac's WCC vendor path `set_sae_password`).
  - None of the 30 BCM4378 firmware images held (`.local/firmware/apple-bcm/…/C-4378__s-B1`) has "sae_ext" in its capability list.
  - **So a WPA3-only network cannot be joined.** WPA2/WPA3 transition networks connect as WPA2-PSK (with PMF from 0.1.70.3).
  - **This reopens only with a firmware image whose capability list contains `sae_ext`** (host-run SAE).
  - A user-mode helper that reads saved passwords to feed the firmware's own SAE is out of scope: it is a credential-handling component outside the driver model.
- **Hidden SSID:** directed probes from Windows' scan SSID list (0.1.70.4).
- **Not offered** (Windows never asks): WEP, WPA (v1), TKIP, 802.1X / enterprise, OWE, GCMP. A WPA2 network with a TKIP group cipher is refused 0x10.
