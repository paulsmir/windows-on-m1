#include "render_admission.h"

C_ASSERT(sizeof(DXGKARG_UPDATEMONITORLINKINFO) == 16);

/* C6 step 1: the display set (display_topology.h).  AddDevice sets the
 * count and the identity binding; nothing else writes them yet. */
_Use_decl_annotations_ VOID AdmissionDisplayInitialize(
    ADMISSION_CONTEXT *Context, ULONG Count) {
  ULONG index;
  ADMISSION_DISPLAY *display;
  AdmissionDisplayBindingIdentity(&Context->Binding, Count);
  Context->ScanoutBrokerDisplay = 0u;
  /* C6 step 2: every display's modes come from its provider (the fixed
   * panel table while each display is a fixed-panel broker instance), its
   * vsync period from the same provider at run time. */
  for (index = 0u; index < AdmissionDisplayCount(Context); ++index) {
    display = &Context->Display[index];
    display->Modes = &AdmissionFixedPanelModeProvider;
    display->Modes->VsyncRate(Context, index, &display->VsyncRateNumerator,
                              &display->VsyncRateDenominator);
  }
}

/* C6 step 2: the mode provider of target Target (NULL beyond the count). */
static const ADMISSION_DISPLAY_MODE_PROVIDER *AdmissionDisplayModes(
    ADMISSION_CONTEXT *Context, ULONG Target) {
  ADMISSION_DISPLAY *display = AdmissionDisplayAt(Context, Target);
  return display == NULL ? NULL : display->Modes;
}

static BOOLEAN AdmissionDisplayModeAt(ADMISSION_CONTEXT *Context, ULONG Target,
                                      ULONG Index, ULONG *Width, ULONG *Height,
                                      ULONG *Stride) {
  const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
      AdmissionDisplayModes(Context, Target);
  *Width = 0u;
  *Height = 0u;
  *Stride = 0u;
  return modes != NULL &&
                 modes->SourceModeAt(Context, Target, Index, Width, Height,
                                     Stride)
             ? TRUE
             : FALSE;
}

static BOOLEAN AdmissionDisplayModeSupported(ADMISSION_CONTEXT *Context,
                                             ULONG Target, ULONG Width,
                                             ULONG Height, ULONG Stride) {
  const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
      AdmissionDisplayModes(Context, Target);
  return modes != NULL &&
                 modes->SourceModeSupported(Context, Target, Width, Height,
                                            Stride)
             ? TRUE
             : FALSE;
}

static ULONG AdmissionDisplayModeScalingSupport(ADMISSION_CONTEXT *Context,
                                                ULONG Target, ULONG Width,
                                                ULONG Height) {
  const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
      AdmissionDisplayModes(Context, Target);
  return modes == NULL ? 0u
                       : modes->ScalingSupport(Context, Target, Width, Height);
}

static BOOLEAN AdmissionDisplayModeResolveScaling(
    ADMISSION_CONTEXT *Context, ULONG Target, ULONG Width, ULONG Height,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Requested,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING *Resolved) {
  const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
      AdmissionDisplayModes(Context, Target);
  *Resolved = D3DKMDT_VPPS_UNINITIALIZED;
  return modes != NULL &&
                 modes->ResolveScaling(Context, Target, Width, Height,
                                       Requested, Resolved)
             ? TRUE
             : FALSE;
}

/* The native signal of Target; all zero without a provider. */
static VOID AdmissionDisplayNativeSignal(ADMISSION_CONTEXT *Context,
                                         ULONG Target,
                                         D3DKMDT_VIDEO_SIGNAL_INFO *Signal) {
  const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
      AdmissionDisplayModes(Context, Target);
  RtlZeroMemory(Signal, sizeof(*Signal));
  if (modes != NULL)
    modes->NativeSignal(Context, Target, Signal);
}

_Use_decl_annotations_ ULONG AdmissionDisplayCount(ADMISSION_CONTEXT *Context) {
  return Context == NULL || Context->Binding.Count > ADMISSION_MAX_DISPLAYS
             ? 0u
             : Context->Binding.Count;
}

_Use_decl_annotations_ ADMISSION_DISPLAY *AdmissionDisplayAt(
    ADMISSION_CONTEXT *Context, ULONG TargetId) {
  return TargetId < AdmissionDisplayCount(Context) ? &Context->Display[TargetId]
                                                   : NULL;
}

_Use_decl_annotations_ ADMISSION_DISPLAY *AdmissionDisplayForSource(
    ADMISSION_CONTEXT *Context, ULONG SourceId) {
  if (Context == NULL)
    return NULL;
  return AdmissionDisplayAt(
      Context, AdmissionDisplayBindingTarget(&Context->Binding, SourceId));
}

_Use_decl_annotations_ ADMISSION_DISPLAY *AdmissionDisplayScanoutOwner(
    ADMISSION_CONTEXT *Context) {
  return Context == NULL
             ? NULL
             : AdmissionDisplayAt(Context, Context->ScanoutBrokerDisplay);
}

_Use_decl_annotations_ VOID AdmissionDisplaySeedInherited(
    ADMISSION_CONTEXT *Context) {
  ULONG index;
  ADMISSION_DISPLAY *display;
  ADMISSION_DISPLAY_MODE mode;
  for (index = 0u; index < AdmissionDisplayCount(Context); ++index) {
    display = &Context->Display[index];
    if (display->Modes == NULL)
      continue;
    RtlZeroMemory(&mode, sizeof(mode));
    display->Modes->InheritedMode(Context, index, &mode);
    display->DisplayActive = TRUE;
    display->SourceVisible = TRUE;
    display->CommittedWidth = mode.Width;
    display->CommittedHeight = mode.Height;
    display->CommittedStride = mode.Stride;
    display->CommittedFormat = mode.Format;
    display->CommittedScaling = (ULONG)D3DKMDT_VPPS_IDENTITY;
  }
}

_Use_decl_annotations_ VOID AdmissionDisplayStopAll(ADMISSION_CONTEXT *Context) {
  ULONG index;
  for (index = 0u; index < AdmissionDisplayCount(Context); ++index) {
    Context->Display[index].DisplayActive = FALSE;
    Context->Display[index].SourceVisible = FALSE;
  }
}

_Use_decl_annotations_ BOOLEAN AdmissionDisplayScanoutPresent(
    ADMISSION_CONTEXT *Context) {
  ULONG index;
  for (index = 0u; index < AdmissionDisplayCount(Context); ++index)
    if (Context->Display[index].ScanoutRuntime != NULL)
      return TRUE;
  return FALSE;
}

_Use_decl_annotations_ ULONG AdmissionDisplayIndex(
    ADMISSION_CONTEXT *Context, const ADMISSION_DISPLAY *Display) {
  ULONG index;
  for (index = 0u; index < AdmissionDisplayCount(Context); ++index)
    if (&Context->Display[index] == Display)
      return index;
  return ADMISSION_DISPLAY_UNBOUND;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiUpdateMonitorLinkInfo(
    CONST HANDLE Adapter, DXGKARG_UPDATEMONITORLINKINFO *Args) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  if (context == NULL || !context->Started || Args == NULL ||
      AdmissionDisplayAt(context, Args->VideoPresentTargetId) == NULL)
    return STATUS_INVALID_PARAMETER;
  /* Answer the connection-lifetime query without advertising optional link
   * features. UsageHints are OS input, not capability bits to echo back. */
  Args->MonitorLinkInfo.Capabilities.Value = 0u;
  Args->MonitorLinkInfo.DitheringSupport.Value = 0u;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSetPalette(
    HANDLE Adapter, const DXGKARG_SETPALETTE *SetPalette) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  NTSTATUS status = STATUS_NOT_SUPPORTED;

  if (context == NULL || SetPalette == NULL ||
      AdmissionDisplayForSource(context, SetPalette->VidPnSourceId) == NULL ||
      SetPalette->NumEntries == 0 ||
      SetPalette->FirstEntry >= 256 ||
      SetPalette->NumEntries > 256 - SetPalette->FirstEntry ||
      SetPalette->pLookupTable == NULL)
    return STATUS_INVALID_PARAMETER;
  InterlockedExchange(&context->PaletteStatus, (LONG)status);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryChildRelations(
    PVOID MiniportDeviceContext, PDXGK_CHILD_DESCRIPTOR ChildRelations,
    ULONG ChildRelationsSize) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  NTSTATUS status = STATUS_SUCCESS;
  ULONG index;

  if (context == NULL)
    return STATUS_INVALID_PARAMETER;
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryChildRelations, 1u,
                            STATUS_PENDING);
  if (!context->Started || ChildRelations == NULL)
    status = STATUS_INVALID_PARAMETER;
  /* dxgkrnl passes NumberOfChildren + 1 descriptors. */
  else if (ChildRelationsSize <
           ((SIZE_T)AdmissionDisplayCount(context) + 1u) *
               sizeof(DXGK_CHILD_DESCRIPTOR))
    status = STATUS_BUFFER_TOO_SMALL;
  if (!NT_SUCCESS(status)) {
    AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                              AdmissionDisplayDdiQueryChildRelations, 2u,
                              status);
    return status;
  }

  RtlZeroMemory(ChildRelations, ChildRelationsSize);
  /* C6: one video-output child per display; its ChildUid (and AcpiUid) is
   * its target id, its kind and hot-plug awareness its mode provider's (the
   * integrated panel: INTERNAL, interruptible). */
  for (index = 0u; index < AdmissionDisplayCount(context); ++index) {
    const ADMISSION_DISPLAY_MODE_PROVIDER *modes =
        context->Display[index].Modes;
    ChildRelations[index].ChildDeviceType = TypeVideoOutput;
    ChildRelations[index].ChildCapabilities.HpdAwareness =
        modes != NULL ? modes->HpdAwareness : HpdAwarenessInterruptible;
    ChildRelations[index]
        .ChildCapabilities.Type.VideoOutput.InterfaceTechnology =
        modes != NULL ? modes->OutputTechnology : D3DKMDT_VOT_INTERNAL;
    ChildRelations[index]
        .ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness =
        D3DKMDT_MOA_NONE;
    ChildRelations[index].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes =
        FALSE;
    ChildRelations[index].AcpiUid = index;
    ChildRelations[index].ChildUid = index;
  }
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryChildRelations, 2u,
                            status);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryChildStatus(
    PVOID MiniportDeviceContext, PDXGK_CHILD_STATUS ChildStatus,
    BOOLEAN NonDestructiveOnly) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  NTSTATUS status = STATUS_SUCCESS;

  UNREFERENCED_PARAMETER(NonDestructiveOnly);
  if (context == NULL)
    return STATUS_INVALID_PARAMETER;
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryChildStatus, 1u,
                            STATUS_PENDING);
  if (!context->Started || ChildStatus == NULL ||
      AdmissionDisplayAt(context, ChildStatus->ChildUid) == NULL)
    status = STATUS_INVALID_PARAMETER;
  else if (ChildStatus->Type != StatusConnection)
    status = STATUS_NOT_SUPPORTED;
  else
    /* C6: the child's display is connected (every display today). */
    ChildStatus->HotPlug.Connected =
        (context->Binding.ConnectedMask & (1u << ChildStatus->ChildUid)) != 0u
            ? TRUE
            : FALSE;
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryChildStatus, 2u, status);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryDeviceDescriptor(
    PVOID MiniportDeviceContext, ULONG ChildUid,
    PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  NTSTATUS status;

  if (context == NULL)
    return STATUS_INVALID_PARAMETER;
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryDeviceDescriptor, 1u,
                            STATUS_PENDING);
  if (!context->Started || DeviceDescriptor == NULL ||
      AdmissionDisplayAt(context, ChildUid) == NULL)
    status = STATUS_INVALID_PARAMETER;
  else
    status = STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
  AdmissionRecordDisplayDdi(context->PhysicalDeviceObject,
                            AdmissionDisplayDdiQueryDeviceDescriptor, 2u,
                            status);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSetPointerPosition(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_SETPOINTERPOSITION *SetPointerPosition) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  ADMISSION_DISPLAY *display;

  if (context == NULL || !context->Started || SetPointerPosition == NULL ||
      (display = AdmissionDisplayForSource(
           context, SetPointerPosition->VidPnSourceId)) == NULL)
    return STATUS_INVALID_PARAMETER;
  if (!display->DisplayActive || !SetPointerPosition->Flags.Visible)
    return STATUS_SUCCESS;
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSetPointerShape(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_SETPOINTERSHAPE *SetPointerShape) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;

  if (context == NULL || !context->Started || SetPointerShape == NULL ||
      AdmissionDisplayForSource(context, SetPointerShape->VidPnSourceId) ==
          NULL)
    return STATUS_INVALID_PARAMETER;
  return STATUS_NOT_SUPPORTED;
}

