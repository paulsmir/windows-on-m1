# Scan-out broker: display instances (ABI v2, 2026-11-13)

Supersedes v1 (commit 201aed63). v2 applies the architect's review in
`investigation/analysis/COMPLETENESS-C6-second-display.md` section 4 (on
`origin/gpu/memory-latency`; nine changes, all accepted) and the operator's
requirement of the same day: **N displays, with this machine's single
external display as data, not structure.** Implements decision D2 (m1n1 owns
the display hardware; the guest drives it through a versioned broker).

Baseline: m1n1 `gpu/c1-brightness` 7fe680d7 (panel broker at offset 0x400 of
the AGX broker page; commands 0-5; results 0-24; capability bits 0-10). The
connector block is modelled and host-tested in
`drivers/apple-extdisplay/common/{include/axd_extconn.h,src/axd_extconn.c}`
(stand-alone: stdint/stdbool/stddef only), the reference the KMD host tests
run against.

## 1. Instances, discovery, versioning

* Every display is a **display instance** with an index `0..N-1`: the
  built-in panel and each external pipe alike. On the MacBook Air M1,
  N = 2 (panel + `dispext0`); later machines publish other counts. Nothing
  in the layout or the model assumes one external display or a fixed
  port-to-pipe mapping; which USB-C port feeds which pipe is per-machine
  data (`AXD_PLATFORM`, generated from the device tree, inside m1n1).
* **Capability.** The panel broker's `REG_CAPABILITIES` gains a 4-bit
  field `CAP_DISPLAY_INSTANCES` in bits 19:16 = N (0 = no instance pages, as
  today; bits 11-15 stay free for the brightness/display-power line). There
  is no "one external display" bit.
* **Pages.** Each instance is its own 4 KiB broker page, published by the
  generated ACPI as one `QWordMemory` resource per instance on the GPU
  device, listed in order by a `_DSD` key (`"apple,display-instance-pages"`
  = the `_CRS` indices of the N resources). The KMD maps only resources the
  key names; today's KMD ignores unknown memory resources (C6 note,
  `interrupt.c:61-77`), so an old KMD with the new ACPI is safe. The
  existing AGX broker page is unchanged (it has no free 0x800 span:
  occupied at 0x100, 0x280, 0x400-0x550, 0x600, 0x700, 0x800-0xb60, 0xc00,
  0xd00, 0xe00, 0xf00).
* **Panel instance.** Instance 0 is the panel: its present block is an
  alias of the panel broker at 0x400 (same state, two decodes), its
  connector block is always CONNECTED with one mode record. The legacy
  window stays for old KMDs; a new KMD uses only instance pages: one code
  path, no panel constants.
* Each page reports `INSTANCE = index | count << 8`; the KMD checks that
  every page agrees with the capability field before using any of them.

## 2. Instance page layout

| Range | Content |
|---|---|
| 0x000-0x1ff | **Present block**: the panel broker's register layout and command set (QUERY, REGISTER_POOL, PRESENT, RELEASE, COMMIT_LAYERS, V3 layer records, scaled-source destination, and DISPLAY_POWER), bound to this instance's coprocessor. Brightness registers (0x140-0x14f) only where the hardware has a backlight (panel); on other instances they refuse access. DISPLAY_POWER registers as on the panel: 0x150 DISPLAY_POWER (rw), 0x154 PANEL_DARK (ro; panel only, reads 0 elsewhere), 0x158-0x15f refused. Bounds (`REG_WIDTH/HEIGHT`, destination and layer rectangles) are the active mode's size. 0x1f0 `LATCH_FLAGS` (ro): bit 0 `NO_SWAP` for the last latched receipt. |
| 0x200-0x3ff | **Connector block** (`axd_extconn.h`), below. |
| 0x400-0x7ff | **EDID window**, read-only, `EDID_LENGTH` bytes (whole 128-byte blocks, max 1024), zero beyond. The panel may publish none. |
| 0x800-0xfff | reserved, reads zero. |

### Connector block

| Offset | Name | Access | Meaning |
|---|---|---|---|
| 0x200 | MAGIC | ro | "AXDC" |
| 0x204 | VERSION | ro | 2 |
| 0x208 | STATE | ro | 0 DISCONNECTED, 1 LINK_PENDING, 2 CONNECTED, 3 LINK_FAILED |
| 0x20c | LINK | ro | port \| pin letter << 8 \| lanes << 16 \| DPCD rate << 24 (0 for the panel) |
| 0x210 | EVENT_SEQ | ro | bumps at every connection change and at guest reset |
| 0x214 | EDID_LENGTH | ro | bytes in the EDID window |
| 0x218 | MODE_COUNT | ro | <= 32 |
| 0x21c | MODE_LIST_SEQ | ro | EVENT_SEQ at which the list was published |
| 0x220 | MODE_SELECT | rw | record shown at MODE_RECORD |
| 0x224 | ACTIVE_MODE | ro | index, or 0xffffffff |
| 0x228-0x247 | MODE_RECORD | ro | width, height, refresh (mHz), pixel clock (kHz), flags (bit 0 preferred), coprocessor timing id, HTotal \| VTotal << 16, ColorId \| bpc << 16 |
| 0x248 | EXPECT_SEQ | rw | the MODE_LIST_SEQ the guest chose from |
| 0x24c | RESULT | ro | result of the last connector command |
| 0x250 | COMMAND | wo | 0x10 SET_MODE |
| 0x254 | INSTANCE | ro | index \| count << 8 |
| 0x258 | CONNECTOR | ro | 1 internal panel, 2 DisplayPort (alt mode, incl. DP-to-HDMI docks), 3 native HDMI port |
| 0x25c | SETTLE_SEQ | ro | bumps when a SET_MODE settles (success or failure) |
| 0x260 | FLAGS | ro | bit 0 HOTPLUG (connection can change at run time) |

