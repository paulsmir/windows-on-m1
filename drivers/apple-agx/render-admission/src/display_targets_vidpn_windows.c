/* TBX-S2a 3/3: VidPN handling of external targets (k >= 1).  FULL GRAPHICS.
 *
 * Compiled only with APPLE_AGX_EXTERNAL_DISPLAY_VIDPN (not defined by the
 * project; a build variant), and acting only when the display-target table
 * has more than one target (Wom1ExternalDisplays and broker instances,
 * display_targets_windows.c).  The panel path 0 -> 0 keeps the existing
 * rc106/rc110 code in display.c unchanged; this file handles every other
 * path of a topology:
 *   - topology admission (identity paths, clone 0 -> k only with Clone),
 *   - EnumVidPnCofuncModality for external paths: target modes from the
 *     table (signal timing from AdmissionDisplaySignalFromMode), source
 *     modes of the target's sizes, identity scaling and rotation only,
 *   - IsSupportedVidPn for external paths,
 *   - CommitVidPn of an external source,
 *   - RecommendMonitorModes of an external target,
 *   - 3b: SetVidPnSourceAddress of source k through a broker client on
 *     instance page k, its LATCHED interrupt as CrtcVsync of target k, the
 *     instance's HOTPLUG bit as a DPC that calls IndicateChildStatus.
 * Deterministic parts are in display_targets.c (host test
 * display_targets_test).  NOT COMPILED WITH THE WDK on the TBX line. */
#include "render_admission.h"
#include "display_targets.h"

#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)

NTSTATUS AdmissionDisplayInstanceStartAtCommit(ADMISSION_CONTEXT *Context, ULONG Source);

#define ADMISSION_DISPLAY_MAX_PATHS (ADMISSION_DISPLAY_TARGETS_MAX * ADMISSION_DISPLAY_TARGETS_MAX)

static VOID FillSignal(D3DKMDT_VIDEO_SIGNAL_INFO *Signal, CONST ADMISSION_DISPLAY_SIGNAL *S) {
  RtlZeroMemory(Signal, sizeof(*Signal));
  Signal->VideoStandard = D3DKMDT_VSS_OTHER;
  Signal->ActiveSize.cx = S->ActiveWidth;
  Signal->ActiveSize.cy = S->ActiveHeight;
  Signal->TotalSize.cx = S->TotalWidth;
  Signal->TotalSize.cy = S->TotalHeight;
  Signal->PixelRate = S->PixelRate;
  Signal->HSyncFreq.Numerator = S->HSyncNumerator;
  Signal->HSyncFreq.Denominator = S->HSyncDenominator;
  Signal->VSyncFreq.Numerator = S->VSyncNumerator;
  Signal->VSyncFreq.Denominator = S->VSyncDenominator;
  Signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

/* The refresh of a signal in mHz (VSyncFreq is a rational). */
static ULONG SignalMilliHz(CONST D3DKMDT_VIDEO_SIGNAL_INFO *Signal) {
  if (Signal->VSyncFreq.Denominator == 0u)
    return 0u;
  return (ULONG)(((ULONGLONG)Signal->VSyncFreq.Numerator * 1000u +
                  Signal->VSyncFreq.Denominator / 2u) /
                 Signal->VSyncFreq.Denominator);
}

BOOLEAN AdmissionDisplayMultiTarget(ADMISSION_CONTEXT *Context) {
  return Context->DisplayTargets.Count > 1u ? TRUE : FALSE;
}

/* The path that ends on the panel (target 0), or NO_MORE_ELEMENTS. */
NTSTATUS AdmissionDisplayAcquirePanelPath(CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                                          D3DKMDT_HVIDPNTOPOLOGY Topology,
                                          CONST D3DKMDT_VIDPN_PRESENT_PATH **Path) {
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
  NTSTATUS status = TopologyInterface->pfnAcquireFirstPathInfo(Topology, &path);

  *Path = NULL;
  while (NT_SUCCESS(status) && status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET &&
         path != NULL) {
    if (path->VidPnTargetId == 0u) {
      *Path = path;
      return STATUS_SUCCESS;
    }
    status = TopologyInterface->pfnAcquireNextPathInfo(Topology, path, &next);
    (void)TopologyInterface->pfnReleasePathInfo(Topology, path);
    path = next;
    next = NULL;
  }
  /* finding 8: a success-class end without a path is "no panel path" */
  return NT_SUCCESS(status) ? STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET : status;
}

/* Every path of the topology as (source, target); FALSE when it does not
 * fit or the topology is not admitted. */
static NTSTATUS CollectPaths(CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                             D3DKMDT_HVIDPNTOPOLOGY Topology, ADMISSION_DISPLAY_PATH *Paths,
                             ULONG *Count) {
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
  NTSTATUS status = TopologyInterface->pfnAcquireFirstPathInfo(Topology, &path);

  *Count = 0u;
  while (NT_SUCCESS(status) && status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET &&
         path != NULL) {
    if (*Count >= ADMISSION_DISPLAY_MAX_PATHS) {
      (void)TopologyInterface->pfnReleasePathInfo(Topology, path);
      return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
    }
    Paths[*Count].Source = path->VidPnSourceId;
    Paths[*Count].Target = path->VidPnTargetId;
    ++*Count;
    status = TopologyInterface->pfnAcquireNextPathInfo(Topology, path, &next);
    (void)TopologyInterface->pfnReleasePathInfo(Topology, path);
    path = next;
    next = NULL;
  }
  return status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET ? STATUS_SUCCESS : status;
}

static BOOLEAN TopologyAdmitted(ADMISSION_CONTEXT *Context, CONST ADMISSION_DISPLAY_PATH *Paths,
                                ULONG Count) {
  KIRQL irql;
  BOOLEAN ok;

  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  ok = AdmissionDisplayTopologyOk(&Context->DisplayTargets, Paths, Count) ? TRUE : FALSE;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  return ok;
}

/* IsSupportedVidPn for the external paths of hDesiredVidPn (the panel path
 * is judged by display.c).  *Supported is FALSE when any external path or
 * the topology is refused. */
NTSTATUS AdmissionDisplayExternalIsSupported(ADMISSION_CONTEXT *Context,
                                             CONST DXGK_VIDPN_INTERFACE *VidPnInterface,
                                             D3DKMDT_HVIDPN VidPn,
                                             CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                                             D3DKMDT_HVIDPNTOPOLOGY Topology, BOOLEAN *Supported) {
  ADMISSION_DISPLAY_PATH paths[ADMISSION_DISPLAY_MAX_PATHS];
  ULONG count = 0u, i;
  NTSTATUS status = CollectPaths(TopologyInterface, Topology, paths, &count);

  *Supported = FALSE;
  if (!NT_SUCCESS(status))
    return status == STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED ? STATUS_SUCCESS : status;
  if (!TopologyAdmitted(Context, paths, count))
    return STATUS_SUCCESS;
  for (i = 0u; i < count; ++i) {
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *sourceSetInterface = NULL;
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
    CONST D3DKMDT_VIDPN_SOURCE_MODE *source = NULL;
    CONST D3DKMDT_VIDPN_TARGET_MODE *target = NULL;
    D3DKMDT_HVIDPNSOURCEMODESET sourceSet = 0;
    D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
    BOOLEAN ok;
    KIRQL irql;

    if (paths[i].Target == 0u)
      continue;
    status = VidPnInterface->pfnAcquireSourceModeSet(VidPn, paths[i].Source, &sourceSet,
                                                     &sourceSetInterface);
    if (NT_SUCCESS(status))
      status = sourceSetInterface->pfnAcquirePinnedModeInfo(sourceSet, &source);
    if (NT_SUCCESS(status))
      status = VidPnInterface->pfnAcquireTargetModeSet(VidPn, paths[i].Target, &targetSet,
                                                       &targetSetInterface);
    if (NT_SUCCESS(status))
      status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet, &target);
    if (NT_SUCCESS(status)) {
      KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
      ok = AdmissionDisplayExternalPathOk(
               &Context->DisplayTargets, paths[i].Target, source != NULL,
               source != NULL ? (ULONG)source->Format.Graphics.PrimSurfSize.cx : 0u,
               source != NULL ? (ULONG)source->Format.Graphics.PrimSurfSize.cy : 0u,
               target != NULL,
               target != NULL ? (ULONG)target->VideoSignalInfo.ActiveSize.cx : 0u,
               target != NULL ? (ULONG)target->VideoSignalInfo.ActiveSize.cy : 0u,
               target != NULL ? SignalMilliHz(&target->VideoSignalInfo) : 0u)
               ? TRUE : FALSE;
      KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
    } else {
      ok = FALSE;
    }
    if (target != NULL)
      targetSetInterface->pfnReleaseModeInfo(targetSet, target);
    if (targetSet != 0)
      VidPnInterface->pfnReleaseTargetModeSet(VidPn, targetSet);
    if (source != NULL)
      sourceSetInterface->pfnReleaseModeInfo(sourceSet, source);
    if (sourceSet != 0)
      VidPnInterface->pfnReleaseSourceModeSet(VidPn, sourceSet);
    if (!NT_SUCCESS(status))
      return status;
    if (!ok)
      return STATUS_SUCCESS;
  }
  *Supported = TRUE;
  return STATUS_SUCCESS;
}

