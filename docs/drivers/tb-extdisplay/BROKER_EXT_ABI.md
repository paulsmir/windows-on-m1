# Scan-out broker: display instances (ABI v2, 2026-11-13)

> **The fixed contract for the first instance is `INSTANCE_PAGE_S1PB.md`
> (2026-12-24). It wins where the two differ (its section 9).** In
> particular, section 1 below is wrong that an old KMD is safe with the new
> ACPI: the GPU driver refuses an unknown memory resource and does not start.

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

## 8. m1n1 implementation plan for S1p (on `gpu/bench-next`, 2026-11-15)

Design only; nothing here is implemented yet. It maps section 6 onto the
bench-next code and splits it into steps that each have one hardware
variable.

### 8.1 What exists to build on

* `struct hv_agx_scanout_broker` is already a plain state struct
  (`hv_agx_scanout_broker.h:249`). A second instance is a second struct,
  with no code changes in the broker itself.
* `struct hv_agx_scanout_service` takes `ops` and `opaque`
  (`hv_agx_scanout_service.h:124-155`). Today every op ignores `opaque` and
  calls the global `display_scanout_*` (`hv_agx_power_mmio.c:640-660`,
  `:815-830`). An external instance gets its own ops table whose `opaque`
  is the pipe's `dcp_ext_t *`.
* `dcp_ext` (S1d) owns the external pipe per instance; `tbx_coldplug`
  (S1f-b) leaves it booted, connected, with a mode set and a frame shown.

### 8.2 Steps

