/* SPDX-License-Identifier: MIT */
/*
 * Paths, modes and flips of an adapter with a panel and display pipes.
 *
 * Source and target 0 were the panel alone, and its code knows nothing else.
 * It still answers for the panel: whatever Windows asks that concerns the
 * panel is passed on, and when a VidPN has more than the one path 0 -> 0, the
 * panel's code gets a view of it that has just this path.
 *
 * Order and duties of the callbacks: Microsoft Learn, "VidPN Objects and
 * Interfaces" and the pages of the functions.
 */
#include "display_ext.h"

#include "render_allocation.h"

#define NO_PANEL 0xffffffffu
#define MAX_PLANES 8u /* of one source; the panel's code takes fewer */

/* One path of a VidPN, copied.  No object of Windows stays open. */
typedef struct NEED {
  BOOLEAN Present, HasSource, SourceOk, HasTarget;
  ULONG Source;
  D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
  D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
  DEX_SIZE Size;
  D3DDDIFORMAT Format;
  DEX_SIZE Screen;
  D3DDDI_RATIONAL Rate;
} NEED;

typedef struct NEEDS {
  ULONG Count;
  BOOLEAN Known; /* all sources and targets exist, each target once */
  NEED Path[DEX_MAX_TARGETS];
} NEEDS;

/* ---- the panel's view of a VidPN --------------------------------------------- */

typedef struct VIEW {
  LIST_ENTRY Link;
  PKTHREAD Thread;
  const DEX_ADAPTER *Adapter;
  const NEEDS *Needs;
  D3DKMDT_HVIDPN VidPn;
  ULONG Source; /* what the panel shows */
  ULONG Added;  /* source modes that everyone can show */
  const DXGK_VIDPN_INTERFACE *Windows;
  const DXGK_VIDPNTOPOLOGY_INTERFACE *WindowsPaths;
  const DXGK_VIDPNSOURCEMODESET_INTERFACE *WindowsModes;
  DXGK_VIDPN_INTERFACE Interface;
  DXGK_VIDPNTOPOLOGY_INTERFACE Paths;
  DXGK_VIDPNSOURCEMODESET_INTERFACE Modes;
  const D3DKMDT_VIDPN_PRESENT_PATH *WindowsPath;
  D3DKMDT_VIDPN_PRESENT_PATH Path;
} VIEW;

static struct {
  KSPIN_LOCK Lock;
  LIST_ENTRY Views;
  DXGKCB_QUERYVIDPNINTERFACE Windows;
} V;

/* The panel's code runs in the thread that made the view. */
static VIEW *CurrentView(VOID) {
  const PKTHREAD thread = KeGetCurrentThread();
  VIEW *found = NULL;
  PLIST_ENTRY e;
  KIRQL irql;

  KeAcquireSpinLock(&V.Lock, &irql);
  for (e = V.Views.Flink; e != &V.Views; e = e->Flink)
    if (CONTAINING_RECORD(e, VIEW, Link)->Thread == thread)
      found = CONTAINING_RECORD(e, VIEW, Link);
  KeReleaseSpinLock(&V.Lock, irql);
  return found;
}

static BOOLEAN PipesShow(const DEX_ADAPTER *a, const NEEDS *needs, ULONG source,
                         DEX_SIZE size);

static NTSTATUS APIENTRY ViewFirstPath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY Topology,
    DEREF_OUT_CONST_PPD3DKMDT_VIDPN_PRESENT_PATH Path) {
  VIEW *v = CurrentView();
  const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
  NTSTATUS status = v->WindowsPaths->pfnAcquireFirstPathInfo(Topology, &path);

  while (status == STATUS_SUCCESS && path->VidPnTargetId != 0u) {
    status = v->WindowsPaths->pfnAcquireNextPathInfo(Topology, path, &next);
    (VOID)v->WindowsPaths->pfnReleasePathInfo(Topology, path);
    path = next;
  }
  if (status != STATUS_SUCCESS)
    return status;
  v->WindowsPath = path;
  v->Path = *path;
  v->Path.VidPnSourceId = 0u;
  *Path = &v->Path;
  return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY ViewNextPath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY Topology,
    IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH_CONST Path,
    DEREF_OUT_CONST_PPD3DKMDT_VIDPN_PRESENT_PATH Next) {
  UNREFERENCED_PARAMETER(Topology);
  UNREFERENCED_PARAMETER(Path);
  *Next = NULL;
  return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}

static NTSTATUS APIENTRY ViewReleasePath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY Topology,
    IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH_CONST Path) {
  VIEW *v = CurrentView();
  const D3DKMDT_VIDPN_PRESENT_PATH *path = v->WindowsPath;

  UNREFERENCED_PARAMETER(Path);
  v->WindowsPath = NULL;
  return v->WindowsPaths->pfnReleasePathInfo(Topology, path);
}

static NTSTATUS APIENTRY ViewNumPathsFromSource(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY Topology,
    IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, OUT_PSIZE_T Count) {
  UNREFERENCED_PARAMETER(Topology);
  *Count = Source == 0u ? 1u : 0u;
  return Source == 0u ? STATUS_SUCCESS : STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY;
}

static NTSTATUS APIENTRY ViewUpdatePath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY Topology,
    IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH Path) {
  const VIEW *v = CurrentView();
  D3DKMDT_VIDPN_PRESENT_PATH path = *Path;

  path.VidPnSourceId = v->Source;
  return v->WindowsPaths->pfnUpdatePathSupportInfo(Topology, &path);
}

static NTSTATUS APIENTRY ViewTopology(
    IN_CONST_D3DKMDT_HVIDPN VidPn, OUT_PD3DKMDT_HVIDPNTOPOLOGY Topology,
    DEREF_OUT_CONST_PPDXGK_VIDPNTOPOLOGY_INTERFACE Interface) {
  VIEW *v = CurrentView();
  NTSTATUS status =
      v->Windows->pfnGetTopology(VidPn, Topology, &v->WindowsPaths);

  if (NT_SUCCESS(status)) {
    /* What the panel's code does not use stays NULL (test_display_ext.py). */
    RtlZeroMemory(&v->Paths, sizeof(v->Paths));
    v->Paths.pfnGetNumPathsFromSource = ViewNumPathsFromSource;
    v->Paths.pfnAcquireFirstPathInfo = ViewFirstPath;
    v->Paths.pfnAcquireNextPathInfo = ViewNextPath;
    v->Paths.pfnReleasePathInfo = ViewReleasePath;
    v->Paths.pfnUpdatePathSupportInfo = ViewUpdatePath;
    *Interface = &v->Paths;
  }
  return status;
}

static NTSTATUS APIENTRY ViewAcquireSources(
    IN_CONST_D3DKMDT_HVIDPN VidPn,
    IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID Source,
    OUT_PD3DKMDT_HVIDPNSOURCEMODESET Set,
    DEREF_OUT_CONST_PPDXGK_VIDPNSOURCEMODESET_INTERFACE Interface) {
  const VIEW *v = CurrentView();

  UNREFERENCED_PARAMETER(Source);
  return v->Windows->pfnAcquireSourceModeSet(VidPn, v->Source, Set, Interface);
}

/* The panel offers its sizes; the monitors beside it must show them too. */
static NTSTATUS APIENTRY ViewAddMode(
    IN_CONST_D3DKMDT_HVIDPNSOURCEMODESET Set,
    IN_PD3DKMDT_VIDPN_SOURCE_MODE_CONST Mode) {
  VIEW *v = CurrentView();
  const DEX_SIZE size = {Mode->Format.Graphics.PrimSurfSize.cx,
                         Mode->Format.Graphics.PrimSurfSize.cy};
  NTSTATUS status;

  if (!PipesShow(v->Adapter, v->Needs, v->Source, size)) {
    /* The set owns what was added, so this one ends here. */
    (VOID)v->WindowsModes->pfnReleaseModeInfo(Set, Mode);
    return STATUS_SUCCESS;
  }
  status = v->WindowsModes->pfnAddMode(Set, Mode);
  if (NT_SUCCESS(status))
    ++v->Added;
  return status;
}

static NTSTATUS APIENTRY ViewCreateSources(
    IN_CONST_D3DKMDT_HVIDPN VidPn,
    IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID Source,
    OUT_PD3DKMDT_HVIDPNSOURCEMODESET Set,
    DEREF_OUT_CONST_PPDXGK_VIDPNSOURCEMODESET_INTERFACE Interface) {
  VIEW *v = CurrentView();
  NTSTATUS status = v->Windows->pfnCreateNewSourceModeSet(
      VidPn, v->Source, Set, &v->WindowsModes);

  UNREFERENCED_PARAMETER(Source);
  if (NT_SUCCESS(status)) {
    v->Added = 0u;
    v->Modes = *v->WindowsModes;
    v->Modes.pfnAddMode = ViewAddMode;
    *Interface = &v->Modes;
  }
  return status;
}

static NTSTATUS APIENTRY ViewAssignSources(
    IN_CONST_D3DKMDT_HVIDPN VidPn,
    IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID Source,
    IN_CONST_D3DKMDT_HVIDPNSOURCEMODESET Set) {
  const VIEW *v = CurrentView();

  UNREFERENCED_PARAMETER(Source);
  if (v->Added == 0u)
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  return v->Windows->pfnAssignSourceModeSet(VidPn, v->Source, Set);
}

VOID DexVidPnInterface(DXGKCB_QUERYVIDPNINTERFACE Windows) {
  V.Windows = Windows;
}

_Use_decl_annotations_ NTSTATUS APIENTRY DexQueryVidPnInterface(
    CONST D3DKMDT_HVIDPN VidPn, CONST DXGK_VIDPN_INTERFACE_VERSION Version,
    CONST DXGK_VIDPN_INTERFACE **Interface) {
  VIEW *v = CurrentView();
  NTSTATUS status;

  if (v == NULL || v->VidPn != VidPn)
    return V.Windows(VidPn, Version, Interface);
  status = V.Windows(VidPn, Version, &v->Windows);
  if (!NT_SUCCESS(status))
    return status;
  v->Interface = *v->Windows;
  v->Interface.pfnGetTopology = ViewTopology;
  v->Interface.pfnAcquireSourceModeSet = ViewAcquireSources;
  v->Interface.pfnCreateNewSourceModeSet = ViewCreateSources;
  v->Interface.pfnAssignSourceModeSet = ViewAssignSources;
  v->Interface.pfnAssignMultisamplingMethodSet = NULL; /* as above */
  *Interface = &v->Interface;
  return STATUS_SUCCESS;
}