static NTSTATUS AddTargetMode(CONST DXGK_VIDPNTARGETMODESET_INTERFACE *SetInterface,
                              D3DKMDT_HVIDPNTARGETMODESET Set, CONST ADMISSION_DISPLAY_MODE *Mode) {
  D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;
  ADMISSION_DISPLAY_SIGNAL signal;
  NTSTATUS status;

  if (!AdmissionDisplaySignalFromMode(Mode, &signal))
    return STATUS_SUCCESS; /* skip a mode with no valid signal */
  status = SetInterface->pfnCreateNewModeInfo(Set, &mode);
  if (!NT_SUCCESS(status))
    return status;
  /* as display.c: only our fields; the manager's Id and sentinels stay */
  FillSignal(&mode->VideoSignalInfo, &signal);
  mode->Preference = Mode->Preferred ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
  status = SetInterface->pfnAddMode(Set, mode);
  if (!NT_SUCCESS(status)) {
    (void)SetInterface->pfnReleaseModeInfo(Set, mode);
    if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
      status = STATUS_SUCCESS;
  }
  return status;
}

static NTSTATUS AddSourceMode(CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *SetInterface,
                              D3DKMDT_HVIDPNSOURCEMODESET Set, ULONG Width, ULONG Height) {
  D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
  D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID id;
  NTSTATUS status = SetInterface->pfnCreateNewModeInfo(Set, &mode);

  if (!NT_SUCCESS(status))
    return status;
  id = mode->Id; /* EXP1884: keep the manager's unique Id */
  RtlZeroMemory(mode, sizeof(*mode));
  mode->Id = id;
  mode->Type = D3DKMDT_RMT_GRAPHICS;
  mode->Format.Graphics.PrimSurfSize.cx = Width;
  mode->Format.Graphics.PrimSurfSize.cy = Height;
  mode->Format.Graphics.VisibleRegionSize = mode->Format.Graphics.PrimSurfSize;
  mode->Format.Graphics.Stride = Width * 4u;
  mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
  mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
  mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
  status = SetInterface->pfnAddMode(Set, mode);
  if (!NT_SUCCESS(status)) {
    (void)SetInterface->pfnReleaseModeInfo(Set, mode);
    if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
      status = STATUS_SUCCESS;
  }
  return status;
}

/* One external path of EnumVidPnCofuncModality. */
static NTSTATUS CofuncExternalPath(ADMISSION_CONTEXT *Context,
                                   CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args,
                                   CONST DXGK_VIDPN_INTERFACE *VidPnInterface,
                                   CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                                   D3DKMDT_HVIDPNTOPOLOGY Topology,
                                   CONST D3DKMDT_VIDPN_PRESENT_PATH *Path) {
  D3DKMDT_HVIDPN vidPn = Args->hConstrainingVidPn;
  CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
  CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *sourceSetInterface = NULL;
  CONST D3DKMDT_VIDPN_TARGET_MODE *pinnedTarget = NULL;
  CONST D3DKMDT_VIDPN_SOURCE_MODE *pinnedSource = NULL;
  D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
  D3DKMDT_HVIDPNSOURCEMODESET sourceSet = 0;
  ADMISSION_DISPLAY_TARGET snapshot;
  ULONG pinnedWidth = 0u, pinnedHeight = 0u, i;
  BOOLEAN targetPivot = Args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET &&
                        Args->EnumPivot.VidPnTargetId == Path->VidPnTargetId;
  BOOLEAN sourcePivot = Args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE &&
                        Args->EnumPivot.VidPnSourceId == Path->VidPnSourceId;
  KIRQL irql;
  NTSTATUS status;

  /* the target's modes as they are now (the table may change in the DPC) */
  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  snapshot = Context->DisplayTargets.Target[Path->VidPnTargetId];
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  if (!snapshot.Connected || snapshot.ModeCount == 0u)
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;

  status = VidPnInterface->pfnAcquireTargetModeSet(vidPn, Path->VidPnTargetId, &targetSet,
                                                   &targetSetInterface);
  if (NT_SUCCESS(status))
    status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet, &pinnedTarget);
  if (!NT_SUCCESS(status))
    goto Exit;
  if (pinnedTarget != NULL) {
    pinnedWidth = (ULONG)pinnedTarget->VideoSignalInfo.ActiveSize.cx;
    pinnedHeight = (ULONG)pinnedTarget->VideoSignalInfo.ActiveSize.cy;
  } else if (!targetPivot) {
    (void)VidPnInterface->pfnReleaseTargetModeSet(vidPn, targetSet);
    targetSet = 0;
    targetSetInterface = NULL;
    ULONG pinnedSourceWidth = 0u, pinnedSourceHeight = 0u;
    BOOLEAN haveSource = FALSE;
    /* finding 7: a pinned source restricts the targets to its size
     * (identity scaling only on external paths) */
    {
      CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *si = NULL;
      CONST D3DKMDT_VIDPN_SOURCE_MODE *ps = NULL;
      D3DKMDT_HVIDPNSOURCEMODESET ss = 0;
      if (NT_SUCCESS(VidPnInterface->pfnAcquireSourceModeSet(vidPn, Path->VidPnSourceId, &ss, &si))) {
        if (NT_SUCCESS(si->pfnAcquirePinnedModeInfo(ss, &ps)) && ps != NULL) {
          haveSource = TRUE;
          pinnedSourceWidth = (ULONG)ps->Format.Graphics.PrimSurfSize.cx;
          pinnedSourceHeight = (ULONG)ps->Format.Graphics.PrimSurfSize.cy;
          si->pfnReleaseModeInfo(ss, ps);
        }
        VidPnInterface->pfnReleaseSourceModeSet(vidPn, ss);
      }
    }
    status = VidPnInterface->pfnCreateNewTargetModeSet(vidPn, Path->VidPnTargetId, &targetSet,
                                                       &targetSetInterface);
    for (i = 0u; NT_SUCCESS(status) && i < snapshot.ModeCount; ++i) {
      if (!AdmissionDisplayTargetModeFitsSource(&snapshot.Modes[i], haveSource ? 1u : 0u,
                                                pinnedSourceWidth, pinnedSourceHeight))
        continue;
      status = AddTargetMode(targetSetInterface, targetSet, &snapshot.Modes[i]);
    }
    if (NT_SUCCESS(status))
      status = VidPnInterface->pfnAssignTargetModeSet(vidPn, Path->VidPnTargetId, targetSet);
    if (!NT_SUCCESS(status))
      goto Exit;
    targetSet = 0;
    targetSetInterface = NULL;
  }

  /* source k (an external source; source 0 of a clone path is the panel's) */
  if (Path->VidPnSourceId != 0u && !sourcePivot) {
    status = VidPnInterface->pfnAcquireSourceModeSet(vidPn, Path->VidPnSourceId, &sourceSet,
                                                     &sourceSetInterface);
    if (NT_SUCCESS(status))
      status = sourceSetInterface->pfnAcquirePinnedModeInfo(sourceSet, &pinnedSource);
    if (!NT_SUCCESS(status))
      goto Exit;
    if (pinnedSource == NULL) {
      (void)VidPnInterface->pfnReleaseSourceModeSet(vidPn, sourceSet);
      sourceSet = 0;
      sourceSetInterface = NULL;
      status = VidPnInterface->pfnCreateNewSourceModeSet(vidPn, Path->VidPnSourceId,
                                                         &sourceSet, &sourceSetInterface);
      /* identity only: one source per target size (or the pinned target's) */
      for (i = 0u; NT_SUCCESS(status) && i < snapshot.ModeCount; ++i) {
        if (pinnedTarget != NULL && (snapshot.Modes[i].Width != pinnedWidth ||
                                     snapshot.Modes[i].Height != pinnedHeight))
          continue;
        status = AddSourceMode(sourceSetInterface, sourceSet, snapshot.Modes[i].Width,
                               snapshot.Modes[i].Height);
      }
      if (NT_SUCCESS(status))
        status = VidPnInterface->pfnAssignSourceModeSet(vidPn, Path->VidPnSourceId, sourceSet);
      if (!NT_SUCCESS(status))
        goto Exit;
      sourceSet = 0;
      sourceSetInterface = NULL;
    }
  }

  {
    D3DKMDT_VIDPN_PRESENT_PATH updated = *Path;
    BOOLEAN changed = FALSE;
    /* d3dkmddi.h (EnumVidPnCofuncModality): with a scaling or rotation
     * pivot on this path, that support is not to be updated */
    BOOLEAN scalingPivot = Args->EnumPivotType == D3DKMDT_EPT_SCALING &&
                           Args->EnumPivot.VidPnSourceId == Path->VidPnSourceId &&
                           Args->EnumPivot.VidPnTargetId == Path->VidPnTargetId;
    BOOLEAN rotationPivot = Args->EnumPivotType == D3DKMDT_EPT_ROTATION &&
                            Args->EnumPivot.VidPnSourceId == Path->VidPnSourceId &&
                            Args->EnumPivot.VidPnTargetId == Path->VidPnTargetId;
    if (!scalingPivot && Path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
      RtlZeroMemory(&updated.ContentTransformation.ScalingSupport,
                    sizeof(updated.ContentTransformation.ScalingSupport));
      updated.ContentTransformation.ScalingSupport.Identity = 1;
      changed = TRUE;
    }
    if (!rotationPivot && Path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
      RtlZeroMemory(&updated.ContentTransformation.RotationSupport,
                    sizeof(updated.ContentTransformation.RotationSupport));
      updated.ContentTransformation.RotationSupport.Identity = 1;
      updated.ContentTransformation.RotationSupport.Offset0 = 1;
      changed = TRUE;
    }
    if (changed)
      status = TopologyInterface->pfnUpdatePathSupportInfo(Topology, &updated);
  }

  /* AcquirePinnedModeInfo returns the success-class MODE_NOT_PINNED when
   * nothing is pinned; report plain success to the caller. */
  if (NT_SUCCESS(status))
    status = STATUS_SUCCESS;

