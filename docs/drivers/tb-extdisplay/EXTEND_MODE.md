# Extend mode: second display in Windows, external pipe ownership, hot-plug

Status 2026-11-17, offline. Nothing in this document has run on hardware.

It builds on:
- `KMD_SECOND_TARGET.md`: the table design;
- `S1M_MIRROR.md`: the m1n1 external-pipe engine;
- `BROKER_EXT_ABI.md` §7-8: instance pages;
- `ROADMAP_TO_WINDOWS.md` §7: ownership agreed with the USB line.

## Code so far

**KMD patch series.** Branch `tbx/kmd-second-target`, in worktree
`.local/kmd-wt` of this worktree, from pkg/next 04fe217c2. Not on the GPU
branch.

| Patch | Commit | What | Verified |
|---|---|---|---|
| 1/3 | 02d9d213f | `display_targets.{h,c}`: pure table, EDID DTD decoding, EDID ∩ pipe ∩ link merge | host test `display_targets_test` (ASan/UBSan, `-Wconversion`) |
| 2/3 | 538eb5dc6 | `display_targets_windows.c`: StartDevice counts, the three child DDIs, instance-page reader, hot-plug → `DxgkCbIndicateChildStatus` | display test set fails as on 04fe217c2; **not WDK-compiled** |
| 3a | de8573905 | `display_targets_vidpn_windows.c`: IsSupported, Cofunc, Commit, RecommendMonitorModes, UpdateActivePath, Visibility for external paths. Pure parts: signal timing, topology, external path pins. | host tests plus a gating text test; **not WDK-compiled** |
| 3b | 7c3adb874 | Per-instance broker clients (the shared `apple_agx_scanout.c` over instance pages), external present, per-instance vsync, the hot-plug bit → DPC | display and wider KMD test sets fail as on 04fe217c2; **not WDK-compiled** |

**Gating.** All of 3a and 3b is behind `APPLE_AGX_EXTERNAL_DISPLAY_VIDPN`,
which the project does not define. Without it, 2/3 forces the instance
count to 1. With it, the registry switch `Wom1ExternalDisplays` (default
off) and an instance-page ACPI resource are both still required. So the
default build and the default registry behave as 04fe217c2.

### Note for the AppleAgx KMD owner

1. **Base.** Branch `tbx/kmd-second-target` is pkg/next 04fe217c2 plus
   five commits. They touch:
   - `display.c` and `lifecycle.c` (hooks), `interrupt.c` (hooks under the
     flag), `render_admission.h` (context fields and prototypes),
     `AppleAgxRenderAdmission.vcxproj` (three new files);
   - three new sources and one host test;
   - two text assertions in `tests/test_apple_agx_render_admission.py`,
     which now pin the table calls instead of the literal single-display
     code.
2. **Before any hardware use:**
   - a WDK build of the default project, then a build with
     `/D APPLE_AGX_EXTERNAL_DISPLAY_VIDPN`. Check /W4 /WX, C4242 and the
     C4201 nameless union.
   - Review the IRQL of every call. The ISR part runs at DIRQL: only MMIO,
     `DxgkCbNotifyInterrupt` and `DxgkCbQueueDpc`. The spin lock is never
     taken in the ISR.
   - The m1n1 instance pages (S1p-a/b) and the Mu `QWordMemory` at
     0x300030000 must exist.
3. **Not covered yet:**
   - The UMD still pins primaries to source 0 (`umd_primary_backbuffer.h:66`,
     `umd_win32_screen.c:1010`). Full screen on the external display needs
     that change.
   - Clone stays off (`Clone` = 0).
   - Instance power: visibility of an external source is only table state.
   - GetScanLine and the pointer DDIs still answer only for the panel
     (software cursor on the external display).
4. **ATOMIC CONTRACT for the first extend run:** the five commits together
   with the flag. Child, topology, commit, present and vsync of target 1
   are one invariant for dxgkrnl (§3.3).

### WDK compile gate (builder, 2026-11-17)

**Setup.**
- Builder directory: `APPLE AGX\active\tbx-kmd-gate`. pkg/next and the
  bench package directories were not touched.
- Sources: `render-admission` plus `shared` from `git archive`.
- Build: KMD project only, `Release|ARM64`, pinned WDK
  (`/p:WindowsTargetPlatformVersion=10.0.26100.0`, the build-driver.ps1
  SDK properties), `RunCodeAnalysis=true`, G3 qualification on, page
  profile 16. The project's own `/W4 /WX` were confirmed in the compiler
  command logs on all 137 translation units.
- The UMD was not built. The only build errors are the packaging step's
  copies of the UMD DLLs, the same in every tree including the base. No
  package for the bench.

