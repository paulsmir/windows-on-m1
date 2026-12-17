# W3: country / regulatory (two variant sketches for the decision)

**Status:** variant 2 implemented (AppleBcmWlan 0.1.10.0, commit 7a92a3a9f) and
**hardware-validated by T1** (EXP2530/EXP2531, see "T1 measured").  User decision 2026-11-16 (via the architect): "Да, Франция вручную": manual adapter
property, value FR on this machine; variant 1 is the later automatic layer.

## Implemented (variant 2)

- **Property.** INF `Ndi\params\CountryCode`, enum = "0" (Not set, default) + the 219 ISO
  codes of the loaded CLM's country table; nothing is written at install.
- **Bus step** (`BcmCountryStep`, STAGE_COUNTRY 0x8000, miniport only, after the CLM):
  1. read the property from the driver key;
  2. census `chanspecs` + `per_chan_info`;
  3. SET `country` {ISO, 0, ISO};
  4. GET;
  5. verdict (`bcm_country_verdict`: applied / set refused / no read-back / mismatch / bad config);
  6. census again.
- **Gate.** `CountryState == BCM_CC_APPLIED` is the only key:
  - `BcmBusEscanRunEx` builds the active form (`bcm_escan_build_active_id`, one wildcard SSID)
    only then;
  - `BcmTxPost` refuses otherwise;
  - the miniport TX path checks it next to `Associated`.
  - Not set / refused / mismatch = exactly the passive 0.1.9.0 behaviour.
- **Tests:** host `test_bcm_reg.c` and the active-escan cases in `test_bcm_escan.c`; static
  `tests/test_wifi_bt_w3_country.py` (removing any of the three gates fails it).

### Facts established for it

- **CLM** (`shikoku-X3.clmb`, sha256 00a1d0cf…):
  - a sorted table of 222 nine-byte records {cc[2], rev, 6 locale bytes};
  - every rev is 0, so FR/0 exists and no other regrev does;
  - FR's locale bytes equal DE and GB, and differ from US;
  - the layout is a reading of a closed format; the hardware read-back is the proof.
- **Asahi** does not set a country on J313:
  - no `brcm,ccode-map[-trivial]` in the DT and none added by m1n1;
  - 4378 is not in the ISO-fallback chip list;
  - so brcmfmac's translate returns -EINVAL and the firmware stays at the CLM default (US).
- **Per-channel passive** is enforced by the firmware: brcmfmac sends one `scan_type` per
  escan over all channels, including NO_IR and radar ones, and only reads the per-channel
  flags.  This is inference from source; the census shows the flags.

First transmitting checkpoint: T1 sheet `WIFI-W3-T1-RUNSHEET.md` (handoff and shared notes).

### T1 measured: VALIDATED (manual variant)

EXP2530 (phase A) and EXP2531 (phase B), one boot, m1n1 609a98bc with BAR_TRAP, AppleBcmWlan
0.1.10.0.  Both PASS.

**Phase A, property Not set:**
- CountryState 0; firmware default US/US/0.
- 9 scans, all requested AUTO by Windows, all run passive (ScanActiveRefused 9).
- Records per scan: 12/12/11/12/14/16/18/16, mean 13.9; about 2.9 s per scan.
- TX 0. DART unchanged.

**Phase B, FR set through the advanced property and re-read with `pnputil /restart-device`
(no reboot needed):**
- CountrySetFw 0, CountryGetFw 0; read-back FR/FR/0; CountryState 1.
- 8 scans, all active.
- Records per scan: 11/25/22/21/23/14/19, mean 19.3 (+39 % over A); about 2.1 s per scan.
- TxCountryRefused 0, all TX 0, Associated 0. DART unchanged.
- Radio on with FR for 6 min 24 s.
- **Back to Not set:** passive again, ScanActiveRefused 3.

**Census, firmware `chanspecs` + `per_chan_info`, US → FR:**

| Marker | US (CLM default) | FR |
|---|---|---|
| chanspecs total | 86 | 79 |
| 2.4 GHz channels | 13 (12/13 **passive**) | 13 (12/13 **active**) |
| channel 14 | 0 | 0 |
| 5 GHz channels | 25 | 24 |
| DFS 52..144 present | 16 | 15 |
| radar-flagged 5 GHz | 16 | 15 |
| passive 5 GHz | 16 | 15 |
| channel 144 | 1 | 0 |
| U-NII-3 149..165 | 5, active | 5, active, no passive/radar flag |

**Corrections to the predictions of the T1 sheet:**
- The US column has 13 channels on 2.4 GHz, with 12 and 13 passive, not "11 / 0".
- The open U-NII-3 cell is answered: this CLM's FR locale allows 149–165 as active channels.
- The firmware marks DFS channels radar and passive by itself, which is what the
  per-channel-passive inference expected.

## Before the decision (sketch, kept for the record)

## Common facts (sources)

**Firmware mechanism.**
- brcmfmac sets the regulatory domain with the `country` iovar, carrying
  `struct brcmf_fil_country_le {char country_abbrev[4]; __le32 rev; char ccode[4];}`
  (fwil_types.h).
- The ISO alpha-2 code is translated through a DT `brcm,ccode-map` (ISO → ccode/rev).
- Without a map, there is a "trivial" map (`brcm,ccode-map-trivial`): ccode = ISO code,
  rev 0 (cfg80211.c `brcmf_translate_country_code`, of.c).
- *To verify:* that Asahi's Apple DTs use the trivial map. The DTs are not in the local copy.
- The firmware applies the CLM table for that ccode/rev: channels, active/passive per
  channel, TX power.