Exit:
  if (pinnedSource != NULL)
    sourceSetInterface->pfnReleaseModeInfo(sourceSet, pinnedSource);
  if (sourceSet != 0)
    VidPnInterface->pfnReleaseSourceModeSet(vidPn, sourceSet);
  if (pinnedTarget != NULL && targetSetInterface != NULL)
    targetSetInterface->pfnReleaseModeInfo(targetSet, pinnedTarget);
  if (targetSet != 0)
    VidPnInterface->pfnReleaseTargetModeSet(vidPn, targetSet);
  return status;
}

/* EnumVidPnCofuncModality for every external path (display.c runs the
 * panel path).  Refuses a topology the table does not admit. */
NTSTATUS AdmissionDisplayExternalCofunc(ADMISSION_CONTEXT *Context,
                                        CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args,
                                        CONST DXGK_VIDPN_INTERFACE *VidPnInterface,
                                        CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                                        D3DKMDT_HVIDPNTOPOLOGY Topology) {
  ADMISSION_DISPLAY_PATH paths[ADMISSION_DISPLAY_MAX_PATHS];
  ULONG count = 0u, i;
  NTSTATUS status = CollectPaths(TopologyInterface, Topology, paths, &count);

  if (!NT_SUCCESS(status))
    return status;
  if (!TopologyAdmitted(Context, paths, count))
    return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
  for (i = 0u; i < count; ++i) {
    CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    if (paths[i].Target == 0u)
      continue;
    status = TopologyInterface->pfnAcquirePathInfo(Topology, paths[i].Source, paths[i].Target,
                                                   &path);
    if (!NT_SUCCESS(status))
      return status;
    status = CofuncExternalPath(Context, Args, VidPnInterface, TopologyInterface, Topology, path);
    (void)TopologyInterface->pfnReleasePathInfo(Topology, path);
    if (!NT_SUCCESS(status))
      return status;
  }
  return STATUS_SUCCESS;
}

/* CommitVidPn of source k >= 1: commit (or drop) the external target(s) it
 * drives.  The panel's source 0 stays in display.c. */
NTSTATUS AdmissionDisplayExternalCommit(ADMISSION_CONTEXT *Context,
                                        CONST DXGKARG_COMMITVIDPN *CommitVidPn) {
  CONST DXGK_VIDPN_INTERFACE *vidPnInterface = NULL;
  CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topologyInterface = NULL;
  CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
  CONST D3DKMDT_VIDPN_TARGET_MODE *pinned = NULL;
  D3DKMDT_HVIDPNTOPOLOGY topology = 0;
  D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
  D3DDDI_VIDEO_PRESENT_TARGET_ID target = 0;
  SIZE_T paths = 0;
  ULONG source = CommitVidPn->AffectedVidPnSourceId;
  BOOLEAN skipStart = FALSE;
  ADMISSION_DISPLAY_MODE mode;
  KIRQL irql;
  NTSTATUS status;

  if (source == 0u || !AdmissionDisplayTargetsSourceOk(&Context->DisplayTargets, source))
    return STATUS_INVALID_PARAMETER;
  if (CommitVidPn->Flags.PathPoweredOff || CommitVidPn->hFunctionalVidPn == 0) {
    KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
    Context->DisplayTargets.Target[source].Visible = 0u;
    KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
    return STATUS_SUCCESS;
  }
  status = Context->Interface.DxgkCbQueryVidPnInterface(
      CommitVidPn->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidPnInterface);
  if (NT_SUCCESS(status))
    status = vidPnInterface->pfnGetTopology(CommitVidPn->hFunctionalVidPn, &topology,
                                            &topologyInterface);
  if (NT_SUCCESS(status))
    status = topologyInterface->pfnGetNumPathsFromSource(topology, source, &paths);
  if (status == STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY || (NT_SUCCESS(status) && paths == 0)) {
    /* source k left the topology: its target is no longer committed */
    KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
    Context->DisplayTargets.Target[source].Committed = 0u;
    Context->DisplayTargets.Target[source].Visible = 0u;
    KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
    return STATUS_SUCCESS;
  }
  if (!NT_SUCCESS(status))
    return status;
  if (paths != 1)
    return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED; /* external sources do not clone */
  status = topologyInterface->pfnEnumPathTargetsFromSource(topology, source, 0, &target);
  if (NT_SUCCESS(status))
    status = vidPnInterface->pfnAcquireTargetModeSet(CommitVidPn->hFunctionalVidPn, target,
                                                     &targetSet, &targetSetInterface);
  if (NT_SUCCESS(status))
    status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet, &pinned);
  /* STATUS_GRAPHICS_MODE_NOT_PINNED (0x401E0307) is a success-class
   * status: an unpinned target mode must be tested on the pointer. */
  if (NT_SUCCESS(status) && pinned == NULL)
    status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  if (NT_SUCCESS(status) && pinned != NULL) {
    RtlZeroMemory(&mode, sizeof(mode));
    mode.Width = (ULONG)pinned->VideoSignalInfo.ActiveSize.cx;
    mode.Height = (ULONG)pinned->VideoSignalInfo.ActiveSize.cy;
    mode.RefreshMilliHz = SignalMilliHz(&pinned->VideoSignalInfo);
    KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
    status = AdmissionDisplayTargetsCommit(&Context->DisplayTargets, source, (ULONG)target, &mode)
                 ? STATUS_SUCCESS
                 : STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    /* d3dkmddi.h (CommitVidPn MonitorConnectivityChecks): with the checks
     * ignored, a path to a target without a monitor is not an error; nothing
     * is committed to hardware and its flips complete without a present. */
    if (!NT_SUCCESS(status) &&
        CommitVidPn->MonitorConnectivityChecks == D3DKMDT_MCC_IGNORE &&
        !AdmissionDisplayTargetsConnected(&Context->DisplayTargets, (ULONG)target))
      skipStart = TRUE;
    KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
    if (skipStart) {
      status = STATUS_SUCCESS;
    } else
    /* finding 5: qualify and register the instance here (PASSIVE); a
     * deferred flip of the previous mode is completed, not queued with the
     * new geometry */
    if (NT_SUCCESS(status))
      status = AdmissionDisplayInstanceStartAtCommit(Context, source);
  }
  if (pinned != NULL)
    targetSetInterface->pfnReleaseModeInfo(targetSet, pinned);
  if (targetSet != 0)
    vidPnInterface->pfnReleaseTargetModeSet(CommitVidPn->hFunctionalVidPn, targetSet);
  return status;
}

/* RecommendMonitorModes of an external target: its modes, the preferred one
 * marked (the monitor's EDID preferred mode when there is one). */