**Results.**

| Tree | External-display define in the tlogs | Compile + link | `.sys` bytes |
|---|---|---|---|
| base 04fe217c2 | 0 | pass | 704,696 |
| 376f4c706, flag off | 0 | pass, no warning | 708,792 |
| 376f4c706, flag on (define added to the builder copy only) | 137 / 274 | pass, no warning | 718,592 |

**Two gate mistakes, found and corrected during the run.**
- `CL=/D…` in the environment does not reach MSBuild's CL task.
- A `Directory.Build.props` that I had placed in the gate's root directory
  applied the define to every tree below it. The compiler command logs
  showed both, so the flag-off build was redone in a clean tree.
- Release objects here are LTCG (`/GL`), so `dumpbin` cannot disassemble
  or list them. An object-by-object identity proof is therefore not
  available.

**Equivalence with `Wom1ExternalDisplays` absent (how it was checked).**
1. **3a/3b compiled out.** The flag-off tlogs carry no
   `APPLE_AGX_EXTERNAL_DISPLAY_VIDPN`, so none of 3a/3b is in the binary.
   The size difference to the base is 4 KiB, which is patches 1 and 2.
2. **Patch 2 at runtime.** The registry read fails → SwitchOn 0 → Count 1.
   Then the code paths below return exactly what 04fe217c2 returns. The
   host test `TestDefaultIsToday` covers the table's side, and the
   remaining glue was checked by reading the code.
   - StartDevice reports 1 and 1.
   - QueryChildRelations: buffer check (1 + 1) × size; child 0 with
     TypeVideoOutput, HpdAwarenessInterruptible, VOT_INTERNAL, MOA_NONE,
     no SDTV modes, AcpiUid 0, ChildUid 0.
   - QueryChildStatus: ChildUid ≠ 0 → INVALID_PARAMETER; a type other than
     StatusConnection → NOT_SUPPORTED; otherwise Connected = TRUE.
   - QueryDeviceDescriptor: ChildUid 0 →
     STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED; ChildUid ≠ 0 →
     INVALID_PARAMETER.
   - StopDevice: the unmap is a no-op.
   - Added work only: one registry query and `KeInitializeSpinLock` at
     StartDevice, and a spin-lock acquire in QueryChildStatus.
3. **Field offsets.** The new context fields are at the end of
   `ADMISSION_CONTEXT` (376f4c706), so no existing field offset moved.
4. **Host and text tests.** The display test set and 52 wider KMD tests
   fail exactly as on 04fe217c2.

### dxgkrnl callback order for a second target, checked against every DDI (2026-11-17)

**Sources.**
- Pinned WDK 26100: `d3dkmddi.h` routine descriptions and `dispmprt.h`.
- Microsoft's documented monitor hot-plug and VidPN sequence, from memory. The pages were not re-fetched tonight (no downloads), so the order of steps 3-5 is "documented, not re-read". Order facts taken straight from the header are marked (H).
- The driver registers the classic DDIs only (`driver.c`): no `DxgkDdiQueryConnectionChange`, `DxgkDdiDisplayDetectControl` or `DxgkDdiSetTimingsFromVidPn`. So dxgkrnl uses child status and CommitVidPn.

