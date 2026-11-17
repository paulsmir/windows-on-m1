# What the USB line delivers to the external-display line (TBX)

Short contract, 2026-11-17. It sits on top of the ownership agreement:
- `drv-usb.md` night report;
- `ROADMAP_TO_WINDOWS.md` §7;
- USB `DESIGN.md` 5.4, the mailbox at IPA 0x300020000, GSIV 961.

Each item is marked:
- **DONE**: exists on `usb/u1b-benchint` (USB line's answer, 2026-11-17);
- **NEED**: TBX needs it;
- **NO**: TBX explicitly does not need it.

## A. Inside m1n1 (EL2): this is where the display line lives

| # | Item | Status |
|---|---|---|
| A1 | Per-port snapshot: STATUS, DATA_STATUS (all 32 bits), POWER_STATUS in `port[K].last`. Named bits `HV_TIPD_DATA_USB3` (5) and `HV_TIPD_DATA_DP` (8). | DONE |
| A2 | Names for DATA_STATUS bits 10-11 (DP pin assignment: TBX decodes `((d >> 10) & 3) << 1 \| ((d >> 5) & 1)` → pin letter) | NEED (USB will add; TBX masks raw bits until then) |
| A3 | A change counter per port (`snapshot_seq`, bumped whenever any of the three words changes) that TBX can read from the scanout-service tick without touching the bus | NEED |
| A4 | Alt-mode policy output: for DP enter, a reason-1 PHY_PLAN executed by the USB executor. TBX starts any display action (crossbar, dcpext connect) only after `PHY_RESULT` = done for that `PLAN_SEQ`. TBX needs a non-blocking read of (`PLAN_SEQ`, `PHY_RESULT`, plan mode, flipped) per port. | NEED |
| A5 | Exit ordering: before the executor applies a reason-2 (DP exit) or reason-3 (detach) plan on a port with an active display, it calls `tbx_display_teardown_begin(port)` and polls `tbx_display_teardown_done(port)`, bounded at 200 ms. After the bound it proceeds; TBX then marks the pipe failed and never touches it again until the next DP enter. | NEED (TBX provides the two functions) |
| A6 | Boot adoption: the cold plug's executed mode (port, mode, flipped) is taken by `hv_typec_port_adopt` as a reason-4 plan, so the port driver issues no PHY_REQUEST for it. | NEED (USB API exists; merge order U1b → TBX) |
| A7 | atcphy record mode (TBX b2fe32eb): the USB adapter to `hv_mmio_seq`. A recorded DP link-rate change is split before the TX_CAL_CODE read. Error branches after a failed poll are run by the executor. | USB will do it (next session) |
| A8 | Runtime DP link-rate and lane changes requested by the dcpext firmware (DPTX AP calls SET_LINK_RATE / SET_ACTIVE_LANE_COUNT) run `atcphy_dp_*`, which polls. At runtime TBX submits them as a recorded sequence to the USB executor's queue and answers the AP call when the replay completes. This needs a "DP parameter" request kind beside PHY_PLAN that leaves the mode unchanged, so the executor accepts it while the xHCI window is guest-mapped. | NEED (new, see below) |
| A9 | Only the USB engine touches i2c0 after guest entry; TBX never does. | agreed |

**A8 in detail.** The executor today refuses mode changes while the xHCI
window is mapped. A link-rate change leaves the mode as it is, so TBX asks
for a separate request type: `TYPEC_REQ_DP_PARAM(port, seq-recording)`.
- It is accepted in any state where the plan mode includes DP.
- It is ordered after any pending plan on that port.
- Its result is reported to TBX.

Until it exists, runtime link retraining at the guest stage is out of
scope. The cold plug trains before the guest. A retrain while the guest
runs then fails the pipe: TBX answers the AP call with an error and the
connector goes LinkFailed.

## B. The guest mailbox (0x300020000, GSIV 961, `AppleTypeCPort.sys`)

| # | Item | Status |
|---|---|---|
| B1 | Display data (connection, modes, EDID, hot-plug) in the USB mailbox | NO: it goes through the TBX instance pages (0x300030000) and the scanout vINTID 889 instance bit, to the GPU KMD |
| B2 | `PHY_PLAN` mode values 3 (DP) and 4 (USB3+DP), with the `HOST` / `SUPERSPEED` meanings as in USB DESIGN 5.4. Pin D → `USB3_DP \| HOST \| SUPERSPEED`. Pin C/E with a hub → `DP \| HOST`. | DONE (design) |
| B3 | The port driver never asks for a DP mode on its own: a `PHY_REQUEST` that differs from the plan is refused with code 8 | DONE (design) |
| B4 | A `FLAGS` bit telling the port driver that DP owns lanes, for its UI or diagnostics | optional; not needed by TBX |

## C. What TBX gives back

- **`tbx_display_teardown_begin/done(port)`** (A5).
- **The cold plug's executed mode for A6:** port, mode, flipped, the
  `hpm_*` words it read and their read count.
- **Recorded DP parameter sequences for A8:** from atcphy record mode, the
  same recorder interface as A7.
- **The pipe state per port**, so the alt-mode policy can count failures:
  none, connecting, active, failed.

## PORTABILITY

- **Port numbering and controllers.** Ports, controllers and buses come
  from the ADT on both sides: `hv_usb_pc` discovery, and the TBX pipe rows
  in `display_ext.c`.
- **Controller variants.** The CD321x (I2C) and SN201202x (SPMI) differ
  only in the USB transport. TBX consumes the same three status words.
- **More pipes or ports.** On M1 Pro/Max (two dcpext, three or four ports)
  the port → pipe choice is a TBX table decision. A5 and A8 are per port.