NTSTATUS AdmissionDisplayExternalMonitorModes(ADMISSION_CONTEXT *Context,
                                              CONST DXGKARG_RECOMMENDMONITORMODES *Args) {
  CONST DXGK_MONITORSOURCEMODESET_INTERFACE *set = Args->pMonitorSourceModeSetInterface;
  ADMISSION_DISPLAY_TARGET snapshot;
  ADMISSION_DISPLAY_MODE preferred;
  BOOLEAN havePreferred;
  ULONG i;
  KIRQL irql;
  NTSTATUS status = STATUS_SUCCESS;

  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  snapshot = Context->DisplayTargets.Target[Args->VideoPresentTargetId];
  havePreferred = AdmissionDisplayTargetsPreferred(&Context->DisplayTargets,
                                                   Args->VideoPresentTargetId, &preferred)
                      ? TRUE : FALSE;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  for (i = 0u; i < snapshot.ModeCount; ++i) {
    D3DKMDT_MONITOR_SOURCE_MODE *mode = NULL;
    ADMISSION_DISPLAY_SIGNAL signal;
    CONST ADMISSION_DISPLAY_MODE *m = &snapshot.Modes[i];

    if (!AdmissionDisplaySignalFromMode(m, &signal))
      continue;
    status = set->pfnCreateNewModeInfo(Args->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status))
      break;
    RtlZeroMemory(mode, sizeof(*mode));
    FillSignal(&mode->VideoSignalInfo, &signal);
    mode->Origin = D3DKMDT_MCO_DRIVER;
    mode->Preference = havePreferred && preferred.Width == m->Width &&
                               preferred.Height == m->Height &&
                               preferred.RefreshMilliHz == m->RefreshMilliHz
                           ? D3DKMDT_MP_PREFERRED
                           : D3DKMDT_MP_NOTPREFERRED;
    mode->ColorBasis = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    mode->ColorCoeffDynamicRanges.FourthChannel = 8;
    status = set->pfnAddMode(Args->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status)) {
      (void)set->pfnReleaseModeInfo(Args->hMonitorSourceModeSet, mode);
      if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
        status = STATUS_SUCCESS;
        continue;
      }
      break;
    }
  }
  return status;
}

/* SetVidPnSourceVisibility(D3DDDI_ID_ALL): every external source too. */
VOID AdmissionDisplayExternalVisibilityAll(ADMISSION_CONTEXT *Context, BOOLEAN Visible) {
  KIRQL irql;
  ULONG k;

  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  for (k = 1u; k < Context->DisplayTargets.Count; ++k)
    Context->DisplayTargets.Target[k].Visible = Visible ? 1u : 0u;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
}

/* SetVidPnSourceVisibility of source k >= 1: table state only (the
 * instance's power command belongs to the per-instance broker client, 3b). */
NTSTATUS AdmissionDisplayExternalVisibility(ADMISSION_CONTEXT *Context, ULONG Source,
                                            BOOLEAN Visible) {
  KIRQL irql;

  if (!AdmissionDisplayTargetsSourceOk(&Context->DisplayTargets, Source))
    return STATUS_INVALID_PARAMETER;
  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  Context->DisplayTargets.Target[Source].Visible = Visible ? 1u : 0u;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  return STATUS_SUCCESS;
}


/* ---- 3b: per-instance broker clients ----
 *
 * The instance page's present block (offset 0x000-0x1ff) has the panel
 * broker's register layout; the shared client adds
 * APPLE_AGX_SCANOUT_MMIO_OFFSET to every register, so the Io subtracts it.
 * Instance k's client registers the same pool as the panel (one guest
 * pool, mapped by m1n1 into the external pipe's DARTs, BROKER_EXT_ABI
 * 8.5) and presents the flips of source k. */

#define ADMISSION_INSTANCE_STRIDE 0x4000u
#define ADMISSION_INSTANCE_BLOCK 0x200u
#define ADMISSION_INSTANCE_IRQ_HOTPLUG (1u << 2) /* AXD_IRQ_HOTPLUG */
#define ADMISSION_INSTANCE_IRQ_NO_SWAP (1u << 4) /* AXD_IRQ_NO_SWAP: set with LATCHED */
#define ADMISSION_INSTANCE_IRQ_EXTRA (ADMISSION_INSTANCE_IRQ_HOTPLUG | ADMISSION_INSTANCE_IRQ_NO_SWAP)
#define ADMISSION_INSTANCE_RELEASE_MS 1000ULL
#define ADMISSION_INSTANCE_RETRIES 3u /* of one flip after IRQ_ERROR (the panel's RQ-1 idea) */
#define ADMISSION_INSTANCE_MAX_POLLS 40000u
#define ADMISSION_INSTANCE_REGISTER_MS 2000ULL

static volatile UCHAR *InstanceBlock(struct _ADMISSION_DISPLAY_INSTANCE *I) {
  return I->Adapter->DisplayInstancePages + (SIZE_T)(I->Instance - 1u) * ADMISSION_INSTANCE_STRIDE;
}

static BOOLEAN InstanceOffset(APPLE_AGX_SCANOUT_U32 Offset, APPLE_AGX_SCANOUT_U32 Width,
                              ULONG *Out) {
  if (Offset < APPLE_AGX_SCANOUT_MMIO_OFFSET)
    return FALSE;
  Offset -= APPLE_AGX_SCANOUT_MMIO_OFFSET;
  if (Width == 0u || Offset > ADMISSION_INSTANCE_BLOCK || Width > ADMISSION_INSTANCE_BLOCK - Offset)
    return FALSE;
  *Out = Offset;
  return TRUE;
}

static APPLE_AGX_SCANOUT_U64 InstanceNow(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  return (APPLE_AGX_SCANOUT_U64)(KeQueryInterruptTime() / 10000ULL);
}