/* EXP1880 receipt-only: VidPN construction never reached CommitVidPn once
 * an A8B8G8R8 source mode was offered; kinds 5 (cofunctional modality) and 6
 * (IsSupportedVidPn) record where dxgkrnl stops. */
static VOID AdmissionDisplayRingRecord(ADMISSION_CONTEXT *Context, ULONG Kind,
    ULONG Flags, ULONG Detail, ULONGLONG Address, ULONGLONG Allocation);

/* rc106: the panel target keeps its native timing; the source mode set is
 * the display's offered list (native only unless the broker scales).  A
 * pinned source mode must be one of them.  C6: Target is the display the
 * path drives; its mode provider answers. */
static BOOLEAN AdmissionDisplaySourceModeOffered(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST D3DKMDT_VIDPN_SOURCE_MODE *Mode) {
  return Mode->Type == D3DKMDT_RMT_GRAPHICS &&
         Mode->Format.Graphics.VisibleRegionSize.cx ==
             Mode->Format.Graphics.PrimSurfSize.cx &&
         Mode->Format.Graphics.VisibleRegionSize.cy ==
             Mode->Format.Graphics.PrimSurfSize.cy &&
         AdmissionDisplayModeSupported(
             Context, Target, (ULONG)Mode->Format.Graphics.PrimSurfSize.cx,
             (ULONG)Mode->Format.Graphics.PrimSurfSize.cy,
             (ULONG)Mode->Format.Graphics.Stride) &&
         AdmissionScanoutFormatSupported(
             Context, Mode->Format.Graphics.PixelFormat) &&
         Mode->Format.Graphics.PixelValueAccessMode == D3DKMDT_PVAM_DIRECT;
}

/* TRUE when Scaling (any D3DKMDT_VPPS value) can be committed with the
 * pinned source mode, or with some offered mode when none is pinned. */
static BOOLEAN AdmissionDisplayScalingCofunctional(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST D3DKMDT_VIDPN_SOURCE_MODE *Pinned,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling) {
  D3DKMDT_VIDPN_PRESENT_PATH_SCALING resolved = D3DKMDT_VPPS_UNINITIALIZED;
  ULONG index, width, height, stride;
  if (Pinned != NULL)
    return AdmissionDisplaySourceModeOffered(Context, Target, Pinned) &&
           AdmissionDisplayModeResolveScaling(
               Context, Target, (ULONG)Pinned->Format.Graphics.PrimSurfSize.cx,
               (ULONG)Pinned->Format.Graphics.PrimSurfSize.cy, Scaling,
               &resolved);
  for (index = 0u; AdmissionDisplayModeAt(Context, Target, index, &width,
                                          &height, &stride);
       ++index) {
    if (AdmissionDisplayModeResolveScaling(Context, Target, width, height,
                                           Scaling, &resolved))
      return TRUE;
  }
  return FALSE;
}

/* D3DKMDT_VPPS_x support bits of the pinned mode, or of every offered mode
 * while the source is unpinned (WDK: identity only at equal source and
 * target size, centered/stretched/aspect-ratio only below it). */
static ULONG AdmissionDisplayScalingSupport(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST D3DKMDT_VIDPN_SOURCE_MODE *Pinned) {
  ULONG index, width, height, stride, support = 0u;
  if (Pinned != NULL)
    return AdmissionDisplaySourceModeOffered(Context, Target, Pinned)
               ? AdmissionDisplayModeScalingSupport(
                     Context, Target,
                     (ULONG)Pinned->Format.Graphics.PrimSurfSize.cx,
                     (ULONG)Pinned->Format.Graphics.PrimSurfSize.cy)
               : 0u;
  for (index = 0u; AdmissionDisplayModeAt(Context, Target, index, &width,
                                          &height, &stride);
       ++index)
    support |= AdmissionDisplayModeScalingSupport(Context, Target, width,
                                                  height);
  return support;
}

static VOID AdmissionDisplayFillScalingSupport(
    ULONG Support, D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT *ScalingSupport) {
  RtlZeroMemory(ScalingSupport, sizeof(*ScalingSupport));
  if ((Support & (1u << (ULONG)D3DKMDT_VPPS_IDENTITY)) != 0u)
    ScalingSupport->Identity = 1;
  if ((Support & (1u << (ULONG)D3DKMDT_VPPS_CENTERED)) != 0u)
    ScalingSupport->Centered = 1;
  if ((Support & (1u << (ULONG)D3DKMDT_VPPS_STRETCHED)) != 0u)
    ScalingSupport->Stretched = 1;
  if ((Support & (1u << (ULONG)D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX)) != 0u)
    ScalingSupport->AspectRatioCenteredMax = 1;
}

/* rc110 (EXP2049): Windows lists the modes of a fixed panel from its monitor
 * source modes and pins a target mode with that signal; a scaled laptop mode
 * is therefore also a target (and monitor) mode of its own size, which the
 * driver fits into the native panel like a panel fitter.  Its signal is the
 * mode's active size on the native blanking and refresh rate.  C6: the
 * native signal is the display's (mode provider); the native blanking is
 * kept, VSync stays native and HSync = native pixel rate * total height /
 * native total pixels, so the panel gets exactly the rc110 signals
 * (test_rc106: test_provider_numbers_are_the_rc110_constants). */
static VOID AdmissionFillScaledSignalInfo(ADMISSION_CONTEXT *Context,
                                          ULONG Target,
                                          D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                                          ULONG Width, ULONG Height) {
  ULONGLONG hsync, nativeTotal;
  ULONG blankWidth, blankHeight;
  AdmissionDisplayNativeSignal(Context, Target, Signal);
  if (Width == (ULONG)Signal->ActiveSize.cx &&
      Height == (ULONG)Signal->ActiveSize.cy)
    return;
  blankWidth = (ULONG)Signal->TotalSize.cx - (ULONG)Signal->ActiveSize.cx;
  blankHeight = (ULONG)Signal->TotalSize.cy - (ULONG)Signal->ActiveSize.cy;
  nativeTotal =
      (ULONGLONG)Signal->TotalSize.cx * (ULONGLONG)Signal->TotalSize.cy;
  Signal->ActiveSize.cx = Width;
  Signal->ActiveSize.cy = Height;
  Signal->TotalSize.cx = Width + blankWidth;
  Signal->TotalSize.cy = Height + blankHeight;
  /* VSyncFreq stays the native one. */
  hsync = nativeTotal == 0ULL
              ? 0ULL
              : (Signal->PixelRate * (ULONGLONG)Signal->TotalSize.cy) /
                    nativeTotal;
  Signal->HSyncFreq.Numerator = (UINT)hsync;
  Signal->HSyncFreq.Denominator = 1u;
  Signal->PixelRate = hsync * (ULONGLONG)Signal->TotalSize.cx;
}

static BOOLEAN AdmissionDisplayTargetIsNative(ADMISSION_CONTEXT *Context,
                                              ULONG Target, ULONG Width,
                                              ULONG Height) {
  D3DKMDT_VIDEO_SIGNAL_INFO native;
  AdmissionDisplayNativeSignal(Context, Target, &native);
  return Width == (ULONG)native.ActiveSize.cx &&
                 Height == (ULONG)native.ActiveSize.cy
             ? TRUE
             : FALSE;
}

/* A pinned target mode is the native signal or an offered scaled size. */
static BOOLEAN AdmissionDisplayTargetOffered(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST D3DKMDT_VIDPN_TARGET_MODE *TargetMode, ULONG *Width,
    ULONG *Height) {
  *Width = (ULONG)TargetMode->VideoSignalInfo.ActiveSize.cx;
  *Height = (ULONG)TargetMode->VideoSignalInfo.ActiveSize.cy;
  return AdmissionDisplayModeSupported(Context, Target, *Width, *Height,
                                       *Width * 4u);
}

/* The path transforms that mean identity for a scaled target: the driver
 * decides for NOTSPECIFIED / UNPINNED / UNINITIALIZED. */
static BOOLEAN AdmissionDisplayIdentityRequested(
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling) {
  return Scaling == D3DKMDT_VPPS_IDENTITY ||
                 Scaling == D3DKMDT_VPPS_NOTSPECIFIED ||
                 Scaling == D3DKMDT_VPPS_UNPINNED ||
                 Scaling == D3DKMDT_VPPS_UNINITIALIZED
             ? TRUE
             : FALSE;
}

