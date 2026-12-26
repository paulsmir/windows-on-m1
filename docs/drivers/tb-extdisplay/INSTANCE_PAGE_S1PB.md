# Instance page S1p-b: the contract between m1n1, Mu and the KMD (2026-12-24)

This is the fixed contract for the first external display that Windows
drives itself (one full-graphics adapter, two sources, two targets). It
completes `BROKER_EXT_ABI.md` (register layout, ABI v2). Where the two
differ, this file wins; section 9 lists the differences.

Status: m1n1 code (`tbx/v3-instance`, `TBX_INSTANCE_PAGES=1`), KMD side
(`tbx/kmd-ext-3119`) and Mu patch (`mu/`) are written and tested on the
host. Nothing here has run on hardware.

## 1. Sources read

| Layer | Source | Fact used |
|---|---|---|
| m1n1 | `hv_agx_scanout_broker.c`, `hv_agx_scanout_service.c` | the panel's register block, receipts, state machine; every bound is the constant 2560x1600 |
| m1n1 | `hv_agx_power_mmio.c` | page trap under `broker_lock`; service tick at 1 kHz; vINTID 889 injection |
| m1n1 | `tbx_coldplug.c`, `tbx_mirror.c`, `dcp_ext.c` | pipe left running with one mode; IOVA rule; iBoot asynchronous swap |
| KMD | `display_targets_windows.c`, `display_targets_vidpn_windows.c`, `apple_agx_scanout.c` (branch `tbx/kmd-ext-3119`) | what the driver reads, writes and waits for |
| KMD | `lifecycle.c` `AdmissionG3FirmwareResourcesPresent`, `backend_platform_windows.c` `AdmissionPlatformValidateResources` | both refuse an unknown memory resource |
| Mu | `J313AppleAgxAbiAdmission.asl.inc` at 95263b9785 | AGX0 `_CRS` with two templates, `LREG` read of the broker page |

## 2. Address, size, presence

| Item | Value |
|---|---|
| Base (guest physical) | `0x300030000` |
| Size | `0x10000`, one trapped range |
| Stride | `0x4000`; external instance k (k >= 1) is at base + (k - 1) * stride |
| Panel | instance 0, no page here; it stays at the AGX broker page + 0x400 |
| Used neighbours | `0x300010000` ANS broker, `0x300020000` USB mailbox, `0x300040000` CPPC |

**Presence has one source: the panel broker's `REG_CAPABILITIES`
(`0x300000408`), bits 19:16 = N.** N counts the panel. N = 0 is today.

* m1n1 sets N = 2 only when the build has `TBX_INSTANCE_PAGES=1` and the
  boot-time cold plug reached DONE. Otherwise the bits stay 0 and the range
  is not trapped.
* Mu adds the memory resource to AGX0 `_CRS` only when N >= 2 (section 7).
* The trap is one more stage-2 operation. It is declared in
  `hv_launch_budget.h`, so the launch contract still fits.
* The KMD reads the capability word before it maps the range. It uses the pages only with the registry switch, the resource, and
  N equal to the count in the page's INSTANCE register.

So an absent page is exactly today's behaviour in every mix of versions,
and no layer touches an untrapped address.

Inside the range the decoder is total: an unknown offset, an unused
instance or a wrong width reads 0 and ignores writes. A guest access never
faults.

## 3. Versions

* Present block: MAGIC "AGXS", ABI 2.
* Connector block: MAGIC "AXDC", VERSION 2. The register layout of
  `BROKER_EXT_ABI.md` section 2 is unchanged, so the version is unchanged.
* A reader that finds another magic or version uses the panel only.
* New registers go into reserved space (which reads 0). A change of meaning
  raises VERSION.

## 4. What the guest may write

| Register | Use |
|---|---|
| 0x14 IRQ_STATUS | write 1 to clear |
| 0x18 IRQ_ENABLE | causes 0-4 |
| 0x60-0xa4 staging, 0x98 COMMAND | REGISTER_POOL, PRESENT, RELEASE, QUERY |
| 0x220 MODE_SELECT, 0x248 EXPECT_SEQ, 0x250 COMMAND | mode record window, SET_MODE |

Everything else is read-only.

## 5. Connector: state, modes, EDID

* **State.** CONNECTED after a cold plug that reached DONE. LINK_FAILED
  after a coprocessor failure (section 8). There is no unplug event yet:
  the port policy is not in m1n1.
* **Modes.** The coprocessor's timing list comes from the monitor's EDID
  (EXP2477: 45 timings, 16 colour modes). S1p-b publishes **one** record,
  the mode the cold plug set, marked preferred and active.
  Reason: `SET_MODE` on iBoot is a blocking exchange, and the tick that
  owns the pipe may not block. Windows must not be offered a mode that
  cannot be set.
* **SET_MODE** (0x10) with that record and the right EXPECT_SEQ settles at
  once: OK, SETTLE_SEQ + 1, MODE_SETTLED. Any other request gets the result
  code of the ABI. The KMD needs no SET_MODE for this version.
* **Totals and pixel clock.** The iBoot list has none. HTotal/VTotal are
  the active size and PixelClockKHz is 0 = unknown; the KMD derives them.