static APPLE_AGX_SCANOUT_BOOL InstanceRead32(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                             APPLE_AGX_SCANOUT_U32 *Value) {
  struct _ADMISSION_DISPLAY_INSTANCE *i = Context;
  ULONG at;
  if (i == NULL || Value == NULL || i->Adapter->DisplayInstancePages == NULL ||
      !InstanceOffset(Offset, sizeof(*Value), &at))
    return APPLE_AGX_SCANOUT_FALSE;
  *Value = READ_REGISTER_ULONG((volatile ULONG *)(InstanceBlock(i) + at));
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL InstanceRead64(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                             APPLE_AGX_SCANOUT_U64 *Value) {
  struct _ADMISSION_DISPLAY_INSTANCE *i = Context;
  ULONG at;
  if (i == NULL || Value == NULL || i->Adapter->DisplayInstancePages == NULL ||
      !InstanceOffset(Offset, sizeof(*Value), &at))
    return APPLE_AGX_SCANOUT_FALSE;
  *Value = READ_REGISTER_ULONG64((volatile ULONG64 *)(InstanceBlock(i) + at));
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL InstanceWrite32(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                              APPLE_AGX_SCANOUT_U32 Value) {
  struct _ADMISSION_DISPLAY_INSTANCE *i = Context;
  ULONG at;
  if (i == NULL || i->Adapter->DisplayInstancePages == NULL ||
      !InstanceOffset(Offset, sizeof(Value), &at))
    return APPLE_AGX_SCANOUT_FALSE;
  WRITE_REGISTER_ULONG((volatile ULONG *)(InstanceBlock(i) + at), Value);
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL InstanceWrite64(void *Context, APPLE_AGX_SCANOUT_U32 Offset,
                                              APPLE_AGX_SCANOUT_U64 Value) {
  struct _ADMISSION_DISPLAY_INSTANCE *i = Context;
  ULONG at;
  if (i == NULL || i->Adapter->DisplayInstancePages == NULL ||
      !InstanceOffset(Offset, sizeof(Value), &at))
    return APPLE_AGX_SCANOUT_FALSE;
  WRITE_REGISTER_ULONG64((volatile ULONG64 *)(InstanceBlock(i) + at), Value);
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL InstancePause(void *Context) {
  LARGE_INTEGER interval;
  UNREFERENCED_PARAMETER(Context);
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return APPLE_AGX_SCANOUT_FALSE;
  interval.QuadPart = -10000LL;
  return NT_SUCCESS(KeDelayExecutionThread(KernelMode, FALSE, &interval))
             ? APPLE_AGX_SCANOUT_TRUE : APPLE_AGX_SCANOUT_FALSE;
}

/* PASSIVE (first flip of source k after its commit): qualify instance k,
 * register the panel's pool on it and enable its interrupts. */
static NTSTATUS InstanceStart(ADMISSION_CONTEXT *Context, ULONG Instance) {
  struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[Instance];
  ADMISSION_SCANOUT_MEMORY_VIEW window;
  APPLE_AGX_SCANOUT_IO io;

  if (i->Ready)
    return STATUS_SUCCESS;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL || Context->DisplayInstancePages == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  if (!NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &window)))
    return STATUS_INVALID_DEVICE_STATE;
  i->Adapter = Context;
  i->Instance = Instance;
  RtlZeroMemory(&io, sizeof(io));
  io.Context = i;
  io.NowMs = InstanceNow;
  io.Read32 = InstanceRead32;
  io.Read64 = InstanceRead64;
  io.Write32 = InstanceWrite32;
  io.Write64 = InstanceWrite64;
  io.Pause = InstancePause;
  if (AppleAgxScanoutInitialize(&i->Client, &io, 1ULL, ADMISSION_INSTANCE_MAX_POLLS) !=
          AppleAgxScanoutOk ||
      AppleAgxScanoutQualify(&i->Client) != AppleAgxScanoutOk ||
      AppleAgxScanoutRegisterPool(&i->Client, window.GuestIpaAddress, window.Bytes,
                                  InstanceNow(NULL) + ADMISSION_INSTANCE_REGISTER_MS) !=
          AppleAgxScanoutOk ||
      AppleAgxScanoutEnableInterrupts(&i->Client) != AppleAgxScanoutOk)
    return STATUS_DEVICE_HARDWARE_ERROR;
  /* Review finding 2: the shared client enables LATCHED | ERROR only;
   * HOTPLUG (bit 2) and NO_SWAP (bit 4) of the instance's IRQ_ENABLE are
   * kept on (they are already on from AdmissionDisplayInstancesArm). */
  (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_ENABLE,
                        APPLE_AGX_SCANOUT_IRQ_MASK | ADMISSION_INSTANCE_IRQ_EXTRA);
  i->Ready = TRUE;
  return STATUS_SUCCESS;
}

/* ---- 3b flips: review fixes 2026-11-17 (findings 1, 3, 5, 9) ----
 *
 * One flip is outstanding per instance.  A flip that arrives while one is
 * pending is kept as the instance's deferred flip (latest wins) and queued
 * by the ISR when the pending one latches (or fails), so the flip DDI does
 * not fail with BUSY.  A flip on a source whose target is not connected or
 * not committed (unplug in progress) is completed at once with its vsync,
 * because dxgkrnl removes the path only after the hot-plug notification. */

typedef struct _ADMISSION_INSTANCE_FLIP {
  struct _ADMISSION_DISPLAY_INSTANCE *Instance;
  ADMISSION_CONTEXT *Adapter;
  APPLE_AGX_U64 Offset;
  ULONGLONG Address;
  ULONGLONG PresentId; /* MPO3 plane 0 PresentId, 0 for the legacy DDI */
  BOOLEAN Mpo;
  BOOLEAN Complete; /* no present: report the vsync now */
  APPLE_AGX_SCANOUT_RESULT Result;
} ADMISSION_INSTANCE_FLIP;

static VOID InstanceNotify(ADMISSION_CONTEXT *Context, ULONG Target, ULONGLONG Address,
                           BOOLEAN Mpo, ULONGLONG PresentId) {
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 info;

  RtlZeroMemory(&data, sizeof(data));
  RtlZeroMemory(&info, sizeof(info));
  if (Mpo) {
    info.LayerIndex = 0u;
    info.PresentId = PresentId;
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
    data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = Target;
    data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1u;
    data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &info;
  } else {
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    data.CrtcVsync.VidPnTargetId = Target;
    data.CrtcVsync.PhysicalAddress.QuadPart = (LONGLONG)Address;
  }
  Context->Interface.DxgkCbNotifyInterrupt(Context->Interface.DeviceHandle, &data);
}

/* At device IRQL (ISR or synchronized routine): queue Offset on instance k. */
static APPLE_AGX_SCANOUT_RESULT InstanceQueueAtDirql(struct _ADMISSION_DISPLAY_INSTANCE *I,
                                                     APPLE_AGX_U64 Offset, ULONGLONG Address,
                                                     BOOLEAN Mpo, ULONGLONG PresentId) {
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_RESULT r = AppleAgxScanoutQueuePresent(&I->Client, Offset, &sequence);
  if (r == AppleAgxScanoutOk) {
    I->PendingOffset = Offset;
    I->PendingAddress = Address;
    I->PendingMpo = Mpo;
    I->PendingPresentId = PresentId;
  }
  return r;
}

static KSYNCHRONIZE_ROUTINE InstanceFlipSynchronized;

static BOOLEAN InstanceFlipSynchronized(PVOID SynchronizeContext) {
  ADMISSION_INSTANCE_FLIP *f = (ADMISSION_INSTANCE_FLIP *)SynchronizeContext;
  struct _ADMISSION_DISPLAY_INSTANCE *i = f->Instance;

  if (f->Complete) {
    InstanceNotify(f->Adapter, i->Instance, f->Address, f->Mpo, f->PresentId);
    (void)f->Adapter->Interface.DxgkCbQueueDpc(f->Adapter->Interface.DeviceHandle);
    f->Result = AppleAgxScanoutOk;
    return TRUE;
  }
  if (i->Client.PresentPending) {
    /* finding 5: keep the newest flip; the ISR queues it at the latch */
    if (i->DeferredValid && i->DeferredMpo) {
      /* the replaced MPO flip still completes (dropped frame) */
      InstanceNotify(f->Adapter, i->Instance, i->DeferredAddress, TRUE, i->DeferredPresentId);
    }
    i->DeferredValid = TRUE;
    i->DeferredOffset = f->Offset;
    i->DeferredAddress = f->Address;
    i->DeferredMpo = f->Mpo;
    i->DeferredPresentId = f->PresentId;
    f->Result = AppleAgxScanoutOk;
    return TRUE;
  }
  f->Result = InstanceQueueAtDirql(i, f->Offset, f->Address, f->Mpo, f->PresentId);
  return TRUE;
}

/* The flip of source k >= 1 from either DDI.  hAllocation / segment /
 * address as DXGKARG_SETVIDPNSOURCEADDRESS carries them. */
static NTSTATUS ExternalFlip(ADMISSION_CONTEXT *Context, ULONG Source, HANDLE Allocation,
                             UINT Segment, LONGLONG PrimaryAddress, BOOLEAN Mpo,
                             ULONGLONG PresentId) {
  struct _ADMISSION_DISPLAY_INSTANCE *i;
  ADMISSION_ALLOCATION_HANDLE *allocation;
  ADMISSION_SCANOUT_MEMORY_VIEW window;
  ADMISSION_DISPLAY_MODE mode;
  ADMISSION_INSTANCE_FLIP f;
  ULONGLONG bytes;
  ULONG format;
  BOOLEAN committed;
  BOOLEAN done = FALSE;
  KIRQL irql;
  NTSTATUS status;

  if (Source == 0u || !AdmissionDisplayTargetsSourceOk(&Context->DisplayTargets, Source) ||
      Allocation == NULL || Segment != ADMISSION_MEMORY_LOCAL_SEGMENT || PrimaryAddress <= 0)
    return STATUS_INVALID_PARAMETER;
  i = &Context->DisplayInstance[Source];
  RtlZeroMemory(&f, sizeof(f));
  f.Instance = i;
  f.Adapter = Context;
  f.Address = (ULONGLONG)PrimaryAddress;
  f.Mpo = Mpo;
  f.PresentId = PresentId;
  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  committed = Context->DisplayTargets.Target[Source].Committed &&
              Context->DisplayTargets.Target[Source].Connected &&
              Context->DisplayTargets.Target[Source].Source == Source;
  mode = Context->DisplayTargets.Target[Source].Mode;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  i->Adapter = Context;
  i->Instance = Source;
  /* finding 5: an unplugged / uncommitted target or an instance that did
   * not start completes the flip without a present. */
  if (!committed || !i->Ready) {
    f.Complete = TRUE;
    status = Context->Interface.DxgkCbSynchronizeExecution(
        Context->Interface.DeviceHandle, InstanceFlipSynchronized, &f, 0u, &done);
    return NT_SUCCESS(status) && done ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
  }
  allocation = (ADMISSION_ALLOCATION_HANDLE *)Allocation;
  if (allocation->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC)
    return STATUS_INVALID_HANDLE;
  if (allocation->Object.Description.Width != mode.Width ||
      allocation->Object.Description.Height != mode.Height)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE; /* identity only */
  format = AdmissionScanoutFormatCode(Context,
                                      (D3DDDIFORMAT)allocation->Object.Description.Format);
  if (format == 0u)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  if (!NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &window)))
    return STATUS_INVALID_ADDRESS;
  bytes = (ULONGLONG)allocation->Object.Description.Pitch * mode.Height;
  if (AppleAgxLocalSegmentAddressToGpuVa(
          ADMISSION_MEMORY_LOCAL_SEGMENT, Segment, Context->Memory.Topology.Local.Base,
          window.Bytes, 0ULL, (APPLE_AGX_U64)PrimaryAddress,
          (bytes + (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) & ~(APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL),
          0ULL, &f.Offset) != AppleAgxLocalSegmentAddressOk)
    return STATUS_INVALID_ADDRESS;
  /* geometry: written while no flip of this instance runs at DIRQL with a
   * different mode (the mode changes only through CommitVidPn) */
  i->Client.PresentFormat = format;
  i->Client.PresentWidth = mode.Width;
  i->Client.PresentHeight = mode.Height;
  i->Client.PresentStride = allocation->Object.Description.Pitch;
  i->Client.PresentSurfaceBytes = bytes;
  i->Client.PresentDestOrigin = 0u;
  i->Client.PresentDestSize = mode.Width | (mode.Height << 16);
  f.Result = AppleAgxScanoutTransportFailed;
  status = Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, InstanceFlipSynchronized, &f, 0u, &done);
  if (!NT_SUCCESS(status) || !done)
    return STATUS_DEVICE_BUSY;
  return f.Result == AppleAgxScanoutOk ? STATUS_SUCCESS : STATUS_DEVICE_HARDWARE_ERROR;
}

