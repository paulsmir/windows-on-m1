# KMD second display target: design and the table that carries it

Status 2026-11-17, offline. This is a proposal for the AppleAgx KMD owner: the
TBX line does not edit `drivers/apple-agx`.

**Model:** `drivers/apple-extdisplay/common/{include,src}/axd_targets.*`, a
pure C table. It is WDK-free; the KMD maps its enums onto `D3DKMDT_*`.

**Host test:** `tests/axd_targets_test.c`, run by
`tests/test_tb_extdisplay.py` under ASan/UBSan with `-Wconversion`.

## 1. Sources

- KMD pkg/next 04fe217c2, `drivers/apple-agx/render-admission/src`:
  - `lifecycle.c`, `display.c`, `scanout_windows.c`, `allocation_windows.c`,
    `mpo_windows.c`, `post_display_windows.c`;
  - the UMD's `umd_primary_backbuffer.h` and `umd_win32_screen.c`.
- WDK DDI contracts (behaviour only):
  - DxgkDdiStartDevice (source and child counts);
  - DxgkDdiQueryChildRelations / QueryChildStatus / QueryDeviceDescriptor;
  - the VidPN DDIs (IsSupportedVidPn, EnumVidPnCofuncModality,
    CommitVidPn, RecommendMonitorModes);
  - DxgkCbIndicateChildStatus;
  - DXGKARGCB_NOTIFY_INTERRUPT_DATA CrtcVsync VidPnTargetId;
  - DxgkDdiStopDeviceAndReleasePostDisplayOwnership.
- Broker instance pages: BROKER_EXT_ABI.md §7-8. Connector block model:
  `axd_extconn.c`.

## 2. Contract: what changes and what stays

| KMD place (pkg/next) | Today | With the table (switch on, broker instances ≥ 2) |
|---|---|---|
| `lifecycle.c:1037-1038` StartDevice | 1 source, 1 child | `axd_targets_init` → `count` sources and children |
| `display.c:74-88` QueryChildRelations | child 0: VOT_INTERNAL, HpdAwarenessInterruptible, ChildUid 0, AcpiUid 0 | `axd_targets_child(uid)`. Child 0 unchanged. Child k: VOT_DISPLAYPORT_EXTERNAL, Interruptible, ChildUid k, AcpiUid 0, broker instance k. |
| `display.c:107` QueryChildStatus | rejects ChildUid ≠ 0 | `target_ok`; connected from `t[k].connected` (the connector block) |
| `display.c:129` QueryDeviceDescriptor | rejects ChildUid ≠ 0 | EDID window of instance k, or STATUS_MONITOR_NO_DESCRIPTOR when EDID_LENGTH is 0 (§5) |
| `display.c` 27, 42, 145, 158 (palette, pointer) | source/target ≠ 0 rejected | `source_ok` / `target_ok` |
| `display.c` 415, 541, 923, 1027/1029 (IsSupported, CofuncModality, Commit, UpdateActivePath) | path ≠ 0→0 rejected | `axd_targets_path_ok` (identity; 0→k with clone) |
| `display.c` 252, 268; `lifecycle.c:1024` (J313 constant mode) | one mode | `axd_targets_mode_ok` per target. Target 0 keeps the panel mode. |
| `display.c:980` CommittedWidth (one field) | global | `axd_targets_commit` → `t[k].mode`, `t[k].source` |
| `display.c:805`, `:851` (visibility, commit source) | source 0 | per target (`t[k].visible`) → instance k power (§6) |
| `display.c:1056` RecommendMonitorModes | target 0 | `axd_targets_preferred(k)`: largest area, then nearest 60 Hz, then earlier entry. Same rule as the cold plug. |
| `display.c:1133` GetScanLine | target 0 | per target, from instance k's vblank counter |
| `display.c:1314` | source 0 | `source_ok` |
| `allocation_windows.c:288`, `mpo_windows.c:605/1052`, `scanout_windows.c:1684` | source 0 | `source_ok`; the present goes to `axd_targets_present_mask(source)` |
| `scanout_windows.c:2165, 2172` vsync VidPnTargetId 0 | always 0 | `axd_targets_vsync_target(instance)` |
| `display.c:1355-1362` → `post_display_windows.c:47-54` release | any TargetId → internal panel | unchanged: `axd_targets_post_target` = 0. External pipes are blanked by m1n1 (§7). |
| `umd_primary_backbuffer.h:66`, `umd_win32_screen.c:1010` | VidPnSourceId 0 | from the primary's DDI source id |

**Default.** The switch is off, or the broker shows one instance (any
m1n1 without instance pages). In that case `count = 1` and the KMD behaves
as today: `test_default_is_today` checks the whole surface of the table.

## 3. Ownership