**S1p-a: connector block only (no present).** Build flag
`TBX_INSTANCE_PAGES` (off by default).
* `CAP_DISPLAY_INSTANCES` = 2 in the panel broker's capabilities.
  Instance 0 aliases the panel broker. Instance 1's connector block is
  filled once from the cold-plug record:
  * STATE CONNECTED;
  * LINK = port | 'D' << 8 | lanes << 16 | rate;
  * one MODE_RECORD (the active timing, refresh in mHz from the 16.16
    value, ColorId and bpc from the chosen colour mode);
  * ACTIVE_MODE 0, CONNECTOR 2, EDID_LENGTH 0.
  * FLAGS HOTPLUG. Correction 2026-11-17: the model sets it for every
    external instance. S1p-a raises no hot-plug event, but the flag tells
    the KMD that the target can change.
  * Implemented as host model `axd_coldplug.c` (`AxdExtConnFromColdplug`).
    The iBoot list has no totals, so HTotal/VTotal are the active size (the
    model's lower bound) and PixelClockKHz is 0 (unknown).
* Present commands on instance 1 return INVALID_COMMAND.
* Model: the `axd_extconn.c` host model, with a new host test that feeds
  it the cold-plug record and compares the page bytes.

**S1p-b: present block on instance 1.**
* A second broker plus service with `ext_scanout_ops`, implemented with
  `dcp_ext` and the pipe's iBoot interface:

  | Op | Implementation |
  |---|---|
  | `map` / `unmap` | the pipe's two DARTs (`dart-dcpext`, `dart-dispext0`) |
  | `reserve_iova` / `free_iova` | a per-instance IOVA range above the cold-plug framebuffer |
  | `present_begin` / `present_poll` | `dcp_ib_swap_async_begin` / poll on the pipe's iBoot |
  | `present_latch_poll` | "swap applied", because the iBoot frontend has no D589 latch (see below) |
  | quiesce (RELEASE) | per-pipe surface selection (ROADMAP section 5): the cold-plug frame, otherwise one clear swap |

* **Limitation to measure:** LATCHED on an iBoot pipe means "swap
  applied", not "first scanned frame". The KMD's vsync for target 1 is
  only as good as that. The S1p-b run measures the applied-to-applied
  period against the mode's refresh.

**S1p stand-in without a guest.**
* Proxy op `P_TBX_INSTANCE_MMIO` (0x1407, built only with the flag). It
  forwards (instance, offset, value, is_write) to that instance's page
  decoder, the same function the HV trap will call.
* The Python stand-in drives this op through the section 7 sequence:
  capability, INSTANCE agreement, connector read, pool register, present a
  pattern, LATCHED count and period, RELEASE.
* There is no guest, so no HV trap or vINTID delivery is exercised. Those
  start with S2a.

### 8.3 Open points for the architect

1. **Guest IPA of the instance pages.** It must be agreed with the Mu
   generator owner (one `QWordMemory` per instance plus the `_DSD` key).
   Not chosen here: no free span is known to me in the current IPA map.
2. **Whether S1p-a's connector block may come from the cold-plug record.**
   The alternative is waiting for the alt-mode policy (`axd_altmode`). The
   record is the proven path, and the policy owns hot plug later.
3. **Per-pipe release state in `display.c`** (ROADMAP section 5). It
   touches PD-1's code, so the broker owner decides the shape.

### 8.4 PORTABILITY

* The instance count, port → pipe mapping and DART names come from the
  ADT (`display_ext.c` pipe rows, `AXD_PLATFORM`).
* The link budget and timing choice are pure functions of trained lanes,
  rate and the firmware's timing list (`tbx_coldplug_plan.c`), with no
  J313 literals.
* The `bpp × 3/4` wire rule is a DCP colour-mode fact measured on
  t8103/dcpext (EXP2477). It must be re-measured on other DCP firmware
  before reuse.

### 8.5 Per-pipe broker contract after S1m (2026-11-17)

S1m (`S1M_MIRROR.md`) built most of what an external broker instance
needs on the m1n1 side. This section fixes the contract so that the S1p-b
instance reuses those pieces rather than duplicating them.

* **One owner per pipe, one tick.**
  * Everything for external pipe k runs from the scanout-service tick,
    inside the broker lock, after the panel service step.
  * Per tick it does at most:
    * one AFK poll, or one swap poll plus the DPTX port's pending calls;
    * one 2 MiB map or unmap per DART pair;
    * one swap start.
  * Nothing runs in the MMIO trap path.
  * The panel's service state is only read.
* **Ops of instance k** (S1p-b `ext_scanout_ops`, `opaque` = the pipe's
  `dcp_ext_t *`):

  | Op | S1m piece |
  |---|---|
  | `reserve_iova` | `find_iova`: one range free in both DARTs |
  | `map` / `unmap` | `map_both` / `unmap_both` (dart-dispext0 first on map, last on unmap) |
  | `present_begin` / `present_poll` | `swap_start` / `swap_poll` (iBoot async, DPTX calls served while pending) |
  | `present_latch_poll` | "applied" (iBoot has no D589 latch; see 8.2) |
  | `quiesce_begin` / `quiesce_poll` | swap to the pipe's own surface (GOP or the cold-plug frame), then unmap after it applied |
  | pump | `afk_epic_work` while no command is in flight |

* **Pool sharing between instances.** An instance may map the panel's
  registered pool (clone / mirror) or its own pool (extend). In both cases:
  * it maps only after the owning service finished mapping;
  * it unmaps only when neither its shown nor its in-flight surface lies in
    that pool.
* **Release and emergency per pipe.**
  * RELEASE and A1 EMERGENCY of the panel service move every external
    instance to its own surface.
  * The panel's PD-1/A1 code does not change. The external instances
    follow the panel service's state, which they read and never write.
  * This answers open point 3 of 8.3 without touching `display.c`: no
    per-pipe state is added to PD-1.
* **Failure.** A pump error stops instance k for good:
  * no unmap (firmware may still scan);
  * no swap;
  * connector STATE moves to an error value, so the KMD reports the target
    disconnected;
  * recovery is a reboot.
* **Still open.**
  * 8.3 point 1 (instance page IPA).
  * The vINTID choice (KMD_SECOND_TARGET.md §8, recommendation: shared line
    with an instance mask).