/* DxgkDdiSetVidPnSourceAddress of source k >= 1. */
NTSTATUS AdmissionDisplayExternalPresent(ADMISSION_CONTEXT *Context,
                                         CONST DXGKARG_SETVIDPNSOURCEADDRESS *Args) {
  return ExternalFlip(Context, Args->VidPnSourceId, Args->hAllocation, Args->PrimarySegment,
                      Args->PrimaryAddress.QuadPart, FALSE, 0ULL);
}

/* Finding 1: DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 of source
 * k >= 1 (dxgkrnl flips every source through it while MPO3 is reported).
 * External targets show one plane: layer 0, enabled or off. */
NTSTATUS AdmissionDisplayExternalSet3(ADMISSION_CONTEXT *Context,
                                      DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Args) {
  DXGK_MULTIPLANE_OVERLAY_PLANE3 *plane;
  const DXGK_PRIMARYCONTEXTDATA *primary;

  if (Args->PlaneCount > 1u || (Args->PlaneCount != 0u && Args->ppPlanes == NULL))
    return STATUS_INVALID_PARAMETER;
  Args->OutputFlags.Value = 0u;
  if (Args->PlaneCount == 0u)
    return STATUS_SUCCESS; /* nothing to show; the last surface stays */
  plane = Args->ppPlanes[0];
  if (plane == NULL || plane->LayerIndex != 0u)
    return STATUS_INVALID_PARAMETER;
  plane->OutputFlags.Value = 0u;
  if (!plane->InputFlags.Enabled) {
    /* plane off: complete its PresentId at once; the pipe keeps its frame */
    struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[Args->VidPnSourceId];
    ADMISSION_INSTANCE_FLIP f;
    BOOLEAN done = FALSE;
    if (!AdmissionDisplayTargetsSourceOk(&Context->DisplayTargets, Args->VidPnSourceId))
      return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&f, sizeof(f));
    i->Adapter = Context;
    i->Instance = Args->VidPnSourceId;
    f.Instance = i;
    f.Adapter = Context;
    f.Address = i->ActiveAddress;
    f.Mpo = TRUE;
    f.PresentId = plane->PresentId;
    f.Complete = TRUE;
    return NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
               Context->Interface.DeviceHandle, InstanceFlipSynchronized, &f, 0u, &done)) &&
                   done
               ? STATUS_SUCCESS
               : STATUS_DEVICE_BUSY;
  }
  if (plane->ContextCount == 0u || plane->ppContextData == NULL ||
      plane->ppContextData[0] == NULL)
    return STATUS_INVALID_PARAMETER;
  primary = plane->ppContextData[0];
  return ExternalFlip(Context, Args->VidPnSourceId, primary->hAllocation, primary->SegmentId,
                      primary->SegmentAddress.QuadPart, TRUE, plane->PresentId);
}

/* ISR (DIRQL), shared scanout vINTID.  Per external instance:
 *   HOTPLUG  -> acknowledged, DPC refreshes the connector (finding 2);
 *   ERROR    -> the failed flip is taken off the client and completed as a
 *               dropped frame (finding 3);
 *   LATCHED  -> vsync of target k, unless NO_SWAP (finding 9: a swap that
 *               completed at unplug is not a vblank);
 *   then the deferred flip, if any, is queued (finding 5). */
BOOLEAN AdmissionDisplayInstancesInterrupt(ADMISSION_CONTEXT *Context) {
  ULONG k;
  BOOLEAN handled = FALSE, dpc = FALSE;

  if (Context->DisplayInstancePages == NULL)
    return FALSE;
  for (k = 1u; k < Context->DisplayTargets.Count; ++k) {
    struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[k];
    APPLE_AGX_SCANOUT_U32 raw = 0u, status = 0u;
    APPLE_AGX_SCANOUT_U64 latched = 0ULL;
    APPLE_AGX_SCANOUT_RESULT r;
    BOOLEAN failed = FALSE, latchedNow = FALSE, vblank = FALSE;
    ULONG target = AdmissionDisplayTargetsVsyncTarget(&Context->DisplayTargets, k);

    i->Adapter = Context;
    i->Instance = k;
    if (!InstanceRead32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS, &raw))
      continue;
    if ((raw & ADMISSION_INSTANCE_IRQ_HOTPLUG) != 0u) {
      (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS,
                            ADMISSION_INSTANCE_IRQ_HOTPLUG);
      InterlockedExchange(&Context->DisplayHotplugPending, 1);
      handled = dpc = TRUE;
    }
    if (!i->Ready) {
      /* NO_SWAP belongs to a flip; without a started client just clear it */
      if ((raw & ADMISSION_INSTANCE_IRQ_NO_SWAP) != 0u)
        (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS,
                              ADMISSION_INSTANCE_IRQ_NO_SWAP);
      continue;
    }
    r = AppleAgxScanoutConsumeInterrupt(&i->Client, &status, &latched);
    if (r != AppleAgxScanoutOk)
      continue;
    handled = TRUE;
    if ((status & APPLE_AGX_SCANOUT_IRQ_ERROR) != 0u) {
      APPLE_AGX_SCANOUT_U64 failedSequence = 0ULL;
      APPLE_AGX_SCANOUT_U32 broker = 0u;
      if (AppleAgxScanoutTakePresentFailure(&i->Client, &failedSequence, &broker) ==
          AppleAgxScanoutOk) {
        i->FailedFlips++;
        failed = TRUE;
      }
    }
    if ((status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u && i->PendingAddress != 0ULL) {
      APPLE_AGX_SCANOUT_U32 again = 0u;
      if (i->Client.PresentPending) {
        /* a latch that is not the pending sequence: protocol slip; release
         * the client so the instance does not stay busy for good */
        i->Client.PresentPending = APPLE_AGX_SCANOUT_FALSE;
        i->Client.PendingPresentSequence = 0ULL;
      }
      latchedNow = TRUE;
      /* NO_SWAP is set with LATCHED; it may have appeared after <raw> */
      (void)InstanceRead32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS,
                           &again);
      vblank = ((raw | again) & ADMISSION_INSTANCE_IRQ_NO_SWAP) == 0u;
      if (!vblank)
        (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS,
                              ADMISSION_INSTANCE_IRQ_NO_SWAP);
      if (vblank) {
        i->ActiveAddress = i->PendingAddress;
        /* finding 6: this latch is the period's vsync; the grid restarts */
        AdmissionDisplayVsyncLatch(&i->Vsync, KeQueryInterruptTime());
      }
    }
    /* finding 3, second pass: a failed flip that nothing newer replaces is
     * queued again (bounded), so a legacy flip is not left unreported. */
    if (failed && !latchedNow && !i->DeferredValid && i->Retries < ADMISSION_INSTANCE_RETRIES) {
      i->Retries++;
      if (InstanceQueueAtDirql(i, i->PendingOffset, i->PendingAddress, i->PendingMpo,
                               i->PendingPresentId) == AppleAgxScanoutOk)
        continue;
    }
    if (failed || latchedNow) {
      /* What dxgkrnl is told:
       *  - a real latch: the vsync of the flip;
       *  - NO_SWAP (finding 9) or a dropped flip: an MPO flip reports its
       *    PresentId (the flip queue must drain), a legacy flip reports
       *    nothing unless it was dropped for good with nothing newer queued. */
      BOOLEAN report = (latchedNow && vblank) || i->PendingMpo ||
                       (failed && !latchedNow && !i->DeferredValid);
      if (report)
        InstanceNotify(Context, target, latchedNow && vblank ? i->ActiveAddress : i->PendingAddress,
                       i->PendingMpo, i->PendingPresentId);
      i->PendingAddress = 0ULL;
      i->PendingOffset = 0ULL;
      i->PendingMpo = FALSE;
      i->PendingPresentId = 0ULL;
      i->Retries = 0u;
      dpc = TRUE;
      if (i->DeferredValid) {
        i->DeferredValid = FALSE;
        if (InstanceQueueAtDirql(i, i->DeferredOffset, i->DeferredAddress, i->DeferredMpo,
                                 i->DeferredPresentId) != AppleAgxScanoutOk)
          InstanceNotify(Context, target, i->DeferredAddress, i->DeferredMpo, i->DeferredPresentId);
      }
    }
  }
  if (dpc)
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  return handled;
}

