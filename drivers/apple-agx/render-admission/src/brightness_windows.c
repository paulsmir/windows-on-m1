#include "render_admission.h"

/* C1 step 3: internal-panel brightness (design investigation/analysis/
 * COMPLETENESS-C1-brightness.md).
 *
 * Windows contract (WDK 26100 dispmprt.h, d3dkmdt.h): dxgkrnl obtains
 * DXGK_BRIGHTNESS_INTERFACE (GUID_DEVINTERFACE_BRIGHTNESS, version 1) or
 * DXGK_BRIGHTNESS_INTERFACE_2 (GUID_DEVINTERFACE_BRIGHTNESS_2, version 2)
 * through DxgkDdiQueryInterface; every callback is PASSIVE_LEVEL; levels
 * are percentages (UCHAR).  The power manager owns persistence and calls
 * SetBrightness after boot and resume.
 *
 * Hardware contract: m1n1 owns DCP; the scan-out broker advertises
 * CAP_BRIGHTNESS and takes millinits (clamped to its range, never "off").
 * Each change in the ACTIVE state is one DCP swap that occupies the present
 * gate until its latch, like a flip.
 *
 * Translation: levels 1..100, percent -> millinits through the fixed curve
 * of apple_agx_brightness.c (1 = the visible floor; 0 is not offered).  SetBrightness records the
 * newest level and returns; one broker request is outstanding at a time
 * and later requests coalesce to the newest (AppleAgxBrightness*).  A
 * request that meets the gate or the broker busy is resent from the DPC
 * that follows the next latch.  Caps are all zero (no smooth, adaptive or
 * nits brightness); version 3 stays refused. */

#define ADMISSION_BRIGHTNESS_MAX_KICKS 4u

/* dispmprt.h GUID_DEVINTERFACE_BRIGHTNESS / _2 / _3 (values copied so this
 * file does not need INITGUID; tests/test_render_brightness.py compares
 * them with the pinned WDK header). */
static const GUID AdmissionGuidBrightness = {
    0xfde5bba4, 0xb3f9, 0x46fb, {0xbd, 0xaa, 0x07, 0x28, 0xce, 0x31, 0x00, 0xb4}};
static const GUID AdmissionGuidBrightness2 = {
    0x148a3c98, 0x0ecd, 0x465a, {0xb6, 0x34, 0xb0, 0x5f, 0x19, 0x5f, 0x77, 0x39}};
static const GUID AdmissionGuidBrightness3 = {
    0x197a4a6e, 0x0391, 0x4322, {0x96, 0xea, 0xc2, 0x76, 0x0f, 0x88, 0x1d, 0x3a}};

static BOOLEAN AdmissionBrightnessGuidEqual(const GUID *Left,
                                            const GUID *Right) {
  return RtlCompareMemory(Left, Right, sizeof(GUID)) == sizeof(GUID) ? TRUE
                                                                     : FALSE;
}

_Use_decl_annotations_ VOID AdmissionBrightnessInitialize(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_BRIGHTNESS *brightness = &Context->Brightness;

  KeInitializeSpinLock(&brightness->Lock);
  ExInitializeRundownProtection(&brightness->Rundown);
  brightness->RundownWaited = FALSE;
  brightness->Enabled = 0;
  brightness->Owed = 0;
  brightness->Exposed = 0;
  brightness->References = 0;
  brightness->Level = 0u;
  brightness->Receipt.Version = (LONG)ADMISSION_BRIGHTNESS_RECEIPT_VERSION;
  brightness->Receipt.Bytes = (LONG)sizeof(brightness->Receipt);
}

/* Callback entry: the context is exposed and not being stopped. */
static ADMISSION_CONTEXT *AdmissionBrightnessEnter(PVOID Context) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Context;

  if (context == NULL ||
      InterlockedCompareExchange(&context->Brightness.Exposed, 0, 0) == 0 ||
      !ExAcquireRundownProtection(&context->Brightness.Rundown))
    return NULL;
  if (InterlockedCompareExchange(&context->Brightness.Exposed, 0, 0) == 0) {
    ExReleaseRundownProtection(&context->Brightness.Rundown);
    return NULL;
  }
  return context;
}

static VOID AdmissionBrightnessLeave(ADMISSION_CONTEXT *Context) {
  ExReleaseRundownProtection(&Context->Brightness.Rundown);
}