/* A path to Target is supported when: the target is unpinned or native and
 * the source/scaling pair follows the rc106 rules; or the target is a
 * scaled size, the source (if pinned) has exactly that size and the
 * transform is identity. */
static BOOLEAN AdmissionDisplayPathSupported(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST D3DKMDT_VIDPN_SOURCE_MODE *Source,
    CONST D3DKMDT_VIDPN_TARGET_MODE *TargetMode,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling) {
  ULONG targetWidth = 0u, targetHeight = 0u;
  if (TargetMode != NULL) {
    if (!AdmissionDisplayTargetOffered(Context, Target, TargetMode,
                                       &targetWidth, &targetHeight))
      return FALSE;
    if (!AdmissionDisplayTargetIsNative(Context, Target, targetWidth,
                                        targetHeight)) {
      if (Source != NULL &&
          (!AdmissionDisplaySourceModeOffered(Context, Target, Source) ||
           (ULONG)Source->Format.Graphics.PrimSurfSize.cx != targetWidth ||
           (ULONG)Source->Format.Graphics.PrimSurfSize.cy != targetHeight))
        return FALSE;
      return AdmissionDisplayIdentityRequested(Scaling);
    }
  }
  return AdmissionDisplayScalingCofunctional(Context, Target, Source, Scaling);
}

static NTSTATUS AdmissionDisplayAddTargetMode(
    ADMISSION_CONTEXT *Context, ULONG Target,
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *TargetSetInterface,
    D3DKMDT_HVIDPNTARGETMODESET TargetSet, ULONG Width, ULONG Height) {
  D3DKMDT_VIDPN_TARGET_MODE *targetMode = NULL;
  NTSTATUS status = TargetSetInterface->pfnCreateNewModeInfo(TargetSet,
                                                             &targetMode);
  if (!NT_SUCCESS(status))
    return status;
  /* The manager initializes Id and the V1 MinimumVSyncFreq sentinel.
   * Clearing the whole WDDM2.9+ object turns that sentinel into an
   * unsupported minimum-refresh request. Only fill our mode fields. */
  AdmissionFillScaledSignalInfo(Context, Target, &targetMode->VideoSignalInfo,
                                Width, Height);
  targetMode->Preference =
      AdmissionDisplayTargetIsNative(Context, Target, Width, Height)
          ? D3DKMDT_MP_PREFERRED
          : D3DKMDT_MP_NOTPREFERRED;
  status = TargetSetInterface->pfnAddMode(TargetSet, targetMode);
  if (!NT_SUCCESS(status))
    (void)TargetSetInterface->pfnReleaseModeInfo(TargetSet, targetMode);
  return status;
}

static NTSTATUS AdmissionDisplayAddSourceMode(
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *SourceSetInterface,
    D3DKMDT_HVIDPNSOURCEMODESET SourceSet, ULONG Width, ULONG Height,
    ULONG Stride, D3DDDIFORMAT Format) {
  D3DKMDT_VIDPN_SOURCE_MODE *sourceMode = NULL;
  D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID sourceModeId = 0;
  NTSTATUS status =
      SourceSetInterface->pfnCreateNewModeInfo(SourceSet, &sourceMode);
  if (!NT_SUCCESS(status))
    return status;
  /* EXP1884: the manager assigns each new mode a unique Id; zeroing it
   * made the second source mode a duplicate (pfnAddMode
   * STATUS_GRAPHICS_MODE_ID_MUST_BE_UNIQUE) and no VidPN was committed. */
  sourceModeId = sourceMode->Id;
  RtlZeroMemory(sourceMode, sizeof(*sourceMode));
  sourceMode->Id = sourceModeId;
  sourceMode->Type = D3DKMDT_RMT_GRAPHICS;
  sourceMode->Format.Graphics.PrimSurfSize.cx = Width;
  sourceMode->Format.Graphics.PrimSurfSize.cy = Height;
  sourceMode->Format.Graphics.VisibleRegionSize =
      sourceMode->Format.Graphics.PrimSurfSize;
  sourceMode->Format.Graphics.Stride = Stride;
  sourceMode->Format.Graphics.PixelFormat = Format;
  sourceMode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
  sourceMode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
  status = SourceSetInterface->pfnAddMode(SourceSet, sourceMode);
  if (!NT_SUCCESS(status))
    (void)SourceSetInterface->pfnReleaseModeInfo(SourceSet, sourceMode);
  return status;
}

/* C6 step 3: the topology of a VidPN checked against the adapter's
 * displays (display_topology.h): every path's ids through the binding rules
 * instead of a comparison with 0.  The candidate starts empty. */
static VOID AdmissionDisplayTopologyStart(ADMISSION_CONTEXT *Context,
                                          ADMISSION_DISPLAY_BINDING *Candidate) {
  AdmissionDisplayTopologyBegin(Candidate, AdmissionDisplayCount(Context),
                                Context->Binding.ConnectedMask);
}

/* One path of a desired VidPN: its pinned source mode must be offered by the
 * path's display and its pinned scaling cofunctional with that mode; a
 * pinned scaled target restricts the source to its size (rc106, rc110). */
static NTSTATUS AdmissionIsSupportedPath(
    ADMISSION_CONTEXT *Context, CONST DXGK_VIDPN_INTERFACE *VidPnInterface,
    D3DKMDT_HVIDPN VidPn, CONST D3DKMDT_VIDPN_PRESENT_PATH *Path,
    BOOLEAN *Supported) {
  CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *sourceSetInterface = NULL;
  CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
  CONST D3DKMDT_VIDPN_SOURCE_MODE *pinnedSourceMode = NULL;
  CONST D3DKMDT_VIDPN_TARGET_MODE *pinnedTargetMode = NULL;
  D3DKMDT_HVIDPNSOURCEMODESET sourceSet = 0;
  D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
  NTSTATUS status;

  *Supported = FALSE;
  status = VidPnInterface->pfnAcquireSourceModeSet(
      VidPn, Path->VidPnSourceId, &sourceSet, &sourceSetInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = sourceSetInterface->pfnAcquirePinnedModeInfo(sourceSet,
                                                        &pinnedSourceMode);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = VidPnInterface->pfnAcquireTargetModeSet(
      VidPn, Path->VidPnTargetId, &targetSet, &targetSetInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet,
                                                        &pinnedTargetMode);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = STATUS_SUCCESS;
  *Supported = AdmissionDisplayPathSupported(
      Context, Path->VidPnTargetId, pinnedSourceMode, pinnedTargetMode,
      Path->ContentTransformation.Scaling);

Exit:
  if (pinnedTargetMode != NULL && targetSetInterface != NULL && targetSet != 0)
    targetSetInterface->pfnReleaseModeInfo(targetSet, pinnedTargetMode);
  if (targetSet != 0)
    VidPnInterface->pfnReleaseTargetModeSet(VidPn, targetSet);
  if (pinnedSourceMode != NULL && sourceSetInterface != NULL && sourceSet != 0)
    sourceSetInterface->pfnReleaseModeInfo(sourceSet, pinnedSourceMode);
  if (sourceSet != 0)
    VidPnInterface->pfnReleaseSourceModeSet(VidPn, sourceSet);
  return status;
}

static NTSTATUS AdmissionIsSupportedVidPnImpl(
    CONST HANDLE MiniportDeviceContext,
    DXGKARG_ISSUPPORTEDVIDPN *IsSupportedVidPn) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  CONST DXGK_VIDPN_INTERFACE *vidPnInterface = NULL;
  CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topologyInterface = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *nextPath = NULL;
  D3DKMDT_HVIDPNTOPOLOGY topology = 0;
  ADMISSION_DISPLAY_BINDING candidate;
  D3DKMDT_VIDPN_PRESENT_PATH paths[ADMISSION_MAX_DISPLAYS];
  ULONG pathCount = 0u, index;
  BOOLEAN pathSupported = FALSE;
  NTSTATUS status;

  if (context == NULL || !context->Started || IsSupportedVidPn == NULL)
    return STATUS_INVALID_PARAMETER;
  IsSupportedVidPn->IsVidPnSupported = FALSE;
  if (IsSupportedVidPn->hDesiredVidPn == 0) {
    IsSupportedVidPn->IsVidPnSupported = TRUE;
    return STATUS_SUCCESS;
  }

  status = context->Interface.DxgkCbQueryVidPnInterface(
      IsSupportedVidPn->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1,
      &vidPnInterface);
  if (!NT_SUCCESS(status))
    return status;
  status = vidPnInterface->pfnGetTopology(IsSupportedVidPn->hDesiredVidPn,
                                          &topology,
                                          &topologyInterface);
  if (!NT_SUCCESS(status))
    return status;
  status = topologyInterface->pfnAcquireFirstPathInfo(topology, &path);
  if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
    IsSupportedVidPn->IsVidPnSupported = TRUE;
    return STATUS_SUCCESS;
  }
  if (!NT_SUCCESS(status))
    return status;
  /* C6: the topology first (any subset of the displays, no clone, one
   * source per target); an unsupportable topology is a supported query
   * with a FALSE verdict. */
  AdmissionDisplayTopologyStart(context, &candidate);
  for (;;) {
    if (AdmissionDisplayTopologyAdd(&candidate, path->VidPnSourceId,
                                    path->VidPnTargetId) !=
        ADMISSION_TOPOLOGY_OK) {
      status = STATUS_SUCCESS;
      goto Exit;
    }
    paths[pathCount++] = *path;
    status = topologyInterface->pfnAcquireNextPathInfo(topology, path,
                                                        &nextPath);
    if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
      break;
    if (!NT_SUCCESS(status))
      goto Exit;
    topologyInterface->pfnReleasePathInfo(topology, path);
    path = nextPath;
    nextPath = NULL;
  }
  /* rc106/rc110 per path, against the path's display. */
  for (index = 0u; index < pathCount; ++index) {
    status = AdmissionIsSupportedPath(context, vidPnInterface,
                                      IsSupportedVidPn->hDesiredVidPn,
                                      &paths[index], &pathSupported);
    if (!NT_SUCCESS(status) || !pathSupported)
      goto Exit;
  }
  status = STATUS_SUCCESS;
  IsSupportedVidPn->IsVidPnSupported = TRUE;

