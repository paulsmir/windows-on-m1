#include "render_admission.h"
#include "apple_agx_vsync.h"

/* C6 step 2: the fixed-panel mode provider, the only implementation of
 * ADMISSION_DISPLAY_MODE_PROVIDER today.  It answers for a display whose
 * broker instance is the fixed panel the firmware lit: the inherited
 * native mode, the scan-out's offered source modes (native only unless the
 * broker scales) and the panel's measured signal.  Its numbers are the
 * existing fixed-panel table (apple_agx_fixed_panel, apple_agx_scanout.h,
 * apple_agx_vsync.h); a connector-record provider replaces it per display
 * once a broker instance publishes mode records (design steps 4-5). */

/* Fixed J313 mode2 measured from the retained DCP owner in EXP495.
 * Active2560x1600,total2642x1682; fixed16:16 refresh3932151 derives266630kHz
 * at the reference clock precision. This describes the inherited mode only. */
static VOID AdmissionFillPanelSignalInfo(D3DKMDT_VIDEO_SIGNAL_INFO *Signal) {
  RtlZeroMemory(Signal, sizeof(*Signal));
  Signal->VideoStandard = D3DKMDT_VSS_OTHER;
  Signal->ActiveSize.cx = 2560u;
  Signal->ActiveSize.cy = 1600u;
  Signal->TotalSize.cx = 2642u;
  Signal->TotalSize.cy = 1682u;
  Signal->PixelRate = 266630000ULL;
  Signal->HSyncFreq.Numerator = 266630000u;
  Signal->HSyncFreq.Denominator = 2642u;
  Signal->VSyncFreq.Numerator = 266630000u;
  Signal->VSyncFreq.Denominator = 2642u * 1682u;
  Signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static BOOLEAN AdmissionFixedPanelSourceModeAt(ADMISSION_CONTEXT *Context,
                                               ULONG Target, ULONG Index,
                                               ULONG *Width, ULONG *Height,
                                               ULONG *Stride) {
  UNREFERENCED_PARAMETER(Target);
  return AdmissionScanoutSourceModeAt(Context, Index, Width, Height, Stride);
}

static BOOLEAN AdmissionFixedPanelSourceModeSupported(
    ADMISSION_CONTEXT *Context, ULONG Target, ULONG Width, ULONG Height,
    ULONG Stride) {
  UNREFERENCED_PARAMETER(Target);
  return AdmissionScanoutSourceModeSupported(Context, Width, Height, Stride);
}

static ULONG AdmissionFixedPanelScalingSupport(ADMISSION_CONTEXT *Context,
                                               ULONG Target, ULONG Width,
                                               ULONG Height) {
  UNREFERENCED_PARAMETER(Target);
  return AdmissionScanoutScalingSupport(Context, Width, Height);
}

static BOOLEAN AdmissionFixedPanelResolveScaling(
    ADMISSION_CONTEXT *Context, ULONG Target, ULONG Width, ULONG Height,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Requested,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING *Resolved) {
  UNREFERENCED_PARAMETER(Target);
  return AdmissionScanoutResolveScaling(Context, Width, Height, Requested,
                                        Resolved);
}

static VOID AdmissionFixedPanelNativeSignal(ADMISSION_CONTEXT *Context,
                                            ULONG Target,
                                            D3DKMDT_VIDEO_SIGNAL_INFO *Signal) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Target);
  AdmissionFillPanelSignalInfo(Signal);
}

static VOID AdmissionFixedPanelInheritedMode(ADMISSION_CONTEXT *Context,
                                             ULONG Target,
                                             ADMISSION_DISPLAY_MODE *Mode) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Target);
  Mode->Width = APPLE_AGX_SCANOUT_J313_WIDTH;
  Mode->Height = APPLE_AGX_SCANOUT_J313_HEIGHT;
  Mode->Stride = APPLE_AGX_SCANOUT_J313_STRIDE;
  Mode->Format = D3DDDIFMT_A8R8G8B8;
}

static VOID AdmissionFixedPanelVsyncRate(ADMISSION_CONTEXT *Context,
                                         ULONG Target, ULONG *Numerator,
                                         ULONG *Denominator) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Target);
  *Numerator = APPLE_AGX_VSYNC_RATE_NUMERATOR;
  *Denominator = APPLE_AGX_VSYNC_RATE_DENOMINATOR;
}

const ADMISSION_DISPLAY_MODE_PROVIDER AdmissionFixedPanelModeProvider = {
    AdmissionFixedPanelSourceModeAt,
    AdmissionFixedPanelSourceModeSupported,
    AdmissionFixedPanelScalingSupport,
    AdmissionFixedPanelResolveScaling,
    AdmissionFixedPanelNativeSignal,
    AdmissionFixedPanelInheritedMode,
    AdmissionFixedPanelVsyncRate,
    /* J313 is a portable computer: the integrated panel follows the
     * documented portable-laptop contract (dxgkrnl may query connection
     * status through DxgkDdiQueryChildStatus). */
    D3DKMDT_VOT_INTERNAL,
    HpdAwarenessInterruptible,
};