/* Send the newest owed value while the broker stores it at once; stop at a
 * pending swap (its latch resumes from the DPC), BUSY or a failure without a
 * newer value.  Any IRQL up to DISPATCH_LEVEL; the caller holds the rundown. */
static VOID AdmissionBrightnessKick(ADMISSION_CONTEXT *Context) {
  ADMISSION_BRIGHTNESS *brightness = &Context->Brightness;
  APPLE_AGX_BRIGHTNESS_U32 mnits = 0u;
  APPLE_AGX_BRIGHTNESS_BOOL take;
  ULONG outcome;
  ULONG kicks;
  KIRQL irql;

  for (kicks = 0u; kicks < ADMISSION_BRIGHTNESS_MAX_KICKS; ++kicks) {
    KeAcquireSpinLock(&brightness->Lock, &irql);
    take = AppleAgxBrightnessTakeSubmission(&brightness->State, &mnits);
    KeReleaseSpinLock(&brightness->Lock, irql);
    if (!take)
      return;
    outcome = AdmissionScanoutBrightnessSubmit(Context, (ULONG)mnits);
    InterlockedExchange(&brightness->Receipt.LastSubmitMnits, (LONG)mnits);
    KeAcquireSpinLock(&brightness->Lock, &irql);
    switch (outcome) {
    case ADMISSION_BRIGHTNESS_SUBMIT_STORED:
      AppleAgxBrightnessComplete(&brightness->State);
      break;
    case ADMISSION_BRIGHTNESS_SUBMIT_PENDING:
      break;
    case ADMISSION_BRIGHTNESS_SUBMIT_BUSY:
      AppleAgxBrightnessBusy(&brightness->State);
      break;
    default:
      AppleAgxBrightnessFail(&brightness->State);
      break;
    }
    KeReleaseSpinLock(&brightness->Lock, irql);
    switch (outcome) {
    case ADMISSION_BRIGHTNESS_SUBMIT_STORED:
      InterlockedIncrement(&brightness->Receipt.Stored);
      break;
    case ADMISSION_BRIGHTNESS_SUBMIT_PENDING:
      InterlockedIncrement(&brightness->Receipt.Pending);
      return;
    case ADMISSION_BRIGHTNESS_SUBMIT_BUSY:
      InterlockedIncrement(&brightness->Receipt.Busy);
      /* The holder of the gate may have left before Owed was set. */
      InterlockedExchange(&brightness->Owed, 1);
      if (!AdmissionScanoutPresentGateFree(Context))
        return;
      break;
    default:
      InterlockedIncrement(&brightness->Receipt.Failed);
      InterlockedExchange(&brightness->Receipt.LastFailure, (LONG)mnits);
      /* A newer value may have come meanwhile; its setter left it to us. */
      break;
    }
  }
}

/* ---- DXGK_BRIGHTNESS_INTERFACE(_2) callbacks, PASSIVE_LEVEL ---- */

static VOID AdmissionBrightnessReference(PVOID Context) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Context;
  if (context != NULL)
    InterlockedExchange(&context->Brightness.Receipt.References,
                        InterlockedIncrement(&context->Brightness.References));
}

static VOID AdmissionBrightnessDereference(PVOID Context) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Context;
  if (context != NULL)
    InterlockedExchange(&context->Brightness.Receipt.References,
                        InterlockedDecrement(&context->Brightness.References));
}

static NTSTATUS AdmissionBrightnessGetPossible(PVOID Context, ULONG BufferSize,
                                               PUCHAR LevelCount,
                                               PUCHAR BrightnessLevels) {
  ADMISSION_CONTEXT *context;
  ULONG level;

  if (LevelCount == NULL)
    return STATUS_INVALID_PARAMETER;
  *LevelCount = 0u;
  context = AdmissionBrightnessEnter(Context);
  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  if (BrightnessLevels == NULL || BufferSize < APPLE_AGX_BRIGHTNESS_LEVELS) {
    AdmissionBrightnessLeave(context);
    *LevelCount = (UCHAR)APPLE_AGX_BRIGHTNESS_LEVELS;
    return STATUS_BUFFER_TOO_SMALL;
  }
  for (level = 0u; level < APPLE_AGX_BRIGHTNESS_LEVELS; ++level)
    BrightnessLevels[level] =
        (UCHAR)(level + APPLE_AGX_BRIGHTNESS_MIN_PERCENT);
  *LevelCount = (UCHAR)APPLE_AGX_BRIGHTNESS_LEVELS;
  AdmissionBrightnessLeave(context);
  return STATUS_SUCCESS;
}