/* DPC: hot-plug refresh and IndicateChildStatus (display_targets_windows.c). */
static VOID VsyncScheduleAll(ADMISSION_CONTEXT *Context);

VOID AdmissionDisplayInstancesDpc(ADMISSION_CONTEXT *Context) {
  if (InterlockedExchange(&Context->DisplayHotplugPending, 0) != 0)
    AdmissionDisplayTargetsHotplug(Context);
  /* finding 6: a latch (re)starts the grid; arm the timers that are idle */
  VsyncScheduleAll(Context);
}

/* ---- Review finding 6: software vsync of external targets ----
 *
 * The panel's model (scanout_windows.c VsyncTimer): while dxgkrnl has
 * CRTC_VSYNC enabled, a timer at the end of each refresh period of the
 * committed mode reports CrtcVsync of target k with the address of the last
 * latched flip, unless a real latch already reported that period (the latch
 * restarts the grid, display_targets.c).  Before the first latch of a
 * commit there is no grid and no software vsync, as on the panel.  The tick
 * fires a margin after the deadline so a latch due at the boundary wins. */
#define ADMISSION_INSTANCE_VSYNC_MARGIN_100NS 5000ULL /* the panel's tick margin */

typedef struct _ADMISSION_VSYNC_TICK {
  ADMISSION_CONTEXT *Context;
  ULONG Target;
  BOOLEAN Tick; /* FALSE: only read the next deadline */
} ADMISSION_VSYNC_TICK;

static KSYNCHRONIZE_ROUTINE VsyncTickSynchronized;

static BOOLEAN VsyncTickSynchronized(PVOID SynchronizeContext) {
  ADMISSION_VSYNC_TICK *t = (ADMISSION_VSYNC_TICK *)SynchronizeContext;
  ADMISSION_CONTEXT *Context = t->Context;
  ULONG k = t->Target;
  struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[k];
  CONST ADMISSION_DISPLAY_TARGET *target = &Context->DisplayTargets.Target[k];
  BOOLEAN live = k < Context->DisplayTargets.Count && i->Ready &&
                 InterlockedCompareExchange(&Context->DisplayVsyncStopping, 0, 0) == 0 &&
                 InterlockedCompareExchange(&Context->DisplayVsyncEnabled, 0, 0) != 0 &&
                 target->Connected && target->Committed;

  if (live && t->Tick && AdmissionDisplayVsyncAdvance(&i->Vsync, KeQueryInterruptTime())) {
    InstanceNotify(Context, AdmissionDisplayTargetsVsyncTarget(&Context->DisplayTargets, k),
                   i->ActiveAddress, FALSE, 0ULL);
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  }
  Context->DisplayVsyncDeadlineValid[k] =
      live && AdmissionDisplayVsyncDeadline(&i->Vsync, &Context->DisplayVsyncDeadline[k]);
  return TRUE;
}

static BOOLEAN VsyncSynchronize(ADMISSION_CONTEXT *Context, ULONG Target, BOOLEAN Tick) {
  ADMISSION_VSYNC_TICK t;
  BOOLEAN done = FALSE;

  t.Context = Context;
  t.Target = Target;
  t.Tick = Tick;
  return Context->InterfaceValid && Context->Interface.DxgkCbSynchronizeExecution != NULL &&
         NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
             Context->Interface.DeviceHandle, VsyncTickSynchronized, &t, 0u, &done)) &&
         done;
}

/* <= DISPATCH, DisplayVsyncLock held. */
static VOID VsyncSchedule(ADMISSION_CONTEXT *Context, ULONG Target) {
  ULONGLONG next, now;
  LARGE_INTEGER due;

  if (Context->DisplayVsyncArmed[Target] ||
      InterlockedCompareExchange(&Context->DisplayVsyncStopping, 0, 0) != 0 ||
      InterlockedCompareExchange(&Context->DisplayVsyncEnabled, 0, 0) == 0 ||
      !VsyncSynchronize(Context, Target, FALSE) || !Context->DisplayVsyncDeadlineValid[Target])
    return;
  next = Context->DisplayVsyncDeadline[Target] + ADMISSION_INSTANCE_VSYNC_MARGIN_100NS;
  now = KeQueryInterruptTime();
  due.QuadPart = next > now && next - now <= (ULONGLONG)MAXLONGLONG ? -(LONGLONG)(next - now)
                                                                    : -1LL;
  (void)KeSetTimer(&Context->DisplayVsyncTimer[Target], due, &Context->DisplayVsyncDpc[Target]);
  Context->DisplayVsyncArmed[Target] = TRUE;
}

static VOID VsyncScheduleAll(ADMISSION_CONTEXT *Context) {
  KIRQL oldIrql;
  ULONG k;

  if (!Context->DisplayVsyncInitialized)
    return;
  KeAcquireSpinLock(&Context->DisplayVsyncLock, &oldIrql);
  for (k = 1u; k < Context->DisplayTargets.Count; ++k)
    VsyncSchedule(Context, k);
  KeReleaseSpinLock(&Context->DisplayVsyncLock, oldIrql);
}

static KDEFERRED_ROUTINE VsyncTimerDpc;

_Use_decl_annotations_ static VOID VsyncTimerDpc(KDPC *Dpc, PVOID DeferredContext, PVOID Arg1,
                                                 PVOID Arg2) {
  ADMISSION_CONTEXT *Context = (ADMISSION_CONTEXT *)DeferredContext;
  KIRQL oldIrql;
  ULONG k;

  UNREFERENCED_PARAMETER(Arg1);
  UNREFERENCED_PARAMETER(Arg2);
  if (Context == NULL)
    return;
  k = (ULONG)(Dpc - &Context->DisplayVsyncDpc[0]);
  if (k == 0u || k >= ADMISSION_DISPLAY_TARGETS_MAX)
    return;
  KeAcquireSpinLock(&Context->DisplayVsyncLock, &oldIrql);
  Context->DisplayVsyncArmed[k] = FALSE;
  if (InterlockedCompareExchange(&Context->DisplayVsyncStopping, 0, 0) == 0 &&
      VsyncSynchronize(Context, k, TRUE))
    VsyncSchedule(Context, k);
  KeReleaseSpinLock(&Context->DisplayVsyncLock, oldIrql);
}

/* StartDevice (PASSIVE), before any instance interrupt is enabled. */
static VOID VsyncInitialize(ADMISSION_CONTEXT *Context) {
  ULONG k;

  KeInitializeSpinLock(&Context->DisplayVsyncLock);
  for (k = 0u; k < ADMISSION_DISPLAY_TARGETS_MAX; ++k) {
    KeInitializeTimer(&Context->DisplayVsyncTimer[k]);
    KeInitializeDpc(&Context->DisplayVsyncDpc[k], VsyncTimerDpc, Context);
    Context->DisplayVsyncArmed[k] = FALSE;
    Context->DisplayVsyncDeadlineValid[k] = FALSE;
  }
  InterlockedExchange(&Context->DisplayVsyncStopping, 0);
  Context->DisplayVsyncInitialized = TRUE;
}

/* <= DISPATCH, DisplayVsyncLock held. */
static VOID VsyncCancelAll(ADMISSION_CONTEXT *Context) {
  ULONG k;

  for (k = 1u; k < ADMISSION_DISPLAY_TARGETS_MAX; ++k) {
    (void)KeCancelTimer(&Context->DisplayVsyncTimer[k]);
    (void)KeRemoveQueueDpc(&Context->DisplayVsyncDpc[k]);
    Context->DisplayVsyncArmed[k] = FALSE;
  }
}

/* DxgkDdiControlInterrupt(CRTC_VSYNC) is adapter-wide (<= DISPATCH): the
 * panel keeps its own timer; this turns the external targets' on or off. */
