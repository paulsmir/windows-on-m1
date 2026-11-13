# Scan-out broker extension: external display pipe (proposal v1, 2026-11-13)

Implements architect decision D2: m1n1 owns `dcpext`, the crossbar, the ATC DP
PHY and the DPTX callbacks; the guest drives the external pipe through a
versioned, capability-gated extension of the existing scan-out broker. Not
implemented in m1n1 yet; the connector block is modelled and tested in
`drivers/apple-extdisplay/common/{include/axd_extconn.h,src/axd_extconn.c}`.

Baseline read: m1n1 `gpu/c1-brightness` 7fe680d7
(`src/hv_agx_scanout_broker.h`: window at offset 0x400 of the AGX broker
page, size 0x150 with brightness; commands 0-5; results 0-24; capability
bits 0-10).

## 1. Discovery and versioning

* New capability bit in the **panel** broker's `REG_CAPABILITIES`:
  `CAP_EXTERNAL_PIPE = 1 << 16`. Bits 11-15 are left for the brightness /
  display-power family now in flight, so the two lines version independently.
* With the bit set, the panel broker decodes one new read-only register,
  `REG_EXT_WINDOW` (u32, offset of the external instance inside the broker
  page), placed by the broker owner at the first free offset after the
  display-power registers. Without the bit the offset refuses access exactly
  as today, and the external window does not decode at all: a guest that does
  not know the extension sees no change, byte for byte.
* The external instance has its own magic `"AGXE"` (0x45584741) at offset 0
  and its own `REG_ABI_VERSION` = 1 for this extension.

## 2. External instance layout

| Range | Content |
|---|---|
| 0x000-0x1ff | **Present block**: the panel broker's register layout and command set (QUERY, REGISTER_POOL, PRESENT, RELEASE, COMMIT_LAYERS; V3 layer records; CAP_SCALED_SOURCE destination rectangle), bound to `dcpext`. Brightness registers are absent (external monitors are not driven by the panel backlight). Its own pool registration, sequences, receipts and `REG_NEGOTIATED`. |
| 0x200-0x3ff | **Connector block** (`axd_extconn.h`): MAGIC "AXDC", VERSION, STATE, LINK, EVENT_SEQ, EDID_LENGTH, MODE_COUNT, MODE_LIST_SEQ, MODE_SELECT (rw), ACTIVE_MODE, MODE_RECORD (32 B), EXPECT_SEQ (rw), RESULT, COMMAND (wo). |
| 0x400-0x7ff | **EDID window**, read-only, `EDID_LENGTH` bytes (whole 128-byte blocks, max 1024), zero beyond. |

Panel constants of the present block become mode-dependent: `REG_WIDTH` /
`REG_HEIGHT` and the destination bounds of `DEST_*` / layer records are the
active mode's size; the 2x up / 0.5x down scaling rule and the 32x32 minimum
stay. PRESENT/COMMIT_LAYERS is refused with `NO_SINK` (0x40) while the
connector is LINK_PENDING or LINK_FAILED, or CONNECTED without an active
mode; while DISCONNECTED it completes without a swap (section 5).

## 3. Connector state, events, modes

* `STATE`: 0 DISCONNECTED, 1 LINK_PENDING (alt mode entered, DCPEXT
  training), 2 CONNECTED (EDID and modes valid), 3 LINK_FAILED.
* `LINK` = port | pin letter << 8 | lanes << 16 | DPCD rate code << 24.
* Every state change increments `EVENT_SEQ` and raises `IRQ_STATUS` bit 2
  (`IRQ_HOTPLUG`) of the external instance on the broker's existing interrupt
  line. The KMD reads STATE and turns it into `DxgkCbIndicateChildStatus`.