static NTSTATUS AdmissionBrightnessSet(PVOID Context, UCHAR Brightness) {
  ADMISSION_CONTEXT *context;
  APPLE_AGX_BRIGHTNESS_U32 mnits;
  KIRQL irql;

  if (Brightness > APPLE_AGX_BRIGHTNESS_MAX_PERCENT) {
    if (Context != NULL)
      InterlockedIncrement(
          &((ADMISSION_CONTEXT *)Context)->Brightness.Receipt.SetRefusals);
    return STATUS_INVALID_PARAMETER;
  }
  context = AdmissionBrightnessEnter(Context);
  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  InterlockedIncrement(&context->Brightness.Receipt.Sets);
  KeAcquireSpinLock(&context->Brightness.Lock, &irql);
  /* 0 is not offered; asked for, it is the visible floor, never off. */
  if (Brightness < APPLE_AGX_BRIGHTNESS_MIN_PERCENT)
    Brightness = APPLE_AGX_BRIGHTNESS_MIN_PERCENT;
  mnits = AppleAgxBrightnessPercentToMillinits(&context->Brightness.Range,
                                               Brightness);
  context->Brightness.Level = Brightness;
  AppleAgxBrightnessRequest(&context->Brightness.State, mnits);
  KeReleaseSpinLock(&context->Brightness.Lock, irql);
  InterlockedExchange(&context->Brightness.Receipt.Level, (LONG)Brightness);
  AdmissionBrightnessKick(context);
  AdmissionRecordBrightness(context);
  /* For the next start: the first picture comes at the user's level, before
   * Windows asks for the interface. */
  {
    ULONG level = Brightness;
    (void)AdmissionDeviceValueWrite(context, L"Wom1BrightnessLevel", REG_DWORD,
                                    &level, sizeof(level));
  }
  AdmissionBrightnessLeave(context);
  return STATUS_SUCCESS;
}

static NTSTATUS AdmissionBrightnessGet(PVOID Context, PUCHAR Brightness) {
  ADMISSION_CONTEXT *context;
  KIRQL irql;

  if (Brightness == NULL)
    return STATUS_INVALID_PARAMETER;
  context = AdmissionBrightnessEnter(Context);
  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  InterlockedIncrement(&context->Brightness.Receipt.Gets);
  KeAcquireSpinLock(&context->Brightness.Lock, &irql);
  *Brightness = context->Brightness.Level;
  KeReleaseSpinLock(&context->Brightness.Lock, irql);
  AdmissionBrightnessLeave(context);
  return STATUS_SUCCESS;
}

/* v2: no smooth, adaptive or nits brightness is implemented. */
static NTSTATUS AdmissionBrightnessGetCaps(PVOID Context,
                                           DXGK_BRIGHTNESS_CAPS *Caps) {
  ADMISSION_CONTEXT *context;

  if (Caps == NULL)
    return STATUS_INVALID_PARAMETER;
  context = AdmissionBrightnessEnter(Context);
  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  Caps->Value = 0u;
  AdmissionBrightnessLeave(context);
  return STATUS_SUCCESS;
}

/* Only the state the caps describe (nothing enabled) is accepted. */
static NTSTATUS AdmissionBrightnessSetState(PVOID Context,
                                            DXGK_BRIGHTNESS_STATE *State) {
  ADMISSION_CONTEXT *context;
  NTSTATUS status;

  if (State == NULL)
    return STATUS_INVALID_PARAMETER;
  context = AdmissionBrightnessEnter(Context);
  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  status = State->Value == 0u ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
  AdmissionBrightnessLeave(context);
  return status;
}

/* No backlight optimization exists: only "disabled" is truthful. */
static NTSTATUS AdmissionBrightnessSetOptimization(
    PVOID Context, DXGK_BACKLIGHT_OPTIMIZATION_LEVEL Level) {
  ADMISSION_CONTEXT *context = AdmissionBrightnessEnter(Context);
  NTSTATUS status;

  if (context == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  status = Level == DxgkBacklightOptimizationDisable ? STATUS_SUCCESS
                                                     : STATUS_NOT_SUPPORTED;
  AdmissionBrightnessLeave(context);
  return status;
}

static NTSTATUS AdmissionBrightnessGetReduction(PVOID Context,
                                                DXGK_BACKLIGHT_INFO *Info) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Info);
  return STATUS_NOT_SUPPORTED;
}