| # | dxgkrnl step | Our DDI for target/source k ≥ 1 | What happens to target 0 in the same call | Verdict |
|---|---|---|---|---|
| 0 | StartDevice → `QueryChildRelations` (count + 1 entries) → `QueryChildStatus(StatusConnection)` per child | Count from the table; child k VOT_DISPLAYPORT_EXTERNAL, HpdAwarenessInterruptible; status from the connector block. Hot-plug interrupts are armed here. | child 0 descriptor and `Connected = TRUE` unchanged | ok |
| 1 | Plug: the driver calls `DxgkCbIndicateChildStatus` (≤ DISPATCH (H)) | from the DPC after the HOTPLUG bit, outside the table lock | not indicated | ok |
| 2 | `QueryDeviceDescriptor(k)` in 128-byte steps until NO_MORE_DESCRIPTOR_DATA | EDID window; NO_DESCRIPTOR when m1n1 has none | child 0: CHILD_DESCRIPTOR_NOT_SUPPORTED, unchanged | ok |
| 3 | `RecommendMonitorModes(k)` (PASSIVE (H)); `UpdateMonitorLinkInfo(k)` | table modes with EDID timing; preferred marked. Link info is answered as for the panel (**was refused; fixed**). | target 0 path unchanged | fixed |
| 4 | `IsSupportedVidPn` on candidate topologies; **before** `EnumVidPnCofuncModality` (H: "support has been confirmed via IsSupportedVidPn") | external paths plus topology admission (identity; clone only with Clone) | the panel path is found by target id, then the unchanged rc106/rc110 rules; a topology without a panel path is supported | ok |
| 5 | `EnumVidPnCofuncModality` per pivot (source, target, scaling, rotation (H)) | target set from the table, pruned by a pinned source; source set of target sizes; identity only. A scaling or rotation pivot on the path is not updated (**added**). | panel path code unchanged; reached through the panel-path lookup | fixed |
| 6 | `CommitVidPn` once per affected source (PASSIVE (H)), `MonitorConnectivityChecks` (H) | source k: table commit, instance start (qualify, register pool, enable interrupts), deferred flip of the old mode dropped. With checks IGNORE and no monitor it succeeds without hardware (**added**). | **was broken:** the source-0 commit took the topology's first path and refused when that was an external one. It now finds the panel's path. | fixed |
| 7 | `CreateAllocation(SHAREDPRIMARYSURFACE, VidPnSourceId k)` | accepted at a target-mode size (review finding 1) | source 0 unchanged | ok |
| 8 | `SetVidPnSourceVisibility(k or ID_ALL)` | table state. ID_ALL now covers external sources (**added**). | panel code unchanged, also for ID_ALL | fixed; instance power is still open |
| 9 | `CheckMultiPlaneOverlaySupport3`, all sources' planes merged into one call | an external plane is supported only as that source's committed full-screen primary (**was: every merged call refused**) | the panel's planes are judged by the unchanged rules as a call of their own | fixed |
| 10 | flips: `SetVidPnSourceAddressWithMultiPlaneOverlay3` while MPO3 is reported, else `SetVidPnSourceAddress` | one PRESENT on instance k; deferred while one is pending; completes at once when unplugged | source 0 unchanged | ok |
| 11 | vsync: `ControlInterrupt(CRTC_VSYNC)` is adapter-wide; `DxgkCbNotifyInterrupt` with `VidPnTargetId` (H) | CrtcVsync or MPO2 vsync of target k at each latch; between flips a per-target timer reports CrtcVsync once per refresh period of the committed mode (fedbee6ce) | panel vsync timer unchanged | fixed in fedbee6ce (finding 6) |
| 12 | `UpdateActiveVidPnPresentPath`, `GetScanLine`, pointer DDIs | identity paths admitted; scan line and pointer answer as the panel does (NOT_SUPPORTED → software cursor) (**were INVALID_PARAMETER**) | unchanged | fixed |
| 13 | Unplug: IndicateChildStatus(disconnected) → dxgkrnl recommits without the path | the table drops the commit; later flips complete without a present; `CommitVidPn` for source k "not in topology" clears state | panel recommitted through step 6 | ok; the instance keeps its last frame until stop (instance power open) |
| 14 | StopDevice | instances detached from the ISR and their interrupts disabled (synchronized), RELEASE, reset; pages unmapped after the interrupt stop | unchanged order for the panel | fixed |
| — | `CommitVidPn(AffectedVidPnSourceId = D3DDDI_ID_ALL)` | not handled (INVALID_PARAMETER), as today for the panel | same as today | **open, low**: the driver has never seen it on hardware; needed if dxgkrnl uses it for a multi-source commit |

### Second look at the review fixes and final gate (2026-11-17, after aaa58de41)

| Finding | Second look | Result |
|---|---|---|
| 1 primary and MPO3 entry | the merged Check3 call still refused every configuration with an external plane | fixed in 4db4d99db: external planes judged on their own (`AdmissionDisplayExternalPlaneOk`, host-tested), panel planes by the unchanged rules |
| 2 hot-plug arming | arming zeroed instance state at PASSIVE while the ISR uses it | fixed in 4db4d99db: arm, stop and reset run inside `DxgkCbSynchronizeExecution` |
| 3 failed present | a failed legacy flip with nothing newer queued was never reported | fixed in c6c876be8: the same flip is queued again up to 3 times, then completed |
| 4 stop ordering | the instance reset raced the ISR | fixed in 4db4d99db: detach → release → reset |
| 5 flip DDI | a deferred flip could be queued with a new mode's geometry | fixed in 4db4d99db: dropped (an MPO one completes) at the next commit |
| 6 vsync without flips | fixed in fedbee6ce: per-target software vsync, grid restarted by every real latch | fixed |
| 7 target pruning | stands as fixed | — |
| 8 NULL path | stands as fixed | — |
| 9 NO_SWAP | a cancelled legacy flip was still reported as a CrtcVsync; NO_SWAP read only before the latch was consumed | fixed in c6c876be8: re-read and acknowledged; only an MPO flip reports its PresentId then |
| new | the source-0 CommitVidPn took the first path, which may be an external one | fixed in 4db4d99db |
| new | UpdateMonitorLinkInfo, GetScanLine, pointer, Visibility(ID_ALL) refused or ignored external targets | fixed in 4db4d99db |
| new | scaling/rotation pivot and MonitorConnectivityChecks IGNORE rules (d3dkmddi.h) | fixed in dfcd0a418 |