* Modes: `MODE_COUNT` (<= 32) records selected through `MODE_SELECT`:
  width, height, refresh (mHz), pixel clock (kHz), flags (bit 0 preferred),
  DCP timing id. `MODE_LIST_SEQ` names the list; `SET_MODE` (0x10) must carry
  it in `EXPECT_SEQ`, so a hot-plug between the guest's choice and the
  command cannot apply a mode from the old sink (`MODE_STALE` 0x42).
* Different display scales: the mode list comes from the DCP (EDID); the KMD
  may additionally offer scaled sizes for the active mode through the present
  block's scaled source within the 2x / 0.5x rule, as for the panel's 11
  sizes. Windows' DPI scale is OS policy and needs nothing from the broker.

## 4. Commands and results (ranges disjoint from the panel broker)

| Command | Meaning |
|---|---|
| 0x10 SET_MODE | program `Modes[MODE_SELECT].DcpId` on `dcpext`; OK = accepted, `ACTIVE_MODE` updates when m1n1 completes |
| 0x11 BLANK | swap with no layers, keep the link and the mode |

| Result | Meaning |
|---|---|
| 0x40 NO_SINK | not CONNECTED |
| 0x41 MODE_INDEX | `MODE_SELECT` >= `MODE_COUNT` |
| 0x42 MODE_STALE | `EXPECT_SEQ` != `MODE_LIST_SEQ` |
| 0x43 LINK_DOWN | LINK_FAILED, or the action failed in m1n1 |
| 0x44 INVALID_COMMAND | unknown connector command |
| 0x45 BUSY | the previous connector action is not finished |

Every command leaves exactly one result; no command touches hardware unless
it returns OK.

## 5. Lifecycle contracts (D2 conditions)

* **Unplug**: STATE -> DISCONNECTED, EDID/modes cleared, `ACTIVE_MODE` =
  none, pool registration kept. A PRESENT/COMMIT_LAYERS to a disconnected
  target completes with an immediate receipt and no DCP swap (so DWM never
  waits on a missing monitor); the KMD removes the target after the event.
* **Link failure**: STATE -> LINK_FAILED; retried only after HPD drops (alt
  mode policy) - the KMD reports the target disconnected.
* **TDR / KMD stop**: the guest issues RELEASE on the external present block
  -> m1n1 blanks the pipe (no layers) and keeps link and mode; the restarted
  KMD reads STATE/ACTIVE_MODE and re-registers its pool.
* **Guest reset (VM restart)**: m1n1 resets both blocks' guest-written state
  (`AxdExtConnGuestReset`, present block to UNREGISTERED after blanking),
  keeps the link, and bumps `EVENT_SEQ` with `IRQ_HOTPLUG` so the new KMD
  starts from a fresh event.
* **Guest loss with lanes in DP** (hypervisor shutdown or panic path): m1n1
  releases DPTX and the crossbar; the PHY change back to USB still waits
  for the xHCI mapping to be gone (USB session contract).

## 6. What m1n1 must implement (owner: broker / m1n1)

1. A second `hv_agx_scanout_broker` instance bound to `dcpext` + `dart-dcpext`
   / `dart-dispext0`, with mode-dependent bounds.
2. The connector block from `axd_extconn.c`, fed by the alt-mode policy
   (`AxdActTarget`, link result) and the DCP (EDID via the AV service, modes
   via IOMFB timing elements or the iBoot `getTimingModes` path).
3. `CAP_EXTERNAL_PIPE` and `REG_EXT_WINDOW` in the panel broker.
4. IRQ bit 2 on the existing broker interrupt.

## 7. What the KMD needs (C6, GPU side)

Second source and child (`D3DKMDT_VOT_DISPLAYPORT_EXTERNAL`,
`HpdAwarenessInterruptible`), child status from `STATE` on `IRQ_HOTPLUG`,
`DxgkDdiQueryDeviceDescriptor` from the EDID window, VidPN modes from the mode
records (plus scaled sizes), commit = `SET_MODE` with `EXPECT_SEQ`, presents
of source 1 through the external present block.