**Today's state.**
- The Apple CLM blob is loaded (EXP2516 onward).
- `country` reads back **US**.
- NVRAM `ccode=XZ` is in neither CLM.
- The ADT root `region-info` is **"FN/A"**. That is the Apple market suffix: FN = France.
  Mapping table below; to confirm.

**Windows.**
- WDI/WiFiCx defines no OS → driver country message (W2 note §6).
- The only regulatory-adjacent OS input is "bands not allowed" in SET_ADAPTER_CONFIGURATION.
- So regulatory is the IHV's job ("the adapter must not violate regulatory restrictions").

**Shared rule (both variants).**
- Until a country is applied and read back (`country` GET = the applied code, rev), the
  driver stays in **passive-only** mode:
  - escan never active;
  - TX gate closed (W4 `Associated` cannot become 1);
  - no association task accepted (W5 answers TASK_CONNECT with failure).
- Receipts carry only the code and its source; never an SSID or BSSID.

## Variant 1: factory region via Mu + 802.11d consensus

**1. Factory region.**
- Mu reads ADT `/` `region-info` (already in the ADT dump) and exposes the 2-char suffix to
  Windows as an ACPI device property: `_DSD` on the WLAN device (`"apple,region-info"`,
  string).
- The driver maps it to ISO alpha-2 through an explicit table, e.g. FN → FR, LL → US,
  B → GB, D → DE, ZP → HK, CH → CN, J → JP. The full table comes from Apple's published
  region suffixes; any entry not in it means passive-only.
- It then applies `country` = {ISO, 0, ISO} (trivial map) and reads it back.
- Owner: Mu (exposure only, no policy) + driver (policy).
- Portability: the table is SoC-independent; Mu reads the same ADT path on M2+.

**2. 802.11d consensus** (handles a machine that left its factory country).

- *Input:* only the passive scan results the driver already gets. Each `bss_info` carries
  its IEs (ie_off/ie_len, W2). The Country IE (element 7) holds 2 country chars, an
  environment byte, then channel/power triplets.
  - Kept per scan cycle, in memory only: for each distinct BSSID (never stored or logged
    beyond the cycle), the country code, the band, and the channel.
- *Rule* (evaluated after each completed scan cycle):
  - A country C has **consensus** when, within the last 2 cycles:
    - at least **3 distinct BSS** advertise C;
    - they sit on at least **2 distinct channels**;
    - and no other country is advertised by more than 1 BSS.
  - **Conflict** is two countries each with ≥ 2 BSS, or the consensus country disagrees
    with the applied one but has not yet held it for 3 consecutive cycles. On conflict,
    nothing changes. If no country is applied yet, stay passive-only.
  - **Switch:** apply C only after consensus holds for **3 consecutive cycles** (hysteresis),
    and only while not associated. With an association up, wait for disconnect.
  - **Factory region vs consensus:** the factory region is applied at boot. A consensus for a
    different C replaces it under the switch rule.
  - **No BSS with a Country IE** (rural, or only legacy APs): keep the factory region.
  - **Loss of consensus never reverts** to passive-only once a country is applied. The last
    applied code stays until a new consensus holds.
- *Edge cases:*
  - "XX"/world codes in the IE are ignored.
  - Environment byte 'O'/'I'/' ' does not matter.
  - Malformed IEs (len < 3) are ignored and counted.
- *Host-testable:* the IE parser and the consensus state machine (common C, like
  bcm_scan_sm). Tests: majority, conflict, hysteresis, IE-less environment, malformed IE,
  travel FR → DE.
- *Effort:* Mu property ½ day; driver table + apply + readback 1 day; consensus with tests
  1–2 days.

## Variant 2: manual only

- A user-visible adapter setting: an NDIS advanced property declared in the INF
  (`Ndi\params\CountryCode`, enum of ISO codes + "Not set"). It shows in Device Manager →
  adapter → Advanced, and NetAdapter reads it as a registry keyword at start.
- **"Not set" (default) = passive-only.**
- When set, the driver applies `country` = {ISO, 0, ISO}, reads it back, and records
  receipt CountrySource = 2 (manual).
- No ADT, no Mu change, no scan logic.
- *Effort:* about 1 day (INF + keyword read + apply + readback + static tests).
- *Trade-off:* simplest and fully user-controlled. Wrong if the user travels and forgets to
  change it. That is the user's call, made in Windows' own UI.

## Recommendation for the decision

- Variant 1 gives correct behaviour without user action. Variant 2 is the smaller,
  deterministic first step.
- They compose: Variant 2's setting can later act as an override above Variant 1.
- Whichever is chosen, the first transmitting checkpoint is the same: see
  WIFI-FIRST-TRANSMIT.md in the shared notes, and below.

## First transmitting checkpoints (what each needs)

**T1. Active scan** (the smallest transmission: probe requests on channels the CLM allows
active).
- Needs only the country decision, plus the variant implemented.
- Pass: country GET = applied code; active escan returns ≥ the passive BSS count; no DART
  change.
- Nothing else transmits: no association, TX gate closed.

**T2. Association, WPA2-PSK.** Needs from the user:
1. a test access point they control: WPA2-PSK with CCMP. WPA3-only cannot work on this
   firmware (W2 §5); WPA2/WPA3 transition mode is fine.
2. the passphrase typed by the user in Windows' own Wi-Fi UI (flyout or Settings) on the
   guest desktop. It never goes through the bench, files or chat.
3. Location allowed for the Wi-Fi UI while connecting, if Windows hides the list under Deny.
4. confirmation of the AP's client list / DHCP lease, optional.

Driver work before T2: W5.
- TASK_CONNECT: join, wsec, wpa_auth for host 4-way.
- EAPOL through the W4 data path.
- SET_ADD_CIPHER_KEYS → wsec_key.
- Association/link indications.
- Disconnect and roaming refusal.
