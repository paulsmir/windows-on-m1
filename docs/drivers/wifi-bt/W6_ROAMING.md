# W6: firmware re-association under WiFiCx (design note)

**Status:** design only.
- Known-good package: AppleBcmWlan 0.1.20.0. W5 pass list read twice: EXP2553, EXP2554.
- No identifiers in this note: counts, channels, bands, codes and milliseconds only.

## 1. Observed contract (hardware traces)

| Run | Package | Joined | Firmware move | New-BSS outcome |
|---|---|---|---|---|
| EXP2547 | 0.1.17.0 | 2.4 GHz ch 6 | new M1 from 1881 ms (not traced as events then) | deauth reason 15 at 5892 ms |
| EXP2549 | 0.1.18.0 (roam_off 1) | 2.4 GHz ch 6 | ROAM_START 8421 → ROAM_PREP 8453 (other BSS) → AUTH/LINK/REASSOC 8501 (5 GHz ch 100, 80 MHz) → ROAM 8563, reason 19 | M1 8516 / 9522 / 10520 / 11514; Windows' M2 at 11514; deauth reason 15 at 12525 |
| EXP2551 | 0.1.19.0 (+ wnm 0, bit 19 clear) | 2.4 GHz ch 6 | ROAM_START 1683 → ROAM_PREP 1736 → AUTH/LINK/REASSOC 1774–1778 → ROAM 1790, reason 19 | M1 1790 / 2777 / 3786 / 4794; M2 4818; deauth reason 15 at 5787 |
| EXP2553/2554 | 0.1.20.0 | 2.4 GHz ch 6 (one candidate) | none in 123.8 s | W5 pass list: ping 4/4 ×4, clean disconnect |

**Timing budget.**
- **Firmware's own move:** from ROAM_START to the new association takes about 80–100 ms.
- **The new BSS's patience:** it sends M1 four times about 1 s apart and deauthenticates about 1 s after the last. So about **4 s from the first M1 to the deauth**.
- **Windows:** in both runs it answered only the 4th M1, with no handshake context for a BSS it never chose.
- **Whatever the host must do to own the new association has to finish inside ~3 s.** That includes a WDI association result with the request/response IEs and a key reset.

**What does not stop it** (each with read-back):
- `roam_off` 1 (brcmfmac roamoff profile): RoamOffReadback 1.
- `wnm` 0: WnmReadback 0, our association request's bit 19 clear.

**What avoided it:** in EXP2553/2554 the same join on the same BSS held for 123.8 s twice, with no roam-class event. EXP2547–2551 all ran before 16:00Z. The trigger is therefore conditional: time, AP state, or the 5 GHz BSS's state.

**Reason 19** is not defined in any local source. brcmfmac `fweh.h:145-158` stops at 10.

## 2. Contract (WDK headers and Learn, read 2026-11-16)

**Adapter-initiated roaming is not allowed:**
- NDIS_STATUS_WDI_INDICATION_DISASSOCIATION: "The port must not trigger a roam on its own." Before the indication, "the port must clear the state associated with this peer."
- Roaming is host-driven:
  - ROAMING_NEEDED: "the host may trigger a roam scan and/or a roam operation";
  - OID_WDI_TASK_ROAM: the host "requests that the adapter tries to roam", with a preferred BSS list; normal execution time 10 s;
  - ROAM_COMPLETE: "completion of OID_WDI_TASK_ROAM", no payload.
- **No indication reports a roam the adapter made by itself.**

**Related fields:**
- WDI_TLV_STATION_CAPABILITIES has a UINT8 field: "whether the adapter may attempt association to a BSSID that is not specified in the Preferred BSSID list during a Station connect." It is about connect, not roam. Ours is 0.
- ASSOCIATION_PARAMETERS_REQUEST and OID_WDI_SET_ASSOCIATION_PARAMETERS (1 s) let the adapter ask for per-BSSID parameters (e.g. a PMKID). The host answers only when it has them.
- **802.11v belongs to the host** (TlvGenerated_.hpp):
  - interface capability `BSSTransitionSupported` ("supports BSS Transition frames"), ours FALSE;
  - connect setting `BSSTransitionSupported` decides bit 19;
  - `RoamTrigger` names the AP's BSS Transition Request.

**DISASSOCIATION reasons** (WDI_ASSOC_STATUS, Learn):
- ROAMING_BETTER_AP_FOUND 10;
- ROAMING_ASSOCIATION_LOST 11;
- ROAMING_LOW_LINK_QUALITY 15;
- DISASSOCIATED_BY_HOST 7.
- Learn states no reconnect behaviour for any value.

## 3. Options and the decision

**Recommended end state: O3, with O2 as the interim guard.**
- **Prevent autonomous moves (O3).** This is the only form that satisfies "must not trigger a roam on its own". On top of it, W6 implements host roaming properly:
  - ROAMING_NEEDED on link-quality loss: a host-tested RSSI/beacon-loss rule with a measured threshold;
  - OID_WDI_TASK_ROAM: a join to the host's chosen BSS, then the association result, then ROAM_COMPLETE;
  - 802.11v through Windows (BTM frames to the host) before `BSSTransitionSupported` is ever claimed.