| Concern | Owner |
|---|---|
| Sources, children, VidPN, commit, present routing, vsync reporting, child status | KMD |
| Connector state, mode list, EDID | m1n1 per instance (cold-plug record now; the alt-mode policy later) |
| Swaps, latch/applied, DART mappings, per-pipe release | m1n1 broker instance k (§8 of BROKER_EXT_ABI, S1p-b) |
| Port controller, ATC PHY mode | USB line (drv-usb contract) |
| Hot-plug interrupt to the guest | broker instance k connector-change, through its own vINTID or the panel broker's line with an instance mask (open, §8) |

## 4. Clone ("Duplicate") is the mirror

- **What Windows asks for.** In Duplicate, Windows commits one source on
  two targets (the clone path 0 → k).
- **How the table serves it.** With `clone`, `path_ok(0, k)` holds and
  `present_mask(0)` has both bits set.
- **The KMD side.** It sends the same primary surface to both broker
  instances, each with its own destination rectangle in its target's mode.
- **The m1n1 side.** It is the S1m mechanism: the external instance maps
  the same pool and scales. S1m therefore stays useful past the first
  result. Its pool mapping, swap engine and fit/scale rules become the
  external instance's ops.

## 5. Mode list and monitor identity

- **Mode list.** It comes from the connector block (`MODE_RECORD`s):
  refresh in mHz from the iBoot 16.16 value, filtered by the trained link
  budget (`tbx_cp_pick_timing` rule).
- **EDID.**
  - Not yet known whether dcpext exposes raw EDID. The EXP2477 iBoot
    exchange gave timings and colour modes, not EDID.
  - Until it is known, QueryDeviceDescriptor returns
    STATUS_MONITOR_NO_DESCRIPTOR for external children and the modes come
    from RecommendMonitorModes.
  - The cost: Windows names the monitor "Generic Non-PnP Monitor" and
    keeps no per-monitor settings. The single next step is a read-only
    iBoot/IOMFB property dump on the bench (S1e-style op).

## 6. Power and visibility

- **Per target.** SetVidPnSourceVisibility(k, off) → instance k power off
  (iBoot SET_POWER false); on → power on, then the next present.
- **Monitor sleep.** Windows' display-off sets visibility off on all
  sources.
- **Target 0.** Keeps today's path.

## 7. Release and reboot

- **Release DDI.** The DDI hands the POST display to the next owner, which
  is the internal panel. Windows may pass any TargetId; the table answers
  target 0 (today's behaviour, PD-1c).
- **External pipes.** The m1n1 instance shows its GOP or blank surface on
  RELEASE and unmaps after the pipe left the pool. That is S1m's rule, so
  nothing on the external pipe reads guest memory after the guest stops
  owning it.

## 8. Open points (decisions for the architect / KMD owner)

1. **Hot-plug interrupt.** Two options:
   - **A:** a vINTID per instance. It costs an ACPI `Interrupt` per
     instance and a KMD ISR entry for each.
   - **B:** the panel broker's existing vINTID, with an instance bit in
     IRQ_STATUS. It needs no ACPI or ISR change; the KMD reads the
     instance mask in its existing ISR.

   I recommend B.
2. **Instance page IPA.** Still open (BROKER_EXT_ABI §8.3).
3. **Registry switch name.** I propose `Wom1ExternalDisplays` (DWORD,
   default 0), in line with the other `Wom1*` switches.

## 9. Tests (RED/GREEN)

`tests/axd_targets_test.c`:

- **Default (`test_default_is_today`):** switch off or one instance gives
  exactly today's surface: one child, only 0→0, panel mode only, release 0,
  vsync 0.
- **Two targets (`test_two_targets`):**
  - descriptor of child 1;
  - no path before connect;
  - cold-plug list → notify once, preferred 3440×1440@59.973;
  - identity commits and present masks;
  - bad mode refused without state change;
  - unplug drops the commit and notifies;
  - replug with a new list notifies and requires a recommit;
  - the panel is never changed through a connector block.
- **Clone (`test_clone`):** 0→1 is admitted only with clone; one present
  goes to both.
- **Edge cases (`test_preferred_ties_and_caps`):** nearest-60 Hz ties go
  to the earlier entry, the instance count is capped, and an oversized
  list is truncated without overrun.

## 10. PORTABILITY

- **No SoC knowledge in the table.** The count comes from the broker's
  instance capability. Modes come from the connector block. The panel
  mode is an input.
- **Other SoCs.** M1 Pro/Max and later with more dcpext pipes only raise
  the instance count; `AXD_TARGETS_MAX` (4) is the only constant, and it
  is a table bound.
- **Firmware.** No firmware layout is involved; the iBoot/IOMFB versions
  stay in m1n1.