The coprocessor's timing records are the source of truth for target modes;
with pixel clock and totals the KMD derives the exact rational refresh and
`TotalSize` Windows needs. EDID is for identity and colorimetry.

## 3. Interrupt

One shared virtual interrupt (today's vINTID 889) for all instances. Each
instance has its own `IRQ_STATUS`/`IRQ_ENABLE` in its present block
(offsets 0x14/0x18, write-1-to-clear as the panel's): bit 0 LATCHED, bit 1
ERROR, bit 2 HOTPLUG, bit 3 MODE_SETTLED, bit 4 NO_SWAP (only together with
LATCHED). The ISR loops over the N instances it mapped, reads and
acknowledges each; dxgkrnl reports MessageNumber 0 for every line anyway, and
a second interrupt resource would break today's KMD resource discovery.

## 4. Commands and results (disjoint from the present block's)

| Result | Meaning |
|---|---|
| 0x40 NO_SINK | not CONNECTED |
| 0x41 MODE_INDEX | MODE_SELECT >= MODE_COUNT |
| 0x42 MODE_STALE | EXPECT_SEQ != MODE_LIST_SEQ |
| 0x43 LINK_DOWN | LINK_FAILED, or the mode change failed in m1n1 |
| 0x44 INVALID_COMMAND | unknown connector command (v1's 0x11 BLANK is withdrawn) |
| 0x45 BUSY | the previous SET_MODE has not settled |
| 0x46 FIXED | SET_MODE on a fixed-mode instance (panel) |

`SET_MODE` returns OK when accepted; the change completes when `SETTLE_SEQ`
bumps and `MODE_SETTLED` is raised, with `ACTIVE_MODE` and `RESULT` final.
CommitVidPn waits for that, bounded, at PASSIVE.

**Blanking and display power** use the present block's DISPLAY_POWER, as
defined for the panel on m1n1 `gpu/b1-display-power` 442f3bb2 (numbers
allocated, semantics pending one review round): capability bit 11; command 6
with argument BLANK or ON staged in register 0x150; BLANK is one clear swap
(no surfaces) completing through the normal receipt and latch, ON is stored
and the next present lights the display; RELEASE while blank is allowed and
resets to ON; refusals INVALID_POOL (unregistered), BUSY (swap pending);
result 25 DISPLAY_BLANK for a present or layer commit while blank. On an
external instance there is no backlight: BLANK only clears the pipe (DP sink
stays linked).

## 5. Lifecycle

* **Per-instance latch and vsync.** Each present block raises LATCHED on
  its own coprocessor's swap completion; the KMD keeps one timeline per
  display with that display's period.
* **Shared pool.** The same pool IPA may be registered in several instances;
  m1n1 maps it into each instance's DARTs. Primaries live in one segment and
  move between targets.
* **Unplug.** STATE -> DISCONNECTED, EDID/modes cleared, ACTIVE_MODE = none,
  pool registration kept. A swap pending at unplug, and every later
  PRESENT/COMMIT_LAYERS, completes with LATCHED | NO_SWAP and
  `LATCH_FLAGS.NO_SWAP` = 1, so the KMD does not count it as a vblank and no
  present waits on a missing monitor. A SET_MODE pending at unplug settles
  with LINK_DOWN.
* **Link failure.** STATE -> LINK_FAILED; retried after HPD drops (alt-mode
  policy). The KMD reports the target disconnected.
* **TDR / KMD stop.** RELEASE on the present block: m1n1 blanks the pipe and
  keeps link and mode; the restarted KMD reads STATE/ACTIVE_MODE.
* **Guest reset.** Guest-written state resets on every instance, link and
  mode stay, EVENT_SEQ bumps and HOTPLUG is raised.
* **HPD through a DP branch device** (dock converters): CONNECTED only with
  at least one mode; until the converter reports a sink the instance stays
  LINK_PENDING (DESIGN 2.7).

## 6. What m1n1 implements (broker owner)

1. Instance pages (one per display) and `CAP_DISPLAY_INSTANCES`; the panel
   instance's present block aliases the panel broker.
2. One `hv_agx_scanout_broker` per external instance, bound to that pipe's
   coprocessor and DARTs, with mode-dependent bounds and `LATCH_FLAGS`.
3. The connector block from `axd_extconn.c` per instance, fed by the alt-mode
   policy (`AXD_PLATFORM` routing, `AxdActTarget`, link result) and the
   coprocessor (EDID via the AV service, timing records).
4. IRQ causes 2-4 on the shared interrupt.

The Mu generator adds the N page resources and the `_DSD` key.

## 7. KMD interface points (C6 note section 4)

Capability probe; EVENT_SEQ/STATE/LINK in the DPC; EDID window read at
PASSIVE with an EVENT_SEQ check before and after; MODE_SELECT/RECORD; SET_MODE
with EXPECT_SEQ and the SETTLE_SEQ wait; each present block through the
existing shared client given its base pointer; ISR acknowledgement of every
instance. Child descriptors come from CONNECTOR and FLAGS (no
internal/external boolean in the KMD).
