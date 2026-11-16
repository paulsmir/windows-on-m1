# W6: host-driven roaming — implementation plan

Design basis: `W6_ROAMING.md` (decision: O3 end state, O2 interim guard, O1 rejected). This note turns it into ordered, separately testable packages. Each package is one commit, has its own host tests and receipts, and gets its own preregistered hardware checkpoint. None is mixed into a diagnostic build.

## Sources

- **Learn:**
  - `NDIS_STATUS_WDI_INDICATION_ROAMING_NEEDED`: "the host may trigger a roam scan and/or a roam operation";
  - `OID_WDI_TASK_ROAM`: preferred BSS list, normal execution time 10 s; ROAM_COMPLETE has no payload;
  - DISASSOCIATION: "The port must not trigger a roam on its own";
  - LINK_STATE_CHANGE: quality threshold 5, read 2026-11-17.
- **WDK headers:** `TlvGenerated_.hpp` (`WDI_TASK_ROAM_PARAMETERS`, `WDI_INDICATION_ROAMING_NEEDED_PARAMETERS`), `dot11wificxtypes.hpp` (`WDI_SCAN_TRIGGER_ROAM` 3, `_FAST_ROAM` 6).
- **brcmfmac:**
  - `brcmf_dongle_roam`, `brcmf_bss_roaming_done` (the firmware-roam path we do not use);
  - `brcmf_cfg80211_connect` (the join reused for a host roam).
- **Measured:**
  - EXP2547/2551: a firmware move with the roam engine at its default;
  - EXP2565–73: every off-channel dwell kills the station flowring;
  - 0.1.33.0 receipts `WlanFwMoves*`.

## Ownership

- **Windows** decides when and where to roam. It receives ROAMING_NEEDED, scans with trigger ROAM/FAST_ROAM, and sends TASK_ROAM.
- **The driver:**
  - detects link degradation;
  - executes TASK_ROAM as a join to Windows' choice;
  - keeps the firmware from moving by itself (`roam_off` 1 now; O3 control later);
  - cleans up any move the firmware makes anyway (O2).
- **Firmware:** association, keys, the data path. Roam engine off.

## Packages, in order

### R1. O2 guard: fail a firmware move cleanly

**Trigger.** `bcm_fw_move_class` = 1 (ROAM or REASSOC, status 0) with an address ≠ the joined BSSID. 0.1.33.0 already counts this as `WlanFwMoveOther`.

**Action**, on the worker:
1. C_DISASSOC;
2. `WlanDropPeer`: flows, keys, RX hold;
3. DISASSOCIATION with `WDI_ASSOC_STATUS_ROAMING_BETTER_AP_FOUND`.

Windows' own reconnect logic decides what happens next.

**Loop bound.** At most 3 O2 actions per 5 min; after that, report receipts only. Receipts `WlanO2Moves` and `WlanO2Suppressed`.

**Host tests:** the move rule (same BSS: no action; other BSS: action; status ≠ 0: no action) and the loop bound.

**Checkpoint.** Run with `RoamEngine` = 1 (0.1.33.0 key), where firmware moves are likely. Expected: a move followed within 200 ms by DISASSOCIATION, then a Windows reconnect, with no 4-way deadlock (the EXP2547 pattern).

### R2. ROAMING_NEEDED from link quality

**Input.** The 0.1.34.0 link samples, every 2 s: RSSI → quality, TX failures and retries from `sta_info`.

**Rule** (host-tested, thresholds are receipts first, then fixed from bench data):
- RSSI below −75 dBm (the brcmfmac `WL_ROAM_TRIGGER_LEVEL`, already sent as ROAM_TRIGGER) for 3 consecutive samples; or
- TX failures over 50 % of TX in a 6 s window with at least 20 frames;
- at most one indication per 30 s.

**Indication.** ROAMING_NEEDED with `WDI_ASSOC_STATUS_ROAMING_ASSOCIATION_LOST` or the quality reason the header offers. The exact reason enum is chosen from `TlvGenerated_.hpp` at implementation time.

**Checkpoint.** Attenuate or walk away; expect ROAMING_NEEDED, then a Windows ROAM-trigger scan.
- With the 0.1.36.0 guard on, that scan is a full scan followed by a flowring refresh (G2), because its trigger is ROAM/FAST_ROAM.

### R3. OID_WDI_TASK_ROAM

**Parse** the preferred BSS list, as TASK_CONNECT does (`WlanDoConnect`'s BSS list, join order).

**Execute**, on the worker:
1. disassociate the current BSS: C_DISASSOC, `WlanDropPeer`, flows deleted;
2. join the first acceptable BSS of Windows' list with the same join path;
3. ASSOCIATION_RESULT per attempt, then ROAM_COMPLETE.

This is a break-before-make roam. A reassociation request (make-before-break, `join` to a new BSSID while associated) is a later optimisation, once its firmware behaviour is measured.

**Budget.** 10 s normal execution time. The join already bounds its attempt time.

**Abort.** TASK_ABORT ends the attempt; Learn requires a dot11 reset afterwards, which already exists (`WLAN_WORK_RESET`).

**Keys.** A new PTK/GTK comes from Windows' 4-way after the association result, as on connect. The 0.1.17.0 M4 hold and 0.1.23.0 RX hold apply unchanged.

**Capability.** Advertise roam support only when R3 lands. Today's capabilities do not claim it, so Windows reconnects instead of roaming.

**Checkpoint.** Two APs with the same SSID: Windows-initiated roam, ROAM_COMPLETE, 4-way, ping continuity (outage measured).

### R4. 802.11v BTM through Windows

- `BSSTransitionSupported` from the connect parameters is already honoured (ext-cap bit 19).
- BTM requests are frames Windows handles.
- The driver passes the action frames up and down. Firmware `wnm` stays 0 (0.1.19.0).
- This needs the action-frame RX/TX path, which is a separate rung.

### R5. O3: firmware cannot move at all

- Needs the steering control's name and value: the vendor headers, whose download is pending the user's permission.
- When it is named: a package that sets it, plus a receipt proving no `WlanFwMoves` over a soak.
- R1 stays as the net.

## Dependencies and order

1. **R1 first.** It needs nothing new and turns the worst observed failure (EXP2547) into a clean reconnect.
2. **R2 and R3 together.** ROAMING_NEEDED without TASK_ROAM support only triggers Windows reconnects, which is still better than a dead link.
3. **The flowring root cause** (open) affects every roam scan. Until it is fixed, the 0.1.36.0 G2 refresh must be on whenever R2 is on.

## Portability (M2..M5)

- The move rule, link-quality rule and loop bound are common code, OS- and chip-independent.
- The firmware event numbers (ROAM 19, REASSOC 9, ROAM_PREP 32, ROAM_START 37) are the brcmfmac set shared by msgbuf parts.
- The O3 control is per firmware family and goes in a table keyed by the firmware version string once known.