* **EDID.** EDID_LENGTH = 0. The path from the coprocessor to raw EDID
  bytes is not known, and no EDID is invented. Windows then shows a generic
  monitor with the driver's mode list.

## 6. Swap, latch, vsync, interrupt

* **Pool.** The instance registers the panel's pool: same IPA, same size,
  after the panel's registration finished. Any other range is refused
  (UNMAPPED). m1n1 takes the physical base from the panel service and does
  not walk the pages again.
* **Time to register.** The panel service moves 256 KiB per tick. For the
  312 MiB pool of today (0x18000000 - 0x4000000 - 0x800000) and three
  passes that is about 3.7 s, and the KMD waits 2 s. The instance service
  moves 2 MiB per tick: 3 x 156 ticks, about 0.5 s. RELEASE needs 2 x 156
  ticks, about 0.3 s, and the KMD waits 1 s.
* **PRESENT.** BGRA8888 or RGBA8888, stride a multiple of 64, offset
  aligned to 64 KiB. Source and destination bounds are the active mode, not
  the panel. One swap in flight; the next PRESENT is refused BUSY until the
  latch.
* **CAP_FIXED_J313** stays set because the client requires it. On an
  instance it promises only the linear 32-bit formats. The size comes from
  the mode record.
* **LATCHED means "swap applied"** on this pipe: the iBoot interface has no
  scan-out latch event. The KMD restarts its software vsync grid at each
  latch and reports the periods between flips itself. To measure on
  hardware: the latch period under a continuous flip load against the
  mode's refresh.
* **Interrupt.** Shared vINTID 889. Causes: 0 LATCHED, 1 ERROR, 2 HOTPLUG,
  3 MODE_SETTLED, 4 NO_SWAP. Each cause makes its own edge, so a HOTPLUG
  that arrives while LATCHED is being served is not lost. m1n1 makes at
  most one injection per tick for the panel and the instances together, and
  none while 889 is still pending or active in a list register.

## 7. Mu

Build flag `J313_AGX_DISPLAY_INSTANCES` (default FALSE: byte-identical
tables). With the flag, `_CRS` reads the capability word and, only for
N >= 2, appends one `QWordMemory` (base and size of section 2).

The condition matters. The standing driver refuses an unknown memory
resource in two places, so an unconditional entry would stop the GPU
driver from starting. With the condition, a Mu image with the flag behaves
like today's until an m1n1 with instances boots under it.

**Order of installation: KMD that accepts the resource, then Mu, then m1n1
with `TBX_INSTANCE_PAGES=1`.**

Patch, recipe and offline check: `mu/README.md`.

## 8. Ownership and failure

* One owner per pipe. `TBX_INSTANCE_PAGES` and `TBX_MIRROR` exclude each
  other in one build.
* All pipe work runs in the scan-out tick, after the panel's step, under
  `broker_lock`. One tick does at most one coprocessor poll and one service
  step. The page trap only stages and queues.
* The panel's service and broker are read, never written. The one exception
  is the capability field, set once before the guest starts.
* **Panel RELEASE or loss of its pool:** an instance that still holds the
  pool releases itself: swap to its own surface, then unmap.
* **Panel EMERGENCY (bugcheck):** the instance swaps to its own surface and
  stays terminal.
* **Own surface:** the frame the cold plug allocated and showed.
* **Panel gone for good:** after three failed releases the instance keeps
  its mapping. It never unmaps memory that the pipe may still scan.
* **Pump error, or a swap with no answer for 500 ms** (the limit in
  `dcp_iboot.c`)**:** the instance stops for
  good. No swap and no unmap, because firmware may still scan. STATE
  becomes LINK_FAILED with HOTPLUG, every queued or later command is
  answered with an error, and recovery is a reboot. The panel is not
  affected.

## 9. Differences from `BROKER_EXT_ABI.md`

| ABI text | Contract here | Reason |
|---|---|---|
| 4 KiB page per instance, one resource each, `_DSD` list | one 64 KiB resource, 16 KiB stride, no `_DSD` key | what the KMD implements; a stage-2 page is 16 KiB |
| instance 0 is an alias of the panel | no panel page | the KMD keeps the panel's path unchanged |
| "an old KMD with the new ACPI is safe" | wrong: it fails to start | the two strict parsers of section 1; hence the condition in section 7 |
| several modes, SET_MODE | one mode in this version | section 5 |
| NO_SWAP completion after unplug | not produced yet | no unplug event yet |

## 10. Portability

Base, size and stride are software addresses, equal on every machine that
uses this broker. Mode, link and pipe come from the cold-plug record and
the device tree. The bounds are per instance. More pipes means a larger N
and further strides (up to four in this range).

## 11. First hardware checkpoint

After the cold-plug run of `TBX-V3-ATT2` has passed, and with a KMD that
accepts the resource:

1. m1n1 with instances, Mu with the flag, KMD switch **off**. Expected:
   the GPU starts, one display in Windows, the external monitor keeps the
   cold-plug frame.
2. Same boot chain, switch **on**. Expected: second display in Windows
   with the one mode; m1n1 log lines `TBX instance: on`, `pool mapped`,
   `first swap applied`.

Stop line: the GPU device has any problem code, or the log shows `TBX
instance: stopped`. Recovery: switch off and boot the standing pair.