/* Between these two the panel's code sees source -> panel as 0 -> 0. */
static VOID OpenView(VIEW *v, const DEX_ADAPTER *a, const NEEDS *needs,
                     D3DKMDT_HVIDPN vidPn) {
  RtlZeroMemory(v, sizeof(*v));
  v->Thread = KeGetCurrentThread();
  v->Adapter = a;
  v->Needs = needs;
  v->VidPn = vidPn;
  v->Source = needs->Path[0].Source;
  ExInterlockedInsertTailList(&V.Views, &v->Link, &V.Lock);
}
static VOID CloseView(VIEW *v) {
  KIRQL irql;

  KeAcquireSpinLock(&V.Lock, &irql);
  RemoveEntryList(&v->Link);
  KeReleaseSpinLock(&V.Lock, irql);
}

/* Exactly what the panel's code expects without pipes. */
static BOOLEAN PanelOnly(const NEEDS *needs) {
  return needs->Known &&
         (needs->Count == 0u ||
          (needs->Count == 1u && needs->Path[0].Present &&
           needs->Path[0].Source == 0u));
}

/* ---- reading a VidPN ------------------------------------------------------------ */

static NTSTATUS ReadSource(const DXGK_VIDPN_INTERFACE *vidPnInterface,
                           D3DKMDT_HVIDPN vidPn, NEED *need) {
  const DXGK_VIDPNSOURCEMODESET_INTERFACE *modes;
  const D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
  D3DKMDT_HVIDPNSOURCEMODESET set;
  NTSTATUS status = vidPnInterface->pfnAcquireSourceModeSet(
      vidPn, need->Source, &set, &modes);

  if (!NT_SUCCESS(status))
    return status;
  status = modes->pfnAcquirePinnedModeInfo(set, &mode);
  if (NT_SUCCESS(status) && mode != NULL) {
    const D3DKMDT_GRAPHICS_RENDERING_FORMAT *format = &mode->Format.Graphics;

    need->HasSource = TRUE;
    need->Size.Width = format->PrimSurfSize.cx;
    need->Size.Height = format->PrimSurfSize.cy;
    need->Format = format->PixelFormat;
    need->SourceOk =
        mode->Type == D3DKMDT_RMT_GRAPHICS &&
        format->VisibleRegionSize.cx == format->PrimSurfSize.cx &&
        format->VisibleRegionSize.cy == format->PrimSurfSize.cy &&
        format->PixelValueAccessMode == D3DKMDT_PVAM_DIRECT;
    (VOID)modes->pfnReleaseModeInfo(set, mode);
  }
  (VOID)vidPnInterface->pfnReleaseSourceModeSet(vidPn, set);
  return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

static NTSTATUS ReadTarget(const DXGK_VIDPN_INTERFACE *vidPnInterface,
                           D3DKMDT_HVIDPN vidPn, ULONG target, NEED *need) {
  const DXGK_VIDPNTARGETMODESET_INTERFACE *modes;
  const D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;
  D3DKMDT_HVIDPNTARGETMODESET set;
  NTSTATUS status =
      vidPnInterface->pfnAcquireTargetModeSet(vidPn, target, &set, &modes);

  if (!NT_SUCCESS(status))
    return status;
  status = modes->pfnAcquirePinnedModeInfo(set, &mode);
  if (NT_SUCCESS(status) && mode != NULL) {
    need->HasTarget = TRUE;
    need->Screen.Width = mode->VideoSignalInfo.ActiveSize.cx;
    need->Screen.Height = mode->VideoSignalInfo.ActiveSize.cy;
    need->Rate = mode->VideoSignalInfo.VSyncFreq;
    (VOID)modes->pfnReleaseModeInfo(set, mode);
  }
  (VOID)vidPnInterface->pfnReleaseTargetModeSet(vidPn, set);
  return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

static NTSTATUS Read(const DEX_ADAPTER *a, D3DKMDT_HVIDPN vidPn, NEEDS *needs) {
  const DXGK_VIDPN_INTERFACE *vidPnInterface;
  const DXGK_VIDPNTOPOLOGY_INTERFACE *paths;
  const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next;
  D3DKMDT_HVIDPNTOPOLOGY topology;
  NTSTATUS status;
  ULONG t;

  RtlZeroMemory(needs, sizeof(*needs));
  needs->Known = TRUE;
  if (vidPn == 0)
    return STATUS_SUCCESS;
  status = V.Windows(vidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidPnInterface);
  if (!NT_SUCCESS(status))
    return status;
  status = vidPnInterface->pfnGetTopology(vidPn, &topology, &paths);
  if (!NT_SUCCESS(status))
    return status;
  status = paths->pfnAcquireFirstPathInfo(topology, &path);
  while (status == STATUS_SUCCESS) {
    t = path->VidPnTargetId;
    ++needs->Count;
    if (t > a->Units || path->VidPnSourceId > a->Units ||
        needs->Path[t].Present) {
      needs->Known = FALSE;
    } else {
      needs->Path[t].Present = TRUE;
      needs->Path[t].Source = path->VidPnSourceId;
      needs->Path[t].Scaling = path->ContentTransformation.Scaling;
      needs->Path[t].Rotation = path->ContentTransformation.Rotation;
    }
    next = NULL;
    status = paths->pfnAcquireNextPathInfo(topology, path, &next);
    (VOID)paths->pfnReleasePathInfo(topology, path);
    path = next;
  }
  if (status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
    return NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status;
  for (t = 0u; t <= a->Units; ++t) {
    if (!needs->Path[t].Present)
      continue;
    status = ReadSource(vidPnInterface, vidPn, &needs->Path[t]);
    if (NT_SUCCESS(status))
      status = ReadTarget(vidPnInterface, vidPn, t, &needs->Path[t]);
    if (!NT_SUCCESS(status))
      return status;
  }
  return STATUS_SUCCESS;
}

/* ---- what a pipe can do ------------------------------------------------------------ */

/* The lists of all monitors stay as they are in between. */
static VOID LockModes(const DEX_ADAPTER *a) {
  ULONG i;

  for (i = 0u; i < a->Units; ++i)
    (VOID)DexModesBegin(a->Unit[i]);
}
static VOID UnlockModes(const DEX_ADAPTER *a) {
  ULONG i;

  for (i = a->Units; i-- > 0u;)
    DexModesEnd(a->Unit[i]);
}

static const DCP_PIPE_LIMITS *Limits(const DEX_UNIT *unit) {
  return &unit->Core.Row->Planes;
}

/* FALSE: Windows has asked for something that was never offered.  Free: the
 * driver chooses. */
static BOOLEAN Scaling(D3DKMDT_VIDPN_PRESENT_PATH_SCALING asked, BOOLEAN same,
                       DEX_SCALING *scaling, BOOLEAN *free) {
  *free = FALSE;
  switch (asked) {
  case D3DKMDT_VPPS_IDENTITY:
    *scaling = DexScalingIdentity;
    return same;
  case D3DKMDT_VPPS_CENTERED:
    *scaling = DexScalingCentered;
    break;
  case D3DKMDT_VPPS_STRETCHED:
    *scaling = DexScalingStretched;
    break;
  case D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX:
    *scaling = DexScalingAspect;
    break;
  case D3DKMDT_VPPS_UNINITIALIZED:
  case D3DKMDT_VPPS_UNPINNED:
  case D3DKMDT_VPPS_NOTSPECIFIED:
    *scaling = same ? DexScalingIdentity : DexScalingAspect;
    *free = TRUE;
    break;
  default:
    return FALSE;
  }
  return TRUE;
}

static BOOLEAN Fits(const DEX_UNIT *unit, DEX_SIZE size, DEX_SIZE screen,
                    D3DKMDT_VIDPN_PRESENT_PATH_SCALING asked, DCP_RECT *rect) {
  DEX_SCALING scaling;
  BOOLEAN free;

  if (!Scaling(asked, size.Width == screen.Width && size.Height == screen.Height,
               &scaling, &free))
    return FALSE;
  if (DexFit(size, screen, scaling, Limits(unit), rect))
    return TRUE;
  return free && scaling == DexScalingAspect &&
         DexFit(size, screen, DexScalingCentered, Limits(unit), rect);
}

static DEX_SIZE ScreenOf(const DCP_TIMING *timing) {
  const DEX_SIZE size = {timing->H.Active, timing->V.Active};

  return size;
}

static const DCP_TIMING *Listed(const DEX_MODES *modes, ULONG i) {
  return &modes->Timings[modes->Index[i]];
}

static const DCP_TIMING *Pinned(const DEX_MODES *modes, const NEED *need) {
  return DexFindTiming(modes->Timings, modes->Index, &modes->List, need->Screen,
                       need->Rate.Numerator, need->Rate.Denominator);
}

/* On the pinned timing, or on any that Windows could still choose. */
static BOOLEAN PipeShows(const DEX_UNIT *unit, const NEED *need, DEX_SIZE size) {
  DCP_RECT unused;
  ULONG i;

  if (need->HasTarget)
    return Fits(unit, size, need->Screen, need->Scaling, &unused);
  for (i = 0u; i < unit->Modes.List.Count; ++i)
    if (Fits(unit, size, ScreenOf(Listed(&unit->Modes, i)), need->Scaling,
             &unused))
      return TRUE;
  return FALSE;
}

static BOOLEAN PipesShow(const DEX_ADAPTER *a, const NEEDS *needs, ULONG source,
                         DEX_SIZE size) {
  ULONG t;

  for (t = 1u; t <= a->Units; ++t)
    if (needs->Path[t].Present && needs->Path[t].Source == source &&
        !PipeShows(a->Unit[t - 1u], &needs->Path[t], size))
      return FALSE;
  return TRUE;
}

static BOOLEAN PanelShows(const DEX_ADAPTER *a, DEX_SIZE size) {
  ULONG i, width, height, stride;

  for (i = 0u;
       AdmissionScanoutSourceModeAt(a->Panel, i, &width, &height, &stride); ++i)
    if (width == size.Width && height == size.Height)
      return TRUE;
  return FALSE;
}

static BOOLEAN FormatOk(const DEX_ADAPTER *a, D3DDDIFORMAT format,
                        ULONG *core) {
  if (format == D3DDDIFMT_A8R8G8B8)
    *core = DCP_FORMAT_BGRA8;
  else if (AdmissionScanoutFormatSupported(a->Panel, format))
    *core = DCP_FORMAT_RGBA8; /* AdmissionScanoutFormatCode */
  else
    return FALSE;
  return TRUE;
}

static BOOLEAN RotationOk(const NEED *need) {
  return need->Rotation == D3DKMDT_VPPR_IDENTITY ||
         need->Rotation == D3DKMDT_VPPR_UNINITIALIZED ||
         need->Rotation == D3DKMDT_VPPR_UNPINNED ||
         need->Rotation == D3DKMDT_VPPR_NOTSPECIFIED;
}

/* The pipes of a topology can exist together, whatever their modes are. */
static BOOLEAN TopologyOk(const DEX_ADAPTER *a, const NEEDS *needs) {
  DEX_ROUTES routes;
  uint32_t sharing = 0u;
  ULONG t;

  if (!needs->Known)
    return FALSE;
  /* Whoever shares a picture may lose track of the others, so its DART must
   * keep it from writing. */
  for (t = 1u; t <= a->Units; ++t)
    if (a->Unit[t - 1u]->Backend.Config.Row->DartFormat->NoWriteBits != 0u)
      sharing |= 1u << t;
  DexRoutesInit(&routes, a->Units + 1u);
  for (t = 0u; t <= a->Units; ++t)
    if (needs->Path[t].Present &&
        !DexRoutesAdd(&routes, needs->Path[t].Source, t, a->Units + 1u, sharing))
      return FALSE;
  return TRUE;
}

/* ---- questions about a VidPN ---------------------------------------------------------- */

/* Sizes that a source of pipes can have.  FALSE: beyond the last one. */
static BOOLEAN SizeAt(const DEX_ADAPTER *a, const NEEDS *needs, ULONG source,
                      ULONG i, DEX_SIZE *size) {
  ULONG t, stride;

  if (needs->Path[0].Present && needs->Path[0].Source == source)
    return AdmissionScanoutSourceModeAt(a->Panel, i, (PULONG)&size->Width,
                                        (PULONG)&size->Height, &stride);
  for (t = 1u; t <= a->Units; ++t)
    if (needs->Path[t].Present && needs->Path[t].Source == source) {
      const DEX_MODES *modes = &a->Unit[t - 1u]->Modes;
      DEX_SIZE sizes[DCP_MAX_TIMINGS];
      const ULONG count =
          DexSourceSizes(modes->Timings, modes->Index, &modes->List, NULL,
                         Limits(a->Unit[t - 1u]), sizes, DCP_MAX_TIMINGS);

      if (i >= count)
        return FALSE;
      *size = sizes[i];
      return TRUE;
    }
  return FALSE;
}

static BOOLEAN PipeSupported(const DEX_ADAPTER *a, const NEEDS *needs,
                             ULONG t) {
  const NEED *need = &needs->Path[t];
  const DEX_UNIT *unit = a->Unit[t - 1u];
  DEX_SIZE size;
  ULONG i, format;

  if (unit->Modes.List.Count == 0u || !RotationOk(need) ||
      (need->HasTarget && Pinned(&unit->Modes, need) == NULL))
    return FALSE;
  if (need->HasSource)
    return need->SourceOk && FormatOk(a, need->Format, &format) &&
           PipeShows(unit, need, need->Size);
  for (i = 0u; SizeAt(a, needs, need->Source, i, &size); ++i)
    if (PipesShow(a, needs, need->Source, size))
      return TRUE;
  return FALSE;
}

static NTSTATUS APIENTRY DexIsSupportedVidPn(
    CONST HANDLE Context, DXGKARG_ISSUPPORTEDVIDPN *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  NEEDS needs;
  NTSTATUS status;
  BOOLEAN yes;
  VIEW view;
  ULONG t;

  if (a == NULL || Args == NULL || Args->hDesiredVidPn == 0)
    return DexPanel->DxgkDdiIsSupportedVidPn(Context, Args);
  status = Read(a, Args->hDesiredVidPn, &needs);
  if (!NT_SUCCESS(status))
    return status;
  if (PanelOnly(&needs))
    return DexPanel->DxgkDdiIsSupportedVidPn(Context, Args);
  Args->IsVidPnSupported = FALSE;
  LockModes(a);
  yes = TopologyOk(a, &needs);
  for (t = 1u; yes && t <= a->Units; ++t)
    if (needs.Path[t].Present)
      yes = PipeSupported(a, &needs, t);
  UnlockModes(a);
  if (!yes || !needs.Path[0].Present) {
    Args->IsVidPnSupported = yes;
    return STATUS_SUCCESS;
  }
  OpenView(&view, a, &needs, Args->hDesiredVidPn);
  status = DexPanel->DxgkDdiIsSupportedVidPn(Context, Args);
  CloseView(&view);
  return status;
}

/* ---- modes that go together -------------------------------------------------------------- */

static VOID FillSignal(D3DKMDT_VIDEO_SIGNAL_INFO *signal,
                       const DCP_TIMING *timing) {
  RtlZeroMemory(signal, sizeof(*signal));
  signal->VideoStandard = D3DKMDT_VSS_OTHER;
  signal->TotalSize.cx = timing->H.Total;
  signal->TotalSize.cy = timing->V.Total;
  signal->ActiveSize.cx = timing->H.Active;
  signal->ActiveSize.cy = timing->V.Active;
  signal->VSyncFreq.Numerator = timing->Rate;
  signal->VSyncFreq.Denominator = 65536u;
  signal->HSyncFreq.Numerator =
      (UINT)(((ULONGLONG)timing->Rate * timing->V.Total) >> 8);
  signal->HSyncFreq.Denominator = 256u;
  signal->PixelRate = (SIZE_T)DcpPixelClock(timing);
  signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

/* All five formats have to be said: the one that is really sent. */
static VOID FillWire(D3DKMDT_WIRE_FORMAT_AND_PREFERENCE *wire,
                     const DCP_TIMING *timing, BOOLEAN preferred) {
  const DCP_COLOR *color = DcpFindColor(timing, 8u, DCP_EOTF_SDR);

  wire->Value = 0u;
  wire->Preference = preferred ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
  if (color == NULL)
    return; /* not in the list then */
  switch (color->Encoding) {
  case DCP_ENCODING_YUV444:
    wire->YCbCr444 = D3DKMDT_BITS_PER_COMPONENT_08;
    break;
  case DCP_ENCODING_YUV422:
    wire->YCbCr422 = D3DKMDT_BITS_PER_COMPONENT_08;
    break;
  case DCP_ENCODING_YUV420:
    wire->YCbCr420 = D3DKMDT_BITS_PER_COMPONENT_08;
    break;
  default:
    wire->Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
    break;
  }
}

static NTSTATUS AddSource(const DXGK_VIDPNSOURCEMODESET_INTERFACE *modes,
                          D3DKMDT_HVIDPNSOURCEMODESET set, DEX_SIZE size,
                          D3DDDIFORMAT format) {
  D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
  D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID id;
  NTSTATUS status = modes->pfnCreateNewModeInfo(set, &mode);

  if (!NT_SUCCESS(status))
    return status;
  id = mode->Id; /* Windows has chosen it */
  RtlZeroMemory(mode, sizeof(*mode));
  mode->Id = id;
  mode->Type = D3DKMDT_RMT_GRAPHICS;
  mode->Format.Graphics.PrimSurfSize.cx = size.Width;
  mode->Format.Graphics.PrimSurfSize.cy = size.Height;
  mode->Format.Graphics.VisibleRegionSize = mode->Format.Graphics.PrimSurfSize;
  mode->Format.Graphics.Stride = DexStride(size.Width);
  mode->Format.Graphics.PixelFormat = format;
  mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
  mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
  status = modes->pfnAddMode(set, mode);
  if (!NT_SUCCESS(status))
    (VOID)modes->pfnReleaseModeInfo(set, mode);
  return status;
}

static NTSTATUS OfferSources(const DEX_ADAPTER *a, const NEEDS *needs,
                             const DXGK_VIDPN_INTERFACE *vidPnInterface,
                             D3DKMDT_HVIDPN vidPn, ULONG source) {
  const DXGK_VIDPNSOURCEMODESET_INTERFACE *modes;
  D3DKMDT_HVIDPNSOURCEMODESET set;
  DEX_SIZE size;
  ULONG i, added = 0u;
  NTSTATUS status = vidPnInterface->pfnCreateNewSourceModeSet(vidPn, source,
                                                              &set, &modes);

  if (!NT_SUCCESS(status))
    return status;
  for (i = 0u; NT_SUCCESS(status) && SizeAt(a, needs, source, i, &size); ++i) {
    if (!PipesShow(a, needs, source, size))
      continue;
    status = AddSource(modes, set, size, D3DDDIFMT_A8R8G8B8);
    if (NT_SUCCESS(status) &&
        AdmissionScanoutFormatSupported(a->Panel, D3DDDIFMT_A8B8G8R8))
      status = AddSource(modes, set, size, D3DDDIFMT_A8B8G8R8);
    ++added;
  }
  if (NT_SUCCESS(status))
    status = added == 0u
                 ? STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED
                 : vidPnInterface->pfnAssignSourceModeSet(vidPn, source, set);
  if (!NT_SUCCESS(status))
    (VOID)vidPnInterface->pfnReleaseSourceModeSet(vidPn, set);
  return status;
}

/* The timing goes with the pinned size, or with one that is still possible
 * for all screens of the source. */
static BOOLEAN TimingFits(const DEX_ADAPTER *a, const NEEDS *needs, ULONG t,
                          DEX_SIZE screen) {
  const DEX_UNIT *unit = a->Unit[t - 1u];
  const NEED *need = &needs->Path[t];
  DCP_RECT unused;
  DEX_SIZE size;
  ULONG i;

  if (need->HasSource)
    return Fits(unit, need->Size, screen, need->Scaling, &unused);
  for (i = 0u; SizeAt(a, needs, need->Source, i, &size); ++i)
    if (Fits(unit, size, screen, need->Scaling, &unused) &&
        PipesShow(a, needs, need->Source, size))
      return TRUE;
  return FALSE;
}

static NTSTATUS OfferTargets(const DEX_ADAPTER *a, const NEEDS *needs, ULONG t,
                             const DXGK_VIDPN_INTERFACE *vidPnInterface,
                             D3DKMDT_HVIDPN vidPn) {
  const DEX_UNIT *unit = a->Unit[t - 1u];
  const DXGK_VIDPNTARGETMODESET_INTERFACE *modes;
  D3DKMDT_HVIDPNTARGETMODESET set;
  ULONG i, added = 0u;
  NTSTATUS status = vidPnInterface->pfnCreateNewTargetModeSet(
      vidPn, unit->Target, &set, &modes);

  if (!NT_SUCCESS(status))
    return status;
  for (i = 0u; NT_SUCCESS(status) && i < unit->Modes.List.Count; ++i) {
    const DCP_TIMING *timing = Listed(&unit->Modes, i);
    D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;

    if (!TimingFits(a, needs, t, ScreenOf(timing)))
      continue;
    status = modes->pfnCreateNewModeInfo(set, &mode);
    if (!NT_SUCCESS(status))
      break;
    /* Id and the minimum refresh rate are Windows' (display.c). */
    FillSignal(&mode->VideoSignalInfo, timing);
    FillWire(&mode->WireFormatAndPreference, timing,
             i == unit->Modes.List.Preferred);
    status = modes->pfnAddMode(set, mode);
    if (!NT_SUCCESS(status))
      (VOID)modes->pfnReleaseModeInfo(set, mode);
    ++added;
  }
  if (NT_SUCCESS(status))
    status = added == 0u ? STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED
                         : vidPnInterface->pfnAssignTargetModeSet(
                               vidPn, unit->Target, set);
  if (!NT_SUCCESS(status))
    (VOID)vidPnInterface->pfnReleaseTargetModeSet(vidPn, set);
  return status;
}

static ULONG ScalingBits(const DEX_ADAPTER *a, const NEEDS *needs, ULONG t) {
  const DEX_UNIT *unit = a->Unit[t - 1u];
  const NEED *need = &needs->Path[t];
  ULONG i, j, bits = 0u;
  DEX_SIZE size = {0};

  for (i = 0u; need->HasSource ? i == 0u
                               : SizeAt(a, needs, need->Source, i, &size);
       ++i) {
    if (need->HasSource)
      size = need->Size;
    else if (!PipesShow(a, needs, need->Source, size))
      continue;
    if (need->HasTarget) {
      bits |= DexScalings(size, need->Screen, Limits(unit));
      continue;
    }
    for (j = 0u; j < unit->Modes.List.Count; ++j)
      bits |= DexScalings(size, ScreenOf(Listed(&unit->Modes, j)), Limits(unit));
  }
  return bits;
}

/* pfnUpdatePathSupportInfo wants the whole path, so it is read again. */
static NTSTATUS OfferTransforms(const DEX_ADAPTER *a, const NEEDS *needs,
                                const DXGK_VIDPN_INTERFACE *vidPnInterface,
                                D3DKMDT_HVIDPN vidPn, ULONG t,
                                BOOLEAN scaling, BOOLEAN rotation) {
  const DXGK_VIDPNTOPOLOGY_INTERFACE *paths;
  const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
  D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION *transform;
  D3DKMDT_VIDPN_PRESENT_PATH updated;
  D3DKMDT_HVIDPNTOPOLOGY topology;
  NTSTATUS status;
  ULONG bits;

  scaling = scaling && needs->Path[t].Scaling == D3DKMDT_VPPS_UNPINNED;
  rotation = rotation && needs->Path[t].Rotation == D3DKMDT_VPPR_UNPINNED;
  if (!scaling && !rotation)
    return STATUS_SUCCESS;
  status = vidPnInterface->pfnGetTopology(vidPn, &topology, &paths);
  if (NT_SUCCESS(status))
    status = paths->pfnAcquirePathInfo(topology, needs->Path[t].Source, t, &path);
  if (!NT_SUCCESS(status))
    return status;
  updated = *path;
  transform = &updated.ContentTransformation;
  if (scaling) {
    bits = ScalingBits(a, needs, t);
    RtlZeroMemory(&transform->ScalingSupport, sizeof(transform->ScalingSupport));
    transform->ScalingSupport.Identity = bits >> DexScalingIdentity & 1u;
    transform->ScalingSupport.Centered = bits >> DexScalingCentered & 1u;
    transform->ScalingSupport.Stretched = bits >> DexScalingStretched & 1u;
    transform->ScalingSupport.AspectRatioCenteredMax =
        bits >> DexScalingAspect & 1u;
    if (bits == 0u)
      status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  }
  if (rotation) {
    RtlZeroMemory(&transform->RotationSupport,
                  sizeof(transform->RotationSupport));
    transform->RotationSupport.Identity = 1u;
    transform->RotationSupport.Offset0 = 1u;
  }
  if (NT_SUCCESS(status))
    status = paths->pfnUpdatePathSupportInfo(topology, &updated);
  (VOID)paths->pfnReleasePathInfo(topology, path);
  return status;
}

static NTSTATUS OfferPipes(const DEX_ADAPTER *a, const NEEDS *needs,
                           const DXGKARG_ENUMVIDPNCOFUNCMODALITY *args) {
  const D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE pivot = args->EnumPivotType;
  const DXGK_VIDPN_INTERFACE *vidPnInterface;
  const D3DKMDT_HVIDPN vidPn = args->hConstrainingVidPn;
  ULONG t, done = 0u; /* sources */
  NTSTATUS status =
      V.Windows(vidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidPnInterface);

  if (needs->Path[0].Present)
    done = 1u << needs->Path[0].Source; /* the panel's code does that one */
  for (t = 1u; NT_SUCCESS(status) && t <= a->Units; ++t) {
    const NEED *need = &needs->Path[t];
    const BOOLEAN isPivot = args->EnumPivot.VidPnTargetId == t;

    if (!need->Present)
      continue;
    if (!PipeSupported(a, needs, t))
      return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (!need->HasSource && (done >> need->Source & 1u) == 0u &&
        !(pivot == D3DKMDT_EPT_VIDPNSOURCE &&
          args->EnumPivot.VidPnSourceId == need->Source))
      status = OfferSources(a, needs, vidPnInterface, vidPn, need->Source);
    done |= 1u << need->Source;
    if (NT_SUCCESS(status) && !need->HasTarget &&
        !(pivot == D3DKMDT_EPT_VIDPNTARGET && isPivot))
      status = OfferTargets(a, needs, t, vidPnInterface, vidPn);
    if (NT_SUCCESS(status))
      status = OfferTransforms(a, needs, vidPnInterface, vidPn, t,
                               !(pivot == D3DKMDT_EPT_SCALING && isPivot),
                               !(pivot == D3DKMDT_EPT_ROTATION && isPivot));
  }
  return status;
}

static NTSTATUS APIENTRY DexEnumVidPnCofuncModality(
    CONST HANDLE Context, CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  DXGKARG_ENUMVIDPNCOFUNCMODALITY args;
  NEEDS needs;
  NTSTATUS status;
  VIEW view;

  if (a == NULL || Args == NULL || Args->hConstrainingVidPn == 0)
    return DexPanel->DxgkDdiEnumVidPnCofuncModality(Context, Args);
  status = Read(a, Args->hConstrainingVidPn, &needs);
  if (!NT_SUCCESS(status))
    return status;
  if (PanelOnly(&needs))
    return DexPanel->DxgkDdiEnumVidPnCofuncModality(Context, Args);
  if (!TopologyOk(a, &needs))
    return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
  LockModes(a);
  status = OfferPipes(a, &needs, Args);
  if (NT_SUCCESS(status) && needs.Path[0].Present) {
    args = *Args;
    switch (args.EnumPivotType) {
    case D3DKMDT_EPT_VIDPNSOURCE:
      if (args.EnumPivot.VidPnSourceId != needs.Path[0].Source)
        args.EnumPivotType = D3DKMDT_EPT_NOPIVOT;
      break;
    case D3DKMDT_EPT_NOPIVOT:
      break;
    default:
      if (args.EnumPivot.VidPnTargetId != 0u)
        args.EnumPivotType = D3DKMDT_EPT_NOPIVOT;
      break;
    }
    args.EnumPivot.VidPnSourceId = 0u;
    args.EnumPivot.VidPnTargetId = 0u;
    OpenView(&view, a, &needs, Args->hConstrainingVidPn);
    status = DexPanel->DxgkDdiEnumVidPnCofuncModality(Context, &args);
    CloseView(&view);
  }
  UnlockModes(a);
  return status;
}

/* ---- the monitor ------------------------------------------------------------------------------ */

static NTSTATUS APIENTRY DexRecommendMonitorModes(
    CONST HANDLE Context, CONST DXGKARG_RECOMMENDMONITORMODES *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  const DXGK_MONITORSOURCEMODESET_INTERFACE *set;
  const DEX_MODES *modes;
  NTSTATUS status = STATUS_SUCCESS;
  DEX_UNIT *unit;
  ULONG i;

  if (a == NULL || Args == NULL || Args->VideoPresentTargetId == 0u)
    return DexPanel->DxgkDdiRecommendMonitorModes(Context, Args);
  unit = DexUnitOf(a, Args->VideoPresentTargetId);
  if (unit == NULL)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
  set = Args->pMonitorSourceModeSetInterface;
  modes = DexModesBegin(unit);
  for (i = 0u; NT_SUCCESS(status) && i < modes->List.Count; ++i) {
    D3DKMDT_MONITOR_SOURCE_MODE *mode = NULL;

    status = set->pfnCreateNewModeInfo(Args->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status))
      break;
    FillSignal(&mode->VideoSignalInfo, Listed(modes, i));
    mode->ColorBasis = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    mode->ColorCoeffDynamicRanges.FourthChannel = 8;
    mode->Origin = D3DKMDT_MCO_DRIVER;
    mode->Preference = i == modes->List.Preferred ? D3DKMDT_MP_PREFERRED
                                                  : D3DKMDT_MP_NOTPREFERRED;
    status = set->pfnAddMode(Args->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status)) {
      (VOID)set->pfnReleaseModeInfo(Args->hMonitorSourceModeSet, mode);
      if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
        status = STATUS_SUCCESS; /* from the EDID */
    }
  }
  DexModesEnd(unit);
  return status;
}

static NTSTATUS APIENTRY DexQueryChildRelations(
    PVOID Context, PDXGK_CHILD_DESCRIPTOR Relations, ULONG Size) {
  const DEX_ADAPTER *a = DexFind(Context);
  NTSTATUS status;
  ULONG t;

  /* One more than there are children: the end of the list. */
  if (a != NULL && Size < (a->Units + 2u) * sizeof(*Relations))
    return STATUS_BUFFER_TOO_SMALL;
  status = DexPanel->DxgkDdiQueryChildRelations(Context, Relations, Size);
  if (a == NULL || !NT_SUCCESS(status))
    return status;
  for (t = 1u; t <= a->Units; ++t) {
    DXGK_VIDEO_OUTPUT_CAPABILITIES *output =
        &Relations[t].ChildCapabilities.Type.VideoOutput;

    Relations[t].ChildDeviceType = TypeVideoOutput;
    Relations[t].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
    output->InterfaceTechnology = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
    output->MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    output->SupportsSdtvModes = FALSE;
    Relations[t].AcpiUid = 0u;
    Relations[t].ChildUid = t;
  }
  return status;
}

static NTSTATUS APIENTRY DexQueryChildStatus(PVOID Context,
                                             PDXGK_CHILD_STATUS Status,
                                             BOOLEAN NonDestructiveOnly) {
  const DEX_ADAPTER *a = DexFind(Context);
  DEX_UNIT *unit;

  if (a == NULL || Status == NULL || Status->ChildUid == 0u)
    return DexPanel->DxgkDdiQueryChildStatus(Context, Status,
                                             NonDestructiveOnly);
  unit = DexUnitOf(a, Status->ChildUid);
  if (unit == NULL)
    return STATUS_INVALID_PARAMETER;
  if (Status->Type != StatusConnection)
    return STATUS_NOT_SUPPORTED;
  InterlockedExchange(&unit->Asked, 1); /* before the answer is read */
  Status->HotPlug.Connected = ReadAcquire(&unit->Connected) != 0;
  return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DexQueryDeviceDescriptor(
    PVOID Context, ULONG ChildUid, PDXGK_DEVICE_DESCRIPTOR Descriptor) {
  const DEX_ADAPTER *a = DexFind(Context);
  const DEX_MODES *modes;
  NTSTATUS status = STATUS_SUCCESS;
  DEX_UNIT *unit;

  if (a == NULL || Descriptor == NULL || ChildUid == 0u)
    return DexPanel->DxgkDdiQueryDeviceDescriptor(Context, ChildUid, Descriptor);
  unit = DexUnitOf(a, ChildUid);
  if (unit == NULL)
    return STATUS_INVALID_PARAMETER;
  modes = DexModesBegin(unit);
  if (modes->EdidSize == 0u) {
    status = STATUS_MONITOR_NO_DESCRIPTOR;
  } else if (Descriptor->DescriptorOffset >= modes->EdidSize ||
             Descriptor->DescriptorLength >
                 modes->EdidSize - Descriptor->DescriptorOffset) {
    status = STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
  } else {
    RtlCopyMemory(Descriptor->DescriptorBuffer,
                  modes->Edid + Descriptor->DescriptorOffset,
                  Descriptor->DescriptorLength);
  }
  DexModesEnd(unit);
  return status;
}

/* ---- commit ------------------------------------------------------------------------------------- */

static NTSTATUS MakePath(const DEX_ADAPTER *a, const DEX_UNIT *unit,
                         const NEED *need, BOOLEAN powered, BOOLEAN enforce,
                         DEX_PATH *path) {
  const DCP_TIMING *timing;
  const DCP_COLOR *color;

  RtlZeroMemory(path, sizeof(*path));
  path->Source = need->Source;
  path->Size = need->Size;
  path->Scaling = (ULONG)need->Scaling;
  if (!need->HasSource || !need->SourceOk ||
      !FormatOk(a, need->Format, &path->Format))
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  if (!need->HasTarget)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
  if (!RotationOk(need))
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  if (unit->Modes.List.Count == 0u)
    /* The path may exist without a monitor; nothing is shown on it. */
    return enforce ? STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY : STATUS_SUCCESS;
  if (!powered) /* nothing is shown, so it need not be possible any more */
    return STATUS_SUCCESS;
  timing = Pinned(&unit->Modes, need);
  if (timing == NULL)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
  color = DcpFindColor(timing, 8u, DCP_EOTF_SDR);
  if (color == NULL || !Fits(unit, need->Size, need->Screen, need->Scaling,
                             &path->Rect))
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  path->Rate = timing->Rate;
  path->Lines = timing->V.Active;
  path->TotalLines = timing->V.Total;
  path->Mode.On = true;
  path->Mode.Timing = timing->Id;
  path->Mode.Color = color->Id;
  return STATUS_SUCCESS;
}

static BOOLEAN SamePath(const DEX_PATH *x, const DEX_PATH *y) {
  return x->Source == y->Source && x->Size.Width == y->Size.Width &&
         x->Size.Height == y->Size.Height && x->Format == y->Format &&
         x->Rate == y->Rate && x->Mode.On == y->Mode.On &&
         x->Mode.Timing == y->Mode.Timing && x->Mode.Color == y->Mode.Color &&
         x->Rect.X == y->Rect.X && x->Rect.Y == y->Rect.Y &&
         x->Rect.Width == y->Rect.Width && x->Rect.Height == y->Rect.Height;
}

/* What the panel shows, as far as Windows has said anything. */
static ULONG PanelSource(const DEX_ADAPTER *a) {
  if (a->Path[0].Source != DEX_NO_SOURCE)
    return a->Path[0].Source;
  return DexTargets(a, 0u) == 0u ? 0u : NO_PANEL;
}

/* PanelVisible is what its code believes, and never anything else. */
static VOID Told(DEX_ADAPTER *a, BOOLEAN visible) {
  a->PanelVisible = visible != FALSE;
  if (visible)
    a->PanelDark = FALSE;
}

static NTSTATUS TellVisible(DEX_ADAPTER *a, BOOLEAN visible) {
  DXGKARG_SETVIDPNSOURCEVISIBILITY args;

  Told(a, visible);
  args.VidPnSourceId = 0u;
  args.Visible = visible;
  return DexPanel->DxgkDdiSetVidPnSourceVisibility(a->Panel, &args);
}

static NTSTATUS CommitPanel(DEX_ADAPTER *a, const DXGKARG_COMMITVIDPN *Args,
                            const NEEDS *needs, const DEX_PATH *path) {
  const ULONG old = a->Path[0].Source;
  const BOOLEAN moves = old != DEX_NO_SOURCE && path->Source != DEX_NO_SOURCE &&
                        old != path->Source;
  DXGKARG_COMMITVIDPN args = *Args;
  NTSTATUS status;
  BOOLEAN visible;
  VIEW view;

  /* It would go on reading the picture of the old source, which completes on
   * another screen from now on. */
  if (moves && a->PanelVisible != 0u) {
    status = TellVisible(a, FALSE);
    if (!NT_SUCCESS(status))
      return status;
  }
  args.AffectedVidPnSourceId = 0u;
  if (!moves && Args->AffectedVidPnSourceId == 0u && PanelOnly(needs)) {
    status = DexPanel->DxgkDdiCommitVidPn(a->Panel, Args);
  } else if (path->Source == DEX_NO_SOURCE) {
    args.hFunctionalVidPn = 0;
    status = DexPanel->DxgkDdiCommitVidPn(a->Panel, &args);
  } else {
    OpenView(&view, a, needs, Args->hFunctionalVidPn);
    status = DexPanel->DxgkDdiCommitVidPn(a->Panel, &args);
    CloseView(&view);
  }
  if (!NT_SUCCESS(status)) {
    if (moves && a->Source[old].Visible)
      (VOID)TellVisible(a, TRUE);
    return status;
  }
  /* Its code knows only its own source and may have got another one now.  It
   * makes the panel dark without a path, and Windows need not say again that
   * the source is visible. */
  if (a->PanelVisible == 2u)
    return status;
  visible = path->Source != DEX_NO_SOURCE && a->Source[path->Source].Visible;
  if (path->Source == DEX_NO_SOURCE || Args->Flags.PathPoweredOff)
    a->PanelDark = TRUE;
  /* A transition says neither on nor off (DexCommitVidPn). */
  else if (a->PanelVisible != (ULONG)(visible != FALSE) ||
           (a->PanelDark && visible && !Args->Flags.PathPowerTransition))
    status = TellVisible(a, visible);
  return status;
}

static NTSTATUS CommitPaths(DEX_ADAPTER *a, const DXGKARG_COMMITVIDPN *Args) {
  const BOOLEAN all = Args->AffectedVidPnSourceId == D3DDDI_ID_ALL;
  const BOOLEAN powered = !Args->Flags.PathPoweredOff;
  const LONGLONG until =
      (LONGLONG)KeQueryInterruptTime() + DEX_COMMIT_LIMIT;
  DEX_PATH paths[DEX_MAX_TARGETS];
  ULONG id[DEX_MAX_TARGETS] = {0u};
  ULONG t, changed = 0u, slept = 0u, done;
  BOOLEAN panel;
  NEEDS needs;
  NTSTATUS status = Read(a, Args->hFunctionalVidPn, &needs);

  if (!NT_SUCCESS(status))
    return status;
  if (!all && Args->AffectedVidPnSourceId > a->Units)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
  if (!TopologyOk(a, &needs))
    return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;

  /* 1. The new routes, before anything is changed. */
  RtlCopyMemory(paths, a->Path, sizeof(paths));
  for (t = 0u; t <= a->Units; ++t)
    if (all || paths[t].Source == Args->AffectedVidPnSourceId) {
      RtlZeroMemory(&paths[t], sizeof(paths[t]));
      paths[t].Source = DEX_NO_SOURCE;
    }
  LockModes(a);
  for (t = 0u; t <= a->Units && NT_SUCCESS(status); ++t) {
    const NEED *need = &needs.Path[t];

    if (!need->Present ||
        (!all && need->Source != Args->AffectedVidPnSourceId))
      continue;
    if (t != 0u) {
      status = MakePath(a, a->Unit[t - 1u], need, powered,
                        Args->MonitorConnectivityChecks == D3DKMDT_MCC_ENFORCE,
                        &paths[t]);
    } else {
      RtlZeroMemory(&paths[0], sizeof(paths[0]));
      paths[0].Source = need->Source;
      paths[0].Size = need->Size;
      (VOID)FormatOk(a, need->Format, &paths[0].Format);
    }
  }
  UnlockModes(a);
  if (!NT_SUCCESS(status))
    return status;
  panel = all || a->Path[0].Source == Args->AffectedVidPnSourceId ||
          paths[0].Source == Args->AffectedVidPnSourceId ||
          PanelSource(a) == Args->AffectedVidPnSourceId;

  /* 2. The monitors, all at once.  Those that sleep: see DexCommitVidPn. */
  for (t = 1u; t <= a->Units; ++t)
    if (paths[t].Mode.On &&
        (all || paths[t].Source == Args->AffectedVidPnSourceId)) {
      if (Args->Flags.PathPowerTransition)
        (VOID)InterlockedCompareExchange(&a->Unit[t - 1u]->Asleep,
                                         DEX_ASLEEP_COMMITTED, DEX_ASLEEP);
      else if (DexUnitSleep(a->Unit[t - 1u], FALSE))
        slept |= 1u << t;
    }
  for (t = 1u; t <= a->Units; ++t)
    /* The pipe may have ended a mode by itself: "makes a specified VidPN
     * active" (DxgkDdiCommitVidPn) is true for the same one, too. */
    if (!SamePath(&a->Path[t], &paths[t]) ||
        (paths[t].Mode.On && a->Unit[t - 1u]->Pipe.Dropped)) {
      changed |= 1u << t;
      DexFlipsHold(a->Unit[t - 1u]);
      id[t] = DexUnitCommit(a->Unit[t - 1u], &paths[t].Mode);
    }
  done = changed;
  for (t = 1u; t <= a->Units; ++t)
    if ((changed >> t & 1u) != 0u &&
        !NT_SUCCESS(DexUnitWait(a->Unit[t - 1u], id[t], until))) {
      if (paths[t].Mode.On) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
      } else {
        /* A monitor that goes off never stops the others: it does so later. */
        DexFlipsLeave(a->Unit[t - 1u]);
        done &= ~(1u << t);
      }
    }

  /* 3. The panel, which has not noticed anything so far. */
  if (NT_SUCCESS(status) && panel)
    status = CommitPanel(a, Args, &needs, &paths[0]);
  if (!NT_SUCCESS(status)) {
    for (t = 1u; t <= a->Units; ++t) {
      if ((changed >> t & 1u) != 0u)
        DexUnitRestore(a->Unit[t - 1u], &a->Path[t].Mode);
      if ((slept >> t & 1u) != 0u)
        (VOID)DexUnitSleep(a->Unit[t - 1u], TRUE);
    }
    return status;
  }
  /* Its code must not believe that a source is seen: when the panel's power
   * comes back, that would show the last picture it had.  If nothing at all has
   * a path, everything is as without monitors. */
  if (panel && paths[0].Source == DEX_NO_SOURCE && a->PanelVisible != 0u)
    for (t = 1u; t <= a->Units; ++t)
      if (paths[t].Source != DEX_NO_SOURCE) {
        (VOID)TellVisible(a, FALSE);
        break;
      }

  /* 4. Both, in one step. */
  for (t = 1u; t <= a->Units; ++t)
    if (paths[t].Source != DEX_NO_SOURCE)
      DexUnitVisible(a->Unit[t - 1u], a->Source[paths[t].Source].Visible);
  DexFlipsRoute(a, paths, done);
  return STATUS_SUCCESS;
}

/*
 * What makes a monitor bright again, the same as for the panel (Microsoft,
 * DXGKARG_COMMITVIDPN_FLAGS, wants no driver to wait for DxgkDdiSetPowerState):
 *   - its D0,
 *   - its source made visible,
 *   - a commit with its path and neither flag set,
 *   - a commit with its path and PathPowerTransition, which Windows sets for
 *     off and for on alike, and then a flip.
 * PathPoweredOff makes it dark as before: "the driver must not turn on the
 * monitors", and flips "must still be honored".
 */
static NTSTATUS APIENTRY DexCommitVidPn(CONST HANDLE Context,
                                        CONST DXGKARG_COMMITVIDPN *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  ULONGLONG begin;
  NTSTATUS status;
  ULONG ms;

  if (a == NULL || Args == NULL)
    return DexPanel->DxgkDdiCommitVidPn(Context, Args);
  begin = KeQueryInterruptTime();
  status = CommitPaths(a, Args);
  ms = (ULONG)((KeQueryInterruptTime() - begin) / 10000u);
  if (ms > a->LongestCommit) {
    a->LongestCommit = ms;
    DexRecord(L"Wom1DisplayExtCommitMs", ms);
  }
  if (!NT_SUCCESS(status))
    DexRecord(L"Wom1DisplayExtCommitStatus", (ULONG)status);
  return status;
}

static NTSTATUS APIENTRY DexUpdateActiveVidPnPresentPath(
    CONST HANDLE Context, CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *Args) {
  const DEX_ADAPTER *a = DexFind(Context);
  const D3DKMDT_VIDPN_PRESENT_PATH *path;
  DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH args;
  ULONG scaling;

  if (a == NULL || Args == NULL)
    return DexPanel->DxgkDdiUpdateActiveVidPnPresentPath(Context, Args);
  path = &Args->VidPnPresentPathInfo;
  if (path->VidPnTargetId > a->Units)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
  if (path->VidPnTargetId == 0u) {
    if (path->VidPnSourceId != PanelSource(a))
      return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    args = *Args;
    args.VidPnPresentPathInfo.VidPnSourceId = 0u;
    return DexPanel->DxgkDdiUpdateActiveVidPnPresentPath(Context, &args);
  }
  if (path->VidPnSourceId != a->Path[path->VidPnTargetId].Source)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
  if (path->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT)
    return STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
  /* Another transformation comes with a commit. */
  scaling = (ULONG)path->ContentTransformation.Scaling;
  if ((scaling != D3DKMDT_VPPS_NOTSPECIFIED &&
       scaling != D3DKMDT_VPPS_UNINITIALIZED &&
       scaling != a->Path[path->VidPnTargetId].Scaling) ||
      (path->ContentTransformation.Rotation != D3DKMDT_VPPR_IDENTITY &&
       path->ContentTransformation.Rotation != D3DKMDT_VPPR_NOTSPECIFIED &&
       path->ContentTransformation.Rotation != D3DKMDT_VPPR_UNINITIALIZED))
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DexSetVidPnSourceVisibility(
    CONST HANDLE Context, CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  BOOLEAN all;
  ULONG s, t;

  if (a == NULL || Args == NULL)
    return DexPanel->DxgkDdiSetVidPnSourceVisibility(Context, Args);
  all = Args->VidPnSourceId == D3DDDI_ID_ALL;
  if (!all && Args->VidPnSourceId > a->Units)
    return STATUS_INVALID_PARAMETER;
  for (s = 0u; s <= a->Units; ++s)
    if (all || s == Args->VidPnSourceId)
      a->Source[s].Visible = Args->Visible != FALSE;
  for (t = 1u; t <= a->Units; ++t)
    if (a->Path[t].Source != DEX_NO_SOURCE &&
        (all || a->Path[t].Source == Args->VidPnSourceId)) {
      DexUnitVisible(a->Unit[t - 1u], Args->Visible != FALSE);
      if (Args->Visible)
        (VOID)DexUnitSleep(a->Unit[t - 1u], FALSE);
    }
  s = PanelSource(a);
  if (s == NO_PANEL || (!all && s != Args->VidPnSourceId))
    return STATUS_SUCCESS;
  /* Without a path it has only a picture whose memory may be another's by now;
   * if nothing at all has a path, everything is as without monitors. */
  if (Args->Visible && a->Path[0].Source == DEX_NO_SOURCE)
    for (t = 1u; t <= a->Units; ++t)
      if (a->Path[t].Source != DEX_NO_SOURCE)
        return STATUS_SUCCESS;
  if (all || s == 0u) { /* as Windows has said it */
    Told(a, Args->Visible != FALSE);
    return DexPanel->DxgkDdiSetVidPnSourceVisibility(Context, Args);
  }
  return TellVisible(a, Args->Visible);
}

/* ---- flips ------------------------------------------------------------------------------------------ */

typedef struct PANEL_FLIP {
  HANDLE Context;
  DXGKARG_SETVIDPNSOURCEADDRESS *Legacy;
  DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Planes;
} PANEL_FLIP;

/* The arguments are copies, or are put back afterwards. */
static NTSTATUS PanelFlip(PVOID Context) {
  const PANEL_FLIP *flip = Context;

  return flip->Legacy != NULL
             ? DexPanel->DxgkDdiSetVidPnSourceAddress(flip->Context, flip->Legacy)
             : DexPanel->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(
                   flip->Context, flip->Planes);
}

/* What the allocation is, not what the mode says: a full-screen program may
 * flip its own buffers. */
static BOOLEAN Surface(const DEX_ADAPTER *a, ULONG source, HANDLE allocation,
                       UINT segment, PHYSICAL_ADDRESS address,
                       DEX_SURFACE *surface) {
  const ADMISSION_ALLOCATION_HANDLE *handle = allocation;
  const ADMISSION_ALLOCATION_DESCRIPTION *is;
  const DEX_PATH *path = NULL;
  ULONG t;

  for (t = 1u; path == NULL && t <= a->Units; ++t)
    if (a->Path[t].Source == source)
      path = &a->Path[t];
  if (path == NULL) { /* only the panel shows it, and judges it itself */
    surface->Address = (ULONGLONG)address.QuadPart;
    surface->Stride = surface->Format = 0u;
    return TRUE;
  }
  if (segment != ADMISSION_MEMORY_LOCAL_SEGMENT || address.QuadPart <= 0 ||
      handle == NULL ||
      handle->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      handle->ScanoutCapable == 0u) /* its description may be no picture */
    return FALSE;
  is = &handle->Object.Description;
  if (is->Width != path->Size.Width || is->Height != path->Size.Height ||
      is->BytesPerPixel != 4u ||
      !FormatOk(a, (D3DDDIFORMAT)is->Format, &surface->Format))
    return FALSE;
  surface->Address = (ULONGLONG)address.QuadPart;
  surface->Stride = is->Pitch;
  return TRUE;
}

/* Flips of this source are counted here, not only by the panel's code. */
static BOOLEAN Counted(const DEX_ADAPTER *a, ULONG source) {
  return (DexTargets(a, source) & ~1u) != 0u ||
         ReadAcquire(&a->Shared) == (LONG)source + 1;
}

static NTSTATUS APIENTRY DexSetVidPnSourceAddress(
    CONST HANDLE Context, CONST DXGKARG_SETVIDPNSOURCEADDRESS *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  static const DEX_PLANES none = {0u, {{0ull, 0u}}};
  DXGKARG_SETVIDPNSOURCEADDRESS args;
  DEX_SURFACE surface;
  PANEL_FLIP flip;
  BOOLEAN panel;
  ULONG source;

  if (a == NULL || Args == NULL)
    return DexPanel->DxgkDdiSetVidPnSourceAddress(Context, Args);
  source = Args->VidPnSourceId;
  if (source > a->Units)
    return STATUS_INVALID_PARAMETER;
  panel = PanelSource(a) == source;
  if (!Counted(a, source)) {
    if (!panel)
      return STATUS_SUCCESS; /* nobody shows it */
    if (source == 0u)
      return DexPanel->DxgkDdiSetVidPnSourceAddress(Context, Args);
    args = *Args;
    args.VidPnSourceId = 0u;
    return DexPanel->DxgkDdiSetVidPnSourceAddress(Context, &args);
  }
  if (!Surface(a, source, Args->hAllocation, Args->PrimarySegment,
               Args->PrimaryAddress, &surface))
    return STATUS_INVALID_PARAMETER;
  if (!panel)
    return DexFlip(a, source, &surface, &none, NULL, NULL);
  args = *Args;
  args.VidPnSourceId = 0u;
  flip.Context = Context;
  flip.Legacy = &args;
  flip.Planes = NULL;
  return DexFlip(a, source, &surface, &none, PanelFlip, &flip);
}

static NTSTATUS APIENTRY DexSetVidPnSourceAddressWithMultiPlaneOverlay3(
    CONST HANDLE Context,
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Args) {
  DEX_ADAPTER *a = DexFind(Context);
  const DXGK_PRIMARYCONTEXTDATA *primary;
  DEX_SURFACE surface = {0ull, 0u, 0u};
  DEX_PLANES planes = {0u, {{0ull, 0u}}};
  PANEL_FLIP flip;
  NTSTATUS status;
  BOOLEAN panel, listed = FALSE;
  ULONG source, i, t;

  if (a == NULL || Args == NULL)
    return DexPanel->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(Context,
                                                                        Args);
  source = Args->VidPnSourceId;
  if (source > a->Units)
    return STATUS_INVALID_PARAMETER;
  panel = PanelSource(a) == source;
  if (!Counted(a, source)) {
    if (!panel) {
      Args->OutputFlags.Value = 0u;
      return STATUS_SUCCESS;
    }
    Args->VidPnSourceId = 0u;
    status = DexPanel->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(
        Context, Args);
    Args->VidPnSourceId = source;
    return status;
  }
  /* DexCheckMultiPlaneOverlaySupport3 has promised one plane, layer 0.  When a
   * monitor joins a source that had two, Windows switches the other one off. */
  if (Args->PlaneCount > DEX_FLIP_PLANES ||
      (Args->PlaneCount != 0u && Args->ppPlanes == NULL))
    return STATUS_INVALID_PARAMETER;
  for (i = 0u; i < Args->PlaneCount; ++i) {
    DXGK_MULTIPLANE_OVERLAY_PLANE3 *plane = Args->ppPlanes[i];

    if (plane == NULL || (plane->LayerIndex != 0u && plane->InputFlags.Enabled) ||
        (i != 0u && plane->LayerIndex == planes.Plane[0].Layer))
      return STATUS_INVALID_PARAMETER;
    planes.Plane[i].Layer = plane->LayerIndex;
    planes.Plane[i].PresentId = plane->PresentId;
    if (plane->LayerIndex != 0u)
      continue;
    listed = TRUE;
    if (plane->InputFlags.Enabled) {
      if (plane->ContextCount == 0u || plane->ppContextData == NULL ||
          plane->ppContextData[0] == NULL)
        return STATUS_INVALID_PARAMETER;
      primary = plane->ppContextData[0];
      if (!Surface(a, source, primary->hAllocation, primary->SegmentId,
                   primary->SegmentAddress, &surface))
        return STATUS_INVALID_PARAMETER;
    }
  }
  planes.Count = Args->PlaneCount;
  Args->OutputFlags.Value = 0u;
  for (i = 0u; i < Args->PlaneCount; ++i)
    Args->ppPlanes[i]->OutputFlags.Value = 0u;
  /* No plane at all: Windows destroys the picture that is on the screen
   * (EXP955: DxgkDestroyAllocation calls this).  So the monitor lets go of
   * it.  The panel's broker cannot and keeps the last picture.  It is reported
   * as the panel's code does it: layer 0, identifier 0, when it is over. */
  if (Args->PlaneCount == 0u) {
    planes.Count = 1u;
    listed = TRUE;
    for (t = 1u; t <= a->Units; ++t)
      if (a->Path[t].Source == source)
        InterlockedIncrement(&a->Unit[t - 1u]->NoPlanes);
  }
  flip.Context = Context;
  flip.Legacy = NULL;
  flip.Planes = Args;
  Args->VidPnSourceId = 0u;
  status = DexFlip(a, source, listed ? &surface : NULL, &planes,
                   panel ? PanelFlip : NULL, &flip);
  Args->VidPnSourceId = source;
  return status;
}

static NTSTATUS APIENTRY DexGetMultiPlaneOverlayCaps(
    CONST HANDLE Context, DXGKARG_GETMULTIPLANEOVERLAYCAPS *Caps) {
  static const ULONG one = 0x3f800000u; /* 1.0 without a floating-point register */
  const DEX_ADAPTER *a = DexFind(Context);
  NTSTATUS status;
  ULONG source;

  if (a == NULL || Caps == NULL)
    return DexPanel->DxgkDdiGetMultiPlaneOverlayCaps(Context, Caps);
  source = Caps->VidPnSourceId;
  if (source > a->Units)
    return STATUS_INVALID_PARAMETER;
  if (!Counted(a, source) && PanelSource(a) == source) {
    Caps->VidPnSourceId = 0u;
    status = DexPanel->DxgkDdiGetMultiPlaneOverlayCaps(Context, Caps);
    Caps->VidPnSourceId = source;
    return status;
  }
  Caps->MaxPlanes = 1u;
  Caps->MaxRGBPlanes = 1u;
  Caps->MaxYUVPlanes = 0u;
  Caps->OverlayCaps.Value = 0u;
  RtlCopyMemory(&Caps->MaxStretchFactor, &one, sizeof(Caps->MaxStretchFactor));
  RtlCopyMemory(&Caps->MaxShrinkFactor, &one, sizeof(Caps->MaxShrinkFactor));
  return STATUS_SUCCESS;
}

static BOOLEAN Whole(const RECT *rect, DEX_SIZE size) {
  return rect->left == 0 && rect->top == 0 &&
         rect->right == (LONG)size.Width && rect->bottom == (LONG)size.Height;
}

static BOOLEAN PlaneOk(const DEX_ADAPTER *a,
                       const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *plane) {
  const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 *is = &plane->PlaneAttributes;
  const PHYSICAL_ADDRESS any = {.QuadPart = 1};
  DEX_SURFACE unused;
  DEX_SIZE size = {0u, 0u};
  ULONG t;

  for (t = 1u; t <= a->Units; ++t)
    if (a->Path[t].Source == plane->VidPnSourceId)
      size = a->Path[t].Size;
  return plane->LayerIndex == 0u && Whole(&is->SrcRect, size) &&
         Whole(&is->DstRect, size) && Whole(&is->ClipRect, size) &&
         (is->Flags.Value & 3u) == 0u && is->Blend.Value == 0u &&
         is->Rotation == D3DDDI_ROTATION_IDENTITY &&
         is->ColorSpaceType == D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 &&
         /* Only allocations that can be shown lie in the local segment. */
         Surface(a, plane->VidPnSourceId, plane->hAllocation,
                 ADMISSION_MEMORY_LOCAL_SEGMENT, any, &unused) &&
         ((const ADMISSION_ALLOCATION_HANDLE *)plane->hAllocation)
                 ->Win32ClassId == 0u;
}

/* The planes of one source, as the panel's code expects them. */
static NTSTATUS CheckPanelPlanes(HANDLE Context, ULONG source,
                                 DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *Args) {
  DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *planes[MAX_PLANES];
  DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION_WITH_SOURCE *post[MAX_PLANES];
  DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 args;
  ULONG index[MAX_PLANES];
  NTSTATUS status;
  UINT i;

  RtlZeroMemory(&args, sizeof(args));
  args.ppPlanes = planes;
  args.ppPostComposition = post;
  for (i = 0u; i < Args->PlaneCount; ++i)
    if (Args->ppPlanes[i]->VidPnSourceId == source) {
      if (args.PlaneCount == MAX_PLANES) {
        Args->Supported = FALSE;
        return STATUS_SUCCESS;
      }
      index[args.PlaneCount] = i;
      planes[args.PlaneCount++] = Args->ppPlanes[i];
    }
  for (i = 0u; i < Args->PostCompositionCount && Args->ppPostComposition != NULL;
       ++i)
    if (Args->ppPostComposition[i] != NULL &&
        Args->ppPostComposition[i]->VidPnSourceId == source &&
        args.PostCompositionCount < MAX_PLANES)
      post[args.PostCompositionCount++] = Args->ppPostComposition[i];
  for (i = 0u; i < args.PlaneCount; ++i)
    planes[i]->VidPnSourceId = 0u;
  for (i = 0u; i < args.PostCompositionCount; ++i)
    post[i]->VidPnSourceId = 0u;
  status = DexPanel->DxgkDdiCheckMultiPlaneOverlaySupport3(Context, &args);
  for (i = 0u; i < args.PlaneCount; ++i)
    planes[i]->VidPnSourceId = source;
  for (i = 0u; i < args.PostCompositionCount; ++i)
    post[i]->VidPnSourceId = source;
  Args->Supported = args.Supported;
  Args->ReturnInfo = args.ReturnInfo;
  if (!args.Supported && args.ReturnInfo.FailingPlane < args.PlaneCount)
    Args->ReturnInfo.FailingPlane = index[args.ReturnInfo.FailingPlane];
  return status;
}

static NTSTATUS APIENTRY DexCheckMultiPlaneOverlaySupport3(
    CONST HANDLE Context, DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *Args) {
  const DEX_ADAPTER *a = DexFind(Context);
  NTSTATUS status = STATUS_SUCCESS;
  ULONG seen = 0u, others = 0u;
  UINT i, j;

  if (a == NULL || Args == NULL || Args->PlaneCount == 0u ||
      Args->ppPlanes == NULL)
    return DexPanel->DxgkDdiCheckMultiPlaneOverlaySupport3(Context, Args);
  Args->Supported = FALSE;
  Args->ReturnInfo.Value = 0u;
  for (i = 0u; i < Args->PlaneCount; ++i) {
    const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *plane = Args->ppPlanes[i];

    Args->ReturnInfo.FailingPlane = i & 15u;
    if (plane == NULL || plane->VidPnSourceId > a->Units)
      return STATUS_SUCCESS;
    if (plane->VidPnSourceId != 0u ||
        (DexTargets(a, 0u) & ~1u) != 0u)
      others |= 1u << plane->VidPnSourceId;
    seen |= 1u << plane->VidPnSourceId;
    if (!Counted(a, plane->VidPnSourceId))
      continue;
    for (j = 0u; j < i; ++j)
      if (Args->ppPlanes[j]->VidPnSourceId == plane->VidPnSourceId)
        return STATUS_SUCCESS; /* a second plane */
    if ((DexTargets(a, plane->VidPnSourceId) & ~1u) != 0u && !PlaneOk(a, plane))
      return STATUS_SUCCESS;
  }
  if (others == 0u) /* only the panel: as Windows has asked it */
    return DexPanel->DxgkDdiCheckMultiPlaneOverlaySupport3(Context, Args);
  Args->ReturnInfo.Value = 0u;
  Args->Supported = TRUE;
  i = PanelSource(a);
  if (i != NO_PANEL && (seen >> i & 1u) != 0u)
    status = CheckPanelPlanes(Context, i, Args);
  return status;
}

/* ---- the rest ------------------------------------------------------------------------------------------- */

static NTSTATUS APIENTRY DexGetStandardAllocationDriverData(
    HANDLE Context, DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *Args) {
  const DEX_ADAPTER *a = DexFind(Context);
  D3DKMDT_SHAREDPRIMARYSURFACEDATA *primary;
  ADMISSION_ALLOCATION_DESCRIPTION is;
  NTSTATUS status;
  DEX_SIZE size;
  DCP_RECT unused;
  ULONG t, format, source;

  if (a == NULL || Args == NULL ||
      Args->StandardAllocationType !=
          D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE ||
      Args->pCreateSharedPrimarySurfaceData == NULL ||
      Args->pAllocationPrivateDriverData == NULL)
    return DexPanel->DxgkDdiGetStandardAllocationDriverData(Context, Args);
  primary = Args->pCreateSharedPrimarySurfaceData;
  source = primary->VidPnSourceId;
  if (source > a->Units)
    return STATUS_INVALID_PARAMETER;
  size.Width = primary->Width;
  size.Height = primary->Height;
  if (PanelShows(a, size)) {
    primary->VidPnSourceId = 0u;
    status = DexPanel->DxgkDdiGetStandardAllocationDriverData(Context, Args);
    primary->VidPnSourceId = source;
    return status;
  }
  for (t = 0u; t < a->Units; ++t)
    if (size.Width <= a->Unit[t]->Core.Row->Modes.MaxWidth &&
        size.Height <= a->Unit[t]->Core.Row->Modes.MaxHeight &&
        DexFit(size, size, DexScalingIdentity, Limits(a->Unit[t]), &unused))
      break;
  if (t == a->Units || !FormatOk(a, primary->Format, &format) ||
      Args->PhysicalAdapterIndex != 0u ||
      Args->pResourcePrivateDriverData != NULL ||
      !AdmissionAllocationDescribe(size.Width, size.Height, 4u,
                                   (UINT)D3DKMDT_GDISURFACE_TEXTURE,
                                   (UINT)primary->Format, 0u, &is))
    return STATUS_INVALID_PARAMETER;
  if (Args->AllocationPrivateDriverDataSize < sizeof(is))
    return STATUS_BUFFER_TOO_SMALL;
  Args->AllocationPrivateDriverDataSize = sizeof(is);
  Args->ResourcePrivateDriverDataSize = 0u;
  RtlCopyMemory(Args->pAllocationPrivateDriverData, &is, sizeof(is));
  return STATUS_SUCCESS;
}

/*
 * A flip without the GPU: "the driver's DxgkDdiPresent function must validate
 * the source surface" (Microsoft).  The panel's code takes only the size that
 * is committed there, so a picture of a monitor's size is judged here.  Windows
 * does not say for which source it is.
 */
static BOOLEAN MonitorPresent(HANDLE Context, const DXGKARG_PRESENT *Args) {
  const PHYSICAL_ADDRESS any = {.QuadPart = 1};
  const ADMISSION_RENDER_CONTEXT *context = Context;
  const ADMISSION_OPEN_ALLOCATION *opened;
  const ADMISSION_OBJECT_DEVICE *device;
  const ADMISSION_CONTEXT *panel;
  const DEX_ADAPTER *a;
  DEX_SURFACE unused;
  ULONG t;

  if (Context == NULL || Args == NULL || Args->pDmaBuffer != NULL ||
      (Args->Flags.Value & ~8u) != 4u || /* Flip, perhaps FlipWithNoWait */
      Args->pAllocationInfo == NULL || Args->NumSrcAllocations != 1u ||
      Args->NumDstAllocations != 0u || Args->pPrivateDriverData != NULL ||
      Args->PrivateDriverDataSize != 0u ||
      Args->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX]
              .hDeviceSpecificAllocation != NULL)
    return FALSE;
  device = context->Object.Magic == ADMISSION_OBJECT_CONTEXT_MAGIC
               ? context->Object.Device
               : &((const ADMISSION_DEVICE *)Context)->Object;
  if (device == NULL || device->Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      device->Adapter == NULL ||
      device->Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC)
    return FALSE;
  panel = CONTAINING_RECORD(device->Adapter, ADMISSION_CONTEXT, ObjectAdapter);
  a = DexFind(panel);
  opened = Args->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX]
               .hDeviceSpecificAllocation;
  if (a == NULL || opened == NULL ||
      opened->Magic != ADMISSION_OPEN_ALLOCATION_MAGIC ||
      &opened->Device->Object != device || opened->Allocation == NULL ||
      opened->Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      (opened->Allocation->Description.Width == panel->CommittedWidth &&
       opened->Allocation->Description.Height == panel->CommittedHeight))
    return FALSE;
  for (t = 1u; t <= a->Units; ++t)
    if (a->Path[t].Source != DEX_NO_SOURCE &&
        Surface(a, a->Path[t].Source, opened->Allocation,
                ADMISSION_MEMORY_LOCAL_SEGMENT, any, &unused))
      return TRUE;
  return FALSE;
}

static NTSTATUS APIENTRY DexPresent(HANDLE Context, DXGKARG_PRESENT *Args) {
  return MonitorPresent(Context, Args) ? STATUS_SUCCESS
                                       : DexPanel->DxgkDdiPresent(Context, Args);
}

static NTSTATUS APIENTRY DexGetScanLine(HANDLE Context,
                                        DXGKARG_GETSCANLINE *Line) {
  DEX_ADAPTER *a = DexFind(Context);

  if (a == NULL || Line == NULL || Line->VidPnTargetId == 0u)
    return DexPanel->DxgkDdiGetScanLine(Context, Line);
  if (Line->VidPnTargetId > a->Units ||
      a->Path[Line->VidPnTargetId].Source == DEX_NO_SOURCE)
    return STATUS_INVALID_PARAMETER;
  DexFlipsScanLine(a, Line);
  return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DexUpdateMonitorLinkInfo(
    CONST HANDLE Context, DXGKARG_UPDATEMONITORLINKINFO *Args) {
  const DEX_ADAPTER *a = DexFind(Context);

  if (a == NULL || Args == NULL || Args->VideoPresentTargetId == 0u)
    return DexPanel->DxgkDdiUpdateMonitorLinkInfo(Context, Args);
  if (Args->VideoPresentTargetId > a->Units)
    return STATUS_INVALID_PARAMETER;
  Args->MonitorLinkInfo.Capabilities.Value = 0u;
  Args->MonitorLinkInfo.DitheringSupport.Value = 0u;
  return STATUS_SUCCESS;
}

/* There is no hardware pointer; the panel's code says so for any source. */
static NTSTATUS APIENTRY DexSetPointerPosition(
    CONST HANDLE Context, CONST DXGKARG_SETPOINTERPOSITION *Args) {
  const DEX_ADAPTER *a = DexFind(Context);
  DXGKARG_SETPOINTERPOSITION args;

  if (a == NULL || Args == NULL || Args->VidPnSourceId == 0u ||
      Args->VidPnSourceId > a->Units)
    return DexPanel->DxgkDdiSetPointerPosition(Context, Args);
  args = *Args;
  args.VidPnSourceId = 0u;
  return DexPanel->DxgkDdiSetPointerPosition(Context, &args);
}
static NTSTATUS APIENTRY DexSetPointerShape(
    CONST HANDLE Context, CONST DXGKARG_SETPOINTERSHAPE *Args) {
  const DEX_ADAPTER *a = DexFind(Context);
  DXGKARG_SETPOINTERSHAPE args;

  if (a == NULL || Args == NULL || Args->VidPnSourceId == 0u ||
      Args->VidPnSourceId > a->Units)
    return DexPanel->DxgkDdiSetPointerShape(Context, Args);
  args = *Args;
  args.VidPnSourceId = 0u;
  return DexPanel->DxgkDdiSetPointerShape(Context, &args);
}

static NTSTATUS APIENTRY DexControlInterrupt(CONST HANDLE Context,
                                             CONST DXGK_INTERRUPT_TYPE Type,
                                             BOOLEAN Enable) {
  DEX_ADAPTER *a = DexFind(Context);
  NTSTATUS status = DexPanel->DxgkDdiControlInterrupt(Context, Type, Enable);

  if (a != NULL && NT_SUCCESS(status) && Type == DXGK_INTERRUPT_CRTC_VSYNC)
    DexFlipsVsync(a, Enable);
  return status;
}

VOID DexVidPnStart(DEX_ADAPTER *Adapter) {
  Adapter->PanelVisible = 2u;
  Adapter->PanelDark = FALSE;
  DexFlipsInit(Adapter);
}

VOID DexVidPnRegister(DRIVER_INITIALIZATION_DATA *Initialization) {
  KeInitializeSpinLock(&V.Lock);
  InitializeListHead(&V.Views);
  Initialization->DxgkDdiIsSupportedVidPn = DexIsSupportedVidPn;
  Initialization->DxgkDdiEnumVidPnCofuncModality = DexEnumVidPnCofuncModality;
  Initialization->DxgkDdiRecommendMonitorModes = DexRecommendMonitorModes;
  Initialization->DxgkDdiQueryChildRelations = DexQueryChildRelations;
  Initialization->DxgkDdiQueryChildStatus = DexQueryChildStatus;
  Initialization->DxgkDdiQueryDeviceDescriptor = DexQueryDeviceDescriptor;
  Initialization->DxgkDdiCommitVidPn = DexCommitVidPn;
  Initialization->DxgkDdiUpdateActiveVidPnPresentPath =
      DexUpdateActiveVidPnPresentPath;
  Initialization->DxgkDdiSetVidPnSourceVisibility = DexSetVidPnSourceVisibility;
  Initialization->DxgkDdiSetVidPnSourceAddress = DexSetVidPnSourceAddress;
  Initialization->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 =
      DexSetVidPnSourceAddressWithMultiPlaneOverlay3;
  Initialization->DxgkDdiGetMultiPlaneOverlayCaps = DexGetMultiPlaneOverlayCaps;
  Initialization->DxgkDdiCheckMultiPlaneOverlaySupport3 =
      DexCheckMultiPlaneOverlaySupport3;
  Initialization->DxgkDdiGetStandardAllocationDriverData =
      DexGetStandardAllocationDriverData;
  Initialization->DxgkDdiGetScanLine = DexGetScanLine;
  Initialization->DxgkDdiPresent = DexPresent;
  Initialization->DxgkDdiUpdateMonitorLinkInfo = DexUpdateMonitorLinkInfo;
  Initialization->DxgkDdiSetPointerPosition = DexSetPointerPosition;
  Initialization->DxgkDdiSetPointerShape = DexSetPointerShape;
  Initialization->DxgkDdiControlInterrupt = DexControlInterrupt;
}