VOID AdmissionDisplayInstancesVsyncControl(ADMISSION_CONTEXT *Context, BOOLEAN Enable) {
  KIRQL oldIrql;

  InterlockedExchange(&Context->DisplayVsyncEnabled, Enable ? 1 : 0);
  if (!Context->DisplayVsyncInitialized)
    return;
  if (Enable) {
    VsyncScheduleAll(Context);
    return;
  }
  KeAcquireSpinLock(&Context->DisplayVsyncLock, &oldIrql);
  VsyncCancelAll(Context);
  KeReleaseSpinLock(&Context->DisplayVsyncLock, oldIrql);
}

/* Instance state changes that the ISR could observe run inside
 * DxgkCbSynchronizeExecution (re-read 2026-11-17: zeroing an instance at
 * PASSIVE raced the ISR's use of its Adapter pointer and client). */
typedef struct _ADMISSION_INSTANCE_CONTROL {
  ADMISSION_CONTEXT *Context;
  ULONG Operation; /* 0 arm, 1 detach, 2 reset, 3 drop deferred of Source */
  ULONG Source;
  ULONG WasReady;  /* bit k: instance k was ready (detach) */
} ADMISSION_INSTANCE_CONTROL;

static KSYNCHRONIZE_ROUTINE InstanceControlSynchronized;

static BOOLEAN InstanceControlSynchronized(PVOID SynchronizeContext) {
  ADMISSION_INSTANCE_CONTROL *c = (ADMISSION_INSTANCE_CONTROL *)SynchronizeContext;
  ADMISSION_CONTEXT *Context = c->Context;
  ULONG k;

  for (k = 1u; k < Context->DisplayTargets.Count; ++k) {
    struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[k];
    if (c->Operation == 3u) {
      if (k != c->Source)
        continue;
      /* finding 6: the software vsync follows the committed mode; no
       * vsync until the first latch of this commit */
      AdmissionDisplayVsyncStart(&i->Vsync, Context->DisplayTargets.Target[k].Committed
                                                ? Context->DisplayTargets.Target[k].Mode.RefreshMilliHz
                                                : 0u);
      if (!i->DeferredValid)
        continue;
      i->DeferredValid = FALSE;
      if (i->DeferredMpo)
        InstanceNotify(Context, k, i->DeferredAddress, TRUE, i->DeferredPresentId);
      continue;
    }
    if (c->Operation == 1u) {
      /* stop: no more client use by the ISR, no instance interrupt */
      if (i->Ready)
        c->WasReady |= 1u << k;
      i->Ready = FALSE;
      i->DeferredValid = FALSE;
      i->PendingAddress = 0ULL;
      i->Client.PresentPending = APPLE_AGX_SCANOUT_FALSE;
      i->Client.PendingPresentSequence = 0ULL;
      i->Adapter = Context;
      i->Instance = k;
      (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_ENABLE, 0u);
      continue;
    }
    RtlZeroMemory(i, sizeof(*i));
    i->Adapter = Context;
    i->Instance = k;
    if (c->Operation == 0u)
      (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_ENABLE,
                            ADMISSION_INSTANCE_IRQ_EXTRA);
  }
  return TRUE;
}

static ULONG InstanceControl(ADMISSION_CONTEXT *Context, ULONG Operation, ULONG Source) {
  ADMISSION_INSTANCE_CONTROL c;
  BOOLEAN done = FALSE;

  c.Context = Context;
  c.Operation = Operation;
  c.Source = Source;
  c.WasReady = 0u;
  if (Context->Interface.DxgkCbSynchronizeExecution == NULL ||
      !NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, InstanceControlSynchronized, &c, 0u, &done)) ||
      !done)
    return 0u;
  return c.WasReady;
}

/* Finding 2: StartDevice, after the table: HOTPLUG and NO_SWAP enabled on
 * every external instance, connected or not, so a plug is reported. */
VOID AdmissionDisplayInstancesArm(ADMISSION_CONTEXT *Context) {
  VsyncInitialize(Context);
  (void)InstanceControl(Context, 0u, 0u);
}

/* RQ-1 (EXP3181): no external vsync timer or DPC runs after this returns.
 * It uses no dxgkrnl callback, so the Unload backstop may call it when the
 * device handle is already gone.  PASSIVE_LEVEL, idempotent. */
VOID AdmissionDisplayInstancesTimerQuiesce(ADMISSION_CONTEXT *Context) {
  KIRQL oldIrql;

  if (!Context->DisplayVsyncInitialized)
    return;
  InterlockedExchange(&Context->DisplayVsyncStopping, 1);
  KeAcquireSpinLock(&Context->DisplayVsyncLock, &oldIrql);
  VsyncCancelAll(Context);
  KeReleaseSpinLock(&Context->DisplayVsyncLock, oldIrql);
  KeFlushQueuedDpcs();
  Context->DisplayVsyncInitialized = FALSE;
}

/* Finding 4: StopDevice (PASSIVE, interrupts still connected): the ISR
 * stops using the clients and every instance interrupt is disabled
 * (synchronized), then every started instance releases its present block
 * (m1n1 stops scanning the pool), then the state is reset.  The pages are
 * unmapped later, after the interrupt is disconnected. */
VOID AdmissionDisplayInstancesQuiesce(ADMISSION_CONTEXT *Context) {
  ULONG k, wasReady;

  /* finding 6: no timer may notify for an instance that is being stopped;
   * RQ-1: before any return, whatever the state of the pages */
  AdmissionDisplayInstancesTimerQuiesce(Context);
  /* the Unload backstop has no device handle: RemoveDevice ran this body */
  if (Context->DisplayInstancePages == NULL || !Context->InterfaceValid)
    return;
  wasReady = InstanceControl(Context, 1u, 0u);
  for (k = 1u; k < Context->DisplayTargets.Count; ++k)
    if (wasReady & (1u << k))
      (void)AppleAgxScanoutRelease(&Context->DisplayInstance[k].Client,
                                   InstanceNow(NULL) + ADMISSION_INSTANCE_RELEASE_MS);
  (void)InstanceControl(Context, 2u, 0u);
}

/* Finding 5: the instance is started at the commit of its source
 * (PASSIVE), never inside the flip DDI. */
NTSTATUS AdmissionDisplayInstanceStartAtCommit(ADMISSION_CONTEXT *Context, ULONG Source) {
  (void)InstanceControl(Context, 3u, Source);
  return InstanceStart(Context, Source);
}

/* DxgkDdiCheckMultiPlaneOverlaySupport3 with external planes (dxgkrnl
 * merges every source's planes into one call).  Returns FALSE when no
 * plane is external (the caller's rules apply unchanged).  Otherwise
 * *PanelCount / PanelPlanes hold the panel's planes and *ExternalOk says
 * whether every external plane is its source's committed full-screen
 * primary, at most one per source. */
BOOLEAN AdmissionDisplayExternalCheckPlanes(
    ADMISSION_CONTEXT *Context, CONST DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *Args,
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 **PanelPlanes, UINT PanelCapacity,
    UINT *PanelCount, BOOLEAN *ExternalOk, UINT *FailingPlane) {
  UINT index, external = 0u;
  ULONG seen = 0u;
  KIRQL irql;

  *PanelCount = 0u;
  *ExternalOk = TRUE;
  *FailingPlane = 0u;
  for (index = 0u; index < Args->PlaneCount; ++index) {
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *plane = Args->ppPlanes[index];
    BOOLEAN ok;

    if (plane == NULL || plane->VidPnSourceId == 0u) {
      if (*PanelCount < PanelCapacity)
        PanelPlanes[*PanelCount] = plane;
      ++*PanelCount;
      continue;
    }
    ++external;
    ok = plane->VidPnSourceId < ADMISSION_DISPLAY_TARGETS_MAX &&
         (seen & (1u << plane->VidPnSourceId)) == 0u;
    if (ok) {
      CONST RECT *sr = &plane->PlaneAttributes.SrcRect, *dr = &plane->PlaneAttributes.DstRect;
      seen |= 1u << plane->VidPnSourceId;
      KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
      ok = sr->right > sr->left && sr->bottom > sr->top && dr->right > dr->left &&
           dr->bottom > dr->top &&
           AdmissionDisplayExternalPlaneOk(
               &Context->DisplayTargets, plane->VidPnSourceId, plane->LayerIndex,
               (ULONG)(sr->right - sr->left), (ULONG)(sr->bottom - sr->top), dr->left, dr->top,
               (ULONG)(dr->right - dr->left), (ULONG)(dr->bottom - dr->top),
               plane->PlaneAttributes.Rotation == D3DDDI_ROTATION_IDENTITY ? 1u : 0u)
               ? TRUE : FALSE;
      KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
    }
    if (!ok && *ExternalOk) {
      *ExternalOk = FALSE;
      *FailingPlane = index;
    }
  }
  return external != 0u ? TRUE : FALSE;
}

#endif /* APPLE_AGX_EXTERNAL_DISPLAY_VIDPN */