- **Until O3's control is named,** O2 makes an unpreventable move fail cleanly and quickly instead of after 4 s of a dead link.

| Option | Conformance | Timing vs. the ~4 s M1 window | Cost | Verdict |
|---|---|---|---|---|
| **O1.** On ROAM_START/REASSOC to another BSS, indicate ROAMING_NEEDED; complete Windows' TASK_ROAM against the association the firmware already made | Weak. Learn: the port must not roam on its own; TASK_ROAM asks the adapter to roam, and completing it with a fait accompli is not described. If Windows' list lacks the firmware's BSS, or Windows picks another, the adapter must re-join elsewhere and the firmware may move again | Poor. The host "may trigger a roam scan" first (seconds); a full scan alone can exceed the 4 s | Large: TASK_ROAM parse/complete, result for the new BSS from assoc_info, key/peer reset, abort path ("must be followed by a dot11 reset") | No |
| **O2.** On a confirmed firmware move to another BSS: disassociate the firmware (C_DISASSOC), clear peer state, indicate DISASSOCIATION with ROAMING_BETTER_AP_FOUND (10). Windows' own reconnect logic decides what next | Conformant: a network-side event reported as a disassociation, peer state cleared first. The move itself still violated the rule; this only stops the adapter from presenting an association Windows never made | Good. Detection at ROAM (or REASSOC with the other-BSS flag) is ~100 ms after ROAM_START; the outage is Windows' reconnect time | Small: the trace and other-BSS comparison already exist (0.1.18.0); add an event → WLAN_WORK_LINKDOWN path with reason 10; a host-tested rule "move = REASSOC/ROAM status 0 with an address ≠ joined" | **Interim guard.** Loop risk if Windows reconnects to the BSS the firmware leaves again. Bound it with a receipt and a count |
| **O3.** Keep the firmware from moving (the control that `roam_off` and `wnm` do not cover) | Fully conformant (the port does not roam on its own) | n/a (nothing to race) | Needs the control's name and value: vendor headers | **End state** |

**O4 (claim the out-of-list capability and let the firmware choose) is rejected.** That field is about connect only, and still does not license roaming.

**One more source-backed lever, tied to the connect path: B (0.1.20.0).** For multi-candidate connects (Windows' own flyout), try the firmware-preferred band first. This removes the reason to move whenever the 5 GHz BSS is offered. API/profile connects pass one candidate (EXP2553/2554: ConnHostBss 1), so B cannot act there.

## 4. What the vendor headers would settle

The bcmdhd / Infineon `wlioctl.h`, `wlioctl_defs.h` and `bcmevent.h` need the user's permission to download. Each fact below replaces a hypothesis here:

1. **The name of roam reason 19** (WLC_E_REASON_*). It tells whether the move is a band steer, a firmware-internal "better band" logic, an AP request handled outside WNM, or something else.
2. **The control for that path:**
   - `roam_prof` layout and its flags (macOS strings: WL_ROAM_FIND_HIGHER_BAND_ONLY, WL_ROAM_PROF_LAZY, per-band trigger/delta);
   - `wnm_bsstrans_resp` policy values and `wnm_bsstrans_rej`;
   - any band-steer / "roam scan on join" iovar;
   - the WLC_SET_BAND / `band` ioctl, for a band lock as a fallback.
3. **The `wnm` bit layout.** It turns 0.1.19.0's "0 = all off" hypothesis into a fact. The read-back already showed 5 → 0 (EXP2551).
4. **The ROAM_PREP / ROAM_START reason fields and status codes**, so O2's "move" rule matches the firmware's contract exactly, not only the observed pattern.
5. **The meaning of the msgbuf TX_STATUS code.** It settles whether TxStatusNonZero means "not delivered over the air", needed for W6's link-quality rule.

**macOS reference (strings only; values not recoverable).** It sets `roam_off`, `roam_prof`, `join_pref` (per-band boosts), `wnm_bsstrans_resp`, `wnm_bsstrans_rej`, `wnm_bsstrans_roamthrottle`. So the controls exist on this firmware family and are driven by the host.

## Portability (M2..M5)

- **Chip-independent:**
  - the move detection (event type + status + "address ≠ joined");
  - the WDI handling (O2 now, TASK_ROAM later);
  - the firmware event numbers (fweh.h).
- **Per-chip/firmware table entries, not code:**
  - the steering control and its value (O3);
  - reason 19's name;
  - the roam_prof layout version (cf. join_ver / scan_ver handling).
- **Policy, not chip data:** the join-preference boost (+8 dB for 5 GHz, brcmfmac default). Keep it in one constant (BCM_JOINPREF_5G_BOOST) shared by connect ordering and any future roam scoring.