/* ---- binding ---- */

/* Reads the broker once per exposure: range, and the target as the
 * level and as the value the broker already holds.  Not APPLIED: RELEASE and
 * the fail-safe show at least 99 nits whatever the user's level is. */
static NTSTATUS AdmissionBrightnessBind(ADMISSION_CONTEXT *Context) {
  ADMISSION_BRIGHTNESS *brightness = &Context->Brightness;
  APPLE_AGX_SCANOUT_BRIGHTNESS info;
  APPLE_AGX_BRIGHTNESS_RANGE range;
  NTSTATUS status;
  KIRQL irql;

  if (!Context->Started)
    return STATUS_DEVICE_NOT_READY;
  if (InterlockedCompareExchange(&brightness->Enabled, 0, 0) == 0)
    return STATUS_NOT_SUPPORTED;
  if (InterlockedCompareExchange(&brightness->Exposed, 0, 0) != 0)
    return STATUS_SUCCESS;
  status = AdmissionScanoutBrightnessInfo(Context, &info);
  if (!NT_SUCCESS(status))
    return status;
  range.MinMnits = info.MinMnits;
  range.MaxMnits = info.MaxMnits;
  if (!AppleAgxBrightnessRangeValid(&range))
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  AppleAgxBrightnessRangeVisible(&range);
  if (brightness->RundownWaited) {
    ExReInitializeRundownProtection(&brightness->Rundown);
    brightness->RundownWaited = FALSE;
  }
  KeAcquireSpinLock(&brightness->Lock, &irql);
  brightness->Range = range;
  brightness->Level = AppleAgxBrightnessMillinitsToPercent(
      &range, AppleAgxBrightnessClamp(&range, info.TargetMnits));
  AppleAgxBrightnessCoalescerInit(&brightness->State, info.TargetMnits);
  KeReleaseSpinLock(&brightness->Lock, irql);
  InterlockedExchange(&brightness->Receipt.MinMnits, (LONG)info.MinMnits);
  InterlockedExchange(&brightness->Receipt.MaxMnits, (LONG)info.MaxMnits);
  InterlockedExchange(&brightness->Receipt.TargetMnits, (LONG)info.TargetMnits);
  InterlockedExchange(&brightness->Receipt.AppliedMnits,
                      (LONG)info.AppliedMnits);
  InterlockedExchange(&brightness->Receipt.BootMnits, (LONG)info.BootMnits);
  InterlockedExchange(&brightness->Receipt.Level, (LONG)brightness->Level);
  InterlockedExchange(&brightness->Exposed, 1);
  InterlockedExchange(&brightness->Receipt.Exposed, 1);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionBrightnessQueryInterface(
    ADMISSION_CONTEXT *Context, PQUERY_INTERFACE Query) {
  ADMISSION_BRIGHTNESS *brightness;
  USHORT size;
  USHORT version;
  NTSTATUS status;

  if (Context == NULL || Query == NULL || Query->InterfaceType == NULL)
    return STATUS_NOT_SUPPORTED;
  brightness = &Context->Brightness;
  if (AdmissionBrightnessGuidEqual(Query->InterfaceType,
                                   &AdmissionGuidBrightness)) {
    size = (USHORT)sizeof(DXGK_BRIGHTNESS_INTERFACE);
    version = (USHORT)DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
  } else if (AdmissionBrightnessGuidEqual(Query->InterfaceType,
                                          &AdmissionGuidBrightness2)) {
    size = (USHORT)sizeof(DXGK_BRIGHTNESS_INTERFACE_2);
    version = (USHORT)DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
  } else {
    /* GUID_DEVINTERFACE_BRIGHTNESS_3 (millinits, per child) is a later
     * step; every other interface is not provided by this driver. */
    if (AdmissionBrightnessGuidEqual(Query->InterfaceType,
                                     &AdmissionGuidBrightness3))
      InterlockedIncrement(&brightness->Receipt.BindRefusals);
    return STATUS_NOT_SUPPORTED;
  }
  if (Query->Interface == NULL || Query->Size != size ||
      Query->Version != version) {
    InterlockedIncrement(&brightness->Receipt.BindRefusals);
    InterlockedExchange(&brightness->Receipt.LastBindStatus,
                        (LONG)STATUS_NOT_SUPPORTED);
    return STATUS_NOT_SUPPORTED;
  }
  status = AdmissionBrightnessBind(Context);
  InterlockedExchange(&brightness->Receipt.LastBindStatus, (LONG)status);
  if (!NT_SUCCESS(status)) {
    InterlockedIncrement(&brightness->Receipt.BindRefusals);
    AdmissionRecordBrightness(Context);
    return STATUS_NOT_SUPPORTED;
  }
  if (version == DXGK_BRIGHTNESS_INTERFACE_VERSION_1) {
    DXGK_BRIGHTNESS_INTERFACE *v1 =
        (DXGK_BRIGHTNESS_INTERFACE *)Query->Interface;
    v1->Context = Context;
    v1->InterfaceReference = AdmissionBrightnessReference;
    v1->InterfaceDereference = AdmissionBrightnessDereference;
    v1->GetPossibleBrightness = AdmissionBrightnessGetPossible;
    v1->SetBrightness = AdmissionBrightnessSet;
    v1->GetBrightness = AdmissionBrightnessGet;
    InterlockedIncrement(&brightness->Receipt.BindsV1);
  } else {
    DXGK_BRIGHTNESS_INTERFACE_2 *v2 =
        (DXGK_BRIGHTNESS_INTERFACE_2 *)Query->Interface;
    v2->Context = Context;
    v2->InterfaceReference = AdmissionBrightnessReference;
    v2->InterfaceDereference = AdmissionBrightnessDereference;
    v2->GetPossibleBrightness = AdmissionBrightnessGetPossible;
    v2->SetBrightness = AdmissionBrightnessSet;
    v2->GetBrightness = AdmissionBrightnessGet;
    v2->GetBrightnessCaps = AdmissionBrightnessGetCaps;
    v2->SetBrightnessState = AdmissionBrightnessSetState;
    v2->SetBacklightOptimization = AdmissionBrightnessSetOptimization;
    v2->GetBacklightReduction = AdmissionBrightnessGetReduction;
    InterlockedIncrement(&brightness->Receipt.BindsV2);
  }
  /* The provider references the interface it hands out; the caller
   * dereferences it when done (wdm.h INTERFACE convention). */
  AdmissionBrightnessReference(Context);
  AdmissionRecordBrightness(Context);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID AdmissionBrightnessStop(ADMISSION_CONTEXT *Context) {
  ADMISSION_BRIGHTNESS *brightness;

  if (Context == NULL)
    return;
  brightness = &Context->Brightness;
  if (InterlockedExchange(&brightness->Exposed, 0) == 0)
    return;
  InterlockedExchange(&brightness->Receipt.Exposed, 0);
  InterlockedExchange(&brightness->Owed, 0);
  ExWaitForRundownProtectionRelease(&brightness->Rundown);
  brightness->RundownWaited = TRUE;
  AdmissionRecordBrightness(Context);
}

_Use_decl_annotations_ VOID AdmissionBrightnessDpc(ADMISSION_CONTEXT *Context) {
  ADMISSION_CONTEXT *context = AdmissionBrightnessEnter(Context);
  ULONG outcome;
  KIRQL irql;

  if (context == NULL)
    return;
  outcome = AdmissionScanoutBrightnessTakeOutcome(context);
  if (outcome != ADMISSION_BRIGHTNESS_SWAP_NONE) {
    KeAcquireSpinLock(&context->Brightness.Lock, &irql);
    if (outcome == ADMISSION_BRIGHTNESS_SWAP_LATCHED)
      AppleAgxBrightnessComplete(&context->Brightness.State);
    else
      /* The broker keeps the target: the next picture carries it. */
      AppleAgxBrightnessFail(&context->Brightness.State);
    KeReleaseSpinLock(&context->Brightness.Lock, irql);
    InterlockedIncrement(outcome == ADMISSION_BRIGHTNESS_SWAP_LATCHED
                             ? &context->Brightness.Receipt.Latches
                             : &context->Brightness.Receipt.SwapFailures);
  }
  InterlockedExchange(&context->Brightness.Owed, 0);
  /* The gate may be free now (this latch or a flip's): resend the newest
   * owed value, if any. */
  AdmissionBrightnessKick(context);
  AdmissionBrightnessLeave(context);
}