**Final WDK gate, c6c876be8** (same builder directory and procedure): `/W4 /WX` on all 137 units, no warning or error other than the UMD packaging copies.

| Build | Define in tlogs | `.sys` bytes |
|---|---|---|
| flag on | 137 | 722,216 |
| flag off | 0 | 708,792 (unchanged since 376f4c706) |

**Flag-off equivalence for c6c876be8.** Every change since aaa58de41 is inside `APPLE_AGX_EXTERNAL_DISPLAY_VIDPN` blocks; the gating text test pins each hook. The flag-off `.sys` size is unchanged, and the display test set fails exactly as on 04fe217c2.

**WDK gate, fedbee6ce (finding 6, 2026-11-19)**, same directory and procedure: `/W4 /WX` and code analysis on all 137 units, no compiler or linker warning or error; only the UMD packaging copies fail, as before.

| Build | Define in tlogs | `.sys` bytes | sha256 |
|---|---|---|---|
| flag on | 137 | 724,296 | 2cbced63e10659cd705f944c852da2048d0cf957effa6801b21ee26eed27d68a |
| flag off | 0 | 708,792 (unchanged since 376f4c706) | b75f1d6a58634591c6abda8e9f31a1571f5ea53187f4806452f88ac5798e0f4b |

Render test set (`test_apple_agx_render_admission` + 45 `test_render_*`) on fedbee6ce and on 04fe217c2: the same 13 files fail on both; `test_render_display_targets` (4 tests, incl. the new `test_external_software_vsync`) passes.

### Cross-review verdicts and fixes (review by tdr-stage-2b, 2026-11-17; fixes in aaa58de41)

