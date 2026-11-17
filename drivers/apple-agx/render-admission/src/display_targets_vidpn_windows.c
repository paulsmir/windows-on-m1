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
  while (NT_SUCCESS(status) && status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
    if (path->VidPnTargetId == 0u) {
      *Path = path;
      return STATUS_SUCCESS;
    }
    status = TopologyInterface->pfnAcquireNextPathInfo(Topology, path, &next);
    (void)TopologyInterface->pfnReleasePathInfo(Topology, path);
    path = next;
    next = NULL;
  }
  return status;
}

/* Every path of the topology as (source, target); FALSE when it does not
 * fit or the topology is not admitted. */
static NTSTATUS CollectPaths(CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
                             D3DKMDT_HVIDPNTOPOLOGY Topology, ADMISSION_DISPLAY_PATH *Paths,
                             ULONG *Count) {
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
  NTSTATUS status = TopologyInterface->pfnAcquireFirstPathInfo(Topology, &path);

  *Count = 0u;
  while (NT_SUCCESS(status) && status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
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
    status = VidPnInterface->pfnCreateNewTargetModeSet(vidPn, Path->VidPnTargetId, &targetSet,
                                                       &targetSetInterface);
    for (i = 0u; NT_SUCCESS(status) && i < snapshot.ModeCount; ++i)
      status = AddTargetMode(targetSetInterface, targetSet, &snapshot.Modes[i]);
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
    if (Path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
      RtlZeroMemory(&updated.ContentTransformation.ScalingSupport,
                    sizeof(updated.ContentTransformation.ScalingSupport));
      updated.ContentTransformation.ScalingSupport.Identity = 1;
      changed = TRUE;
    }
    if (Path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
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
    KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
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
  i->Ready = TRUE;
  return STATUS_SUCCESS;
}

/* The queue runs synchronized with the ISR (as the panel's,
 * DxgkCbSynchronizeExecution): the ISR consumes the same client's
 * PresentPending and the pending address. */
typedef struct _ADMISSION_INSTANCE_QUEUE {
  struct _ADMISSION_DISPLAY_INSTANCE *Instance;
  APPLE_AGX_U64 Offset;
  ULONGLONG Address;
  APPLE_AGX_SCANOUT_RESULT Result;
} ADMISSION_INSTANCE_QUEUE;

static KSYNCHRONIZE_ROUTINE InstanceQueueSynchronized;

static BOOLEAN InstanceQueueSynchronized(PVOID SynchronizeContext) {
  ADMISSION_INSTANCE_QUEUE *q = (ADMISSION_INSTANCE_QUEUE *)SynchronizeContext;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;

  if (q->Instance->Client.PresentPending) {
    q->Result = AppleAgxScanoutBusy; /* one flip outstanding per instance */
    return TRUE;
  }
  q->Result = AppleAgxScanoutQueuePresent(&q->Instance->Client, q->Offset, &sequence);
  if (q->Result == AppleAgxScanoutOk)
    q->Instance->PendingAddress = q->Address;
  return TRUE;
}

/* SetVidPnSourceAddress of source k >= 1: one PRESENT on instance k with
 * the committed target mode's geometry (identity: source = target size). */
NTSTATUS AdmissionDisplayExternalPresent(ADMISSION_CONTEXT *Context,
                                         CONST DXGKARG_SETVIDPNSOURCEADDRESS *Args) {
  ULONG source = Args->VidPnSourceId;
  struct _ADMISSION_DISPLAY_INSTANCE *i;
  ADMISSION_ALLOCATION_HANDLE *allocation;
  ADMISSION_SCANOUT_MEMORY_VIEW window;
  ADMISSION_DISPLAY_MODE mode;
  APPLE_AGX_U64 offset = 0ULL;
  ULONGLONG bytes;
  ULONG format;
  BOOLEAN committed;
  KIRQL irql;
  NTSTATUS status;

  if (source == 0u || !AdmissionDisplayTargetsSourceOk(&Context->DisplayTargets, source) ||
      Args->hAllocation == NULL || Args->PrimarySegment != ADMISSION_MEMORY_LOCAL_SEGMENT ||
      Args->PrimaryAddress.QuadPart <= 0)
    return STATUS_INVALID_PARAMETER;
  KeAcquireSpinLock(&Context->DisplayTargetsLock, &irql);
  committed = Context->DisplayTargets.Target[source].Committed &&
              Context->DisplayTargets.Target[source].Connected &&
              Context->DisplayTargets.Target[source].Source == source;
  mode = Context->DisplayTargets.Target[source].Mode;
  KeReleaseSpinLock(&Context->DisplayTargetsLock, irql);
  if (!committed)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
  status = InstanceStart(Context, source);
  if (!NT_SUCCESS(status))
    return status;
  i = &Context->DisplayInstance[source];
  allocation = (ADMISSION_ALLOCATION_HANDLE *)Args->hAllocation;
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
          ADMISSION_MEMORY_LOCAL_SEGMENT, Args->PrimarySegment,
          Context->Memory.Topology.Local.Base, window.Bytes, 0ULL,
          (APPLE_AGX_U64)Args->PrimaryAddress.QuadPart,
          (bytes + (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) & ~(APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL),
          0ULL, &offset) != AppleAgxLocalSegmentAddressOk)
    return STATUS_INVALID_ADDRESS;
  i->Client.PresentFormat = format;
  i->Client.PresentWidth = mode.Width;
  i->Client.PresentHeight = mode.Height;
  i->Client.PresentStride = allocation->Object.Description.Pitch;
  i->Client.PresentSurfaceBytes = bytes;
  i->Client.PresentDestOrigin = 0u;
  i->Client.PresentDestSize = mode.Width | (mode.Height << 16);
  {
    ADMISSION_INSTANCE_QUEUE q;
    BOOLEAN done = FALSE;
    q.Instance = i;
    q.Offset = offset;
    q.Address = (ULONGLONG)Args->PrimaryAddress.QuadPart;
    q.Result = AppleAgxScanoutTransportFailed;
    status = Context->Interface.DxgkCbSynchronizeExecution(
        Context->Interface.DeviceHandle, InstanceQueueSynchronized, &q, 0u, &done);
    if (!NT_SUCCESS(status) || !done)
      return STATUS_DEVICE_BUSY;
    if (q.Result == AppleAgxScanoutBusy)
      return STATUS_DEVICE_BUSY;
    if (q.Result != AppleAgxScanoutOk)
      return STATUS_DEVICE_HARDWARE_ERROR;
  }
  return STATUS_SUCCESS;
}

/* ISR (DIRQL), shared scanout vINTID: each ready instance's LATCHED ->
 * CrtcVsync of target k; its HOTPLUG bit -> DPC.  TRUE when any instance
 * had a cause. */
BOOLEAN AdmissionDisplayInstancesInterrupt(ADMISSION_CONTEXT *Context) {
  ULONG k;
  BOOLEAN handled = FALSE, dpc = FALSE;

  if (Context->DisplayInstancePages == NULL)
    return FALSE;
  for (k = 1u; k < Context->DisplayTargets.Count; ++k) {
    struct _ADMISSION_DISPLAY_INSTANCE *i = &Context->DisplayInstance[k];
    APPLE_AGX_SCANOUT_U32 raw = 0u, status = 0u;
    APPLE_AGX_SCANOUT_U64 latched = 0ULL;

    i->Adapter = Context;
    i->Instance = k;
    if (InstanceRead32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS, &raw) &&
        (raw & ADMISSION_INSTANCE_IRQ_HOTPLUG) != 0u) {
      (void)InstanceWrite32(i, APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_IRQ_STATUS,
                            ADMISSION_INSTANCE_IRQ_HOTPLUG);
      InterlockedExchange(&Context->DisplayHotplugPending, 1);
      handled = dpc = TRUE;
    }
    if (!i->Ready)
      continue;
    if (AppleAgxScanoutConsumeInterrupt(&i->Client, &status, &latched) != AppleAgxScanoutOk)
      continue;
    handled = TRUE;
    if ((status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u && i->PendingAddress != 0ULL) {
      DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
      i->ActiveAddress = i->PendingAddress;
      RtlZeroMemory(&data, sizeof(data));
      data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
      data.CrtcVsync.VidPnTargetId = AdmissionDisplayTargetsVsyncTarget(&Context->DisplayTargets, k);
      data.CrtcVsync.PhysicalAddress.QuadPart = (LONGLONG)i->ActiveAddress;
      Context->Interface.DxgkCbNotifyInterrupt(Context->Interface.DeviceHandle, &data);
      dpc = TRUE;
    }
  }
  if (dpc)
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  return handled;
}

/* DPC: hot-plug refresh and IndicateChildStatus (display_targets_windows.c). */
VOID AdmissionDisplayInstancesDpc(ADMISSION_CONTEXT *Context) {
  if (InterlockedExchange(&Context->DisplayHotplugPending, 0) != 0)
    AdmissionDisplayTargetsHotplug(Context);
}

#endif /* APPLE_AGX_EXTERNAL_DISPLAY_VIDPN */