Exit:
  if (nextPath != NULL)
    topologyInterface->pfnReleasePathInfo(topology, nextPath);
  if (path != NULL)
    topologyInterface->pfnReleasePathInfo(topology, path);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiIsSupportedVidPn(
    CONST HANDLE MiniportDeviceContext,
    DXGKARG_ISSUPPORTEDVIDPN *IsSupportedVidPn) {
  NTSTATUS status =
      AdmissionIsSupportedVidPnImpl(MiniportDeviceContext, IsSupportedVidPn);
  if (MiniportDeviceContext != NULL && IsSupportedVidPn != NULL) {
    ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
    AdmissionDisplayRingRecord(context, 6u,
                               IsSupportedVidPn->IsVidPnSupported ? 1u : 0u,
                               (ULONG)status,
                               (ULONGLONG)(ULONG_PTR)IsSupportedVidPn->hDesiredVidPn,
                               0ULL);
    InterlockedIncrement(&context->DisplayModes.IsSupportedCalls);
    InterlockedExchange(&context->DisplayModes.LastIsSupportedStatus,
                        (LONG)status);
    InterlockedExchange(&context->DisplayModes.LastIsSupportedVerdict,
                        IsSupportedVidPn->IsVidPnSupported ? 1 : 0);
  }
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiRecommendFunctionalVidPn(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *RecommendFunctionalVidPn) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(RecommendFunctionalVidPn);
  return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

/* C6 step 3: the cofunctional modes of one path (rc106, rc110), against
 * the path's display; what the receipt and the ring record of it. */
typedef struct _ADMISSION_ENUM_PATH_RECEIPT {
  ULONG OfferedModes, OfferedTargets;
  BOOLEAN PinnedSource, PinnedTarget;
  ULONGLONG PinnedSourceFormat;
} ADMISSION_ENUM_PATH_RECEIPT;

static NTSTATUS AdmissionEnumCofuncPath(
    ADMISSION_CONTEXT *context,
    CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *EnumCofuncModality,
    CONST DXGK_VIDPN_INTERFACE *vidPnInterface,
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topologyInterface,
    D3DKMDT_HVIDPNTOPOLOGY topology, CONST D3DKMDT_VIDPN_PRESENT_PATH *path,
    ADMISSION_ENUM_PATH_RECEIPT *Receipt) {
  CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *sourceSetInterface = NULL;
  CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
  CONST D3DKMDT_VIDPN_SOURCE_MODE *pinnedSourceMode = NULL;
  CONST D3DKMDT_VIDPN_TARGET_MODE *pinnedTargetMode = NULL;
  ULONG modeIndex = 0u, modeWidth = 0u, modeHeight = 0u, modeStride = 0u;
  ULONG offeredModes = 0u, offeredTargets = 0u, scalingSupport = 0u;
  ULONG targetWidth = 0u, targetHeight = 0u;
  BOOLEAN targetScaled = FALSE;
  D3DKMDT_VIDPN_PRESENT_PATH_SCALING resolvedScaling =
      D3DKMDT_VPPS_UNINITIALIZED;
  D3DKMDT_HVIDPNSOURCEMODESET sourceSet = 0;
  D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
  NTSTATUS status;

  /* rc110: the pinned target first; a scaled target restricts the sources
   * to its own size with the identity transform. */
  if (!(EnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET &&
        EnumCofuncModality->EnumPivot.VidPnTargetId == path->VidPnTargetId)) {
    status = vidPnInterface->pfnAcquireTargetModeSet(
        EnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId,
        &targetSet, &targetSetInterface);
    if (!NT_SUCCESS(status))
      goto Exit;
    status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet,
                                                          &pinnedTargetMode);
    if (!NT_SUCCESS(status))
      goto Exit;
    if (pinnedTargetMode != NULL) {
      if (!AdmissionDisplayTargetOffered(context, path->VidPnTargetId,
                                         pinnedTargetMode, &targetWidth,
                                         &targetHeight)) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto Exit;
      }
      targetScaled = !AdmissionDisplayTargetIsNative(
          context, path->VidPnTargetId, targetWidth, targetHeight);
    }
  }

  status = vidPnInterface->pfnAcquireSourceModeSet(
      EnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId,
      &sourceSet, &sourceSetInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = sourceSetInterface->pfnAcquirePinnedModeInfo(sourceSet,
                                                        &pinnedSourceMode);
  if (!NT_SUCCESS(status))
    goto Exit;
  if (pinnedSourceMode == NULL &&
      !(EnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE &&
        EnumCofuncModality->EnumPivot.VidPnSourceId == path->VidPnSourceId)) {
    status = vidPnInterface->pfnReleaseSourceModeSet(
        EnumCofuncModality->hConstrainingVidPn, sourceSet);
    if (!NT_SUCCESS(status))
      goto Exit;
    sourceSet = 0;
    sourceSetInterface = NULL;
    status = vidPnInterface->pfnCreateNewSourceModeSet(
        EnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId,
        &sourceSet, &sourceSetInterface);
    if (!NT_SUCCESS(status))
      goto Exit;
    /* D3D-FS1: DXGI lists R8G8B8A8 display modes only from an A8B8G8R8
     * source mode; offered when the hypervisor scans out RGBA8888.  rc106:
     * a pinned scaling keeps only the modes CommitVidPn would accept with
     * it (the same resolution IsSupportedVidPn applies).  rc110: a scaled
     * target takes the one source of its size. */
    for (modeIndex = 0u;
         AdmissionDisplayModeAt(context, path->VidPnTargetId, modeIndex,
                                &modeWidth, &modeHeight, &modeStride);
         ++modeIndex) {
      if (targetScaled) {
        if (modeWidth != targetWidth || modeHeight != targetHeight ||
            !AdmissionDisplayIdentityRequested(
                path->ContentTransformation.Scaling))
          continue;
      } else if (!AdmissionDisplayModeResolveScaling(
                     context, path->VidPnTargetId, modeWidth, modeHeight,
                     path->ContentTransformation.Scaling, &resolvedScaling)) {
        continue;
      }
      status = AdmissionDisplayAddSourceMode(sourceSetInterface, sourceSet,
                                             modeWidth, modeHeight,
                                             modeStride, D3DDDIFMT_A8R8G8B8);
      if (!NT_SUCCESS(status))
        goto Exit;
      if (AdmissionScanoutFormatSupported(context, D3DDDIFMT_A8B8G8R8)) {
        status = AdmissionDisplayAddSourceMode(
            sourceSetInterface, sourceSet, modeWidth, modeHeight, modeStride,
            D3DDDIFMT_A8B8G8R8);
        if (!NT_SUCCESS(status))
          goto Exit;
      }
      ++offeredModes;
    }
    if (offeredModes == 0u) {
      status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
      goto Exit;
    }
    status = vidPnInterface->pfnAssignSourceModeSet(
        EnumCofuncModality->hConstrainingVidPn, path->VidPnSourceId,
        sourceSet);
    if (!NT_SUCCESS(status))
      goto Exit;
    sourceSet = 0;
    sourceSetInterface = NULL;
  }

  if (targetSet != 0 && pinnedTargetMode == NULL) {
    status = vidPnInterface->pfnReleaseTargetModeSet(
        EnumCofuncModality->hConstrainingVidPn, targetSet);
    if (!NT_SUCCESS(status))
      goto Exit;
    targetSet = 0;
    targetSetInterface = NULL;
    status = vidPnInterface->pfnCreateNewTargetModeSet(
        EnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId,
        &targetSet, &targetSetInterface);
    if (!NT_SUCCESS(status))
      goto Exit;
    /* The native signal (preferred) and, with a scaling broker, one target
     * of every offered size (rc110). */
    for (modeIndex = 0u;
         AdmissionDisplayModeAt(context, path->VidPnTargetId, modeIndex,
                                &modeWidth, &modeHeight, &modeStride);
         ++modeIndex) {
      status = AdmissionDisplayAddTargetMode(
          context, path->VidPnTargetId, targetSetInterface, targetSet,
          modeWidth, modeHeight);
      if (!NT_SUCCESS(status))
        goto Exit;
      ++offeredTargets;
    }
    status = vidPnInterface->pfnAssignTargetModeSet(
        EnumCofuncModality->hConstrainingVidPn, path->VidPnTargetId,
        targetSet);
    if (!NT_SUCCESS(status))
      goto Exit;
    targetSet = 0;
    targetSetInterface = NULL;
  }

  {
    D3DKMDT_VIDPN_PRESENT_PATH updatedPath = *path;
    BOOLEAN changed = FALSE;
    if (path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
      /* rc106: identity for the native source; centered, stretched and
       * aspect-ratio-centered-max for a smaller one (scaled broker only).
       * rc110: identity alone against a scaled target of the source's size. */
      if (targetScaled)
        scalingSupport =
            pinnedSourceMode == NULL ||
                    (AdmissionDisplaySourceModeOffered(context,
                                                       path->VidPnTargetId,
                                                       pinnedSourceMode) &&
                     (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx ==
                         targetWidth &&
                     (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy ==
                         targetHeight)
                ? (1u << (ULONG)D3DKMDT_VPPS_IDENTITY)
                : 0u;
      else
        scalingSupport = AdmissionDisplayScalingSupport(
            context, path->VidPnTargetId, pinnedSourceMode);
      if (scalingSupport == 0u) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto Exit;
      }
      AdmissionDisplayFillScalingSupport(
          scalingSupport, &updatedPath.ContentTransformation.ScalingSupport);
      changed = TRUE;
    }
    if (path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
      RtlZeroMemory(&updatedPath.ContentTransformation.RotationSupport,
                    sizeof(updatedPath.ContentTransformation.RotationSupport));
      updatedPath.ContentTransformation.RotationSupport.Identity = 1;
      updatedPath.ContentTransformation.RotationSupport.Offset0 = 1;
      changed = TRUE;
    }
    if (changed) {
      status = topologyInterface->pfnUpdatePathSupportInfo(topology,
                                                           &updatedPath);
      if (!NT_SUCCESS(status))
        goto Exit;
    }
  }

  status = STATUS_SUCCESS;

Exit:
  Receipt->OfferedModes = offeredModes;
  Receipt->OfferedTargets = offeredTargets;
  Receipt->PinnedSource = pinnedSourceMode != NULL ? TRUE : FALSE;
  Receipt->PinnedTarget = pinnedTargetMode != NULL ? TRUE : FALSE;
  Receipt->PinnedSourceFormat =
      pinnedSourceMode != NULL
          ? (ULONGLONG)pinnedSourceMode->Format.Graphics.PixelFormat
          : 0ULL;
  if (pinnedSourceMode != NULL && sourceSetInterface != NULL && sourceSet != 0)
    sourceSetInterface->pfnReleaseModeInfo(sourceSet, pinnedSourceMode);
  if (pinnedTargetMode != NULL && targetSetInterface != NULL && targetSet != 0)
    targetSetInterface->pfnReleaseModeInfo(targetSet, pinnedTargetMode);
  if (sourceSet != 0)
    vidPnInterface->pfnReleaseSourceModeSet(
        EnumCofuncModality->hConstrainingVidPn, sourceSet);
  if (targetSet != 0)
    vidPnInterface->pfnReleaseTargetModeSet(
        EnumCofuncModality->hConstrainingVidPn, targetSet);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiEnumVidPnCofuncModality(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *EnumCofuncModality) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  CONST DXGK_VIDPN_INTERFACE *vidPnInterface = NULL;
  CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topologyInterface = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *nextPath = NULL;
  D3DKMDT_HVIDPNTOPOLOGY topology = 0;
  ADMISSION_DISPLAY_BINDING candidate;
  ADMISSION_ENUM_PATH_RECEIPT pathReceipt;
  NTSTATUS status = STATUS_INVALID_PARAMETER;

  RtlZeroMemory(&pathReceipt, sizeof(pathReceipt));
  if (context == NULL || !context->Started || EnumCofuncModality == NULL ||
      EnumCofuncModality->hConstrainingVidPn == 0)
    goto Exit;
  status = context->Interface.DxgkCbQueryVidPnInterface(
      EnumCofuncModality->hConstrainingVidPn,
      DXGK_VIDPN_INTERFACE_VERSION_V1, &vidPnInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = vidPnInterface->pfnGetTopology(
      EnumCofuncModality->hConstrainingVidPn, &topology,
      &topologyInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = topologyInterface->pfnAcquireFirstPathInfo(topology, &path);
  if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
    status = STATUS_SUCCESS;
    goto Exit;
  }
  if (!NT_SUCCESS(status))
    goto Exit;
  /* C6: each path in turn, its ids checked into the candidate topology
   * (any subset of the displays, no clone, one source per target). */
  AdmissionDisplayTopologyStart(context, &candidate);
  for (;;) {
    if (AdmissionDisplayTopologyAdd(&candidate, path->VidPnSourceId,
                                    path->VidPnTargetId) !=
        ADMISSION_TOPOLOGY_OK) {
      status = STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
      goto Exit;
    }
    status = AdmissionEnumCofuncPath(context, EnumCofuncModality,
                                     vidPnInterface, topologyInterface,
                                     topology, path, &pathReceipt);
    if (!NT_SUCCESS(status))
      goto Exit;
    status = topologyInterface->pfnAcquireNextPathInfo(topology, path,
                                                        &nextPath);
    if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
      status = STATUS_SUCCESS;
      break;
    }
    if (!NT_SUCCESS(status))
      goto Exit;
    topologyInterface->pfnReleasePathInfo(topology, path);
    path = nextPath;
    nextPath = NULL;
  }

Exit:
  if (context != NULL && EnumCofuncModality != NULL) {
    InterlockedIncrement(&context->DisplayModes.EnumCalls);
    InterlockedExchange(&context->DisplayModes.LastEnumStatus, (LONG)status);
    InterlockedExchange(&context->DisplayModes.LastEnumPivot,
                        (LONG)EnumCofuncModality->EnumPivotType);
    InterlockedExchange(&context->DisplayModes.LastEnumSourceModes,
                        (LONG)pathReceipt.OfferedModes);
    InterlockedExchange(&context->DisplayModes.LastEnumTargetModes,
                        (LONG)pathReceipt.OfferedTargets);
  }
  if (context != NULL && EnumCofuncModality != NULL)
    AdmissionDisplayRingRecord(context, 5u,
        (ULONG)EnumCofuncModality->EnumPivotType |
            ((pathReceipt.PinnedSource ? 1u : 0u) << 8) |
            ((pathReceipt.PinnedTarget ? 1u : 0u) << 9) |
            ((path != NULL ? 1u : 0u) << 10),
        (ULONG)status, pathReceipt.PinnedSourceFormat, 0ULL);
  if (nextPath != NULL && topologyInterface != NULL)
    topologyInterface->pfnReleasePathInfo(topology, nextPath);
  if (path != NULL && topologyInterface != NULL)
    topologyInterface->pfnReleasePathInfo(topology, path);
  return status;
}

/* EXP1131 receipt-only: memory ring, published with the paging profile.
 * Safe at any IRQL: interlocked slot, no waits or callbacks. dxgkrnl
 * serializes flips per source, so the last-flip fields need no lock. */
static VOID AdmissionDisplayRingRecord(ADMISSION_CONTEXT *Context, ULONG Kind,
    ULONG Flags, ULONG Detail, ULONGLONG Address, ULONGLONG Allocation) {
  ADMISSION_DISPLAY_RING *ring;
  ADMISSION_DISPLAY_RING_ENTRY *e;
  LARGE_INTEGER frequency;
  LONGLONG now;
  ULONG gap = 0u, slot;
  if (Context == NULL) return;
  ring = &Context->DisplayRing;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  if (Kind == 3u || Kind == 4u) {
    ULONG k = Kind - 3u;
    LONGLONG elapsed = now - ring->LastFlipQpc[k];
    BOOLEAN keep = ring->LastFlipQpc[k] == 0 ||
        elapsed > frequency.QuadPart / 20 || Flags != ring->LastFlipFlags[k] ||
        Detail != ring->LastFlipDetail[k] ? TRUE : FALSE;
    (void)InterlockedIncrement(&ring->Flips);
    if (ring->LastFlipQpc[k] != 0 && frequency.QuadPart != 0)
      gap = (ULONG)min(elapsed * 1000000 / frequency.QuadPart, (LONGLONG)MAXULONG);
    ring->LastFlipQpc[k] = now;
    ring->LastFlipFlags[k] = Flags;
    ring->LastFlipDetail[k] = Detail;
    if (!keep) return;
  }
  slot = (ULONG)InterlockedIncrement(&ring->Next) - 1u;
  e = &ring->Entries[slot % ADMISSION_DISPLAY_RING_ENTRIES];
  e->Qpc = (ULONGLONG)now;
  e->Address = Address;
  e->Allocation = Allocation;
  e->Kind = Kind;
  e->Flags = Flags;
  e->Detail = Detail;
  e->Gap = gap;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSetVidPnSourceVisibility(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *SetVidPnSourceVisibility) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  ADMISSION_DISPLAY *display;
  ULONG source, first, last;

  if (context == NULL || !context->Started ||
      SetVidPnSourceVisibility == NULL)
    return STATUS_INVALID_PARAMETER;
  /* C6: one source, or every source for D3DDDI_ID_ALL. */
  if (SetVidPnSourceVisibility->VidPnSourceId == D3DDDI_ID_ALL) {
    first = 0u;
    last = AdmissionDisplayCount(context);
  } else {
    if (AdmissionDisplayForSource(
            context, SetVidPnSourceVisibility->VidPnSourceId) == NULL)
      return STATUS_INVALID_PARAMETER;
    first = SetVidPnSourceVisibility->VidPnSourceId;
    last = first + 1u;
  }
  AdmissionDisplayRingRecord(context, 1u, 0u,
      SetVidPnSourceVisibility->Visible ? 1u : 0u, 0ULL, 0ULL);
  for (source = first; source < last; ++source) {
    display = AdmissionDisplayForSource(context, source);
    if (display == NULL)
      continue;
    if (!NT_SUCCESS(AdmissionScanoutSetVisible(
            context, SetVidPnSourceVisibility->Visible ? TRUE : FALSE)))
      return STATUS_DEVICE_HARDWARE_ERROR;
    display->SourceVisible = SetVidPnSourceVisibility->Visible ? TRUE : FALSE;
    InterlockedIncrement(&context->DisplayModes.VisibilityCalls);
    InterlockedExchange(&context->DisplayModes.LastVisible,
                        display->SourceVisible ? 1 : 0);
    /* Show a primary that dxgkrnl set while the source was hidden. A busy
     * queue keeps the deferred address for the next visibility change. */
    if (display->SourceVisible)
      (void)AdmissionScanoutQueueDeferred(context);
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCommitVidPn(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_COMMITVIDPN *CommitVidPn) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  CONST DXGK_VIDPN_INTERFACE *vidPnInterface = NULL;
  CONST DXGK_VIDPNTOPOLOGY_INTERFACE *topologyInterface = NULL;
  CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *sourceSetInterface = NULL;
  CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetSetInterface = NULL;
  CONST D3DKMDT_VIDPN_TARGET_MODE *pinnedTargetMode = NULL;
  D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
  ULONG targetWidth = 0u, targetHeight = 0u;
  D3DKMDT_VIDPN_PRESENT_PATH_SCALING panelScaling = D3DKMDT_VPPS_UNINITIALIZED;
  CONST D3DKMDT_VIDPN_SOURCE_MODE *pinnedSourceMode = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
  D3DKMDT_HVIDPNTOPOLOGY topology = 0;
  D3DKMDT_HVIDPNSOURCEMODESET sourceSet = 0;
  D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling = D3DKMDT_VPPS_UNINITIALIZED;
  SIZE_T numberOfPaths = 0;
  ADMISSION_DISPLAY *display = NULL;
  ADMISSION_DISPLAY *targetDisplay = NULL;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *nextPath = NULL;
  ADMISSION_DISPLAY_BINDING candidate;
  NTSTATUS status = STATUS_INVALID_PARAMETER;

  if (context != NULL && CommitVidPn != NULL)
    AdmissionDisplayRingRecord(context, 2u,
        (ULONG)(CommitVidPn->Flags.PathPowerTransition |
            (CommitVidPn->Flags.PathPoweredOff << 1)),
        CommitVidPn->Flags.PathPoweredOff || CommitVidPn->hFunctionalVidPn == 0
            ? 1u : 0u, 0ULL, (ULONGLONG)(ULONG_PTR)CommitVidPn->hPrimaryAllocation);
  if (context == NULL || !context->Started || CommitVidPn == NULL ||
      (display = AdmissionDisplayForSource(
           context, CommitVidPn->AffectedVidPnSourceId)) == NULL)
    goto Exit;
  if (CommitVidPn->Flags.PathPoweredOff || CommitVidPn->hFunctionalVidPn == 0) {
    status = AdmissionScanoutSetVisible(context, FALSE);
    if (!NT_SUCCESS(status))
      goto Exit;
    display->DisplayActive = FALSE;
    status = STATUS_SUCCESS;
    goto Exit;
  }
  status = context->Interface.DxgkCbQueryVidPnInterface(
      CommitVidPn->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1,
      &vidPnInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = vidPnInterface->pfnGetTopology(CommitVidPn->hFunctionalVidPn,
                                          &topology,
                                          &topologyInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = topologyInterface->pfnGetNumPathsFromSource(
      topology, CommitVidPn->AffectedVidPnSourceId, &numberOfPaths);
  if (status == STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY) {
    status = AdmissionScanoutSetVisible(context, FALSE);
    if (!NT_SUCCESS(status))
      goto Exit;
    display->DisplayActive = FALSE;
    status = STATUS_SUCCESS;
    goto Exit;
  }
  if (!NT_SUCCESS(status))
    goto Exit;
  if (numberOfPaths == 0) {
    status = AdmissionScanoutSetVisible(context, FALSE);
    if (!NT_SUCCESS(status))
      goto Exit;
    display->DisplayActive = FALSE;
    status = STATUS_SUCCESS;
    goto Exit;
  }
  if (numberOfPaths != 1) {
    status = STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
    goto Exit;
  }
  status = vidPnInterface->pfnAcquireSourceModeSet(
      CommitVidPn->hFunctionalVidPn, CommitVidPn->AffectedVidPnSourceId,
      &sourceSet, &sourceSetInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = sourceSetInterface->pfnAcquirePinnedModeInfo(sourceSet,
                                                        &pinnedSourceMode);
  if (!NT_SUCCESS(status))
    goto Exit;
  if (pinnedSourceMode != NULL) {
    InterlockedExchange(&context->DisplayModes.LastCommitWidth,
        (LONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx);
    InterlockedExchange(&context->DisplayModes.LastCommitHeight,
        (LONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy);
    InterlockedExchange(&context->DisplayModes.LastCommitStride,
        (LONG)pinnedSourceMode->Format.Graphics.Stride);
    InterlockedExchange(&context->DisplayModes.LastCommitFormat,
        (LONG)pinnedSourceMode->Format.Graphics.PixelFormat);
  }
  /* rc106: any offered source mode; the panel target stays native. */
  if (pinnedSourceMode == NULL ||
      !AdmissionDisplaySourceModeOffered(
          context, AdmissionDisplayIndex(context, display),
          pinnedSourceMode)) {
    status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    goto Exit;
  }
  status = topologyInterface->pfnAcquireFirstPathInfo(topology, &path);
  if (!NT_SUCCESS(status))
    goto Exit;
  /* C6: the affected source's path; every path met on the way must belong
   * to a supportable topology (display_topology.h). */
  AdmissionDisplayTopologyStart(context, &candidate);
  for (;;) {
    if (AdmissionDisplayTopologyAdd(&candidate, path->VidPnSourceId,
                                    path->VidPnTargetId) !=
        ADMISSION_TOPOLOGY_OK) {
      status = STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
      goto Exit;
    }
    if (path->VidPnSourceId == CommitVidPn->AffectedVidPnSourceId)
      break;
    status = topologyInterface->pfnAcquireNextPathInfo(topology, path,
                                                        &nextPath);
    if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
      status = STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
      goto Exit;
    }
    if (!NT_SUCCESS(status))
      goto Exit;
    topologyInterface->pfnReleasePathInfo(topology, path);
    path = nextPath;
    nextPath = NULL;
  }
  /* The source mode was checked against the display the source drove; a
   * path to another display checks it against that display. */
  targetDisplay = AdmissionDisplayAt(context, path->VidPnTargetId);
  if (targetDisplay != display &&
      !AdmissionDisplaySourceModeOffered(context, path->VidPnTargetId,
                                         pinnedSourceMode)) {
    status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    goto Exit;
  }
  /* rc110: a pinned scaled target (a laptop mode Windows chose by its
   * signal) takes the source of its size with the identity transform; the
   * panel fits it aspect-ratio-centered, as the source-scaling path would. */
  status = vidPnInterface->pfnAcquireTargetModeSet(
      CommitVidPn->hFunctionalVidPn, path->VidPnTargetId, &targetSet,
      &targetSetInterface);
  if (!NT_SUCCESS(status))
    goto Exit;
  status = targetSetInterface->pfnAcquirePinnedModeInfo(targetSet,
                                                        &pinnedTargetMode);
  if (!NT_SUCCESS(status))
    goto Exit;
  if (pinnedTargetMode != NULL) {
    if (!AdmissionDisplayTargetOffered(context, path->VidPnTargetId,
                                       pinnedTargetMode, &targetWidth,
                                       &targetHeight)) {
      status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
      goto Exit;
    }
    InterlockedExchange(&context->DisplayModes.LastCommitTargetWidth,
                        (LONG)targetWidth);
    InterlockedExchange(&context->DisplayModes.LastCommitTargetHeight,
                        (LONG)targetHeight);
  }
  if (pinnedTargetMode != NULL &&
      !AdmissionDisplayTargetIsNative(context, path->VidPnTargetId,
                                      targetWidth, targetHeight)) {
    if ((ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx !=
            targetWidth ||
        (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy !=
            targetHeight ||
        !AdmissionDisplayIdentityRequested(
            path->ContentTransformation.Scaling)) {
      status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
      goto Exit;
    }
    scaling = D3DKMDT_VPPS_IDENTITY;
    panelScaling = D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
  } else {
    if (!AdmissionDisplayModeResolveScaling(
            context, path->VidPnTargetId,
            (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx,
            (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy,
            path->ContentTransformation.Scaling, &scaling)) {
      status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
      goto Exit;
    }
    panelScaling = scaling;
  }
  status = AdmissionScanoutCommit(
      context, (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx,
      (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy,
      (ULONG)pinnedSourceMode->Format.Graphics.Stride,
      pinnedSourceMode->Format.Graphics.PixelFormat, panelScaling);
  if (!NT_SUCCESS(status))
    goto Exit;
  /* C6: the source now scans out on the path's display. */
  if (targetDisplay != display)
    display->DisplayActive = FALSE;
  (void)AdmissionDisplayBindingSet(&context->Binding,
                                   CommitVidPn->AffectedVidPnSourceId,
                                   path->VidPnTargetId);
  display = targetDisplay;
  display->CommittedWidth =
      (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cx;
  display->CommittedHeight =
      (ULONG)pinnedSourceMode->Format.Graphics.PrimSurfSize.cy;
  display->CommittedStride = (ULONG)pinnedSourceMode->Format.Graphics.Stride;
  display->CommittedFormat = pinnedSourceMode->Format.Graphics.PixelFormat;
  display->CommittedScaling = (ULONG)scaling;
  InterlockedExchange(&context->DisplayModes.LastCommitScaling, (LONG)scaling);
  display->DisplayActive = TRUE;
  status = STATUS_SUCCESS;

Exit:
  if (context != NULL && CommitVidPn != NULL) {
    /* Ring kind 8 is a receipt: an unknown source reports the geometry of
     * the display the broker page drives. */
    ADMISSION_DISPLAY *ringDisplay =
        display != NULL ? display : AdmissionDisplayScanoutOwner(context);
    InterlockedIncrement(&context->DisplayModes.CommitCalls);
    InterlockedExchange(&context->DisplayModes.LastCommitStatus, (LONG)status);
    /* Ring kind 8: the commit's status and the geometry now committed. */
    AdmissionDisplayRingRecord(context, 8u, (ULONG)status,
        ringDisplay != NULL
            ? ringDisplay->CommittedWidth | (ringDisplay->CommittedHeight << 16)
            : 0u,
        0ULL, (ULONGLONG)(ULONG_PTR)CommitVidPn->hPrimaryAllocation);
  }
  if (pinnedTargetMode != NULL && targetSetInterface != NULL && targetSet != 0)
    targetSetInterface->pfnReleaseModeInfo(targetSet, pinnedTargetMode);
  if (targetSet != 0 && vidPnInterface != NULL && CommitVidPn != NULL &&
      CommitVidPn->hFunctionalVidPn != 0)
    vidPnInterface->pfnReleaseTargetModeSet(CommitVidPn->hFunctionalVidPn,
                                            targetSet);
  if (nextPath != NULL && topologyInterface != NULL)
    topologyInterface->pfnReleasePathInfo(topology, nextPath);
  if (path != NULL && topologyInterface != NULL)
    topologyInterface->pfnReleasePathInfo(topology, path);
  if (pinnedSourceMode != NULL && sourceSetInterface != NULL && sourceSet != 0)
    sourceSetInterface->pfnReleaseModeInfo(sourceSet, pinnedSourceMode);
  if (sourceSet != 0 && vidPnInterface != NULL && CommitVidPn != NULL &&
      CommitVidPn->hFunctionalVidPn != 0)
    vidPnInterface->pfnReleaseSourceModeSet(
        CommitVidPn->hFunctionalVidPn, sourceSet);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiUpdateActiveVidPnPresentPath(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *UpdateActiveVidPnPresentPath) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  CONST D3DKMDT_VIDPN_PRESENT_PATH *path;
  ADMISSION_DISPLAY *display;

  if (context == NULL || !context->Started ||
      UpdateActiveVidPnPresentPath == NULL)
    return STATUS_INVALID_PARAMETER;
  path = &UpdateActiveVidPnPresentPath->VidPnPresentPathInfo;
  display = AdmissionDisplayForSource(context, path->VidPnSourceId);
  if (display == NULL)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
  if (AdmissionDisplayAt(context, path->VidPnTargetId) != display)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
  if (path->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT)
    return STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
  /* rc106: the active path keeps its committed transform.  Changing it
   * without a commit would race SetVidPnSourceAddress, which reads the
   * destination rectangle at DIRQL; a new scaling needs CommitVidPn. */
  if (path->ContentTransformation.Scaling != D3DKMDT_VPPS_NOTSPECIFIED &&
      path->ContentTransformation.Scaling != D3DKMDT_VPPS_UNINITIALIZED &&
      (ULONG)path->ContentTransformation.Scaling != display->CommittedScaling)
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  if (path->ContentTransformation.Rotation != D3DKMDT_VPPR_IDENTITY &&
      path->ContentTransformation.Rotation != D3DKMDT_VPPR_NOTSPECIFIED &&
      path->ContentTransformation.Rotation != D3DKMDT_VPPR_UNINITIALIZED)
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiRecommendMonitorModes(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_RECOMMENDMONITORMODES *RecommendMonitorModes) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  D3DKMDT_MONITOR_SOURCE_MODE *monitorMode = NULL;
  ULONG index = 0u, width = 0u, height = 0u, stride = 0u, added = 0u;
  NTSTATUS status = STATUS_SUCCESS;

  if (context == NULL || !context->Started || RecommendMonitorModes == NULL ||
      AdmissionDisplayAt(context,
                         RecommendMonitorModes->VideoPresentTargetId) == NULL ||
      RecommendMonitorModes->pMonitorSourceModeSetInterface == NULL ||
      RecommendMonitorModes->pMonitorSourceModeSetInterface
              ->pfnCreateNewModeInfo == NULL ||
      RecommendMonitorModes->pMonitorSourceModeSetInterface->pfnAddMode ==
          NULL ||
      RecommendMonitorModes->pMonitorSourceModeSetInterface
              ->pfnReleaseModeInfo == NULL)
    return STATUS_INVALID_PARAMETER;

  /* The panel's native signal (preferred) and, with a scaling broker, every
   * offered laptop size as a monitor mode of its own (rc110): Windows lists
   * a fixed panel's modes from this set. */
  for (index = 0u;
       AdmissionDisplayModeAt(context,
                              RecommendMonitorModes->VideoPresentTargetId,
                              index, &width, &height, &stride);
       ++index) {
    status = RecommendMonitorModes->pMonitorSourceModeSetInterface
                 ->pfnCreateNewModeInfo(
                     RecommendMonitorModes->hMonitorSourceModeSet,
                     &monitorMode);
    if (!NT_SUCCESS(status))
      break;
    RtlZeroMemory(monitorMode, sizeof(*monitorMode));
    AdmissionFillScaledSignalInfo(context,
                                  RecommendMonitorModes->VideoPresentTargetId,
                                  &monitorMode->VideoSignalInfo, width,
                                  height);
    monitorMode->Origin = D3DKMDT_MCO_DRIVER;
    monitorMode->Preference =
        AdmissionDisplayTargetIsNative(
            context, RecommendMonitorModes->VideoPresentTargetId, width,
            height)
                                  ? D3DKMDT_MP_PREFERRED
                                  : D3DKMDT_MP_NOTPREFERRED;
    monitorMode->ColorBasis = D3DKMDT_CB_SRGB;
    monitorMode->ColorCoeffDynamicRanges.FirstChannel = 8;
    monitorMode->ColorCoeffDynamicRanges.SecondChannel = 8;
    monitorMode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    monitorMode->ColorCoeffDynamicRanges.FourthChannel = 8;
    status = RecommendMonitorModes->pMonitorSourceModeSetInterface
                 ->pfnAddMode(RecommendMonitorModes->hMonitorSourceModeSet,
                              monitorMode);
    if (!NT_SUCCESS(status)) {
      /* The mode object is ours to release when it was not added (KMDOD:
       * also for a mode already in the set, which is not an error). */
      (void)RecommendMonitorModes->pMonitorSourceModeSetInterface
          ->pfnReleaseModeInfo(RecommendMonitorModes->hMonitorSourceModeSet,
                               monitorMode);
      if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
        status = STATUS_SUCCESS;
        continue;
      }
      break;
    }
    ++added;
  }
  InterlockedIncrement(&context->DisplayModes.MonitorModeCalls);
  InterlockedExchange(&context->DisplayModes.LastMonitorModesStatus,
                      (LONG)status);
  InterlockedExchange(&context->DisplayModes.LastMonitorModesAdded,
                      (LONG)added);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryVidPnHWCapability(
    CONST HANDLE MiniportDeviceContext,
    DXGKARG_QUERYVIDPNHWCAPABILITY *VidPnHWCaps) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;

  if (context == NULL || !context->Started || VidPnHWCaps == NULL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(&VidPnHWCaps->VidPnHWCaps,
                sizeof(VidPnHWCaps->VidPnHWCaps));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiGetScanLine(
    HANDLE Adapter, DXGKARG_GETSCANLINE *GetScanLine) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  NTSTATUS status = STATUS_NOT_SUPPORTED;

  if (context == NULL || GetScanLine == NULL ||
      AdmissionDisplayAt(context, GetScanLine->VidPnTargetId) == NULL)
    return STATUS_INVALID_PARAMETER;
  InterlockedExchange(&context->ScanLineStage, 1);
  RtlZeroMemory(GetScanLine, sizeof(*GetScanLine));
  InterlockedExchange(&context->ScanLineStatus, (LONG)status);
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiSetVidPnSourceAddress(
    CONST HANDLE MiniportDeviceContext,
    CONST DXGKARG_SETVIDPNSOURCEADDRESS *SetVidPnSourceAddress) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  ADMISSION_SOURCE_ADDRESS_RECEIPT *receipt = NULL;
  ADMISSION_LOCAL_MEMORY_VIEW selectedMemory;
  ADMISSION_SCANOUT_MEMORY_VIEW scanoutMemory;
  ADMISSION_DISPLAY *display = NULL;
  ADMISSION_DISPLAY *receiptDisplay;
  NTSTATUS status = STATUS_INVALID_PARAMETER;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  ADMISSION_STANDARD_PRESENT_EVENT traceEvent;
#endif

  if (context == NULL)
    return status;
  if (SetVidPnSourceAddress != NULL)
    display = AdmissionDisplayForSource(context,
                                        SetVidPnSourceAddress->VidPnSourceId);
  /* The receipt of an unknown source shows the broker page's display. */
  receiptDisplay = display != NULL ? display
                                   : AdmissionDisplayScanoutOwner(context);
  if (SetVidPnSourceAddress != NULL)
    AdmissionDisplayRingRecord(context, 3u, SetVidPnSourceAddress->Flags.Value,
        SetVidPnSourceAddress->PrimarySegment,
        (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart,
        (ULONGLONG)(ULONG_PTR)SetVidPnSourceAddress->hAllocation);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  RtlZeroMemory(&traceEvent, sizeof(traceEvent));
  traceEvent.Kind = AdmissionStandardPresentEventSourceAddress;
  traceEvent.Phase = AdmissionStandardPresentPhaseEntry;
  traceEvent.Irql = KeGetCurrentIrql();
  if (SetVidPnSourceAddress != NULL) {
    traceEvent.Flags = SetVidPnSourceAddress->Flags.Value;
    traceEvent.SourceId = SetVidPnSourceAddress->VidPnSourceId;
    traceEvent.Segment = SetVidPnSourceAddress->PrimarySegment;
    traceEvent.PrimaryAddress =
        (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart;
    traceEvent.AllocationToken =
        (ULONGLONG)(ULONG_PTR)SetVidPnSourceAddress->hAllocation;
  }
  AdmissionStandardPresentTraceRecordWindows(context, &traceEvent);
#endif
  /* A single caller owns the immutable receipt; no wait, allocation, registry
   * call or deferred work is introduced into this potentially DIRQL path. */
  if (InterlockedCompareExchange(&context->SourceAddressReceiptState, 1, 0) == 0) {
    receipt = &context->SourceAddressReceipt;
    receipt->Version = 2u;
    receipt->Bytes = sizeof(*receipt);
    receipt->Irql = KeGetCurrentIrql();
    receipt->ArgsPresent = SetVidPnSourceAddress != NULL;
    if (SetVidPnSourceAddress != NULL) {
      receipt->SourceId = SetVidPnSourceAddress->VidPnSourceId;
      receipt->PrimarySegment = SetVidPnSourceAddress->PrimarySegment;
      receipt->PrimaryAddress = SetVidPnSourceAddress->PrimaryAddress.QuadPart;
      receipt->Allocation = (ULONGLONG)(ULONG_PTR)SetVidPnSourceAddress->hAllocation;
      receipt->Flags = SetVidPnSourceAddress->Flags.Value;
      receipt->ContextCount = SetVidPnSourceAddress->ContextCount;
    }
    if (receiptDisplay != NULL) {
      receipt->Width = receiptDisplay->CommittedWidth;
      receipt->Height = receiptDisplay->CommittedHeight;
      receipt->Stride = receiptDisplay->CommittedStride;
      receipt->Format = receiptDisplay->CommittedFormat;
      receipt->DisplayActive = receiptDisplay->DisplayActive;
      receipt->SourceVisible = receiptDisplay->SourceVisible;
    }
    receipt->Started = context->Started;
    receipt->ScanoutState = AdmissionScanoutReceiptState(context);
    receipt->SelectedMapStatus = (ULONG)STATUS_INVALID_ADDRESS;
    receipt->CacheCleanPerformed = 0u;
    if (SetVidPnSourceAddress != NULL &&
        SetVidPnSourceAddress->PrimarySegment ==
            ADMISSION_MEMORY_LOCAL_SEGMENT &&
        SetVidPnSourceAddress->PrimaryAddress.QuadPart > 0 &&
        NT_SUCCESS(AdmissionMemoryRuntimeResolveLocal(
            context,
            (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart,
            APPLE_AGX_SCANOUT_J313_SURFACE_SIZE, 0ULL,
            &selectedMemory)) &&
        NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(context,
                                                      &scanoutMemory)) &&
        (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart >=
            context->Memory.Topology.Local.Base) {
      ULONGLONG offset =
          (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart -
          context->Memory.Topology.Local.Base;
      if (offset <= scanoutMemory.Bytes &&
          APPLE_AGX_SCANOUT_J313_SURFACE_SIZE <=
              scanoutMemory.Bytes - offset) {
        receipt->SelectedCpuAddress =
            (ULONGLONG)(ULONG_PTR)selectedMemory.CpuAddress;
        receipt->SelectedHostPhysicalAddress =
            selectedMemory.HostPhysicalAddress;
        receipt->SelectedGuestIpaAddress =
            scanoutMemory.GuestIpaAddress + offset;
        receipt->SelectedSurfaceOffset = offset;
        receipt->SelectedMapStatus = (ULONG)STATUS_SUCCESS;
      }
    }
  }
  InterlockedExchange(&context->SourceAddressStage, 1);
  InterlockedExchange(&context->SourceAddressStatus, (LONG)STATUS_PENDING);
  if (SetVidPnSourceAddress != NULL && context->Started &&
      SetVidPnSourceAddress->hAllocation != NULL &&
      display != NULL &&
      AdmissionDisplayModeSupported(context,
                                    AdmissionDisplayIndex(context, display),
                                    display->CommittedWidth,
                                    display->CommittedHeight,
                                    display->CommittedStride) &&
      AdmissionScanoutFormatSupported(context, display->CommittedFormat)) {
    if (receipt != NULL)
      receipt->QueueCalled = 1u;
    status = AdmissionScanoutQueuePresent(context, SetVidPnSourceAddress);
  }
  InterlockedExchange(&context->SourceAddressStatus, (LONG)status);
  InterlockedExchange(&context->SourceAddressStage, 2);
  InterlockedIncrement(&context->DisplayModes.SourceAddressCalls);
  InterlockedExchange(&context->DisplayModes.LastSourceAddressStatus,
                      (LONG)status);
  if (SetVidPnSourceAddress != NULL)
    InterlockedExchange(&context->DisplayModes.LastSourceAddressFlags,
                        (LONG)SetVidPnSourceAddress->Flags.Value);
  /* Ring kind 7: the flip's status (kind 3 records only its entry). */
  AdmissionDisplayRingRecord(context, 7u, (ULONG)status,
      SetVidPnSourceAddress != NULL ? SetVidPnSourceAddress->Flags.Value : 0u,
      SetVidPnSourceAddress != NULL
          ? (ULONGLONG)SetVidPnSourceAddress->PrimaryAddress.QuadPart : 0ULL,
      SetVidPnSourceAddress != NULL
          ? (ULONGLONG)(ULONG_PTR)SetVidPnSourceAddress->hAllocation : 0ULL);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  {
    ADMISSION_DWM_DDI_EVENT event;
    RtlZeroMemory(&event, sizeof(event));
    event.Kind = AdmissionDwmDdiSourceAddress;
    event.Status = (ULONG)status;
    if (SetVidPnSourceAddress != NULL) {
      event.Flags = SetVidPnSourceAddress->Flags.Value;
      event.SourceId = SetVidPnSourceAddress->VidPnSourceId;
      event.Segment = SetVidPnSourceAddress->PrimarySegment;
      event.Address = (ULONGLONG)
          SetVidPnSourceAddress->PrimaryAddress.QuadPart;
      event.Allocation = (ULONGLONG)(ULONG_PTR)
          SetVidPnSourceAddress->hAllocation;
    }
    AdmissionDwmDdiProbeRecordWindows(context, &event);
  }
#endif
  if (receipt != NULL) {
    receipt->Status = (ULONG)status;
    InterlockedExchange(&context->SourceAddressReceiptState, 2);
  }
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  traceEvent.Phase = AdmissionStandardPresentPhaseExit;
  traceEvent.Status = (ULONG)status;
  AdmissionStandardPresentTraceRecordWindows(context, &traceEvent);
#endif
  return status;
}

/* EXP955: for DriverModel >= WDDM 2.3, dxgkrnl ForcePlanesOff disables
 * plane 0 through this DDI without a NULL check.  One fixed plane: layer 0
 * enable is the SetVidPnSourceAddress flip; disable keeps the last surface. */
_Use_decl_annotations_ NTSTATUS
AdmissionDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(
    CONST HANDLE MiniportDeviceContext,
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Args) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  DXGK_MULTIPLANE_OVERLAY_PLANE3 *plane;
  const DXGK_PRIMARYCONTEXTDATA *primary;
  DXGKARG_SETVIDPNSOURCEADDRESS legacy;
  NTSTATUS status;

  /* S2: two planes only while Wom1MpoTwoPlanes is effective; otherwise
   * everything below is unchanged. */
  if (context != NULL && Args != NULL &&
      AdmissionScanoutMpoEffective(context)) {
    AdmissionDisplayRingRecord(context, 4u,
        Args->PlaneCount != 0u && Args->ppPlanes != NULL &&
                Args->ppPlanes[0] != NULL
            ? Args->ppPlanes[0]->InputFlags.Value : 0u,
        Args->PlaneCount | 0x1000u, 0ULL, 0ULL);
    return AdmissionMpoSetVidPnSourceAddress3(context, Args);
  }
  if (context == NULL || Args == NULL ||
      AdmissionDisplayForSource(context, Args->VidPnSourceId) == NULL ||
      Args->PlaneCount > 1u ||
      (Args->PlaneCount != 0u && Args->ppPlanes == NULL))
    return STATUS_INVALID_PARAMETER;
  AdmissionDisplayRingRecord(context, 4u,
      Args->PlaneCount != 0u && Args->ppPlanes[0] != NULL ?
          Args->ppPlanes[0]->InputFlags.Value : 0u,
      Args->PlaneCount | (Args->PlaneCount != 0u && Args->ppPlanes[0] != NULL &&
          Args->ppPlanes[0]->InputFlags.Enabled ? 0x100u : 0u),
      0ULL, 0ULL);
  Args->OutputFlags.Value = 0u;
  if (Args->PlaneCount == 0u)
    return AdmissionScanoutMpoPlaneOff(context, 0ULL);
  plane = Args->ppPlanes[0];
  if (plane == NULL || plane->LayerIndex != 0u)
    return STATUS_INVALID_PARAMETER;
  plane->OutputFlags.Value = 0u;
  if (!plane->InputFlags.Enabled)
    return AdmissionScanoutMpoPlaneOff(context, plane->PresentId);
  if (plane->ContextCount == 0u || plane->ppContextData == NULL ||
      plane->ppContextData[0] == NULL)
    return STATUS_INVALID_PARAMETER;
  primary = plane->ppContextData[0];
  RtlZeroMemory(&legacy, sizeof(legacy));
  legacy.VidPnSourceId = Args->VidPnSourceId;
  legacy.PrimarySegment = primary->SegmentId;
  legacy.PrimaryAddress = primary->SegmentAddress;
  legacy.hAllocation = primary->hAllocation;
  legacy.Flags.FlipImmediate = plane->InputFlags.FlipImmediate;
  legacy.Flags.FlipOnNextVSync = plane->InputFlags.FlipOnNextVSync;
  AdmissionScanoutTagMpoFlip(context, plane->PresentId);
  status = AdmissionDdiSetVidPnSourceAddress(context, &legacy);
  if (!NT_SUCCESS(status))
    AdmissionScanoutClearMpoFlip(context);
  return status;
}

_Use_decl_annotations_ NTSTATUS
AdmissionDdiStopDeviceAndReleasePostDisplayOwnership(
    PVOID MiniportDeviceContext, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    PDXGK_DISPLAY_INFORMATION DisplayInfo) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;

  /* The POST framebuffer is the display the broker page drives. */
  if (context == NULL || DisplayInfo == NULL ||
      AdmissionDisplayAt(context, TargetId) == NULL ||
      AdmissionDisplayAt(context, TargetId) !=
          AdmissionDisplayScanoutOwner(context))
    return STATUS_INVALID_PARAMETER;
  if (context->PostDisplayInformation.Width == 0u)
    return STATUS_NOT_SUPPORTED;
  *DisplayInfo = context->PostDisplayInformation;
  return AdmissionDdiStopDevice(context);
}

static VOID AdmissionDwmRecordCommit(
    ADMISSION_CONTEXT *Context, ADMISSION_DISPLAY_DDI_TRACE_ID DdiId,
    const VOID *Args, NTSTATUS Status) {
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_DWM_DDI_EVENT event;
  const DXGKARG_COMMITVIDPN *commit;
  if (Context == NULL || DdiId != AdmissionDisplayDdiCommitVidPn)
    return;
  commit = (const DXGKARG_COMMITVIDPN *)Args;
  RtlZeroMemory(&event, sizeof(event));
  event.Kind = AdmissionDwmDdiCommitVidPn;
  event.Status = (ULONG)Status;
  if (commit != NULL) {
    event.SourceId = commit->AffectedVidPnSourceId;
    event.Flags = commit->Flags.PathPoweredOff;
  }
  AdmissionDwmDdiProbeRecordWindows(Context, &event);
#else
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(DdiId);
  UNREFERENCED_PARAMETER(Args);
  UNREFERENCED_PARAMETER(Status);
#endif
}

#define ADMISSION_TRACE_DISPLAY_DDI(Name, Implementation, DdiId, ArgType)     \
  _Use_decl_annotations_ NTSTATUS Name(CONST HANDLE MiniportDeviceContext,   \
                                        ArgType Args) {                       \
    ADMISSION_CONTEXT *context =                                             \
        (ADMISSION_CONTEXT *)MiniportDeviceContext;                           \
    NTSTATUS status;                                                          \
    if (context != NULL)                                                      \
      AdmissionFlushSourceAddressReceipt(context);                           \
    if (context != NULL)                                                      \
      AdmissionRecordDisplayDdi(context->PhysicalDeviceObject, DdiId, 1u,    \
                                STATUS_PENDING);                              \
    status = Implementation(MiniportDeviceContext, Args);                     \
    AdmissionDwmRecordCommit(context, DdiId, Args, status);                  \
    if (context != NULL)                                                      \
      AdmissionRecordDisplayDdi(context->PhysicalDeviceObject, DdiId, 2u,    \
                                status);                                      \
    if (context != NULL)                                                      \
      AdmissionRecordDisplayModes(context);                                  \
    return status;                                                            \
  }

ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiIsSupportedVidPn,
                            AdmissionDdiIsSupportedVidPn,
                            AdmissionDisplayDdiIsSupportedVidPn,
                            DXGKARG_ISSUPPORTEDVIDPN *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiRecommendFunctionalVidPn,
                            AdmissionDdiRecommendFunctionalVidPn,
                            AdmissionDisplayDdiRecommendFunctionalVidPn,
                            const DXGKARG_RECOMMENDFUNCTIONALVIDPN *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiEnumVidPnCofuncModality,
                            AdmissionDdiEnumVidPnCofuncModality,
                            AdmissionDisplayDdiEnumVidPnCofuncModality,
                            const DXGKARG_ENUMVIDPNCOFUNCMODALITY *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiSetVidPnSourceVisibility,
                            AdmissionDdiSetVidPnSourceVisibility,
                            AdmissionDisplayDdiSetVidPnSourceVisibility,
                            const DXGKARG_SETVIDPNSOURCEVISIBILITY *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiCommitVidPn,
                            AdmissionDdiCommitVidPn,
                            AdmissionDisplayDdiCommitVidPn,
                            const DXGKARG_COMMITVIDPN *)
ADMISSION_TRACE_DISPLAY_DDI(
    AdmissionTraceDdiUpdateActiveVidPnPresentPath,
    AdmissionDdiUpdateActiveVidPnPresentPath,
    AdmissionDisplayDdiUpdateActiveVidPnPresentPath,
    const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiRecommendMonitorModes,
                            AdmissionDdiRecommendMonitorModes,
                            AdmissionDisplayDdiRecommendMonitorModes,
                            const DXGKARG_RECOMMENDMONITORMODES *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiQueryVidPnHWCapability,
                            AdmissionDdiQueryVidPnHWCapability,
                            AdmissionDisplayDdiQueryVidPnHWCapability,
                            DXGKARG_QUERYVIDPNHWCAPABILITY *)
ADMISSION_TRACE_DISPLAY_DDI(AdmissionTraceDdiUpdateMonitorLinkInfo,
                            AdmissionDdiUpdateMonitorLinkInfo,
                            AdmissionDisplayDdiUpdateMonitorLinkInfo,
                            DXGKARG_UPDATEMONITORLINKINFO *)

#undef ADMISSION_TRACE_DISPLAY_DDI