| # | Review finding | Verdict | What changed |
|---|---|---|---|
| 1 | External source has no primary surface and cannot flip through MPO3 | **ACCEPTED, fixed** | `allocation_windows.c` accepts the shared primary of source k at a target-mode size (`AdmissionDisplayExternalPrimaryOk`, host-tested). The MPO3 DDI routes source k to `AdmissionDisplayExternalSet3` (one plane, layer 0; PresentId completes through CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2; a plane-off completes at once). `CheckMultiPlaneOverlaySupport3` still refuses a call that includes an external plane, so DWM composes and does not use overlays while extended. That is a performance limit, not a correctness one. |
| 2 | Hot-plug never enabled | **ACCEPTED, fixed** | `AdmissionDisplayInstancesArm` enables HOTPLUG and NO_SWAP on every external instance at StartDevice, connected or not. `InstanceStart` keeps them on after the shared client's LATCHED/ERROR enable. The m1n1 side (S1p-b) must raise HOTPLUG only while it is enabled. |
| 3 | One failed present freezes the target | **ACCEPTED, fixed** | IRQ_ERROR → `AppleAgxScanoutTakePresentFailure`, and the flip completes as a dropped frame. A latch of another sequence releases the client. |
| 4 | Stop unmaps under a live ISR, instances keep running | **ACCEPTED, fixed** | `AdmissionDisplayTargetsQuiesce` (disable interrupts, RELEASE on each started instance, reset its state) runs after G3 stop while the interrupt is still connected. The unmap moved after `AdmissionInterruptStop`. A gating test pins the order. |
| 5 | Flip DDI failures (busy, after unplug, the 2 s start inside the flip) | **ACCEPTED, fixed** | The instance starts at the commit of its source. A flip while one is pending becomes the deferred flip, queued by the ISR at the latch (a replaced MPO flip still completes). A flip on an unplugged or uncommitted target completes at once inside `DxgkCbSynchronizeExecution`. |
| 6 | No vsync for a target without flips | **ACCEPTED, fixed in fedbee6ce** | The KMD-timer option, as the panel's VsyncTimer: while `ControlInterrupt(CRTC_VSYNC)` is on, one timer per external target ends each refresh period of the committed mode (exact `ceil(n x 1e10 / mHz)` deadlines from the last real latch, plus the panel's 0.5 ms margin) and reports CrtcVsync with the last latched address if no latch did. No software vsync before the first latch of a commit (the panel's rule). Timers outside `DisplayInstance`, cancelled and flushed at quiesce before the instances are detached. No m1n1 change. |
| 7 | Cofunctional target modes not pruned by a pinned source | **ACCEPTED, fixed** | `AdmissionDisplayTargetModeFitsSource` (host-tested) filters the target set. |
| 8 | No NULL guard after AcquireFirstPathInfo | **ACCEPTED, fixed** | Path loops stop on a NULL path. `AcquirePanelPath` reports NO_MORE_ELEMENTS on a success-class end without a path, so display.c never sees a NULL path with a success status. |
| 9 | LATCHED or NO_SWAP reported as a vblank | **ACCEPTED, fixed** | NO_SWAP is read from the raw status. The flip completes without counting as a vblank. |

**Rejected:** none.

**Compile gate after the fixes** (same procedure as below, tree aaa58de41):

| Tree | Define in tlogs | Result | `.sys` bytes |
|---|---|---|---|
| flag off | 0 | pass, no warning | 708,792 (unchanged from 376f4c706) |
| flag on | 137 | pass, no warning | 720,680 |

**Flag-off equivalence, restated for aaa58de41.** The evidence of the gate section below still holds. The only change visible without the flag is that `AdmissionDisplayTargetsStop` moved after `AdmissionInterruptStop`. With the switch absent it only unmaps a NULL page pointer, so it is a no-op. `AdmissionDisplayTargetsQuiesce` is empty without the flag. The display test set fails exactly as on 04fe217c2.

### Self-review of 3a/3b against the pinned WDK 26100 headers (2026-11-17)

Every structure and callback the new code fills or calls, checked against
`.local/reference/wdk26100/{d3dkmddi.h,dispmprt.h}` and
`winsdk26100/shared/{d3dkmdt.h,ntstatus.h}`:

| Item | Header | Use | Verdict |
|---|---|---|---|
| `DXGKARG_ENUMVIDPNCOFUNCMODALITY` (hConstrainingVidPn, EnumPivotType, EnumPivot.VidPnSourceId/TargetId) | d3dkmddi.h ~6080 | pivot test per external path | ok |
| `DXGKARG_COMMITVIDPN` (hFunctionalVidPn, AffectedVidPnSourceId, Flags.PathPoweredOff) | d3dkmddi.h ~6915 | ExternalCommit | ok |
| `DXGKARG_RECOMMENDMONITORMODES` (VideoPresentTargetId, hMonitorSourceModeSet, pMonitorSourceModeSetInterface) and `DXGK_MONITORSOURCEMODESET_INTERFACE` pfnCreateNewModeInfo/AddMode/ReleaseModeInfo | ~8446, ~7738 | ExternalMonitorModes; the mode is zeroed as display.c does | ok |
| `DXGKARG_SETVIDPNSOURCEADDRESS` (VidPnSourceId, PrimarySegment, PrimaryAddress, hAllocation) | ~6381 | ExternalPresent | ok |
| `DXGKARG_SETVIDPNSOURCEVISIBILITY` (VidPnSourceId, Visible) | ~6853 | ExternalVisibility | ok |
| `DXGKDDI_VIDPN_CREATENEW{SOURCE,TARGET}MODESET` / `ASSIGN*` / `ACQUIRE*`, `DXGKDDI_VIDPNTOPOLOGY_ACQUIRE{FIRST,NEXT,}PATHINFO`, `UPDATEPATHSUPPORTINFO`, `GETNUMPATHSFROMSOURCE` (SIZE_T out), `ENUMPATHTARGETSFROMSOURCE` (path index) | ~7084-7590 | argument order and types | ok |
| `D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT.Identity`, `..._ROTATION_SUPPORT.Identity/Offset0` | d3dkmdt.h 1012-1033 | identity only | ok |
| `D3DKMDT_VIDEO_SIGNAL_INFO` (ActiveSize, TotalSize, VSyncFreq/HSyncFreq as UINT rationals, PixelRate ULONGLONG) | d3dkmdt.h | FillSignal; HSync numerator is checked ≤ 32 bits in `AdmissionDisplaySignalFromMode` | ok |
| target-mode objects | — | only our fields are written; the manager's Id and V1 sentinels are kept (the display.c rule) | ok |
| `DXGKARGCB_NOTIFY_INTERRUPT_DATA.CrtcVsync` (VidPnTargetId, PhysicalAddress) | ~1030 | zeroed, then type, target and address | ok |
| `DXGKCB_INDICATE_CHILD_STATUS` ≤ DISPATCH | dispmprt.h 1717 | from the DPC, outside the table spin lock | ok |
| `STATUS_GRAPHICS_MODE_NOT_PINNED` = 0x401E0307 (**success class**) | ntstatus.h 17664 | was used as a failure in ExternalCommit, which led to a NULL dereference | **fixed** in c4c3727c6 |
| `STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET` = 0x401E034C (success class) | ntstatus.h 18258 | path loops compare the value explicitly | ok |
| ISR / present race on the client's PresentPending | — | the panel synchronizes with DxgkCbSynchronizeExecution; 3b did not | **fixed** in c4c3727c6 |
| New context fields | — | moved to the end of `ADMISSION_CONTEXT` so that no existing offset moves | 376f4c706 |

## 1. WINDOWS CONTRACT

**Classification (AGENTS.md):** FULL GRAPHICS. AppleAgx is a full WDDM 3.x
driver. Per-target presentation is the flip path on the source the target
is committed to. The display-only `DxgkDdiPresentDisplayOnly` (KMDOD) does
not apply. The child and VidPN DDIs below are common to both models.

Primary sources: the pinned WDK 26100 headers in
`.local/reference/wdk26100` and `winsdk26100/shared`.

**Child DDIs and hot-plug** (`dispmprt.h`):
- `DXGK_CHILD_DESCRIPTOR` (ChildDeviceType, ChildCapabilities, AcpiUid,
  ChildUid). dxgkrnl passes NumberOfChildren + 1 entries.
- `DXGK_CHILD_STATUS`, `StatusConnection` → `HotPlug.Connected`.
- `DXGK_DEVICE_DESCRIPTOR` (DescriptorOffset, DescriptorLength,
  DescriptorBuffer): the monitor's EDID in 128-byte blocks.
  - No more data: `STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA` (0xC01D0008).
  - No EDID at all: `STATUS_MONITOR_NO_DESCRIPTOR` (0xC01D0001), both in
    `ntstatus.h`.
- `DXGKCB_INDICATE_CHILD_STATUS(DeviceHandle, PDXGK_CHILD_STATUS)`,
  `_IRQL_requires_max_(DISPATCH_LEVEL)`. The KMD may call it from its DPC.
- `D3DKMDT_VOT_DISPLAYPORT_EXTERNAL` = 10 and `D3DKMDT_VOT_INTERNAL` =
  0x80000000 (`d3dkmdt.h`).

**Vsync per target:** `DXGKARGCB_NOTIFY_INTERRUPT_DATA.CrtcVsync.VidPnTargetId`
(and `CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId`) in `d3dkmddi.h`.

**StartDevice:** `NumberOfVideoPresentSources` and `NumberOfChildren` are
outputs. Today both are 1 (lifecycle.c:1037-1038 on 04fe217c2).

**Release:** `DxgkDdiStopDeviceAndReleasePostDisplayOwnership(TargetId)`
returns the POST display. On J313 that is always the internal panel
(PD-1c). External pipes are not POST displays; m1n1 blanks them.

**What Windows does with two children:**
1. dxgkrnl queries status and the descriptor (EDID) of each child.
2. It builds VidPN topologies:
   - extend: source k → target k;
   - duplicate: source 0 → targets 0 and 1, which needs the clone path in
     the VidPN DDIs.
3. It commits through `DxgkDdiCommitVidPn` and flips per source with
   `SetVidPnSourceAddress*`.

## 2. ASAHI CONTRACT

Behaviour only; the files are GPL-2.0-only OR MIT. Read from
`.local/reference/asahi-linux-dcp/drivers/gpu/drm/apple`.

- **EDID.** `iomfb.c` reads it through the DCPAV service:
  `dcpavserv_copy_edid` in `epic/dpavservep.c` is AFK service call
  (group 1, command 7). Its command and reply carry max_size and used_size
  (u64) and a 32 KiB buffer. The data has 8 leading bytes, then the EDID.
  The block count is checked against byte 0x7E. So dcpext does expose raw
  EDID; m1n1 only has to make that call.
- **Hot-plug from the DCP.**
  - `dcpep_cb_hotplug` (`iomfb_template.c`) receives the coprocessor's
    "connected" callback.
  - It is ignored on the main (built-in) display and during a modeset.
  - A disconnect drops the mode and EDID, then schedules a connector
    hot-plug event.
  - A DCP crash also reports "disconnected" (`dcp.c`, `dcp_rtk_crashed`).
- **HPD order for DP alt mode** (`dcp.c` 370-407, 411-449): connect, wait
  for the link configuration, then `dptxport_set_hpd(true)`. On
  disconnect: the HPD event first, then `dptxport_set_hpd(false)`.

## 3. TRANSLATION

### 3.1 External pipe ownership

| Phase | Owner | What |
|---|---|---|
| Boot, before the guest | m1n1 cold plug (TBX) | PHY mode, crossbar, dcpext boot and connect, modes, SET_MODE, first frame (built) |
| Guest running | m1n1 per-pipe engine (TBX), from the scanout-service tick | AFK/RTKit service, DARTs, swaps (S1m code), EDID copy, hot-plug callbacks → connector block |
| Guest presentation | KMD target k | commit and flip on source k → broker instance k |
| PHY mode after guest start | USB executor | plans with reason 1/2 (DP enter/exit) |
| Release, reboot, bugcheck | m1n1 | instance k goes back to its own surface, unmaps, then teardown on exit |

### 3.2 Hot-plug path (port controller → Windows child status)

1. The CD3217 interrupt (GPIO 106) is handled by the USB engine. The new
   STATUS/DATA_STATUS snapshot goes to `port[K].last` (USB-owned bus).
2. The alt-mode policy in m1n1 decides from that snapshot:
   - DATA_STATUS bit 8 and pin → DP enter;
   - loss of the DP bit or detach → DP exit.
3. **DP enter.**
   1. The USB executor applies the PHY_PLAN (reason 1) and reports
      PHY_RESULT done.
   2. TBX routes the crossbar, then connects dcpext (boot it if it is not
      running).
   3. TBX waits for the link configuration, then sets HPD (Asahi order).
   4. TBX reads the iBoot timing list and copies the EDID (DCPAV call).
   5. TBX fills connector block k: STATE CONNECTED, LINK, MODE_RECORDs
      after the EDID ∩ pipe ∩ link merge, EDID window, MODE_LIST_SEQ++.
   6. TBX raises the instance-k bit in the scanout broker's IRQ_STATUS
      (shared vINTID 889).
4. **KMD.**
   1. Its ISR sees the instance bit and queues the DPC.
   2. `AdmissionDisplayTargetsHotplug` refreshes target k and calls
      `DxgkCbIndicateChildStatus(Connected)` (patch 2).
   3. dxgkrnl queries status and EDID, then recommends and commits modes
      (patch 3).
5. **DP exit or detach.**
   1. TBX swaps instance k to its own surface and unmaps the pool.
   2. TBX sets HPD false, disconnects dcpext, sets STATE DISCONNECTED,
      bumps the sequence and raises the instance bit.
   3. The KMD reports disconnected.
   4. Only then does the USB executor run the reason-2 or reason-3 plan
      (display teardown first: drv-usb contract).

### 3.3 Patch 3/3: VidPN, present, vsync (written as 3a/3b; design below)

**VidPN DDIs** (display.c on 04fe217c2): each `!= 0` check consults the
table instead.
- 415 IsSupportedVidPn: `PathOk`, and `ModeOk` for the target's modes.
- 541 EnumVidPnCofuncModality: the target-k mode set comes from the
  table, not from the J313 constants at 252/268.
- 923 CommitVidPn: `Commit`, with `CommittedWidth/Height/Stride` becoming
  per-target fields.
- 1027/1029 UpdateActiveVidPnPresentPath: `PathOk`.
- 1056 RecommendMonitorModes: `Preferred` plus the target's list.
- 1133 GetScanLine: instance k vblank.
- 805/851: per-target visibility.
- allocation_windows.c:288, mpo_windows.c:605/1052: `SourceOk`.

**Present:**
- `scanout_windows.c:1684` accepts source k.
- The flip goes to every broker instance in `PresentMask(source)`, each
  with its own destination rectangle in its target's mode.
- Instance 0 is the panel broker as today.
- Instance k is the instance page's present block (BROKER_EXT_ABI §7;
  m1n1 ops from the S1m engine, §8.5).

**Vsync:** `scanout_windows.c:2165/2172` report `VsyncTarget(instance)`.
The instance bit tells which pipe latched.

**UMD:** primaries take VidPnSourceId from the DDI (`umd_primary_backbuffer.h:66`,
`umd_win32_screen.c:1010`).

**ATOMIC CONTRACT** for the hardware step: StartDevice counts, child
relations and the VidPN admission of target 1 must change together.
dxgkrnl enumerates every reported child's target in its VidPN calls, so
reporting a child whose target every VidPN DDI rejects is invalid
(`dispmprt.h` child model; `d3dkmddi.h` VidPN DDIs). That is why patch 2
is inert until patch 3.

### 3.4 EDID and mode list

- **m1n1** (to write, TBX): one DCPAV `copy_edid` call after HPD.
  - It uses the same AFK service call shape as Asahi's: group 1,
    command 7, 32 KiB buffer, 8-byte lead.
  - Its result goes into the instance EDID window (≤ 1024 bytes = 8
    blocks; a longer EDID is cut to whole blocks and its block-count byte
    is not rewritten).
  - On failure, EDID_LENGTH is 0.
- **KMD** (patch 1): `AdmissionDisplayEdidModes` decodes base and CTA DTDs.
  `AdmissionDisplayModesMerge` keeps the EDID modes that the pipe offers
  (same size, refresh within 0.5 %) and that the trained link carries
  (W×H×Hz×wire bits×1.12 ≤ lanes×rate×0.8). It takes the pipe's refresh
  for SET_MODE and the EDID's totals and pixel clock. Without EDID it uses
  the pipe's list filtered by the link. Host-tested on a synthetic
  two-block EDID: 3440×1440@59.973 preferred, 2560×1440, an interlaced
  DTD and a name descriptor skipped, CTA 1080p60 and 2160p60. 4K is
  dropped on 2× HBR2 and kept on 4× HBR2.
- **Where the merge runs** (open, see §4): in the KMD (as now) or in m1n1
  before it fills MODE_RECORDs. Running it in both is safe: the result is
  a fixed point.

### 3.5 Instance page IPA (proposal for the registry)

| IPA window | GSIV | Owner | Proposal |
|---|---|---|---|
| 0x300030000, size 0x10000 | none (shared scanout vINTID 889 with an instance bit in IRQ_STATUS) | TBX display instances | instance k (k ≥ 1) at 0x300030000 + (k − 1) × 0x4000, four instances. Each 16 KiB page holds the present block 0x000-0x1ff, the connector block 0x200-0x3ff and the EDID window 0x400-0x7ff. One ACPI `QWordMemory` on the GPU device (APPL0002) `_CRS`, after the existing ones. |

**Registry note for the architect:** the registry lists GSIV 889 under
CPPC "as reported, not checked". The KMD's generated ABI header names 889
as `J313_AGX_ABI_ADMISSION_SYNTHETIC_SCANOUT_GUEST_INTID`
(`include/j313_agx_abi_admission.generated.h:8` on 04fe217c2). Please
re-check that row. If CPPC also uses 889, the two collide.

## 4. WHAT IS STILL UNKNOWN

1. **Whether dcpext's iBoot swap takes a scaled source rectangle.** R3
   measures it; the NOSCALE fallback is built.
2. **Whether the dcpext RTKit stays healthy with service only once per
   scanout-service tick** (R2/R3).
3. **dcpext hot-plug callback on the iBoot frontend.** Asahi gets
   `cb_hotplug` on the IOMFB endpoint. m1n1's external pipe uses the
   iBoot service and does not start IOMFB. Unknown whether iBoot reports
   plug changes; the alternative is the port-controller event plus an
   iBoot GET_HPD poll after it. Needs a proxy-op measurement (unplug at
   the proxy), one bench step.
4. **DCPAV copy_edid on this firmware** (13.5 layout): the group and
   command numbers come from Asahi's supported firmware. Needs a read-only
   proxy op, one step.
5. **The KMD patches compile with the WDK.** Not built yet. MSVC /W4
   traps to check: C4242 and the C4201 nameless union.
6. **Where the mode merge runs** (m1n1 or KMD). Both are correct; the
   choice affects only who has the link numbers. Recommendation: m1n1
   fills MODE_RECORDs already filtered, and the KMD merge stays as the
   guard.
7. **Clone in hardware:** the same pool surface scanned by two DCPs at
   once. Pool mapping for two pipes is designed (BROKER_EXT_ABI §8.5) but
   not run.

8. **Runtime link retraining.**
   - The dcpext firmware's SET_LINK_RATE and SET_ACTIVE_LANE_COUNT AP calls
     run `atcphy_dp_*`, which polls. That must not block the HV tick.
   - It needs the USB executor's recorded "DP parameter" request
     (`USB_CONTRACT_FOR_TBX.md` A8).
   - Until then, a retrain while the guest runs fails the pipe (connector
     LinkFailed). The cold plug trains before the guest.

## 5. PORTABILITY

- **KMD table.** No SoC data in the table. The instance count comes from
  the broker page; the panel mode is an input; `ADMISSION_DISPLAY_TARGETS_MAX`
  (4) is a table bound.
  - M1 Pro/Max (2 dcpext) and M2/M3 (dcpext plus HDMI on some machines)
    only raise the instance count.
  - An HDMI connector needs one more output enum value
    (`D3DKMDT_VOT_HDMI` = 5) chosen from the connector type that m1n1
    publishes. The table already carries the output per child.
- **EDID decoding** is standard VESA/CTA and independent of the SoC.
- **Instance pages.** One stride and base. The IPA is launch-contract data
  (the registry), not KMD logic beyond one constant.
- **m1n1.** Pipe rows come from the ADT (`display_ext.c`). The DCPAV and
  iBoot layouts are versioned in m1n1 (`os_firmware.version` checks), not
  in the KMD.
