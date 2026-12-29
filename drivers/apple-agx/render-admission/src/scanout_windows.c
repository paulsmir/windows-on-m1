#include "render_admission.h"
#include "apple_agx_fixed_panel_modes.h"
#include "apple_agx_vsync.h"

#define ADMISSION_SCANOUT_TAG 'sRGA'
#define ADMISSION_SCANOUT_TIMEOUT_MS 2000ULL
#define ADMISSION_SCANOUT_MAX_POLLS 40000u
/* A flip in flight, three refused black swaps and slot 1's removal are five
 * refreshes; the usual hide ends after one. */
#define ADMISSION_SCANOUT_BLACK_WAIT_MS 100u

static KDEFERRED_ROUTINE AdmissionScanoutTimerDpc;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutVsyncControl;
static KDEFERRED_ROUTINE AdmissionScanoutDisplayLeaseDpc;
static IO_WORKITEM_ROUTINE AdmissionScanoutDisplayWorker;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutDisplaySync;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutDisplayShowSync;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutSettleSync;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutHideSync;
static ULONGLONG AdmissionScanoutTime100ns(void);
static KSYNCHRONIZE_ROUTINE AdmissionScanoutBrightnessSync;
static VOID AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *Context,
                                           ULONG Stage);

typedef struct _ADMISSION_SCANOUT_RUNTIME {
  ADMISSION_CONTEXT *Adapter;
  APPLE_AGX_FIXED_PANEL Panel;
  BOOLEAN GameModes; /* REG_DWORD Wom1GameModes, absent = on */
  volatile LONG PresentGate;
  volatile LONG PendingValid;
  volatile LONG IrqEnabled;
  volatile LONG VsyncNotifyEnabled;
  volatile LONG Faulted;
  volatile LONG64 PendingPhysicalAddress;
  volatile LONG64 PendingSequence;
  volatile LONG64 PendingQueuedTime100ns;
  volatile LONG64 DeferredPrimaryAddress;
  /* MPO3 flip identity: tagged before the queue, carried with the pending
   * flip, and reported as CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 on latch.
   * S2: up to two (LayerIndex, PresentId) entries; Count 0 = not an MPO3
   * flip.  One plane (today) is Count 1, LayerIndex 0. */
  volatile LONG NextMpoCount;
  volatile LONG NextMpoLayer[2];
  volatile LONG64 NextMpoPresentId[2];
  volatile LONG PendingMpoCount;
  volatile LONG PendingMpoLayer[2];
  volatile LONG64 PendingMpoPresentId[2];
  /* S2: what the pending flip is.  (Defined beside the field so the host
   * replay harness, which extracts this struct, sees the same values.) */
#define ADMISSION_SCANOUT_MPO_KIND_V2 0
#define ADMISSION_SCANOUT_MPO_KIND_TWO_LAYERS 1
#define ADMISSION_SCANOUT_MPO_KIND_REMOVAL 2
  volatile LONG PendingMpoKind;
  /* S2: a two-layer commit was queued and its removal has not latched. */
  volatile LONG Slot1Shown;
  /* rc110: broker format of the primary deferred while the source is hidden. */
  volatile LONG DeferredFormat;
  volatile LONG PlaneOffPending;
  volatile LONG PlaneOffCount;
  volatile LONG PlaneOffLayer[2];
  volatile LONG64 PlaneOffPresentId[2];
  volatile LONG64 LastNotifiedSequence;
  /* RQ-1: the last asynchronous submission (V3 records, or the V2 surface),
   * re-submitted after the broker failed it (IRQ_ERROR, RESULT != OK,
   * RECEIPT == its sequence) from the vertical tick, one try per vsync. */
#define ADMISSION_SCANOUT_RETRY_NONE 0
#define ADMISSION_SCANOUT_RETRY_V3 1
#define ADMISSION_SCANOUT_RETRY_V2 2
#define ADMISSION_SCANOUT_RETRY_TRIES 3
  volatile LONG RetryKind;
  volatile LONG RetryArmed;
  volatile LONG RetryTries;
  volatile LONG64 RetrySequence;
  ULONG RetryCount;
  APPLE_AGX_SCANOUT_LAYER RetryRecords[2];
  ULONG RetrySegment;
  ULONGLONG RetryOffset;
  LONG RetryFormat;
  /* A hidden source (REG_DWORD Wom1BlackOnHide, absent = on).  dxgkrnl may
   * move or free the surfaces of a hidden source, so DCP scans the driver's
   * own black surface then.  BlackSwap 1: that swap holds PresentGate until
   * its latch or failure.  BlackShown: it is the last accepted swap. */
#define ADMISSION_SCANOUT_BLACK_TRIES 3
  BOOLEAN BlackReady;
  ULONGLONG BlackOffset;
  volatile LONG BlackSwap;
  volatile LONG64 BlackSequence;
  volatile LONG BlackShown;
  volatile LONG BlackTries;
  /* The picture to show with the source: HeldCount V3 records, or with 0 the
   * V2 primary in Panel.Deferred*.  HeldRestored: it was on the panel before
   * the hide and dxgkrnl has not programmed it again. */
  volatile LONG HeldCount;
  APPLE_AGX_SCANOUT_LAYER HeldRecords[2];
  LONG64 HeldPrimaryAddress;
  volatile LONG HeldRestored;
  HANDLE HeldAllocation[2];
  /* Of the last accepted V2 flip or restored V3 picture; NULL after a V3
   * flip, whose planes are in MpoPlanes. */
  HANDLE LastAllocation;
  volatile LONG64 LastPrimaryAddress;
  /* A flip without PresentId to a hidden source: its address, reported by
   * the next vsync. */
  volatile LONG64 HiddenPrimaryAddress;
  /* Display power (REG_DWORD Wom1DisplayPower, read at start).  The blank
   * swap holds PresentGate until its latch or failure (DisplaySwap =
   * ADMISSION_DISPLAY_POWER_SWAP_*).  DisplayDark 1: flips are deferred like
   * flips to a hidden source.  DisplayLeaseTimer renews the broker's blank
   * lease while dark; nothing else keeps the panel dark. */
  BOOLEAN DisplayPowerEnabled;
  BOOLEAN DisplayLeaseRenew; /* FALSE (value 2): a test of the lease itself */
  volatile LONG DisplaySwap;
  volatile LONG64 DisplaySwapSequence;
  volatile LONG DisplayDark;
  /* While dark: what Panel.Visible becomes with the light (device IRQL). */
  BOOLEAN DisplayShown;
  /* The panel was lit with no picture held: black is owed, or the broker
   * would show its last picture, whose memory may be another's by now.  Any
   * picture that goes out settles it. */
  volatile LONG DisplayOwesBlack;
  /* While dark, after HiddenCommit: the mode set's primary was programmed.  It
   * lights the panel as a flip does (EXP3273: 0.2 ms after the commit at the
   * wake, never at the off), but starts no wait for the visibility call. */
  volatile LONG DisplayPrimary;
  BOOLEAN DisplayBlankAsked; /* this dark time got as far as the broker */
  KTIMER DisplayLeaseTimer;
  KDPC DisplayLeaseDpc;
  /* Renewals and a wake asked for by a flip run here.  DisplayWorkQueued and
   * the event change under TimerLock.  NULL while the value is off. */
  PIO_WORKITEM DisplayWork;
  BOOLEAN DisplayWorkQueued;
  KEVENT DisplayWorkIdle;
  volatile LONG DisplayRenewDue;
  /* Show without a visibility call (REG_DWORD Wom1ShowAfterFlipMs, 0 = off).
   * EXP3273: at a wake dxgkrnl commits, programs and flips a hidden source
   * and sent no SetVidPnSourceVisibility(TRUE) for 2.1 s.  HiddenCommit: a
   * source mode was committed since the last visibility call; HiddenFlipTime:
   * the first flip after it.  ForcedShow: shown that way, until the next
   * visibility call. */
  ULONGLONG ShowDelay100ns;
  volatile LONG HiddenCommit;
  volatile LONG64 HiddenFlipTime;
  volatile LONG ForcedShow;
  BOOLEAN TimerForShow;
  /* C1: a brightness-only swap holds PresentGate from its SET_BRIGHTNESS
   * until its latch or failure (BrightnessSequence); the ISR frees the gate,
   * reports no flip and leaves BrightnessOutcome for the brightness DPC. */
#define ADMISSION_SCANOUT_BRIGHTNESS_WAIT_MS 100ULL
  volatile LONG BrightnessPending;
  volatile LONG BrightnessOutcome;
  volatile LONG64 BrightnessSequence;
  APPLE_AGX_VSYNC_TIMELINE Timeline;
  KTIMER VsyncTimer;
  KDPC VsyncDpc;
  KSPIN_LOCK TimerLock;
  volatile LONG Stopping, TimelinePaused;
  ULONGLONG TimerDeadline;
  ULONGLONG TimerDue;
  BOOLEAN TimerDeadlineValid;
  BOOLEAN TimerArmed;
  APPLE_AGX_VSYNC_QUERY VsyncReceipt;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  KSPIN_LOCK LeaseLock;
  ADMISSION_DISPLAY_OUTPUT_LEASE ActiveLease;
  ADMISSION_DISPLAY_OUTPUT_LEASE FallbackLease;
  volatile LONG FallbackGeneration;
  ULONGLONG FallbackAllocationToken;
  ULONG PresentCount;
  ADMISSION_PRESENT_QUERY PresentHistory[ADMISSION_PRESENT_QUERY_CAPACITY];
#endif
} ADMISSION_SCANOUT_RUNTIME;

static VOID AdmissionScanoutColorTestStart(ADMISSION_CONTEXT *Context,
                                           ADMISSION_SCANOUT_RUNTIME *Runtime);
static VOID AdmissionScanoutColorTestRecord(ADMISSION_CONTEXT *Context,
                                            ADMISSION_SCANOUT_RUNTIME *Runtime);
static VOID AdmissionScanoutBrightnessRestore(ADMISSION_CONTEXT *Context,
                                              ADMISSION_SCANOUT_RUNTIME *Runtime);

static VOID AdmissionScanoutRetryRecordV3(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                          const APPLE_AGX_SCANOUT_LAYER *Records,
                                          ULONG Count, APPLE_AGX_SCANOUT_U64 Sequence);
static VOID AdmissionScanoutRetryRecordV2(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                          ULONG Segment, ULONGLONG Offset,
                                          LONG Format,
                                          APPLE_AGX_SCANOUT_U64 Sequence);
static VOID AdmissionScanoutHide(ADMISSION_CONTEXT *Context,
                                 ADMISSION_SCANOUT_RUNTIME *Runtime);
static BOOLEAN AdmissionScanoutCompleteHidden(ADMISSION_CONTEXT *Context,
                                              ADMISSION_SCANOUT_RUNTIME *Runtime,
                                              const ADMISSION_MPO_COMPLETION *Completion,
                                              LONG64 Address);
static VOID AdmissionScanoutDropHeld(ADMISSION_SCANOUT_RUNTIME *Runtime);
static VOID AdmissionScanoutNoteHiddenFlip(ADMISSION_CONTEXT *Context,
                                           ADMISSION_SCANOUT_RUNTIME *Runtime);
static KSYNCHRONIZE_ROUTINE AdmissionScanoutVisibleSync;
static KSYNCHRONIZE_ROUTINE AdmissionScanoutForgetSync;
static BOOLEAN AdmissionScanoutPrimaryRecord(ADMISSION_CONTEXT *Context,
                                             APPLE_AGX_SCANOUT_LAYER *Record);

_Use_decl_annotations_ ULONG AdmissionScanoutReceiptState(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Context->ScanoutRuntime;
  return runtime == NULL ? 0u :
      1u | (InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) != 0 ? 2u : 0u);
}

static APPLE_AGX_SCANOUT_U64 AdmissionScanoutNow(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  return (APPLE_AGX_SCANOUT_U64)(KeQueryInterruptTime() / 10000ULL);
}

static BOOLEAN AdmissionScanoutOffsetValid(
    APPLE_AGX_SCANOUT_U32 Offset, APPLE_AGX_SCANOUT_U32 Width) {
  return Width != 0u && Offset <= J313_AGX_G2_POWER_BROKER_SIZE &&
                 Width <= J313_AGX_G2_POWER_BROKER_SIZE - Offset
             ? TRUE
             : FALSE;
}

static APPLE_AGX_SCANOUT_BOOL AdmissionScanoutRead32(
    void *Context, APPLE_AGX_SCANOUT_U32 Offset,
    APPLE_AGX_SCANOUT_U32 *Value) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Context;
  if (runtime == NULL || runtime->Adapter == NULL || Value == NULL ||
      runtime->Adapter->BrokerBase == NULL ||
      !AdmissionScanoutOffsetValid(Offset, sizeof(*Value)))
    return APPLE_AGX_SCANOUT_FALSE;
  *Value = READ_REGISTER_ULONG(
      (volatile ULONG *)(runtime->Adapter->BrokerBase + Offset));
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL AdmissionScanoutRead64(
    void *Context, APPLE_AGX_SCANOUT_U32 Offset,
    APPLE_AGX_SCANOUT_U64 *Value) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Context;
  if (runtime == NULL || runtime->Adapter == NULL || Value == NULL ||
      runtime->Adapter->BrokerBase == NULL ||
      !AdmissionScanoutOffsetValid(Offset, sizeof(*Value)))
    return APPLE_AGX_SCANOUT_FALSE;
  *Value = READ_REGISTER_ULONG64(
      (volatile ULONG64 *)(runtime->Adapter->BrokerBase + Offset));
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL AdmissionScanoutWrite32(
    void *Context, APPLE_AGX_SCANOUT_U32 Offset,
    APPLE_AGX_SCANOUT_U32 Value) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Context;
  if (runtime == NULL || runtime->Adapter == NULL ||
      runtime->Adapter->BrokerBase == NULL ||
      !AdmissionScanoutOffsetValid(Offset, sizeof(Value)))
    return APPLE_AGX_SCANOUT_FALSE;
  WRITE_REGISTER_ULONG(
      (volatile ULONG *)(runtime->Adapter->BrokerBase + Offset), Value);
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL AdmissionScanoutWrite64(
    void *Context, APPLE_AGX_SCANOUT_U32 Offset,
    APPLE_AGX_SCANOUT_U64 Value) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Context;
  if (runtime == NULL || runtime->Adapter == NULL ||
      runtime->Adapter->BrokerBase == NULL ||
      !AdmissionScanoutOffsetValid(Offset, sizeof(Value)))
    return APPLE_AGX_SCANOUT_FALSE;
  WRITE_REGISTER_ULONG64(
      (volatile ULONG64 *)(runtime->Adapter->BrokerBase + Offset), Value);
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL AdmissionScanoutPause(void *Context) {
  LARGE_INTEGER interval;
  UNREFERENCED_PARAMETER(Context);
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return APPLE_AGX_SCANOUT_FALSE;
  interval.QuadPart = -10000LL;
  return NT_SUCCESS(
             KeDelayExecutionThread(KernelMode, FALSE, &interval))
             ? APPLE_AGX_SCANOUT_TRUE
             : APPLE_AGX_SCANOUT_FALSE;
}

static ADMISSION_SCANOUT_RUNTIME *AdmissionScanoutGet(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime;
  if (Context == NULL || Context->ScanoutRuntime == NULL)
    return NULL;
  runtime = (ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime;
  return runtime->Adapter == Context && runtime->Panel.Started
             ? runtime
             : NULL;
}

#if defined(APPLE_AGX_VISIBLE_SCANOUT_QUALIFICATION)
static NTSTATUS AdmissionScanoutQualifyVisible(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime,
    const ADMISSION_SCANOUT_MEMORY_VIEW *Memory) {
  ADMISSION_VISIBLE_SCANOUT_RECEIPT receipt;
  APPLE_AGX_FIXED_PANEL_RESULT panel_result;
  BOOLEAN (*consume_interrupt)(ADMISSION_CONTEXT *) =
      AdmissionScanoutInterrupt;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 started;
  APPLE_AGX_SCANOUT_U64 deadline;
  NTSTATUS status = STATUS_DEVICE_HARDWARE_ERROR;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = ADMISSION_VISIBLE_SCANOUT_RECEIPT_VERSION;
  receipt.Bytes = sizeof(receipt);
  receipt.Status = STATUS_PENDING;
  receipt.CpuAddress = (ULONGLONG)(ULONG_PTR)Memory->CpuAddress;
  receipt.GuestIpaAddress = Memory->GuestIpaAddress;
  receipt.HostPhysicalAddress = Memory->HostPhysicalAddress;
  receipt.SurfaceOffset = 0ULL;
  receipt.SourceVisible = 1u;
  started = AdmissionScanoutNow(Runtime);
  if (!AdmissionVisiblePatternFill(
          Memory->CpuAddress, APPLE_AGX_SCANOUT_J313_SURFACE_SIZE, 590u,
          &receipt.Pattern)) {
    status = STATUS_INVALID_BUFFER_SIZE;
    goto Exit;
  }
  KeMemoryBarrier();
  receipt.Stage = 1u;
  panel_result = AppleAgxFixedPanelCommit(
      &Runtime->Panel, 0u, 0u, APPLE_AGX_SCANOUT_J313_WIDTH,
      APPLE_AGX_SCANOUT_J313_HEIGHT, APPLE_AGX_SCANOUT_J313_STRIDE,
      APPLE_AGX_SCANOUT_FORMAT_BGRA8888);
  if (panel_result != AppleAgxFixedPanelOk) {
    status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    goto Exit;
  }
  receipt.Stage = 2u;
  deadline = AdmissionScanoutNow(Runtime) + ADMISSION_SCANOUT_TIMEOUT_MS;
  if (InterlockedCompareExchange(&Runtime->PresentGate, 1, 0) != 0) {
    status = STATUS_DEVICE_BUSY;
    goto Exit;
  }
  InterlockedExchange64(&Runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  panel_result = AppleAgxFixedPanelQueuePresent(
      &Runtime->Panel, ADMISSION_MEMORY_LOCAL_SEGMENT, 0ULL, &sequence);
  if (panel_result != AppleAgxFixedPanelOk) {
    InterlockedExchange(&Runtime->PresentGate, 0);
    status = STATUS_DEVICE_HARDWARE_ERROR;
    goto Exit;
  }
  receipt.RequestedSequence = sequence;
  InterlockedExchange64(&Runtime->PendingPhysicalAddress,
                        (LONG64)Memory->GuestIpaAddress);
  InterlockedExchange64(&Runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&Runtime->PendingValid, 1);
  receipt.Stage = 3u;
  while ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
             &Runtime->LastNotifiedSequence, 0, 0) != sequence &&
         AdmissionScanoutNow(Runtime) < deadline) {
    (void)consume_interrupt(Context);
    if ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
            &Runtime->LastNotifiedSequence, 0, 0) == sequence)
      break;
    if (!AdmissionScanoutPause(Runtime))
      break;
  }
  if ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
          &Runtime->LastNotifiedSequence, 0, 0) != sequence) {
    status = STATUS_IO_TIMEOUT;
    goto Exit;
  }
  receipt.Stage = 4u;
  receipt.LatchedSequence = sequence;
  Runtime->Panel.ActiveOffset = 0ULL;
  if (!AdmissionScanoutRead64(Runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_APPLIED_SEQUENCE,
          &receipt.AppliedSequence) ||
      !AdmissionScanoutRead64(Runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE,
          &receipt.LatchedSequence) ||
      !AdmissionScanoutRead64(Runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_ACTIVE_OFFSET,
          &receipt.ActiveOffset) ||
      !AdmissionScanoutRead64(Runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_POOL_PA,
          &receipt.PoolPhysicalAddress) ||
      !AdmissionScanoutRead32(Runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_SWAP_ID,
          &receipt.SwapId) ||
      receipt.AppliedSequence != sequence ||
      receipt.LatchedSequence != sequence || receipt.ActiveOffset != 0ULL) {
    status = STATUS_DATA_ERROR;
    goto Exit;
  }
  Runtime->Panel.LastSwapId = receipt.SwapId;
  status = STATUS_SUCCESS;
  receipt.Status = STATUS_SUCCESS;
  if (!AdmissionVisibleScanoutReceiptValid(&receipt))
    status = STATUS_DATA_ERROR;
Exit:
  receipt.Status = (ULONG)status;
  receipt.ElapsedMs = (ULONG)(AdmissionScanoutNow(Runtime) - started);
  AdmissionRecordVisibleScanout(Context, &receipt);
  return status;
}
#endif

#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
_Use_decl_annotations_ NTSTATUS AdmissionScanoutPresentAgxResult(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_RENDER_PACKET_DESCRIPTION *Packet,
    ADMISSION_COMPLETED_OUTPUT *Completed,
    const ADMISSION_TERMINAL_RECEIPT *OutputReceipt,
    const VOID *Source, ULONG SourceBytes,
    ULONGLONG SourceGpuAddress, ULONGLONG SourcePhysicalAddress, ULONG Fence) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_SCANOUT_MEMORY_VIEW memory;
  ADMISSION_LOCAL_MEMORY_VIEW destination;
  ADMISSION_VISIBLE_AGX_RECEIPT receipt;
  ULONGLONG destinationOffset = 0ULL;
  APPLE_AGX_SCANOUT_U64 deadline;
  APPLE_AGX_SCANOUT_U64 started;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_FIXED_PANEL_RESULT panel_result;
  ADMISSION_PRESENT_QUERY historyRecord;
  ADMISSION_PRESENT_VERIFICATION verified;
  ULONG historyIndex = 0u;
  BOOLEAN (*consume_interrupt)(ADMISSION_CONTEXT *) =
      AdmissionScanoutInterrupt;
  BOOLEAN directFramebuffer = FALSE;
  NTSTATUS status = STATUS_DEVICE_HARDWARE_ERROR;
  RtlZeroMemory(&receipt, sizeof(receipt));
  RtlZeroMemory(&historyRecord, sizeof(historyRecord));
  RtlZeroMemory(&verified, sizeof(verified));
  receipt.Version = ADMISSION_VISIBLE_AGX_RECEIPT_VERSION;
  receipt.Bytes = sizeof(receipt);
  receipt.Status = STATUS_PENDING;
  receipt.Fence = Fence;
  receipt.SourceGpuAddress = SourceGpuAddress;
  receipt.SourcePhysicalAddress = SourcePhysicalAddress;
  receipt.Guard = AdmissionVisibleAgxGuardEntry;
  started = AdmissionScanoutNow(runtime);
  if (Context == NULL || Packet == NULL || Completed == NULL ||
      OutputReceipt == NULL ||
      runtime == NULL || Source == NULL ||
      SourceBytes < 1024u || Fence == 0u ||
      Packet->Fence != Fence ||
      SourcePhysicalAddress > MAXULONGLONG - SourceBytes)
    goto Exit;
  receipt.Guard = AdmissionVisibleAgxGuardArguments;
  {
    KIRQL oldIrql;
    KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
    historyIndex = runtime->PresentCount;
    KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  }
  if (historyIndex >= ADMISSION_PRESENT_QUERY_CAPACITY) {
    status = STATUS_BUFFER_OVERFLOW;
    goto Exit;
  }
  if (!runtime->Panel.Committed || !runtime->Panel.Visible)
    goto Exit;
  receipt.Guard = AdmissionVisibleAgxGuardPanel;
  directFramebuffer =
      SourceBytes == APPLE_AGX_SCANOUT_J313_SURFACE_SIZE &&
      Packet->DestinationCpuToken == (ULONGLONG)(ULONG_PTR)Source &&
      Packet->DestinationGpuVa == SourceGpuAddress &&
      Packet->DestinationPhysical == SourcePhysicalAddress &&
      Packet->DestinationBytes == APPLE_AGX_SCANOUT_J313_SURFACE_SIZE;
  receipt.CapturedValid = directFramebuffer
      ? (Packet->AllocationToken != 0ULL ? 1u : 0u)
      : (Packet->VisibleDestinationCpuToken != 0ULL &&
                 Packet->VisibleDestinationGpuVa != 0ULL &&
                 Packet->VisibleDestinationPhysical != 0ULL &&
                 Packet->VisibleDestinationAllocationToken != 0ULL &&
                 Packet->VisibleDestinationBytes != 0u
             ? 1u
             : 0u);
  receipt.CapturedFence = Packet->Fence;
  receipt.DestinationAllocationToken = directFramebuffer
      ? Packet->AllocationToken
      : Packet->VisibleDestinationAllocationToken;
  if (receipt.CapturedValid != 1u ||
      Packet->Fence != Fence ||
      receipt.DestinationAllocationToken == 0ULL)
    goto Exit;
  receipt.Guard = AdmissionVisibleAgxGuardCapturedDestination;
  if (!NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &memory)))
    goto Exit;
  receipt.Guard = AdmissionVisibleAgxGuardScanoutView;
  destination.CpuAddress = (PVOID)(ULONG_PTR)(directFramebuffer
      ? Packet->DestinationCpuToken
      : Packet->VisibleDestinationCpuToken);
  destination.GpuVirtualAddress = directFramebuffer
      ? Packet->DestinationGpuVa
      : Packet->VisibleDestinationGpuVa;
  destination.HostPhysicalAddress = directFramebuffer
      ? Packet->DestinationPhysical
      : Packet->VisibleDestinationPhysical;
  destination.Bytes = directFramebuffer
      ? Packet->DestinationBytes
      : Packet->VisibleDestinationBytes;
  receipt.DestinationCpuAddress =
      (ULONGLONG)(ULONG_PTR)destination.CpuAddress;
  receipt.DestinationPhysicalAddress = destination.HostPhysicalAddress;
  receipt.DestinationBytes = destination.Bytes;
  if (destination.CpuAddress == NULL ||
      memory.Bytes < APPLE_AGX_SCANOUT_J313_SURFACE_SIZE ||
      destination.GpuVirtualAddress < memory.GpuVirtualAddress ||
      destination.GpuVirtualAddress - memory.GpuVirtualAddress >
          memory.Bytes - APPLE_AGX_SCANOUT_J313_SURFACE_SIZE ||
      destination.Bytes < APPLE_AGX_SCANOUT_J313_SURFACE_SIZE)
    goto Exit;
  receipt.Guard = AdmissionVisibleAgxGuardDestinationRange;
  destinationOffset =
      destination.GpuVirtualAddress - memory.GpuVirtualAddress;
  receipt.DestinationOffset = destinationOffset;
  if ((destinationOffset & (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) != 0ULL ||
      memory.HostPhysicalAddress > MAXULONGLONG - destinationOffset ||
      memory.GuestIpaAddress > MAXULONGLONG - destinationOffset ||
      destination.HostPhysicalAddress !=
          memory.HostPhysicalAddress + destinationOffset)
    goto Exit;
  receipt.DestinationGuestIpa = memory.GuestIpaAddress + destinationOffset;
  receipt.Guard = AdmissionVisibleAgxGuardDestinationIdentity;
  if (!AdmissionScanoutRead64(runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_ACTIVE_OFFSET,
          &receipt.ActiveOffsetBefore) ||
      receipt.ActiveOffsetBefore == destinationOffset ||
      (!directFramebuffer &&
       SourcePhysicalAddress < receipt.DestinationPhysicalAddress +
                                   APPLE_AGX_SCANOUT_J313_SURFACE_SIZE &&
       receipt.DestinationPhysicalAddress <
           SourcePhysicalAddress + SourceBytes)) {
    status = STATUS_CONFLICTING_ADDRESSES;
    goto Exit;
  }
  receipt.Guard = AdmissionVisibleAgxGuardActiveSurface;
  if ((directFramebuffer &&
       !AdmissionVisibleAgxUseFramebuffer(Source, SourceBytes, &receipt)) ||
      (!directFramebuffer &&
       !AdmissionVisibleAgxScale16x16(
           Source, SourceBytes, destination.CpuAddress,
           APPLE_AGX_SCANOUT_J313_SURFACE_SIZE, &receipt))) {
    status = STATUS_INVALID_BUFFER_SIZE;
    goto Exit;
  }
  receipt.Guard = AdmissionVisibleAgxGuardScaled;
  KeMemoryBarrier();
  receipt.Stage = 1u;
  if (InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0) {
    status = STATUS_DEVICE_BUSY;
    goto Exit;
  }
  InterlockedExchange64(&runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  panel_result = AppleAgxFixedPanelQueuePresent(
      &runtime->Panel, ADMISSION_MEMORY_LOCAL_SEGMENT, destinationOffset,
      &sequence);
  if (panel_result != AppleAgxFixedPanelOk) {
    InterlockedExchange(&runtime->PresentGate, 0);
    goto Exit;
  }
  if (!AdmissionCompletedOutputMarkPublished(Completed, Fence, sequence)) {
    (void)AdmissionCompletedOutputMarkOwnershipUnknown(
        Completed, Fence, sequence, (ULONG)STATUS_INVALID_DEVICE_STATE);
    status = STATUS_INVALID_DEVICE_STATE;
    goto Exit;
  }
  receipt.RequestedSequence = sequence;
  InterlockedExchange64(&runtime->PendingPhysicalAddress,
                        (LONG64)(Context->Memory.Topology.Local.Base +
                                 destinationOffset));
  InterlockedExchange64(&runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&runtime->PendingValid, 1);
  receipt.Stage = 2u;
  receipt.Guard = AdmissionVisibleAgxGuardQueued;
  deadline = AdmissionScanoutNow(runtime) + ADMISSION_SCANOUT_TIMEOUT_MS;
  while ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
             &runtime->LastNotifiedSequence, 0, 0) != sequence &&
         AdmissionScanoutNow(runtime) < deadline) {
    (void)consume_interrupt(Context);
    if ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
            &runtime->LastNotifiedSequence, 0, 0) == sequence)
      break;
    if (!AdmissionScanoutPause(runtime))
      break;
  }
  if (!AdmissionScanoutRead64(runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_APPLIED_SEQUENCE,
          &receipt.AppliedSequence) ||
      !AdmissionScanoutRead64(runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE,
          &receipt.LatchedSequence) ||
      !AdmissionScanoutRead64(runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_ACTIVE_OFFSET,
          &receipt.ActiveOffsetAfter) ||
      !AdmissionScanoutRead32(runtime,
          APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_REG_SWAP_ID,
          &receipt.SwapId) ||
      receipt.AppliedSequence != sequence || receipt.LatchedSequence != sequence ||
      receipt.ActiveOffsetAfter != destinationOffset) {
    status = STATUS_DATA_ERROR;
    goto Exit;
  }
  if (!AdmissionCompletedOutputMarkLatched(Completed, Fence, sequence)) {
    status = STATUS_INVALID_DEVICE_STATE;
    goto Exit;
  }
  receipt.Stage = 3u;
  receipt.Guard = AdmissionVisibleAgxGuardComplete;
  status = STATUS_SUCCESS;
  receipt.Status = STATUS_SUCCESS;
  if (!AdmissionVisibleAgxReceiptValid(&receipt))
    status = STATUS_DATA_ERROR;
  if (NT_SUCCESS(status)) {
    verified.CandidateBuild = APPLE_AGX_VERSION_BUILD;
    verified.BootGeneration = Context->RenderCorrelation.BootGeneration;
    verified.Index = historyIndex;
    verified.Purpose = AdmissionPresentPurposeRenderFrame;
    verified.Fence = Fence;
    verified.DestinationIndex = Packet->DestinationIndex;
    verified.ExpectedColor = Completed->View.ExpectedColor;
    verified.PixelsExpected = Completed->View.RenderedBytes / 4u;
    verified.PixelsVerified = OutputReceipt->OutputPixelsExpected;
    verified.Format = Completed->View.AllocationFormat;
    verified.Width = Completed->View.AllocationWidth;
    verified.Height = Completed->View.AllocationHeight;
    verified.Pitch = Completed->View.AllocationPitch;
    verified.AllocationToken = receipt.DestinationAllocationToken;
    verified.Sequence = sequence;
    verified.ActiveOffset = receipt.ActiveOffsetAfter;
    verified.PhysicalAddress = receipt.DestinationPhysicalAddress;
    verified.ContentHash = OutputReceipt->OutputTargetFnv1a;
    if (!(OutputReceipt->ValidMask & ADMISSION_TERMINAL_VALID_OUTPUT) ||
        OutputReceipt->Fence != Fence ||
        !AdmissionCompletedOutputReceiptMatchesView(
            &Completed->View, OutputReceipt->DestinationGpuVa,
            OutputReceipt->DestinationPhysical,
            OutputReceipt->DestinationBytes,
            OutputReceipt->OutputBytesExamined) ||
        !AdmissionPresentQueryBuild(&historyRecord, &verified))
      status = STATUS_DATA_ERROR;
  }
  if (NT_SUCCESS(status) &&
      !AdmissionCompletedOutputRecordPresentation(
          Completed, Fence, STATUS_SUCCESS))
    status = STATUS_INVALID_DEVICE_STATE;
  if (NT_SUCCESS(status)) {
    KIRQL oldIrql;
    KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
    if (runtime->PresentCount != historyIndex ||
        !AdmissionCompletedOutputTransferToDisplay(
            Completed, &runtime->ActiveLease, Fence))
      status = STATUS_INVALID_DEVICE_STATE;
    else {
      historyRecord.PublishedToQuery = 1u;
      runtime->PresentHistory[historyIndex] = historyRecord;
      ++runtime->PresentCount;
    }
    KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  }
Exit:
  if (Completed != NULL && !NT_SUCCESS(status)) {
    if (Completed->Phase == AdmissionCompletedOutputPublishedPending ||
        Completed->Phase == AdmissionCompletedOutputLatched)
      (void)AdmissionCompletedOutputMarkOwnershipUnknown(
          Completed, Fence, sequence, (ULONG)status);
    else if (Completed->Phase == AdmissionCompletedOutputPresenting &&
             Completed->PresentationAttempted == 0u)
      (void)AdmissionCompletedOutputRecordPresentation(
          Completed, Fence, (ULONG)status);
  }
  receipt.Status = (ULONG)status;
  receipt.ElapsedMs = runtime == NULL ? 0u :
      (ULONG)(AdmissionScanoutNow(runtime) - started);
  return status;
}
#endif

/* S2: a device-key REG_DWORD switch; TRUE only for the value 1 (the
 * backend_platform_windows.c Wom1 switch pattern).  PASSIVE_LEVEL. */
/* HOLD-3: a DWORD device parameter, Default when absent. */
static ULONG AdmissionScanoutSwitchValue(ADMISSION_CONTEXT *Context,
                                         PCWSTR ValueName, ULONG Default) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u, result = Default;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  if (Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &key)))
    return Default;
  RtlInitUnicodeString(&name, ValueName);
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                 value, sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG))
    result = *(const ULONG *)value->Data;
  ZwClose(key);
  return result;
}

static BOOLEAN AdmissionScanoutSwitchEnabled(ADMISSION_CONTEXT *Context,
                                             PCWSTR ValueName) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u;
  BOOLEAN enabled = FALSE;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  if (Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &key)))
    return FALSE;
  RtlInitUnicodeString(&name, ValueName);
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                 value, sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG) &&
      *(const ULONG *)value->Data == 1u)
    enabled = TRUE;
  ZwClose(key);
  return enabled;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutStart(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime;
  ADMISSION_SCANOUT_MEMORY_VIEW memory;
  APPLE_AGX_SCANOUT_IO io;
  APPLE_AGX_SCANOUT_RESULT scanout_result;
  APPLE_AGX_FIXED_PANEL_RESULT result;
  BOOLEAN two_planes_requested;
  if (Context == NULL || !Context->InterfaceValid ||
      Context->Interface.DxgkCbSynchronizeExecution == NULL ||
      Context->ScanoutRuntime != NULL ||
      Context->BrokerBase == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  InterlockedIncrement(&Context->MpoGate.ScanoutStartCount);
  if (!NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &memory)) ||
      memory.PoolBytes != memory.Bytes ||
      (memory.GuestIpaAddress &
       (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) != 0ULL)
    return STATUS_INVALID_ADDRESS;
  runtime = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(*runtime), ADMISSION_SCANOUT_TAG);
  if (runtime == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(runtime, sizeof(*runtime));
  runtime->Adapter = Context;
  KeInitializeSpinLock(&runtime->TimerLock);
  KeInitializeTimer(&runtime->VsyncTimer);
  KeInitializeDpc(&runtime->VsyncDpc, AdmissionScanoutTimerDpc, runtime);
  /* Here, because Stop also ends a start that got no further than REGISTER. */
  KeInitializeTimer(&runtime->DisplayLeaseTimer);
  KeInitializeDpc(&runtime->DisplayLeaseDpc, AdmissionScanoutDisplayLeaseDpc,
                  runtime);
  runtime->Timeline.Running = APPLE_AGX_SCANOUT_TRUE;
  runtime->Timeline.Enabled = APPLE_AGX_SCANOUT_TRUE;
  runtime->VsyncNotifyEnabled = 1;
  runtime->VsyncReceipt.Magic = APPLE_AGX_VSYNC_QUERY_MAGIC;
  runtime->VsyncReceipt.Version = 1u;
  runtime->VsyncReceipt.Bytes = sizeof(runtime->VsyncReceipt);
  runtime->VsyncReceipt.Generation = Context->Win32BootGeneration;
  runtime->VsyncReceipt.RateNumerator = APPLE_AGX_VSYNC_RATE_NUMERATOR;
  runtime->VsyncReceipt.RateDenominator = APPLE_AGX_VSYNC_RATE_DENOMINATOR;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  KeInitializeSpinLock(&runtime->LeaseLock);
  AdmissionDisplayOutputLeaseInitialize(&runtime->ActiveLease);
  AdmissionDisplayOutputLeaseInitialize(&runtime->FallbackLease);
#endif
  RtlZeroMemory(&io, sizeof(io));
  io.Context = runtime;
  io.NowMs = AdmissionScanoutNow;
  io.Read32 = AdmissionScanoutRead32;
  io.Read64 = AdmissionScanoutRead64;
  io.Write32 = AdmissionScanoutWrite32;
  io.Write64 = AdmissionScanoutWrite64;
  io.Pause = AdmissionScanoutPause;
  result = AppleAgxFixedPanelInitialize(
      &runtime->Panel, &io, memory.GuestIpaAddress, memory.PoolBytes, 1ULL,
      ADMISSION_SCANOUT_MAX_POLLS);
  if (result != AppleAgxFixedPanelOk) {
    ExFreePoolWithTag(runtime, ADMISSION_SCANOUT_TAG);
    return STATUS_INVALID_PARAMETER;
  }
  /* Qualify before REGISTER so an ABI-v1 recovery broker remains untouched. */
  scanout_result = AppleAgxScanoutQualify(&runtime->Panel.Scanout);
  if (scanout_result != AppleAgxScanoutOk ||
      runtime->Panel.Scanout.AbiVersion != APPLE_AGX_SCANOUT_ABI_VERSION_V2 ||
      (runtime->Panel.Scanout.Capabilities &
       APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES) !=
          APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES) {
    ExFreePoolWithTag(runtime, ADMISSION_SCANOUT_TAG);
    return STATUS_NOT_SUPPORTED;
  }
  /* S2: ask the panel to negotiate ABI V3 between its Qualify and
   * REGISTER_POOL.  C2/C5: default on, an opt-out (absent or nonzero = on,
   * an explicit 0 = off: every access as before S2).  Two planes stay
   * effective only with broker CAPABILITIES bit 9 and the negotiation
   * read-back (AppleAgxFixedPanelStart), so a broker without the
   * capability behaves as with the switch off. */
  two_planes_requested =
      AdmissionScanoutSwitchValue(Context, L"Wom1MpoTwoPlanes", 1u) != 0u;
  /* The sizes older games ask for (absent or nonzero = offered).  Read before
   * dxgkrnl asks for the monitor modes; what it took is in the receipt
   * Wom1DisplayModesReceipt (LastEnumTargetModes, LastCommitWidth/Height). */
  runtime->GameModes =
      AdmissionScanoutSwitchValue(Context, L"Wom1GameModes", 1u) != 0u;
  runtime->Panel.RequestTwoLayers =
      two_planes_requested ? APPLE_AGX_SCANOUT_TRUE : APPLE_AGX_SCANOUT_FALSE;
  result = AppleAgxFixedPanelStart(
      &runtime->Panel,
      AdmissionScanoutNow(runtime) + ADMISSION_SCANOUT_TIMEOUT_MS);
  if (result != AppleAgxFixedPanelOk) {
    if (runtime->Panel.Ownership == AppleAgxFixedPanelOwnershipUnknown) {
      Context->ScanoutRuntime = runtime;
      return STATUS_DEVICE_BUSY;
    }
    ExFreePoolWithTag(runtime, ADMISSION_SCANOUT_TAG);
    return STATUS_DEVICE_HARDWARE_ERROR;
  }
  AdmissionScanoutBrightnessRestore(Context, runtime);
  AdmissionScanoutColorTestStart(Context, runtime);
  if (two_planes_requested) {
    RtlZeroMemory((VOID *)&Context->Mpo, sizeof(Context->Mpo));
    RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
    Context->Mpo.Version = (LONG)ADMISSION_MPO_RECEIPT_VERSION;
    Context->Mpo.Bytes = (LONG)sizeof(Context->Mpo);
    Context->Mpo.ContractVersion = (LONG)ADMISSION_MPO_CONTRACT_VERSION;
    Context->Mpo.SwitchSet = 1;
    /* CUR-1 receipt (opt-in, receipt only): read refused clip blocks. */
    Context->Mpo.ClipReadSwitch =
        AdmissionScanoutSwitchEnabled(Context, L"Wom1MpoClipRead") ? 1 : 0;
    Context->Mpo.BrokerAdvertised =
        AppleAgxScanoutTwoLayersAdvertised(&runtime->Panel.Scanout) ? 1 : 0;
    Context->Mpo.Effective =
        AppleAgxFixedPanelTwoLayers(&runtime->Panel) ? 1 : 0;
    /* STRETCH-1: what the plane caps derive from (broker bit 8). */
    Context->Mpo.ScalingSupported =
        Context->Mpo.Effective != 0 &&
                (runtime->Panel.Scanout.Capabilities &
                 APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE) != 0u
            ? 1
            : 0;
    /* NP-1: the Set3-side publish (AdmissionQueueMpoPublish). */
    AdmissionMpoPublishStart(Context);
    AdmissionMpoHoldClear(&Context->MpoHold);
    Context->MpoHoldLock = 0;
    /* HOLD-3: the frame-deadline lead (us), Wom1MpoLeadUs, default 5000
     * (EXP2384: the latest submit seen still latching was 4.08 ms before the
     * vblank), clamped to 1000..12000. */
    Context->MpoLeadUs = AdmissionScanoutSwitchValue(Context, L"Wom1MpoLeadUs", 5000u);
    if (Context->MpoLeadUs < 1000u) Context->MpoLeadUs = 1000u;
    if (Context->MpoLeadUs > 12000u) Context->MpoLeadUs = 12000u;
    /* HOLD-2: Set3 commits through this DPC. */
    AdmissionMpoCommitDpcStart(Context);
    /* CUR-1 v2: zero the scan-out scratch (PASSIVE, before any Set3) and
     * prove it reads back zero; only then may Check3 offer it. */
    {
      ADMISSION_SCANOUT_MEMORY_VIEW scratch;
      ULONGLONG offset = 0ULL, i;
      LONG nonzero = 0;
      AdmissionMpoScratchReset(&Context->MpoScratch);
      Context->MpoScratchCpu = NULL;
      Context->MpoScratchPoolOffset = 0ULL;
      Context->Mpo.VidMmSegment2Kib =
          (LONG)(AdmissionMemoryVidMmLocalBytes(&Context->Memory) >> 10);
      Context->Mpo.PoolKib = (LONG)(Context->Memory.LocalAllocationBytes >> 10);
      if (NT_SUCCESS(AdmissionMemoryRuntimeScanoutScratch(Context, &scratch,
                                                          &offset))) {
        RtlZeroMemory(scratch.CpuAddress, (SIZE_T)scratch.Bytes);
        KeMemoryBarrier();
        for (i = 0ULL; i < scratch.Bytes; ++i)
          if (((volatile const UCHAR *)scratch.CpuAddress)[i] != 0u)
            ++nonzero;
        Context->Mpo.ScratchOffsetKib = (LONG)(offset >> 10);
        Context->Mpo.ScratchNonZeroBytes = nonzero;
        if (nonzero == 0) {
          Context->MpoScratchCpu = (PUCHAR)scratch.CpuAddress;
          Context->MpoScratchPoolOffset = offset;
          Context->Mpo.ScratchReady = 1;
        }
      }
    }
  }
  /* S2-1b: Effective 0 -> 1 at this scanout start. */
  if (AppleAgxFixedPanelTwoLayers(&runtime->Panel)) {
    InterlockedIncrement(&Context->MpoGate.EffectiveTransitions);
    Context->MpoGate.MpoEffectiveSetQpc = AdmissionMpoGateQpc(Context);
  }
  /* The black surface of a hidden source, before anything can scan it. */
  RtlZeroMemory((VOID *)&Context->HiddenSource, sizeof(Context->HiddenSource));
  if (AdmissionScanoutSwitchValue(Context, L"Wom1BlackOnHide", 1u) != 0u) {
    ADMISSION_SCANOUT_MEMORY_VIEW scratch;
    ULONGLONG offset = 0ULL;
    Context->HiddenSource.Enabled = 1;
    if (AppleAgxFixedPanelBlackSupported(&runtime->Panel) &&
        NT_SUCCESS(AdmissionMemoryRuntimeScanoutScratch(Context, &scratch,
                                                        &offset))) {
      RtlZeroMemory((PUCHAR)scratch.CpuAddress + ADMISSION_SCANOUT_BLACK_OFFSET,
                    ADMISSION_SCANOUT_SCRATCH_STEP);
      KeMemoryBarrier();
      runtime->BlackOffset = offset + ADMISSION_SCANOUT_BLACK_OFFSET;
      runtime->BlackReady = TRUE;
      Context->HiddenSource.Ready = 1;
    }
  }
  {
    ULONG delay = AdmissionScanoutSwitchValue(
        Context, L"Wom1ShowAfterFlipMs", ADMISSION_SCANOUT_SHOW_DELAY_MS);
    if (delay > ADMISSION_SCANOUT_SHOW_DELAY_MAX_MS)
      delay = ADMISSION_SCANOUT_SHOW_DELAY_MAX_MS;
    runtime->ShowDelay100ns = (ULONGLONG)delay * 10000ULL;
    Context->HiddenSource.ShowDelayMs = (LONG)delay;
  }
  Context->ScanoutRuntime = runtime;
  AdmissionBugcheckDisplayMap(Context);
  /* A new scan-out starts lit; the display-power machine restarts. */
  {
    ULONG value = AdmissionScanoutSwitchValue(Context, L"Wom1DisplayPower", 0u);
    runtime->DisplayPowerEnabled = value == 1u || value == 2u ? TRUE : FALSE;
    runtime->DisplayLeaseRenew = value == 1u ? TRUE : FALSE;
    /* Without the item no renewal is made: the light is back after a lease. */
    if (runtime->DisplayPowerEnabled) {
      KeInitializeEvent(&runtime->DisplayWorkIdle, NotificationEvent, TRUE);
      runtime->DisplayWork = IoAllocateWorkItem(Context->PhysicalDeviceObject);
    }
  }
  InterlockedIncrement(&Context->DisplayPower.ScanoutGeneration);
  /* Physical latch retirement is an internal runtime requirement, including
   * initial modeset before Windows subscribes to VSync notifications. */
  InterlockedExchange(&runtime->IrqEnabled, 1);
  if (AppleAgxScanoutEnableInterrupts(&runtime->Panel.Scanout) !=
      AppleAgxScanoutOk) {
    InterlockedExchange(&runtime->IrqEnabled, 0);
    return STATUS_DEVICE_HARDWARE_ERROR;
  }
#if defined(APPLE_AGX_VISIBLE_SCANOUT_QUALIFICATION)
  {
    NTSTATUS qualification_status =
        AdmissionScanoutQualifyVisible(Context, runtime, &memory);
    if (!NT_SUCCESS(qualification_status))
      return qualification_status;
  }
#endif
  return STATUS_SUCCESS;
}

static VOID AdmissionScanoutDisplayWorkDrain(ADMISSION_SCANOUT_RUNTIME *Runtime);

/* RQ-1 (EXP3181): RemoveDevice runs this before any refusal. The same
 * steps as the head of AdmissionScanoutStop, without its BUSY returns:
 * Stopping is published under TimerLock, so no tick or interrupt DPC can
 * rearm the timer; a queued tick is removed and running ones are drained.
 * The DIRQL notify-off needs the DXGK interface; without it the ISR is
 * already disconnected. */
_Use_decl_annotations_ VOID AdmissionScanoutQuiesce(ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  runtime = (ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime;
  if (runtime != NULL) {
    KIRQL oldIrql;
    BOOLEAN done = FALSE;
    KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
    InterlockedExchange(&runtime->Stopping, 1);
    InterlockedExchange(&runtime->VsyncNotifyEnabled, 0);
    if (Context->InterfaceValid &&
        Context->Interface.DxgkCbSynchronizeExecution != NULL)
      (void)Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutVsyncControl,
          runtime, 0u, &done);
    (void)KeCancelTimer(&runtime->VsyncTimer);
    runtime->TimerArmed = FALSE;
    (void)KeRemoveQueueDpc(&runtime->VsyncDpc);
    (void)KeCancelTimer(&runtime->DisplayLeaseTimer);
    KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
    KeFlushQueuedDpcs();
    AdmissionScanoutDisplayWorkDrain(runtime);
    InterlockedExchange(&runtime->RetryArmed, 0);
  }
  AdmissionMpoPublishStop(Context);
  AdmissionMpoCommitDpcStop(Context);
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutStop(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime;
  APPLE_AGX_SCANOUT_RESULT scanout_result;
  APPLE_AGX_FIXED_PANEL_RESULT result;
  BOOLEAN wasEffective = FALSE;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  /* C1: the brightness interface fails closed before scan-out goes away. */
  AdmissionBrightnessStop(Context);
  runtime = (ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime;
  if (runtime == NULL)
    return STATUS_SUCCESS;
  /* Before the RELEASE, which gives the panel back with identity. */
  AdmissionScanoutColorTestRecord(Context, runtime);
  /* Its last swap latches within a vsync or two; the interrupt still runs. */
  {
    const ULONGLONG deadline = AdmissionScanoutTime100ns() +
        ADMISSION_SCANOUT_BRIGHTNESS_WAIT_MS * 10000ULL;
    LARGE_INTEGER interval;
    interval.QuadPart = -10000LL;
    while (InterlockedCompareExchange(&runtime->BrightnessPending, 0, 0) != 0 &&
           AdmissionScanoutTime100ns() < deadline)
      (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
  }
  {
    KIRQL oldIrql;
    BOOLEAN done = FALSE;
    NTSTATUS status;
    KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
    InterlockedExchange(&runtime->Stopping, 1);
    InterlockedExchange(&runtime->VsyncNotifyEnabled, 0);
    status = Context->Interface.DxgkCbSynchronizeExecution(
        Context->Interface.DeviceHandle, AdmissionScanoutVsyncControl,
        runtime, 0u, &done);
    (void)KeCancelTimer(&runtime->VsyncTimer);
    runtime->TimerArmed = FALSE;
    (void)KeRemoveQueueDpc(&runtime->VsyncDpc);
    (void)KeCancelTimer(&runtime->DisplayLeaseTimer);
    KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
    /* No rearm is possible once Stopping is published under TimerLock. */
    KeFlushQueuedDpcs();
    AdmissionScanoutDisplayWorkDrain(runtime);
    if (!NT_SUCCESS(status) || !done)
      return STATUS_DEVICE_BUSY;
  }
  InterlockedExchange(&runtime->PresentGate, 1);
  /* RQ-1: no retry outlives the scan-out. */
  InterlockedExchange(&runtime->RetryArmed, 0);
  /* NP-1: no Set3 runs once the scanout stops; drain and free the publish
   * work item (its worker touches the context). */
  AdmissionMpoPublishStop(Context);
  /* HOLD-2: no commit DPC outlives scan-out (the gate is held: a running
   * one commits nothing). */
  AdmissionMpoCommitDpcStop(Context);
  /* HOLD-1: a held set cannot outlive scan-out (counted if dropped). */
  if (Context->MpoHold.Valid)
    InterlockedIncrement(&Context->Mpo.HoldDropped);
  AdmissionMpoHoldClear(&Context->MpoHold);
  if (InterlockedCompareExchange(&runtime->PendingValid, 0, 0) != 0)
    return STATUS_DEVICE_BUSY;
  if (InterlockedCompareExchange(&runtime->BlackSwap, 0, 0) != 0)
    return STATUS_DEVICE_BUSY;
  /* C1: a brightness swap still owes its latch (the broker would refuse
   * the RELEASE as BUSY). */
  if (InterlockedCompareExchange(&runtime->BrightnessPending, 0, 0) != 0)
    return STATUS_DEVICE_BUSY;
  /* Likewise a blank swap; the RELEASE below lights a dark panel. */
  if (InterlockedCompareExchange(&runtime->DisplaySwap, 0, 0) ==
      (LONG)ADMISSION_DISPLAY_POWER_SWAP_PENDING)
    return STATUS_DEVICE_BUSY;
  if (InterlockedExchange(&runtime->IrqEnabled, 0) != 0 &&
      AppleAgxScanoutDisableInterrupts(&runtime->Panel.Scanout) !=
          AppleAgxScanoutOk)
    return STATUS_DEVICE_BUSY;
  {
    BOOLEAN done = FALSE;
    if (!NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
            Context->Interface.DeviceHandle, AdmissionScanoutVsyncControl,
            runtime, 0u, &done)) || !done)
      return STATUS_DEVICE_BUSY;
  }
  /* S2-1b: a RELEASE below clears the V3 negotiation (Effective 1 -> 0). */
  wasEffective = AppleAgxFixedPanelTwoLayers(&runtime->Panel) ? TRUE : FALSE;
  if (runtime->Panel.Ownership == AppleAgxFixedPanelRegistered) {
    result = AppleAgxFixedPanelStop(
        &runtime->Panel,
        AdmissionScanoutNow(runtime) + ADMISSION_SCANOUT_TIMEOUT_MS);
    if (result != AppleAgxFixedPanelOk)
      return STATUS_DEVICE_BUSY;
  } else if (runtime->Panel.Ownership ==
             AppleAgxFixedPanelOwnershipUnknown) {
    scanout_result = AppleAgxScanoutRelease(
        &runtime->Panel.Scanout,
        AdmissionScanoutNow(runtime) + ADMISSION_SCANOUT_TIMEOUT_MS);
    if (scanout_result != AppleAgxScanoutOk)
      return STATUS_DEVICE_BUSY;
    runtime->Panel.Ownership = AppleAgxFixedPanelUnregistered;
  }
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  if (runtime->ActiveLease.Active &&
      !AdmissionDisplayOutputLeaseRetire(&runtime->ActiveLease))
    return STATUS_DEVICE_BUSY;
  if (runtime->FallbackLease.Active &&
      !AdmissionDisplayOutputLeaseRetire(&runtime->FallbackLease))
    return STATUS_DEVICE_BUSY;
#endif
  if (wasEffective && !AppleAgxFixedPanelTwoLayers(&runtime->Panel)) {
    InterlockedIncrement(&Context->MpoGate.EffectiveTransitions);
    InterlockedExchange(&Context->MpoGate.LastEffectiveClearReason,
                        (LONG)ADMISSION_MPO_GATE_CLEAR_STOP);
  }
  /* A1.2: RELEASE removed slot 1 itself (broker.c:328, :838-841). */
  RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
  AdmissionBugcheckDisplayUnmap(Context);
  Context->ScanoutRuntime = NULL;
  ExFreePoolWithTag(runtime, ADMISSION_SCANOUT_TAG);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutClientCopy(
    ADMISSION_CONTEXT *Context, APPLE_AGX_SCANOUT_CLIENT *Client) {
  const ADMISSION_SCANOUT_RUNTIME *runtime =
      (const ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime;
  if (runtime == NULL || Context->BrokerBase == NULL)
    return FALSE;
  *Client = runtime->Panel.Scanout;
  return TRUE;
}

#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
_Use_decl_annotations_ BOOLEAN AdmissionScanoutAllowsRender(
    ADMISSION_CONTEXT *Context, const ADMISSION_ALLOCATION_OBJECT *Owner) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  BOOLEAN allowed;
  KIRQL oldIrql;
  if (runtime == NULL || Owner == NULL)
    return FALSE;
  KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
  allowed = AdmissionDisplayOutputLeaseAllowsRender(
      &runtime->ActiveLease, Owner) ? TRUE : FALSE;
  KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  return allowed;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutRetireQualification(
    ADMISSION_CONTEXT *Context, ADMISSION_RETIREMENT_QUERY *Query) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_SCANOUT_MEMORY_VIEW memory;
  ADMISSION_DISPLAY_OUTPUT_LEASE temporary;
  ADMISSION_ALLOCATION_OBJECT *fallbackOwner = NULL;
  ULONGLONG fallbackToken = 0ULL;
  ULONGLONG expectedActiveOffset = 0ULL;
  APPLE_AGX_SCANOUT_U64 active = 0ULL;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 applied = 0ULL;
  APPLE_AGX_SCANOUT_U64 latched = 0ULL;
  APPLE_AGX_SCANOUT_U64 deadline;
  APPLE_AGX_FIXED_PANEL_RESULT result;
  BOOLEAN (*consumeInterrupt)(ADMISSION_CONTEXT *) =
      AdmissionScanoutInterrupt;
  KIRQL oldIrql;
  BOOLEAN captured = FALSE;
  BOOLEAN moved = FALSE;
  AdmissionDisplayOutputLeaseInitialize(&temporary);
  if (runtime == NULL || Query == NULL ||
      Query->Magic != ADMISSION_RETIREMENT_QUERY_MAGIC ||
      Query->Version != ADMISSION_RETIREMENT_QUERY_VERSION ||
      Query->Command != AdmissionRetirementCommandExecute ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !AdmissionPlatformRuntimeReady(Context) ||
      !NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &memory)))
    return STATUS_INVALID_PARAMETER;
  KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
  if (runtime->ActiveLease.Active && runtime->FallbackLease.Active &&
      runtime->ActiveLease.Owner != runtime->FallbackLease.Owner &&
      runtime->FallbackAllocationToken != 0ULL &&
      runtime->FallbackLease.View.AllocationGpuAddress ==
          memory.GpuVirtualAddress &&
      runtime->FallbackLease.View.AllocationPhysicalAddress ==
          memory.HostPhysicalAddress &&
      runtime->FallbackLease.View.AllocationCpuAddress == memory.CpuAddress &&
      runtime->FallbackLease.View.AllocationBytes ==
          APPLE_AGX_SCANOUT_J313_SURFACE_SIZE &&
      runtime->FallbackLease.View.AllocationWidth ==
          APPLE_AGX_SCANOUT_J313_WIDTH &&
      runtime->FallbackLease.View.AllocationHeight ==
          APPLE_AGX_SCANOUT_J313_HEIGHT &&
      runtime->FallbackLease.View.AllocationPitch ==
          APPLE_AGX_SCANOUT_J313_STRIDE &&
      runtime->FallbackLease.View.AllocationFormat ==
          (ULONG)D3DDDIFMT_A8R8G8B8 &&
      runtime->ActiveLease.View.AllocationGpuAddress >=
          memory.GpuVirtualAddress) {
    fallbackOwner = runtime->FallbackLease.Owner;
    fallbackToken = runtime->FallbackAllocationToken;
    expectedActiveOffset =
        runtime->ActiveLease.View.AllocationGpuAddress -
        memory.GpuVirtualAddress;
    captured = AdmissionDisplayOutputLeaseCapture(
        &temporary, runtime->FallbackLease.Generation, 0u,
        &runtime->FallbackLease.View, fallbackOwner) ? TRUE : FALSE;
  }
  KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  if (!captured)
    return STATUS_DEVICE_NOT_READY;
  if (!AdmissionScanoutRead64(
          runtime, APPLE_AGX_SCANOUT_MMIO_OFFSET +
                       APPLE_AGX_SCANOUT_REG_ACTIVE_OFFSET, &active) ||
      active == 0ULL || active != expectedActiveOffset ||
      InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0) {
    (void)AdmissionDisplayOutputLeaseRetire(&temporary);
    return STATUS_DEVICE_BUSY;
  }
  InterlockedExchange64(&runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  result = AppleAgxFixedPanelQueuePresent(
      &runtime->Panel, ADMISSION_MEMORY_LOCAL_SEGMENT, 0ULL, &sequence);
  if (result != AppleAgxFixedPanelOk) {
    InterlockedExchange(&runtime->PresentGate, 0);
    (void)AdmissionDisplayOutputLeaseRetire(&temporary);
    return STATUS_DEVICE_BUSY;
  }
  InterlockedExchange64(&runtime->PendingPhysicalAddress,
                        (LONG64)Context->Memory.Topology.Local.Base);
  InterlockedExchange64(&runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&runtime->PendingValid, 1);
  deadline = AdmissionScanoutNow(runtime) + ADMISSION_SCANOUT_TIMEOUT_MS;
  while ((APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
             &runtime->LastNotifiedSequence, 0, 0) != sequence &&
         AdmissionScanoutNow(runtime) < deadline) {
    (void)consumeInterrupt(Context);
    if (!AdmissionScanoutPause(runtime))
      break;
  }
  if (!AdmissionScanoutRead64(
          runtime, APPLE_AGX_SCANOUT_MMIO_OFFSET +
                       APPLE_AGX_SCANOUT_REG_APPLIED_SEQUENCE, &applied) ||
      !AdmissionScanoutRead64(
          runtime, APPLE_AGX_SCANOUT_MMIO_OFFSET +
                       APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE, &latched) ||
      !AdmissionScanoutRead64(
          runtime, APPLE_AGX_SCANOUT_MMIO_OFFSET +
                       APPLE_AGX_SCANOUT_REG_ACTIVE_OFFSET, &active) ||
      applied != sequence || latched != sequence || active != 0ULL) {
    InterlockedExchange(&runtime->Faulted, 1);
    (void)AdmissionDisplayOutputLeaseRetire(&temporary);
    return STATUS_DEVICE_BUSY;
  }
  KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
  if (runtime->FallbackLease.Active &&
      runtime->FallbackLease.Owner == fallbackOwner &&
      runtime->FallbackAllocationToken == fallbackToken)
    moved = AdmissionDisplayOutputLeaseMove(
        &runtime->ActiveLease, &runtime->FallbackLease) ? TRUE : FALSE;
  KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  if (!AdmissionDisplayOutputLeaseRetire(&temporary))
    return STATUS_INVALID_DEVICE_STATE;
  if (!moved || !AdmissionRetirementQueryBuild(
                    Query, APPLE_AGX_VERSION_BUILD,
                    Context->RenderCorrelation.BootGeneration,
                    sequence, fallbackToken, active,
                    memory.HostPhysicalAddress))
    return STATUS_INVALID_DEVICE_STATE;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutRetireAllocation(
    ADMISSION_CONTEXT *Context, ADMISSION_ALLOCATION_OBJECT *Owner) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  KIRQL oldIrql;
  BOOLEAN active;
  if (runtime == NULL || Owner == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
  active = AdmissionDisplayOutputLeaseMatches(
      &runtime->ActiveLease, Owner) ? TRUE : FALSE;
  KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  return active ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueryQualification(
    ADMISSION_CONTEXT *Context, ADMISSION_PRESENT_QUERY *Query) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_PRESENT_QUERY result;
  KIRQL oldIrql;
  if (runtime == NULL || Query == NULL ||
      Query->Magic != ADMISSION_PRESENT_QUERY_MAGIC ||
      Query->Version != ADMISSION_PRESENT_QUERY_VERSION ||
      Query->Index >= ADMISSION_PRESENT_QUERY_CAPACITY)
    return STATUS_INVALID_PARAMETER;
  if (!AdmissionPlatformRuntimeReady(Context))
    return STATUS_SUCCESS;
  RtlZeroMemory(&result, sizeof(result));
  result.Magic = ADMISSION_PRESENT_QUERY_MAGIC;
  result.Version = ADMISSION_PRESENT_QUERY_VERSION;
  result.Index = Query->Index;
  KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
  result.PresentCount = runtime->PresentCount;
  if (Query->Index < runtime->PresentCount)
    result = runtime->PresentHistory[Query->Index];
  KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
  *Query = result;
  return STATUS_SUCCESS;
}
#endif

_Use_decl_annotations_ BOOLEAN AdmissionScanoutFormatSupported(
    ADMISSION_CONTEXT *Context, D3DDDIFORMAT Format) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  if (Format == D3DDDIFMT_A8R8G8B8)
    return TRUE;
  return Format == D3DDDIFMT_A8B8G8R8 && runtime != NULL &&
         (runtime->Panel.Scanout.Capabilities &
          APPLE_AGX_SCANOUT_CAP_RGBA8888) != 0u;
}

_Use_decl_annotations_ VOID AdmissionScanoutBrokerInfo(
    ADMISSION_CONTEXT *Context, ULONG *AbiVersion, ULONG *Capabilities) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  *AbiVersion = runtime != NULL ? runtime->Panel.Scanout.AbiVersion : 0u;
  *Capabilities = runtime != NULL ? runtime->Panel.Scanout.Capabilities : 0u;
}

_Use_decl_annotations_ ULONG AdmissionScanoutFormatCode(
    ADMISSION_CONTEXT *Context, D3DDDIFORMAT Format) {
  if (!AdmissionScanoutFormatSupported(Context, Format))
    return 0u;
  return Format == D3DDDIFMT_A8R8G8B8 ? APPLE_AGX_SCANOUT_FORMAT_BGRA8888
                                      : APPLE_AGX_SCANOUT_FORMAT_RGBA8888;
}

/* The shared panel scaling values are the D3DKMDT_VPPS values. */
C_ASSERT((ULONG)AppleAgxFixedPanelScalingIdentity ==
         (ULONG)D3DKMDT_VPPS_IDENTITY);
C_ASSERT((ULONG)AppleAgxFixedPanelScalingCentered ==
         (ULONG)D3DKMDT_VPPS_CENTERED);
C_ASSERT((ULONG)AppleAgxFixedPanelScalingStretched ==
         (ULONG)D3DKMDT_VPPS_STRETCHED);
C_ASSERT((ULONG)AppleAgxFixedPanelScalingAspectRatioCenteredMax ==
         (ULONG)D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX);
C_ASSERT((ULONG)D3DKMDT_VPPS_UNINITIALIZED == 0u &&
         (ULONG)D3DKMDT_VPPS_UNPINNED == 254u &&
         (ULONG)D3DKMDT_VPPS_NOTSPECIFIED == 255u);

_Use_decl_annotations_ BOOLEAN AdmissionScanoutScaledModes(
    ADMISSION_CONTEXT *Context) {
#if ADMISSION_DISPLAY_SCALED_MODES
  /* EXP2053: dxgkrnl asks for monitor modes once, before the panel is
   * Started (the first scanout), so the decision follows the broker's ABI
   * and capabilities read at StartDevice (AdmissionScanoutStart), not the
   * Started state. Commit and flip still require a started panel. */
  ADMISSION_SCANOUT_RUNTIME *runtime;
  if (Context == NULL || Context->ScanoutRuntime == NULL)
    return FALSE;
  runtime = (ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime;
  return runtime->Adapter == Context &&
                 runtime->Panel.Scanout.AbiVersion ==
                     APPLE_AGX_SCANOUT_ABI_VERSION_V2 &&
                 (runtime->Panel.Scanout.Capabilities &
                  APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE) != 0u
             ? TRUE
             : FALSE;
#else
  UNREFERENCED_PARAMETER(Context);
  return FALSE;
#endif
}

/* Whether the table entry is offered; the panel code bounds the index. */
static BOOLEAN AdmissionScanoutModeSwitchedOn(ADMISSION_CONTEXT *Context,
                                              ULONG Index) {
  const ADMISSION_SCANOUT_RUNTIME *runtime =
      Context != NULL
          ? (const ADMISSION_SCANOUT_RUNTIME *)Context->ScanoutRuntime
          : NULL;
  return Index < APPLE_AGX_FIXED_PANEL_BASE_MODE_COUNT ||
                 (runtime != NULL && runtime->GameModes)
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutSourceModeAt(
    ADMISSION_CONTEXT *Context, ULONG Index, ULONG *Width, ULONG *Height,
    ULONG *Stride) {
  APPLE_AGX_FIXED_PANEL_SOURCE_MODE mode;
  *Width = 0u;
  *Height = 0u;
  *Stride = 0u;
  RtlZeroMemory(&mode, sizeof(mode));
  if (!AdmissionScanoutModeSwitchedOn(Context, Index) ||
      !AppleAgxFixedPanelSourceModeAt(
          Index,
          AdmissionScanoutScaledModes(Context) ? APPLE_AGX_SCANOUT_TRUE
                                               : APPLE_AGX_SCANOUT_FALSE,
          &mode))
    return FALSE;
  *Width = mode.Width;
  *Height = mode.Height;
  *Stride = mode.Stride;
  return TRUE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutSourceModeSupported(
    ADMISSION_CONTEXT *Context, ULONG Width, ULONG Height, ULONG Stride) {
  return AdmissionScanoutModeSwitchedOn(
             Context, AppleAgxFixedPanelModeIndex(Width, Height)) &&
                 AppleAgxFixedPanelSourceModeFind(
             Width, Height, Stride,
             AdmissionScanoutScaledModes(Context) ? APPLE_AGX_SCANOUT_TRUE
                                                  : APPLE_AGX_SCANOUT_FALSE,
             NULL)
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ ULONG AdmissionScanoutScalingSupport(
    ADMISSION_CONTEXT *Context, ULONG Width, ULONG Height) {
  return AppleAgxFixedPanelScalingSupport(
      Width, Height,
      AdmissionScanoutScaledModes(Context) ? APPLE_AGX_SCANOUT_TRUE
                                           : APPLE_AGX_SCANOUT_FALSE);
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutResolveScaling(
    ADMISSION_CONTEXT *Context, ULONG Width, ULONG Height,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Requested,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING *Resolved) {
  APPLE_AGX_FIXED_PANEL_SCALING scaling = AppleAgxFixedPanelScalingIdentity;
  *Resolved = D3DKMDT_VPPS_UNINITIALIZED;
  if (!AppleAgxFixedPanelResolveScaling(
          Width, Height,
          AdmissionScanoutScaledModes(Context) ? APPLE_AGX_SCANOUT_TRUE
                                               : APPLE_AGX_SCANOUT_FALSE,
          (APPLE_AGX_SCANOUT_U32)Requested, &scaling))
    return FALSE;
  *Resolved = (D3DKMDT_VIDPN_PRESENT_PATH_SCALING)scaling;
  return TRUE;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutCommit(
    ADMISSION_CONTEXT *Context, ULONG Width, ULONG Height, ULONG Stride,
    D3DDDIFORMAT Format, D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  APPLE_AGX_FIXED_PANEL_RESULT result;
  if (runtime == NULL)
    return STATUS_DEVICE_NOT_READY;
  /* A1.2: slot 1 never survives a source-mode change (rule 24 admits two
   * planes only at 2560x1600; a new mode must not inherit them). */
  AdmissionScanoutMpoRetireSlot1(Context, ADMISSION_MPO_RETIRE_STAGE_COMMIT);
  /* A held picture has the old mode's geometry; dxgkrnl programs the primary
   * after every commit. */
  AdmissionScanoutDropHeld(runtime);
  InterlockedExchange(&runtime->HiddenCommit, 0);
  InterlockedExchange64(&runtime->HiddenFlipTime, 0);
  InterlockedExchange(&runtime->DisplayPrimary, 0);
#if !ADMISSION_DISPLAY_SCALED_MODES
  if (Width != APPLE_AGX_SCANOUT_J313_WIDTH ||
      Height != APPLE_AGX_SCANOUT_J313_HEIGHT)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
#endif
  result = AppleAgxFixedPanelCommitMode(
      &runtime->Panel, 0u, 0u, Width, Height, Stride,
      Format == D3DDDIFMT_A8R8G8B8
          ? APPLE_AGX_SCANOUT_FORMAT_BGRA8888
          : Format == D3DDDIFMT_A8B8G8R8 ? APPLE_AGX_SCANOUT_FORMAT_RGBA8888
                                         : 0u,
      (APPLE_AGX_FIXED_PANEL_SCALING)Scaling);
  if (result != AppleAgxFixedPanelOk)
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  if (!runtime->Panel.Visible)
    InterlockedExchange(&runtime->HiddenCommit, 1);
  return STATUS_SUCCESS;
}

typedef struct _ADMISSION_SCANOUT_VISIBLE_ARGS {
  ADMISSION_SCANOUT_RUNTIME *Runtime;
  BOOLEAN Visible;
} ADMISSION_SCANOUT_VISIBLE_ARGS;

/* Serialized with the vertical tick, which may show the source by itself. */
_Use_decl_annotations_ static BOOLEAN AdmissionScanoutVisibleSync(PVOID Opaque) {
  const ADMISSION_SCANOUT_VISIBLE_ARGS *args = Opaque;
  ADMISSION_SCANOUT_RUNTIME *runtime;
  ADMISSION_CONTEXT *context;
  LONG64 flip;
  LONG commit;
  if (args == NULL || args->Runtime == NULL)
    return FALSE;
  runtime = args->Runtime;
  context = runtime->Adapter;
  runtime->DisplayShown = args->Visible;
  if (AppleAgxFixedPanelSetVisible(
          &runtime->Panel, 0u,
          args->Visible && InterlockedCompareExchange(&runtime->DisplayDark, 0,
                                                      0) == 0
              ? APPLE_AGX_SCANOUT_TRUE
              : APPLE_AGX_SCANOUT_FALSE) !=
      AppleAgxFixedPanelOk)
    return FALSE;
  flip = InterlockedExchange64(&runtime->HiddenFlipTime, 0);
  commit = InterlockedExchange(&runtime->HiddenCommit, 0);
  if (InterlockedExchange(&runtime->ForcedShow, 0) != 0) {
    if (args->Visible)
      InterlockedIncrement(&context->HiddenSource.LateShowCalls);
  } else if (args->Visible && commit != 0) {
    InterlockedIncrement(&context->HiddenSource.ShowCalls);
    InterlockedExchange(
        &context->HiddenSource.LastShowWaitMs,
        flip == 0 ? 0
                  : (LONG)((AdmissionScanoutTime100ns() - (ULONGLONG)flip) /
                           10000ULL));
  }
  return TRUE;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutSetVisible(
    ADMISSION_CONTEXT *Context, BOOLEAN Visible) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_SCANOUT_VISIBLE_ARGS args;
  BOOLEAN done = FALSE;
  if (runtime == NULL)
    return STATUS_DEVICE_NOT_READY;
  /* A1.2: slot 1 never stays on screen once the source is hidden (the black
   * swap takes it off as well). */
  if (!Visible && !runtime->BlackReady)
    AdmissionScanoutMpoRetireSlot1(Context,
                                   ADMISSION_MPO_RETIRE_STAGE_HIDE);
  args.Runtime = runtime;
  args.Visible = Visible;
  if (!NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutVisibleSync, &args,
          0u, &done)) ||
      !done)
    return STATUS_DEVICE_HARDWARE_ERROR;
  if (!Visible && runtime->BlackReady)
    AdmissionScanoutHide(Context, runtime);
  return STATUS_SUCCESS;
}

static VOID AdmissionScanoutSetNextMpo(
    ADMISSION_SCANOUT_RUNTIME *Runtime,
    const ADMISSION_MPO_COMPLETION *Completion) {
  ULONG index;
  ULONG count = Completion->Count > 2u ? 2u : Completion->Count;
  for (index = 0u; index < count; ++index) {
    InterlockedExchange(&Runtime->NextMpoLayer[index],
                        (LONG)Completion->LayerIndex[index]);
    InterlockedExchange64(&Runtime->NextMpoPresentId[index],
                          (LONG64)Completion->PresentId[index]);
  }
  InterlockedExchange(&Runtime->NextMpoCount, (LONG)count);
}

/* The tagged identity moves with the flip that was queued. */
static VOID AdmissionScanoutTakeNextMpo(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                        LONG Kind) {
  ULONG index;
  for (index = 0u; index < 2u; ++index) {
    InterlockedExchange(&Runtime->PendingMpoLayer[index],
                        InterlockedExchange(&Runtime->NextMpoLayer[index], 0));
    InterlockedExchange64(
        &Runtime->PendingMpoPresentId[index],
        InterlockedExchange64(&Runtime->NextMpoPresentId[index], 0));
  }
  InterlockedExchange(&Runtime->PendingMpoKind, Kind);
  InterlockedExchange(&Runtime->PendingMpoCount,
                      InterlockedExchange(&Runtime->NextMpoCount, 0));
}

_Use_decl_annotations_ VOID AdmissionScanoutTagMpoFlip(
    ADMISSION_CONTEXT *Context, ULONGLONG PresentId) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_MPO_COMPLETION completion;
  if (runtime == NULL)
    return;
  RtlZeroMemory(&completion, sizeof(completion));
  completion.Count = 1u;
  completion.LayerIndex[0] = 0u;
  completion.PresentId[0] = PresentId;
  AdmissionScanoutSetNextMpo(runtime, &completion);
}

_Use_decl_annotations_ VOID AdmissionScanoutTagMpoFlipSet(
    ADMISSION_CONTEXT *Context, const ADMISSION_MPO_COMPLETION *Completion) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  if (runtime == NULL || Completion == NULL)
    return;
  AdmissionScanoutSetNextMpo(runtime, Completion);
}

_Use_decl_annotations_ VOID AdmissionScanoutClearMpoFlip(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ULONG index;
  if (runtime == NULL)
    return;
  InterlockedExchange(&runtime->NextMpoCount, 0);
  for (index = 0u; index < 2u; ++index) {
    InterlockedExchange(&runtime->NextMpoLayer[index], 0);
    InterlockedExchange64(&runtime->NextMpoPresentId[index], 0);
  }
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoPlaneOffSet(
    ADMISSION_CONTEXT *Context, const ADMISSION_MPO_COMPLETION *Completion) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ULONG index;
  ULONG count;
  if (Completion == NULL)
    return STATUS_INVALID_PARAMETER;
  if (runtime == NULL) {
    InterlockedIncrement(&Context->Mpo.S3BusyNoRuntime); /* S3-B row I */
    return STATUS_DEVICE_BUSY;
  }
  /* One report waits for the vsync; overwritten, its PresentIds would be
   * lost.  The caller's set is offered again by the next vertical tick. */
  if (InterlockedCompareExchange(&runtime->PlaneOffPending, 0, 0) != 0) {
    InterlockedIncrement(&Context->HiddenSource.HiddenBusy);
    return STATUS_DEVICE_BUSY;
  }
  count = Completion->Count > 2u ? 2u : Completion->Count;
  /* A fixed scanout plane cannot be detached from DCP; the last latched
   * surface keeps scanning and the request completes at the next vsync. */
  for (index = 0u; index < count; ++index) {
    InterlockedExchange(&runtime->PlaneOffLayer[index],
                        (LONG)Completion->LayerIndex[index]);
    InterlockedExchange64(&runtime->PlaneOffPresentId[index],
                          (LONG64)Completion->PresentId[index]);
  }
  InterlockedExchange(&runtime->PlaneOffCount, (LONG)count);
  InterlockedExchange(&runtime->PlaneOffPending, 1);
  return STATUS_SUCCESS;
}

/* No plane is on: nothing to show without a visibility call until the next
 * flip. */
_Use_decl_annotations_ VOID AdmissionScanoutMpoAllPlanesOff(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  if (runtime != NULL) {
    InterlockedExchange64(&runtime->HiddenFlipTime, 0);
    InterlockedExchange(&runtime->DisplayPrimary, 0);
  }
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoPlaneOff(
    ADMISSION_CONTEXT *Context, ULONGLONG PresentId) {
  ADMISSION_MPO_COMPLETION completion;
  NTSTATUS status;
  RtlZeroMemory(&completion, sizeof(completion));
  completion.Count = 1u;
  completion.LayerIndex[0] = 0u;
  completion.PresentId[0] = PresentId;
  status = AdmissionScanoutMpoPlaneOffSet(Context, &completion);
  if (NT_SUCCESS(status))
    AdmissionScanoutMpoAllPlanesOff(Context);
  return status;
}

/* ---- S2: two display planes (broker ABI V3), effective-only ---- */

_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoEffective(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL && AppleAgxFixedPanelTwoLayers(&runtime->Panel)
             ? TRUE
             : FALSE;
}

/* STRETCH-1: layer records may scale (broker CAPABILITIES bit 8,
 * CAP_SCALED_SOURCE, read at StartDevice) and two-layer scan-out is
 * effective (the only path that sends layer records). */
_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoScaledSource(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL && AppleAgxFixedPanelTwoLayers(&runtime->Panel) &&
                 (runtime->Panel.Scanout.Capabilities &
                  APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE) != 0u
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoModeMap(
    ADMISSION_CONTEXT *Context, ADMISSION_MPO_MODE_MAP *Map) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ULONG origin, size;
  RtlZeroMemory(Map, sizeof(*Map));
  if (runtime == NULL || !runtime->Panel.Committed)
    return FALSE;
  origin = runtime->Panel.Scanout.PresentDestOrigin;
  size = runtime->Panel.Scanout.PresentDestSize;
  Map->ModeWidth = runtime->Panel.Scanout.PresentWidth;
  Map->ModeHeight = runtime->Panel.Scanout.PresentHeight;
  Map->Destination.Left = (int)(origin & 0xffffu);
  Map->Destination.Top = (int)(origin >> 16);
  Map->Destination.Right = Map->Destination.Left + (int)(size & 0xffffu);
  Map->Destination.Bottom = Map->Destination.Top + (int)(size >> 16);
  return Map->ModeWidth != 0u && Map->ModeHeight != 0u ? TRUE : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoPool(
    ADMISSION_CONTEXT *Context, ULONGLONG *SegmentBase, ULONGLONG *PoolBytes) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_SCANOUT_MEMORY_VIEW window;
  *SegmentBase = 0ULL;
  *PoolBytes = 0ULL;
  if (runtime == NULL ||
      !NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &window)) ||
      window.GuestIpaAddress != runtime->Panel.PoolIpa ||
      window.Bytes != runtime->Panel.PoolBytes)
    return FALSE;
  /* The pool is the local segment (segment 2); a plane's pool offset is
   * its segment address minus the segment base, as for the V2 primary. */
  *SegmentBase = Context->Memory.Topology.Local.Base;
  *PoolBytes = window.Bytes;
  return TRUE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoGateFree(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL &&
                 InterlockedCompareExchange(&runtime->PresentGate, 0, 0) == 0
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoSlot1MayShow(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  APPLE_AGX_SCANOUT_U32 active = 0u;
  if (runtime == NULL || !AppleAgxFixedPanelTwoLayers(&runtime->Panel))
    return FALSE;
  if (InterlockedCompareExchange(&runtime->Slot1Shown, 0, 0) != 0)
    return TRUE;
  /* Unreadable counts as "may show": a removal swap is always valid. */
  if (AppleAgxScanoutReadActiveLayers(&runtime->Panel.Scanout, &active) !=
      AppleAgxScanoutOk)
    return TRUE;
  return (active & APPLE_AGX_SCANOUT_ACTIVE_SLOT1) != 0u ? TRUE : FALSE;
}

/* Queue a V3 commit with PresentGate already held.  Releases the gate on
 * failure; on a terminal refusal keeps the code and records in the receipt
 * and counts it in *RefusalCounter. */
static NTSTATUS AdmissionScanoutMpoQueueHeld(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime,
    const APPLE_AGX_SCANOUT_LAYER *Records, ULONG Count,
    const ADMISSION_MPO_COMPLETION *Completion, LONGLONG PrimaryAddress,
    BOOLEAN RequireVisible, volatile LONG *RefusalCounter) {
  APPLE_AGX_SCANOUT_RESULT result;
  APPLE_AGX_U64 sequence = 0ULL;
  ULONG index;

  InterlockedExchange64(&Runtime->PendingPhysicalAddress, PrimaryAddress);
  InterlockedExchange64(&Runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  /* AppleAgxFixedPanelQueueCommitLayers's state checks; visibility only
   * for a flip (the slot-1 retirement runs while the source is hidden).
   * Nothing is committed to a dark panel. */
  if (!Runtime->Panel.Started || !Runtime->Panel.Committed ||
      InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0 ||
      (RequireVisible && !Runtime->Panel.Visible))
    result = AppleAgxScanoutNotQualified;
  else
    result = AppleAgxScanoutQueueCommitLayers(&Runtime->Panel.Scanout,
                                              Records, Count, &sequence);
  if (result != AppleAgxScanoutOk) {
    InterlockedExchange64(&Runtime->PendingPhysicalAddress, 0);
    InterlockedExchange(&Runtime->PresentGate, 0);
    if (result == AppleAgxScanoutBusy) {
      InterlockedIncrement(&Context->Mpo.Busy);
      return STATUS_DEVICE_BUSY;
    }
    if (result == AppleAgxScanoutBrokerRejected) {
      /* Contract defect: the table accepted what the broker refuses.
       * Keep the code and the records; no fallback swap is made. */
      InterlockedIncrement(RefusalCounter);
      InterlockedExchange(&Context->Mpo.LastBrokerRefusal,
                          (LONG)Runtime->Panel.Scanout.LastBrokerResult);
      InterlockedExchange(&Context->Mpo.LastRefusalCount, (LONG)Count);
      RtlZeroMemory(Context->Mpo.LastRefusalRecords,
                    sizeof(Context->Mpo.LastRefusalRecords));
      for (index = 0u; index < Count; ++index)
        Context->Mpo.LastRefusalRecords[index] = Records[index];
      /* S3-B: still a defect to surface (counter, records), but the
       * session must survive it: DEVICE_BUSY, not a failure dxgkrnl
       * re-offers forever. */
      InterlockedIncrement(&Context->Mpo.S3BusyBrokerRejected);
      return STATUS_DEVICE_BUSY;
    }
    if (result == AppleAgxScanoutNotQualified) {
      InterlockedIncrement(&Context->Mpo.NotVisible);
      InterlockedIncrement(&Context->Mpo.S3BusyNotQualified);
      return STATUS_DEVICE_BUSY;
    }
    InterlockedIncrement(&Context->Mpo.TransportFailures);
    InterlockedIncrement(&Context->Mpo.S3BusyTransport);
    InterlockedExchange(&Context->Mpo.LastTransportResult, (LONG)result);
    return STATUS_DEVICE_BUSY;
  }
  AdmissionScanoutDropHeld(Runtime);
  InterlockedExchange(&Runtime->BlackShown, 0);
  if (RequireVisible)
    InterlockedExchange64(&Runtime->HiddenPrimaryAddress, 0);
  InterlockedExchange64(&Runtime->LastPrimaryAddress, PrimaryAddress);
  Runtime->LastAllocation = NULL;
  /* Like the broker (slot1_latched at the commit), count slot 1 as shown
   * from the moment a two-layer commit is accepted. */
  if (Count == 2u)
    InterlockedExchange(&Runtime->Slot1Shown, 1);
  AdmissionScanoutSetNextMpo(Runtime, Completion);
  AdmissionScanoutRetryRecordV3(Runtime, Records, Count, sequence);
  InterlockedExchange64(&Runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&Runtime->PendingValid, 1);
  AdmissionScanoutTakeNextMpo(Runtime,
                              Count == 2u
                                  ? ADMISSION_SCANOUT_MPO_KIND_TWO_LAYERS
                                  : ADMISSION_SCANOUT_MPO_KIND_REMOVAL);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoCommit(
    ADMISSION_CONTEXT *Context, const APPLE_AGX_SCANOUT_LAYER *Records,
    ULONG Count, const ADMISSION_MPO_COMPLETION *Completion,
    LONGLONG PrimaryAddress) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);

  if (Records == NULL || Completion == NULL || (Count != 1u && Count != 2u))
    return STATUS_INVALID_PARAMETER;
  /* S3-B: dxgkrnl's Set3 thunk knows SUCCESS and DEVICE_BUSY (a defined
   * retry state); any other status leaves the flip entry unadvanced and it
   * is offered again forever (EXP2374).  A runtime obstacle is DEVICE_BUSY. */
  if (runtime == NULL || !AppleAgxFixedPanelTwoLayers(&runtime->Panel) ||
      !Context->DisplayActive ||
      InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0 ||
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0) {
    InterlockedIncrement(&Context->Mpo.S3BusyNoRuntime);
    return STATUS_DEVICE_BUSY;
  }
  /* A hidden source (EXP3273) or a dark panel: kept for the show and reported
   * at the next vsync.  Refused until then, dxgkrnl waits and times out. */
  if (!Context->SourceVisible || !runtime->Panel.Visible ||
      InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) != 0) {
    ULONG index;
    InterlockedIncrement(&Context->Mpo.NotVisible);
    if (!AdmissionScanoutCompleteHidden(Context, runtime, Completion,
                                        PrimaryAddress)) {
      InterlockedIncrement(&Context->Mpo.S3BusyNotVisible);
      return STATUS_DEVICE_BUSY;
    }
    AdmissionScanoutDropHeld(runtime);
    for (index = 0u; index < Count; ++index)
      runtime->HeldRecords[index] = Records[index];
    runtime->HeldPrimaryAddress = PrimaryAddress;
    InterlockedExchange(&runtime->HeldCount, (LONG)Count);
    AdmissionScanoutNoteHiddenFlip(Context, runtime);
    return STATUS_SUCCESS;
  }
  /* One commit outstanding until its latch (broker BUSY rule). */
  if (InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0) {
    InterlockedIncrement(&Context->Mpo.Busy);
    return STATUS_DEVICE_BUSY;
  }
  InterlockedExchange(&runtime->DisplayOwesBlack, 0);
  return AdmissionScanoutMpoQueueHeld(Context, runtime, Records, Count,
                                      Completion, PrimaryAddress, TRUE,
                                      &Context->Mpo.BrokerRefusals);
}

/* A1.2: no V2 command the driver issues removes DCP slot 1 except RELEASE
 * (m1n1 gpu/s2-broker-v3 hv_agx_scanout_broker.c:328, service.c:524-526):
 * SetVidPnSourceVisibility(FALSE) and a mode commit send nothing to the
 * broker, and the next V2 PRESENT is refused with SLOT1_LATCHED while slot
 * 1 is latched (broker.c:253-254).  So before the source is hidden and
 * before a new source mode is committed, the removal swap (one record, the
 * stored LayerIndex 0 plane, flags 0) is queued here; its latch clears
 * Slot1Shown (ISR).  The plane state is cleared at the same point.  A
 * failure is counted in Wom1MpoReceipt and never fails the hide or the
 * mode commit.  PASSIVE_LEVEL (both callers). */
#define ADMISSION_SCANOUT_RETIRE_WAIT_MS 50u
/* The primary (LayerIndex 0, slot 1 of two) alone, as one opaque record in
 * slot 0 and in the coordinates of the mode still committed. */
static BOOLEAN AdmissionScanoutPrimaryRecord(ADMISSION_CONTEXT *Context,
                                             APPLE_AGX_SCANOUT_LAYER *Record) {
  ADMISSION_MPO_MODE_MAP map;
  RtlZeroMemory(Record, sizeof(*Record));
  return Context->MpoPlanes[0].Valid != 0u &&
                 AdmissionMpoBuildRemoval(&Context->MpoPlanes[0].Input,
                                          Record) == 1u &&
                 AdmissionScanoutMpoModeMap(Context, &map) &&
                 AdmissionMpoMapRecords(&map, Record, 1u) == 1u
             ? TRUE
             : FALSE;
}

static VOID AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *Context,
                                           ULONG Stage) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_MPO_COMPLETION completion;
  APPLE_AGX_SCANOUT_LAYER record;
  LARGE_INTEGER interval;
  LONGLONG primary;
  BOOLEAN built;
  ULONG waited;

  if (runtime == NULL || !AppleAgxFixedPanelTwoLayers(&runtime->Panel) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!AdmissionScanoutMpoSlot1MayShow(Context)) {
    RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
    return;
  }
  InterlockedExchange(&Context->Mpo.LastSlot1RetireStage, (LONG)Stage);
  RtlZeroMemory(&completion, sizeof(completion));
  /* C2: the stored plane is in the outgoing mode's coordinates; this runs
   * before the new mode is committed, so the panel state is still that
   * mode's placement. */
  built = AdmissionScanoutPrimaryRecord(Context, &record);
  primary = Context->MpoPlanes[0].PrimaryAddress;
  RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
  if (!built) {
    InterlockedIncrement(&Context->Mpo.Slot1RetireFailures);
    return;
  }
  /* One commit outstanding: wait (bounded) for the pending flip's latch. */
  interval.QuadPart = -10000LL;
  for (waited = 0u;
       InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0;
       ++waited) {
    if (waited >= ADMISSION_SCANOUT_RETIRE_WAIT_MS ||
        InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0) {
      InterlockedIncrement(&Context->Mpo.Slot1RetireFailures);
      return;
    }
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
  }
  if (NT_SUCCESS(AdmissionScanoutMpoQueueHeld(
          Context, runtime, &record, 1u, &completion, primary, FALSE,
          &Context->Mpo.Slot1RetireRefusals)))
    InterlockedIncrement(&Context->Mpo.Slot1Retires);
  else
    InterlockedIncrement(&Context->Mpo.Slot1RetireFailures);
}

/* A flip to a hidden source or a dark panel: retained, never scanned. */
static NTSTATUS AdmissionScanoutDeferPresent(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime,
    const DXGKARG_SETVIDPNSOURCEADDRESS *Args, ULONGLONG Offset,
    ULONG Format) {
  if (AppleAgxFixedPanelCheckPresent(&Runtime->Panel, Args->PrimarySegment,
                                     Offset) != AppleAgxFixedPanelOk)
    return STATUS_INVALID_PARAMETER;
  if (!AdmissionScanoutCompleteHidden(Context, Runtime, NULL,
                                      Args->PrimaryAddress.QuadPart))
    return STATUS_DEVICE_BUSY;
  AdmissionScanoutDropHeld(Runtime);
  InterlockedExchange(&Runtime->DeferredFormat, (LONG)Format);
  InterlockedExchange64(&Runtime->DeferredPrimaryAddress,
                        Args->PrimaryAddress.QuadPart);
  Runtime->HeldAllocation[0] = Args->hAllocation;
  /* Only stored: the source may be shown meanwhile, and a swap needs
   * PresentGate; the next vertical tick settles it then. */
  Runtime->Panel.DeferredOffset = Offset;
  Runtime->Panel.DeferredValid = APPLE_AGX_SCANOUT_TRUE;
  InterlockedIncrement(&Context->DisplayModes.DeferredFlips);
  /* The primary of a mode set is programmed, not flipped. */
  if (!Args->Flags.ModeChange) {
    AdmissionScanoutNoteHiddenFlip(Context, Runtime);
  } else if (InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0) {
    InterlockedExchange(&Runtime->DisplayPrimary, 1);
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueuePresent(
    ADMISSION_CONTEXT *Context,
    const DXGKARG_SETVIDPNSOURCEADDRESS *Args) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_ALLOCATION_HANDLE *allocation;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  APPLE_AGX_LOCAL_SEGMENT_ADDRESS_RESULT address_result;
  APPLE_AGX_FIXED_PANEL_RESULT result;
  ADMISSION_SCANOUT_MEMORY_VIEW window;
  APPLE_AGX_U64 surface_offset = 0ULL;
  APPLE_AGX_U64 sequence = 0ULL;
  ULONGLONG surface_bytes = 0ULL;
  ULONG format_code = 0u;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  ADMISSION_DISPLAY_OUTPUT_LEASE fallbackCandidate;
  ADMISSION_BACKEND_OUTPUT_VIEW fallbackView;
  ADMISSION_LOCAL_MEMORY_VIEW fallbackMemory;
  BOOLEAN fallbackCandidateValid = FALSE;
  ULONG fallbackGeneration;
  KIRQL oldIrql;
  AdmissionDisplayOutputLeaseInitialize(&fallbackCandidate);
  RtlZeroMemory(&fallbackView, sizeof(fallbackView));
  RtlZeroMemory(&fallbackMemory, sizeof(fallbackMemory));
#endif
  if (runtime == NULL || Args == NULL || Args->VidPnSourceId != 0u ||
      Args->hAllocation == NULL ||
      Args->PrimarySegment != ADMISSION_MEMORY_LOCAL_SEGMENT ||
      Args->PrimaryAddress.QuadPart <= 0 ||
      !Context->DisplayActive ||
      InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0 ||
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
    return STATUS_INVALID_PARAMETER;
  allocation = (ADMISSION_ALLOCATION_HANDLE *)Args->hAllocation;
  if (allocation->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC)
    return STATUS_INVALID_HANDLE;
  description = &allocation->Object.Description;
  InterlockedExchange(&Context->DisplayModes.LastSourceAddressFormat,
                      (LONG)description->Format);
  InterlockedExchange(&Context->DisplayModes.LastSourceAddressWidth,
                      (LONG)description->Width);
  InterlockedExchange(&Context->DisplayModes.LastSourceAddressHeight,
                      (LONG)description->Height);
  /* rc110 (EXP2049): only a linear scanout-capable allocation; an R105
   * native resource is never scanned out, whatever its description says. */
  if (!allocation->ScanoutCapable) {
    InterlockedIncrement(&Context->DisplayModes.LayoutRefusals);
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  }
  /* rc106: the flipped primary has exactly the committed source geometry
   * (2560x1600 unless a scaled source mode is committed). */
  surface_bytes = (ULONGLONG)Context->CommittedStride *
                  Context->CommittedHeight;
  if (!AdmissionAllocationDescriptionValid(description) ||
      !AdmissionScanoutSourceModeSupported(Context, Context->CommittedWidth,
                                           Context->CommittedHeight,
                                           Context->CommittedStride) ||
      description->Width != Context->CommittedWidth ||
      description->Height != Context->CommittedHeight ||
      description->Pitch != Context->CommittedStride ||
      description->BytesPerPixel != 4u ||
      description->Size != surface_bytes) {
    InterlockedIncrement(&Context->DisplayModes.GeometryRefusals);
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  }
  /* rc110 (EXP2049): the primary's format need not equal the committed
   * source mode's pixel format (Context->CommittedFormat): dxgkrnl flips an
   * exclusive fullscreen D3D12 primary in the swapchain's RGBA8 while the
   * source mode is BGRA, and the broker scans either; the PRESENT carries
   * the primary's own format. */
  format_code = AdmissionScanoutFormatCode(Context,
                                           (D3DDDIFORMAT)description->Format);
  if (format_code == 0u) {
    InterlockedIncrement(&Context->DisplayModes.FormatRefusals);
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  }
  if (!NT_SUCCESS(AdmissionMemoryRuntimeScanoutView(Context, &window)) ||
      window.GuestIpaAddress != runtime->Panel.PoolIpa)
    return STATUS_INVALID_ADDRESS;
  /* EXP2055: a 1920x1080 primary is 7680*1080 = 0x7e9000 bytes, not a
   * 64 KiB multiple, and the translation refuses unaligned spans
   * (0xc0000141 on every flip, so the mode set rolled back).  The
   * allocation itself is 64 KiB-aligned in size and placement. */
  address_result = AppleAgxLocalSegmentAddressToGpuVa(
      ADMISSION_MEMORY_LOCAL_SEGMENT, Args->PrimarySegment,
      Context->Memory.Topology.Local.Base,
      window.Bytes, 0ULL,
      (APPLE_AGX_U64)Args->PrimaryAddress.QuadPart,
      (surface_bytes + (APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL)) &
          ~(APPLE_AGX_SCANOUT_ALIGNMENT - 1ULL),
      0ULL, &surface_offset);
  if (address_result != AppleAgxLocalSegmentAddressOk)
    return STATUS_INVALID_ADDRESS;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  if (surface_offset == 0ULL) {
    if (!NT_SUCCESS(AdmissionMemoryRuntimeResolveLocal(
            Context, (ULONGLONG)Args->PrimaryAddress.QuadPart,
            description->Size, 0ULL, &fallbackMemory)))
      return STATUS_INVALID_ADDRESS;
    fallbackView.AllocationCpuAddress = fallbackMemory.CpuAddress;
    fallbackView.AllocationGpuAddress = fallbackMemory.GpuVirtualAddress;
    fallbackView.AllocationPhysicalAddress =
        fallbackMemory.HostPhysicalAddress;
    fallbackView.AllocationBytes = (ULONG)description->Size;
    fallbackView.RenderedCpuAddress = fallbackMemory.CpuAddress;
    fallbackView.RenderedGpuAddress = fallbackMemory.GpuVirtualAddress;
    fallbackView.RenderedPhysicalAddress = fallbackMemory.HostPhysicalAddress;
    fallbackView.RenderedBytes = (ULONG)description->Size;
    fallbackView.AllocationWidth = fallbackView.RenderWidth =
        description->Width;
    fallbackView.AllocationHeight = fallbackView.RenderHeight =
        description->Height;
    fallbackView.AllocationPitch = fallbackView.RenderPitch =
        description->Pitch;
    fallbackView.AllocationFormat = description->Format;
    fallbackView.Framebuffer = APPLE_AGX_TRUE;
    fallbackGeneration = (ULONG)InterlockedIncrement(
        &runtime->FallbackGeneration);
    if (fallbackGeneration == 0u)
      fallbackGeneration = (ULONG)InterlockedIncrement(
          &runtime->FallbackGeneration);
    if (!AdmissionDisplayOutputLeaseCapture(
            &fallbackCandidate, fallbackGeneration, 0u,
            &fallbackView, &allocation->Object))
      return STATUS_DEVICE_BUSY;
    fallbackCandidateValid = TRUE;
  }
#endif
  /* EXP953: dxgkrnl programs a mode-set primary between
   * SetVidPnSourceVisibility(FALSE) and (TRUE), and flips to it (EXP3273).
   * Accept and retain it, report it at the next vsync; it is queued by
   * AdmissionScanoutQueueDeferred when the source is shown. */
  if (!Context->SourceVisible || !runtime->Panel.Visible ||
      InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) != 0) {
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
    if (fallbackCandidateValid)
      (void)AdmissionDisplayOutputLeaseRetire(&fallbackCandidate);
#endif
    return AdmissionScanoutDeferPresent(Context, runtime, Args,
                                        surface_offset, format_code);
  }
  if (InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0) {
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
    if (fallbackCandidateValid)
      (void)AdmissionDisplayOutputLeaseRetire(&fallbackCandidate);
#endif
    return STATUS_DEVICE_BUSY;
  }
  InterlockedExchange(&runtime->DisplayOwesBlack, 0);
  InterlockedExchange64(
      &runtime->PendingPhysicalAddress,
      Args->PrimaryAddress.QuadPart);
  InterlockedExchange64(&runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  if (AppleAgxFixedPanelSetPresentFormat(&runtime->Panel, format_code) !=
      AppleAgxFixedPanelOk) {
    InterlockedExchange64(&runtime->PendingPhysicalAddress, 0);
    InterlockedExchange(&runtime->PresentGate, 0);
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
    if (fallbackCandidateValid)
      (void)AdmissionDisplayOutputLeaseRetire(&fallbackCandidate);
#endif
    InterlockedIncrement(&Context->DisplayModes.FormatRefusals);
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  }
  result = AppleAgxFixedPanelQueuePresent(
      &runtime->Panel, Args->PrimarySegment, surface_offset, &sequence);
  if (result != AppleAgxFixedPanelOk) {
    InterlockedExchange64(&runtime->PendingPhysicalAddress, 0);
    InterlockedExchange(&runtime->PresentGate, 0);
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
    if (fallbackCandidateValid)
      (void)AdmissionDisplayOutputLeaseRetire(&fallbackCandidate);
#endif
    /* The source was hidden or the panel went dark after the check above:
     * nothing reached the broker. */
    if (result == AppleAgxFixedPanelDeferred)
      return AdmissionScanoutDeferPresent(Context, runtime, Args,
                                          surface_offset, format_code);
    return result == AppleAgxFixedPanelPresentPending
               ? STATUS_DEVICE_BUSY
               : STATUS_DEVICE_HARDWARE_ERROR;
  }
  AdmissionScanoutDropHeld(runtime);
  InterlockedExchange(&runtime->BlackShown, 0);
  InterlockedExchange64(&runtime->HiddenPrimaryAddress, 0);
  runtime->LastAllocation = Args->hAllocation;
  InterlockedExchange64(&runtime->LastPrimaryAddress,
                        Args->PrimaryAddress.QuadPart);
  AdmissionScanoutRetryRecordV2(runtime, Args->PrimarySegment, surface_offset,
                                (LONG)format_code, sequence);
  InterlockedExchange64(&runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&runtime->PendingValid, 1);
  AdmissionScanoutTakeNextMpo(runtime, ADMISSION_SCANOUT_MPO_KIND_V2);
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  if (fallbackCandidateValid) {
    BOOLEAN retained;
    KeAcquireSpinLock(&runtime->LeaseLock, &oldIrql);
    if (AdmissionDisplayOutputLeaseMatches(
            &runtime->FallbackLease, &allocation->Object)) {
      retained = AdmissionDisplayOutputLeaseRetire(&fallbackCandidate)
                     ? TRUE
                     : FALSE;
    } else {
      retained = AdmissionDisplayOutputLeaseMove(
          &runtime->FallbackLease, &fallbackCandidate) ? TRUE : FALSE;
    }
    if (retained)
      runtime->FallbackAllocationToken =
          (ULONGLONG)(ULONG_PTR)Args->hAllocation;
    KeReleaseSpinLock(&runtime->LeaseLock, oldIrql);
    if (!retained) {
      if (fallbackCandidate.Active)
        (void)AdmissionDisplayOutputLeaseRetire(&fallbackCandidate);
      return STATUS_INVALID_DEVICE_STATE;
    }
  }
#endif
  return STATUS_SUCCESS;
}

/* C1: brightness registers (CAP_BRIGHTNESS only; no MMIO without it). */
_Use_decl_annotations_ NTSTATUS AdmissionScanoutBrightnessInfo(
    ADMISSION_CONTEXT *Context, APPLE_AGX_SCANOUT_BRIGHTNESS *Brightness) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);

  RtlZeroMemory(Brightness, sizeof(*Brightness));
  if (runtime == NULL ||
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
    return STATUS_DEVICE_NOT_READY;
  if (!AppleAgxScanoutBrightnessAdvertised(&runtime->Panel.Scanout))
    return STATUS_NOT_SUPPORTED;
  return AppleAgxScanoutReadBrightness(&runtime->Panel.Scanout, Brightness) ==
                 AppleAgxScanoutOk
             ? STATUS_SUCCESS
             : STATUS_DEVICE_HARDWARE_ERROR;
}

/* C1, PASSIVE_LEVEL, pool registered and nothing presented (broker READY): the
 * broker stores the level Windows set last, so the first picture has it. */
static VOID AdmissionScanoutBrightnessRestore(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime) {
  ADMISSION_BRIGHTNESS *brightness = &Context->Brightness;
  APPLE_AGX_SCANOUT_BRIGHTNESS info;
  APPLE_AGX_BRIGHTNESS_RANGE range;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;
  const ULONG enabled =
      AdmissionDeviceDword(Context, L"Wom1Brightness", 0u) == 1u ? 1u : 0u;
  ULONG level;

  InterlockedExchange(&brightness->Enabled, (LONG)enabled);
  InterlockedExchange(&brightness->Receipt.Enabled, (LONG)enabled);
  InterlockedExchange(&brightness->Receipt.SavedLevel, 0);
  InterlockedExchange(&brightness->Receipt.SavedOutcome,
                      ADMISSION_BRIGHTNESS_SUBMIT_FAILED);
  if (enabled == 0u ||
      !AppleAgxScanoutBrightnessAdvertised(&Runtime->Panel.Scanout))
    return;
  level = AdmissionDeviceDword(Context, L"Wom1BrightnessLevel", 0u);
  if (level < APPLE_AGX_BRIGHTNESS_MIN_PERCENT ||
      level > APPLE_AGX_BRIGHTNESS_MAX_PERCENT ||
      AppleAgxScanoutReadBrightness(&Runtime->Panel.Scanout, &info) !=
          AppleAgxScanoutOk)
    return;
  InterlockedExchange(&brightness->Receipt.SavedLevel, (LONG)level);
  range.MinMnits = info.MinMnits;
  range.MaxMnits = info.MaxMnits;
  if (!AppleAgxBrightnessRangeValid(&range))
    return;
  AppleAgxBrightnessRangeVisible(&range);
  if (AppleAgxScanoutQueueSetBrightness(
          &Runtime->Panel.Scanout,
          AppleAgxBrightnessPercentToMillinits(&range, (UCHAR)level),
          &sequence, &pending) == AppleAgxScanoutOk &&
      !pending)
    InterlockedExchange(&brightness->Receipt.SavedOutcome,
                        ADMISSION_BRIGHTNESS_SUBMIT_STORED);
}

/* Colour matrix measurement (Wom1ColorTest, REG_DWORD 0x00RRGGBB in percent,
 * absent or 0 = off).  It answers whether DCP takes a matrix and what it does
 * to the picture; nothing is reported to Windows from it (no gamma or colour
 * transform capability). */
#define ADMISSION_COLOR_TEST_NOT_ADVERTISED 0xffffffffu

static VOID AdmissionScanoutColorTestWrite(ADMISSION_CONTEXT *Context) {
  Context->ColorTest.Version = 1u;
  Context->ColorTest.Bytes = (ULONG)sizeof(Context->ColorTest);
  (void)AdmissionDeviceValueWrite(Context, L"Wom1ColorTestReceipt", REG_BINARY,
                                  &Context->ColorTest,
                                  sizeof(Context->ColorTest));
}

/* PASSIVE_LEVEL, broker READY: stored now, sent with the first picture. */
static VOID AdmissionScanoutColorTestStart(ADMISSION_CONTEXT *Context,
                                           ADMISSION_SCANOUT_RUNTIME *Runtime) {
  APPLE_AGX_SCANOUT_U64 matrix[APPLE_AGX_SCANOUT_COLOR_ENTRIES];

  RtlZeroMemory(&Context->ColorTest, sizeof(Context->ColorTest));
  Context->ColorTest.Requested =
      AdmissionDeviceDword(Context, L"Wom1ColorTest", 0u);
  if (!AppleAgxScanoutColorTestMatrix(Context->ColorTest.Requested, matrix))
    return;
  Context->ColorTest.StoreResult =
      AppleAgxScanoutColorAdvertised(&Runtime->Panel.Scanout)
          ? (ULONG)AppleAgxScanoutStoreColorMatrix(&Runtime->Panel.Scanout,
                                                   matrix)
          : ADMISSION_COLOR_TEST_NOT_ADVERTISED;
  Context->ColorTest.BrokerResult = Runtime->Panel.Scanout.LastBrokerResult;
  AdmissionScanoutColorTestWrite(Context);
}

static VOID AdmissionScanoutColorTestRecord(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime) {
  APPLE_AGX_SCANOUT_U32 status = 0u, answer = 0u;

  if (Context->ColorTest.Requested == 0u ||
      Context->ColorTest.StoreResult != (ULONG)AppleAgxScanoutOk)
    return;
  Context->ColorTest.StatusReads++;
  (void)AppleAgxScanoutReadColorStatus(&Runtime->Panel.Scanout,
                                       &status, &answer);
  Context->ColorTest.DcpStatus = status;
  Context->ColorTest.DcpReturn = answer;
  AdmissionScanoutColorTestWrite(Context);
}

_Use_decl_annotations_ VOID AdmissionScanoutColorTestRefresh(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  if (runtime != NULL && Context->ColorTest.DcpStatus == 0u &&
      Context->ColorTest.StatusReads < ADMISSION_COLOR_TEST_MAX_READS)
    AdmissionScanoutColorTestRecord(Context, runtime);
}

/* C1: one SET_BRIGHTNESS under the present gate (one swap outstanding at a
 * time, the broker's BUSY rule).  A swap keeps the gate until its latch
 * (ISR); a stored value or a refusal frees it at once.  A flip that meets
 * the held gate answers DEVICE_BUSY and is offered again after the latch,
 * as for a flip that meets a pending flip.  Device IRQL. */
static ULONG AdmissionScanoutBrightnessSubmitLocked(
    ADMISSION_SCANOUT_RUNTIME *runtime, ULONG Mnits) {
  APPLE_AGX_SCANOUT_RESULT result;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;

  if (runtime == NULL || !runtime->Panel.Started ||
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0 ||
      InterlockedCompareExchange(&runtime->Faulted, 0, 0) != 0)
    return ADMISSION_BRIGHTNESS_SUBMIT_FAILED;
  /* Without interrupts a swap's latch would never free the gate. */
  if (InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0)
    return ADMISSION_BRIGHTNESS_SUBMIT_BUSY;
  if (InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0)
    return ADMISSION_BRIGHTNESS_SUBMIT_BUSY;
  result = AppleAgxScanoutQueueSetBrightness(&runtime->Panel.Scanout,
                                             (APPLE_AGX_SCANOUT_U32)Mnits,
                                             &sequence, &pending);
  if (result == AppleAgxScanoutOk && pending) {
    InterlockedExchange64(&runtime->BrightnessSequence, (LONG64)sequence);
    InterlockedExchange(&runtime->BrightnessPending, 1);
    return ADMISSION_BRIGHTNESS_SUBMIT_PENDING;
  }
  InterlockedExchange(&runtime->PresentGate, 0);
  if (result == AppleAgxScanoutOk)
    return ADMISSION_BRIGHTNESS_SUBMIT_STORED;
  return result == AppleAgxScanoutBusy ? ADMISSION_BRIGHTNESS_SUBMIT_BUSY
                                       : ADMISSION_BRIGHTNESS_SUBMIT_FAILED;
}

typedef struct _ADMISSION_SCANOUT_BRIGHTNESS_ARGS {
  ADMISSION_SCANOUT_RUNTIME *Runtime;
  ULONG Mnits;
  ULONG Outcome;
} ADMISSION_SCANOUT_BRIGHTNESS_ARGS;

_Use_decl_annotations_ static BOOLEAN AdmissionScanoutBrightnessSync(
    PVOID Opaque) {
  ADMISSION_SCANOUT_BRIGHTNESS_ARGS *args = Opaque;
  args->Outcome =
      AdmissionScanoutBrightnessSubmitLocked(args->Runtime, args->Mnits);
  return TRUE;
}

/* Serialized with the interrupt: the latch cannot come before the pending
 * swap is recorded. */
_Use_decl_annotations_ ULONG AdmissionScanoutBrightnessSubmit(
    ADMISSION_CONTEXT *Context, ULONG Mnits) {
  ADMISSION_SCANOUT_BRIGHTNESS_ARGS args;
  BOOLEAN done = FALSE;
  args.Runtime = AdmissionScanoutGet(Context);
  args.Mnits = Mnits;
  args.Outcome = ADMISSION_BRIGHTNESS_SUBMIT_FAILED;
  if (args.Runtime == NULL ||
      !NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutBrightnessSync,
          &args, 0u, &done)) ||
      !done)
    return ADMISSION_BRIGHTNESS_SUBMIT_FAILED;
  return args.Outcome;
}

_Use_decl_annotations_ ULONG AdmissionScanoutBrightnessTakeOutcome(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime == NULL
             ? ADMISSION_BRIGHTNESS_SWAP_NONE
             : (ULONG)InterlockedExchange(&runtime->BrightnessOutcome,
                                          ADMISSION_BRIGHTNESS_SWAP_NONE);
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutPresentGateFree(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL &&
                 InterlockedCompareExchange(&runtime->PresentGate, 0, 0) == 0
             ? TRUE
             : FALSE;
}

/* All timeline and receipt writes are serialized at the adapter's DIRQL.
 * TimerLock only serializes PASSIVE/DPC timer scheduling and teardown;
 * the ISR never acquires it. First32 receipts are immutable, last32 roll. */
static BOOLEAN AdmissionScanoutDisplayWakeAsked(
    ADMISSION_SCANOUT_RUNTIME *Runtime);
static BOOLEAN AdmissionScanoutDisplayWorkQueue(
    ADMISSION_SCANOUT_RUNTIME *Runtime);

/* ---- RQ-1: a swap that fails after acceptance is retried, not fatal ----
 * (investigation/analysis/RQ-1-scanout-failed-swap-retry.md).  The broker
 * reports it as IRQ_ERROR with RESULT != OK and RECEIPT == the pending
 * sequence (m1n1 complete_present / fail_latch).  The flip's PresentIds stay
 * pending and the present gate stays held, so a Set3 meanwhile merges into
 * the HOLD-1 set or answers DEVICE_BUSY.  Device IRQL (ISR) only. */
static VOID AdmissionScanoutRetryRecordV3(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                          const APPLE_AGX_SCANOUT_LAYER *Records,
                                          ULONG Count, APPLE_AGX_SCANOUT_U64 Sequence) {
  ULONG index;
  for (index = 0u; index < Count && index < 2u; ++index)
    Runtime->RetryRecords[index] = Records[index];
  Runtime->RetryCount = Count;
  InterlockedExchange(&Runtime->RetryKind, ADMISSION_SCANOUT_RETRY_V3);
  InterlockedExchange(&Runtime->RetryTries, 0);
  InterlockedExchange64(&Runtime->RetrySequence, (LONG64)Sequence);
}

static VOID AdmissionScanoutRetryRecordV2(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                          ULONG Segment, ULONGLONG Offset,
                                          LONG Format,
                                          APPLE_AGX_SCANOUT_U64 Sequence) {
  Runtime->RetrySegment = Segment;
  Runtime->RetryOffset = Offset;
  Runtime->RetryFormat = Format;
  InterlockedExchange(&Runtime->RetryKind, ADMISSION_SCANOUT_RETRY_V2);
  InterlockedExchange(&Runtime->RetryTries, 0);
  InterlockedExchange64(&Runtime->RetrySequence, (LONG64)Sequence);
}

/* ---- A hidden source (EXP3273) ----
 * DxgkDdiSetVidPnSourceVisibility: hidden, the source's primary is not
 * scanned; vertical syncs go on.  dxgkrnl flips a hidden source (the first
 * present after a wake came 12 ms after the commit, before any visibility
 * call) and waits for that flip, so it is reported, not only accepted. */
static VOID AdmissionScanoutDropHeld(ADMISSION_SCANOUT_RUNTIME *Runtime) {
  InterlockedExchange(&Runtime->HeldCount, 0);
  InterlockedExchange(&Runtime->HeldRestored, 0);
  Runtime->Panel.DeferredValid = APPLE_AGX_SCANOUT_FALSE;
  Runtime->HeldAllocation[0] = NULL;
  Runtime->HeldAllocation[1] = NULL;
}

/* The flip completes at the next vsync: its PresentIds as a plane-off does,
 * without any its address.  Completion NULL: the identity tagged by the
 * caller.  FALSE: an earlier report is still due, nothing changed. */
static BOOLEAN AdmissionScanoutCompleteHidden(
    ADMISSION_CONTEXT *Context, ADMISSION_SCANOUT_RUNTIME *Runtime,
    const ADMISSION_MPO_COMPLETION *Completion, LONG64 Address) {
  ULONG index;
  ULONG count = Completion != NULL
                    ? Completion->Count
                    : (ULONG)InterlockedCompareExchange(&Runtime->NextMpoCount,
                                                        0, 0);
  if (count > 2u)
    count = 2u;
  if (count != 0u &&
      InterlockedCompareExchange(&Runtime->PlaneOffPending, 0, 0) != 0) {
    InterlockedIncrement(&Context->HiddenSource.HiddenBusy);
    return FALSE;
  }
  InterlockedIncrement(&Context->HiddenSource.HiddenFlips);
  /* The address vertical syncs name from now on; an older one waiting is
   * superseded, as by a newer flip on the panel. */
  InterlockedExchange64(&Runtime->HiddenPrimaryAddress, Address);
  /* No latch yet since the start: vertical syncs begin here, not at it. */
  if (!Runtime->Timeline.ActiveValid) {
    AppleAgxVsyncAnchor(&Runtime->Timeline, (ULONGLONG)Address,
                        AdmissionScanoutTime100ns());
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  }
  if (count == 0u)
    return TRUE;
  for (index = 0u; index < count; ++index) {
    InterlockedExchange(&Runtime->PlaneOffLayer[index],
                        Completion != NULL
                            ? (LONG)Completion->LayerIndex[index]
                            : InterlockedExchange(&Runtime->NextMpoLayer[index],
                                                  0));
    InterlockedExchange64(
        &Runtime->PlaneOffPresentId[index],
        Completion != NULL
            ? (LONG64)Completion->PresentId[index]
            : InterlockedExchange64(&Runtime->NextMpoPresentId[index], 0));
  }
  if (Completion == NULL)
    InterlockedExchange(&Runtime->NextMpoCount, 0);
  InterlockedExchange(&Runtime->PlaneOffCount, (LONG)count);
  InterlockedExchange(&Runtime->PlaneOffPending, 1);
  return TRUE;
}

/* PresentGate held: the black surface goes out. */
static VOID AdmissionScanoutQueueBlack(ADMISSION_CONTEXT *Context,
                                       ADMISSION_SCANOUT_RUNTIME *Runtime) {
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_FIXED_PANEL_RESULT result = AppleAgxFixedPanelQueueBlack(
      &Runtime->Panel, Runtime->BlackOffset, &sequence);
  if (result != AppleAgxFixedPanelOk) {
    if (result != AppleAgxFixedPanelPresentPending) {
      InterlockedIncrement(&Context->HiddenSource.BlackFailures);
      InterlockedIncrement(&Runtime->BlackTries);
    }
    InterlockedExchange(&Runtime->PresentGate, 0);
    return;
  }
  InterlockedIncrement(&Context->HiddenSource.BlackSwaps);
  InterlockedExchange64(&Runtime->BlackSequence, (LONG64)sequence);
  InterlockedExchange(&Runtime->BlackShown, 1);
  InterlockedExchange(&Runtime->BlackSwap, 1);
}

/* PresentGate held: the picture held for the source goes out.  Its flip was
 * reported while hidden, so its latch reports an address only.  Of two planes
 * only the primary: SetVidPnSourceVisibility(TRUE) enables no other (Learn,
 * "Multiplane overlay VidPN presentation").  Shown without that call, the
 * flip's own planes. */
static VOID AdmissionScanoutQueueHeld(ADMISSION_CONTEXT *Context,
                                      ADMISSION_SCANOUT_RUNTIME *Runtime) {
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 offset = 0ULL;
  LONG count = InterlockedCompareExchange(&Runtime->HeldCount, 0, 0);
  const BOOLEAN restored =
      InterlockedCompareExchange(&Runtime->HeldRestored, 0, 0) != 0 ? TRUE
                                                                    : FALSE;
  const BOOLEAN visible = Runtime->Panel.Visible ? TRUE : FALSE;
  const LONG format =
      InterlockedCompareExchange(&Runtime->DeferredFormat, 0, 0);
  const LONG64 address =
      count != 0 ? Runtime->HeldPrimaryAddress
                 : InterlockedCompareExchange64(
                       &Runtime->DeferredPrimaryAddress, 0, 0);
  BOOLEAN queued = FALSE, busy = FALSE;

  InterlockedExchange64(&Runtime->PendingPhysicalAddress, address);
  InterlockedExchange64(&Runtime->PendingQueuedTime100ns,
                        (LONG64)AdmissionScanoutTime100ns());
  if (count == 2 &&
      InterlockedCompareExchange(&Runtime->ForcedShow, 0, 0) == 0) {
    APPLE_AGX_SCANOUT_LAYER primary;
    if (AdmissionScanoutPrimaryRecord(Context, &primary))
      Runtime->HeldRecords[0] = primary;
    RtlZeroMemory(&Context->MpoPlanes[1], sizeof(Context->MpoPlanes[1]));
    InterlockedExchange(&Runtime->HeldCount, 1);
    count = 1;
  }
  if (count != 0) {
    APPLE_AGX_SCANOUT_RESULT result = AppleAgxScanoutQueueCommitLayers(
        &Runtime->Panel.Scanout, Runtime->HeldRecords,
        (APPLE_AGX_SCANOUT_U32)count, &sequence);
    queued = result == AppleAgxScanoutOk ? TRUE : FALSE;
    busy = result == AppleAgxScanoutBusy ? TRUE : FALSE;
  } else if (AppleAgxFixedPanelTakeDeferred(&Runtime->Panel, &offset) &&
             /* rc110: the deferred primary keeps the format it came with. */
             AppleAgxFixedPanelSetPresentFormat(
                 &Runtime->Panel, (APPLE_AGX_SCANOUT_U32)format) ==
                 AppleAgxFixedPanelOk) {
    APPLE_AGX_FIXED_PANEL_RESULT result = AppleAgxFixedPanelQueuePresent(
        &Runtime->Panel, APPLE_AGX_FIXED_PANEL_SEGMENT_ID, offset, &sequence);
    queued = result == AppleAgxFixedPanelOk ? TRUE : FALSE;
    busy = result == AppleAgxFixedPanelPresentPending ? TRUE : FALSE;
  }
  if (queued)
    InterlockedExchange(&Runtime->DisplayOwesBlack, 0);
  if (!queued) {
    InterlockedExchange64(&Runtime->PendingPhysicalAddress, 0);
    if (busy && count == 0) {
      Runtime->Panel.DeferredOffset = offset;
      Runtime->Panel.DeferredValid = APPLE_AGX_SCANOUT_TRUE;
    } else if (!busy) {
      InterlockedIncrement(&Context->HiddenSource.HeldFailures);
      AdmissionScanoutDropHeld(Runtime);
    }
    InterlockedExchange(&Runtime->PresentGate, 0);
    return;
  }
  if (count != 0) {
    if (count == 2)
      InterlockedExchange(&Runtime->Slot1Shown, 1);
    Runtime->LastAllocation = restored ? Runtime->HeldAllocation[0] : NULL;
    AdmissionScanoutRetryRecordV3(Runtime, Runtime->HeldRecords, (ULONG)count,
                                  sequence);
  } else {
    Runtime->LastAllocation = Runtime->HeldAllocation[0];
    AdmissionScanoutRetryRecordV2(Runtime, APPLE_AGX_FIXED_PANEL_SEGMENT_ID,
                                  offset, format, sequence);
  }
  InterlockedExchange64(&Runtime->LastPrimaryAddress, address);
  InterlockedExchange(&Runtime->BlackShown, 0);
  AdmissionScanoutDropHeld(Runtime);
  if (visible) {
    InterlockedIncrement(&Context->HiddenSource.HeldShown);
  } else {
    InterlockedIncrement(&Context->Mpo.Slot1Retires);
    if (restored)
      RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
  }
  InterlockedExchange(&Runtime->PendingMpoCount, 0);
  InterlockedExchange(&Runtime->PendingMpoKind,
                      count == 2   ? ADMISSION_SCANOUT_MPO_KIND_TWO_LAYERS
                      : count == 1 ? ADMISSION_SCANOUT_MPO_KIND_REMOVAL
                                   : ADMISSION_SCANOUT_MPO_KIND_V2);
  InterlockedExchange64(&Runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&Runtime->PendingValid, 1);
}

/* A flip after a source mode commit asks for a picture; the first one starts
 * the wait for the visibility call.  <= device IRQL. */
static VOID AdmissionScanoutNoteHiddenFlip(ADMISSION_CONTEXT *Context,
                                           ADMISSION_SCANOUT_RUNTIME *Runtime) {
  if (InterlockedCompareExchange(&Runtime->HiddenCommit, 0, 0) == 0 ||
      InterlockedCompareExchange64(&Runtime->HiddenFlipTime,
                                   (LONG64)AdmissionScanoutTime100ns(), 0) != 0)
    return;
  /* The timer needs <= DISPATCH_LEVEL, and dxgkrnl may switch vertical syncs
   * off as soon as this flip is reported. */
  (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
}

static BOOLEAN AdmissionScanoutShowDue(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                       ULONGLONG *Due) {
  const LONG64 flip =
      InterlockedCompareExchange64(&Runtime->HiddenFlipTime, 0, 0);
  /* A dark panel shows nothing; lighting it looks here again. */
  if (flip == 0 || Runtime->Panel.Visible || Runtime->ShowDelay100ns == 0ULL ||
      InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0 ||
      InterlockedCompareExchange(&Runtime->HiddenCommit, 0, 0) == 0)
    return FALSE;
  *Due = (ULONGLONG)flip + Runtime->ShowDelay100ns;
  return TRUE;
}

/* Device IRQL, from the tick.  A deliberate departure: the source is shown
 * without SetVidPnSourceVisibility(TRUE).  Its picture was programmed by
 * dxgkrnl after the commit, so nothing old is scanned. */
static VOID AdmissionScanoutShowOverdue(ADMISSION_CONTEXT *Context,
                                        ADMISSION_SCANOUT_RUNTIME *Runtime,
                                        ULONGLONG Now) {
  ULONGLONG due;
  if (!AdmissionScanoutShowDue(Runtime, &due) || Now < due)
    return;
  if (!Context->DisplayActive ||
      (InterlockedCompareExchange(&Runtime->HeldCount, 0, 0) == 0 &&
       !Runtime->Panel.DeferredValid)) {
    /* Switched off or gone since: the next flip starts the wait again. */
    InterlockedExchange64(&Runtime->HiddenFlipTime, 0);
    return;
  }
  (void)AppleAgxFixedPanelSetVisible(&Runtime->Panel, 0u,
                                     APPLE_AGX_SCANOUT_TRUE);
  InterlockedExchange(&Context->HiddenSource.LastShowWaitMs,
                      (LONG)((Now - (due - Runtime->ShowDelay100ns)) / 10000ULL));
  InterlockedExchange64(&Runtime->HiddenFlipTime, 0);
  InterlockedExchange(&Runtime->HiddenCommit, 0);
  InterlockedExchange(&Runtime->ForcedShow, 1);
  Context->SourceVisible = TRUE;
  InterlockedIncrement(&Context->HiddenSource.ForcedShows);
  /* The flip's own publish was less than a second ago and nothing need follow
   * on a still screen: this one is due at once. */
  InterlockedExchange64(&Context->MpoPublishTime100ns, 0);
  AdmissionQueueMpoPublish(Context);
}

/* What the panel owes: black under a hidden source, the held picture under a
 * visible one.  Called after every change of either and whenever a swap frees
 * PresentGate, so nothing waits for another DDI call.  Device IRQL. */
static VOID AdmissionScanoutSettle(ADMISSION_CONTEXT *Context,
                                   ADMISSION_SCANOUT_RUNTIME *Runtime) {
  const BOOLEAN visible = Runtime->Panel.Visible ? TRUE : FALSE;
  BOOLEAN removal = FALSE;
  BOOLEAN black = FALSE;
  if (InterlockedCompareExchange(&Runtime->IrqEnabled, 0, 0) == 0 ||
      InterlockedCompareExchange(&Runtime->Stopping, 0, 0) != 0 ||
      InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0 ||
      !Runtime->Panel.Committed)
    return;
  if (visible) {
    if (InterlockedCompareExchange(&Runtime->HeldCount, 0, 0) == 0 &&
        !Runtime->Panel.DeferredValid) {
      if (InterlockedCompareExchange(&Runtime->DisplayOwesBlack, 0, 0) == 0 ||
          InterlockedCompareExchange(&Runtime->BlackShown, 0, 0) != 0 ||
          InterlockedCompareExchange(&Runtime->BlackTries, 0, 0) >=
              ADMISSION_SCANOUT_BLACK_TRIES)
        return;
      black = TRUE;
    }
  } else if (!Runtime->BlackReady ||
             InterlockedCompareExchange(&Runtime->BlackShown, 0, 0) != 0) {
    return;
  } else if (InterlockedCompareExchange(&Runtime->BlackTries, 0, 0) >=
             ADMISSION_SCANOUT_BLACK_TRIES) {
    /* No black: at least slot 1 goes, by the held picture's primary. */
    if (InterlockedCompareExchange(&Runtime->Slot1Shown, 0, 0) == 0 ||
        InterlockedCompareExchange(&Runtime->HeldCount, 0, 0) == 0)
      return;
    removal = TRUE;
  }
  if (InterlockedCompareExchange(&Runtime->PresentGate, 1, 0) != 0)
    return;
  if (removal || (visible && !black))
    AdmissionScanoutQueueHeld(Context, Runtime);
  else
    AdmissionScanoutQueueBlack(Context, Runtime);
}

_Use_decl_annotations_ static BOOLEAN AdmissionScanoutSettleSync(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  AdmissionScanoutSettle(runtime->Adapter, runtime);
  return TRUE;
}

/* Unless a newer picture is held already, the one leaving the panel is kept:
 * dxgkrnl may show the source again without programming it.  Of two planes the
 * primary is kept.  AdmissionScanoutForget drops it when its memory goes.
 * Device IRQL. */
static VOID AdmissionScanoutKeepShown(ADMISSION_CONTEXT *context,
                                      ADMISSION_SCANOUT_RUNTIME *runtime) {
  const LONG kind = InterlockedCompareExchange(&runtime->RetryKind, 0, 0);
  const LONG64 address =
      InterlockedCompareExchange64(&runtime->LastPrimaryAddress, 0, 0);
  if (InterlockedCompareExchange(&runtime->BlackShown, 0, 0) == 0 &&
      InterlockedCompareExchange(&runtime->HeldCount, 0, 0) == 0 &&
      !runtime->Panel.DeferredValid && kind != ADMISSION_SCANOUT_RETRY_NONE &&
      address != 0) {
    if (kind == ADMISSION_SCANOUT_RETRY_V3) {
      if (runtime->RetryCount != 2u ||
          !AdmissionScanoutPrimaryRecord(context, &runtime->HeldRecords[0]))
        runtime->HeldRecords[0] = runtime->RetryRecords[0];
      runtime->HeldPrimaryAddress = address;
      runtime->HeldAllocation[0] = context->MpoPlanes[0].hAllocation;
      runtime->HeldAllocation[1] = context->MpoPlanes[1].hAllocation;
      InterlockedExchange(&runtime->HeldCount, 1);
    } else {
      runtime->Panel.DeferredOffset = runtime->RetryOffset;
      runtime->HeldAllocation[0] = runtime->LastAllocation;
      InterlockedExchange(&runtime->DeferredFormat, runtime->RetryFormat);
      InterlockedExchange64(&runtime->DeferredPrimaryAddress, address);
      runtime->Panel.DeferredValid = APPLE_AGX_SCANOUT_TRUE;
    }
    InterlockedExchange(&runtime->HeldRestored, 1);
  }
}

/* The hide, serialized with the ISR.  A dark panel shows no picture; the last
 * one was kept when it went dark. */
_Use_decl_annotations_ static BOOLEAN AdmissionScanoutHideSync(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  ADMISSION_CONTEXT *context;
  if (runtime == NULL)
    return FALSE;
  context = runtime->Adapter;
  InterlockedExchange(&runtime->BlackTries, 0);
  if (InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) == 0)
    AdmissionScanoutKeepShown(context, runtime);
  AdmissionScanoutSettle(context, runtime);
  return TRUE;
}

static BOOLEAN AdmissionScanoutHideDone(ADMISSION_SCANOUT_RUNTIME *Runtime) {
  if (!Runtime->Panel.Committed ||
      InterlockedCompareExchange(&Runtime->IrqEnabled, 0, 0) == 0 ||
      InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0 ||
      InterlockedCompareExchange(&Runtime->Stopping, 0, 0) != 0)
    return TRUE;
  if (InterlockedCompareExchange(&Runtime->BlackSwap, 0, 0) != 0)
    return FALSE;
  if (InterlockedCompareExchange(&Runtime->BlackShown, 0, 0) != 0)
    return TRUE;
  if (InterlockedCompareExchange(&Runtime->BlackTries, 0, 0) <
      ADMISSION_SCANOUT_BLACK_TRIES)
    return FALSE;
  /* No black: until slot 1 is off or its removal failed too. */
  return InterlockedCompareExchange(&Runtime->Slot1Shown, 0, 0) == 0 ||
                 (InterlockedCompareExchange(&Runtime->HeldCount, 0, 0) == 0 &&
                  InterlockedCompareExchange(&Runtime->PresentGate, 0, 0) == 0)
             ? TRUE
             : FALSE;
}

/* PASSIVE_LEVEL.  Returns once DCP has left the old surfaces (bounded):
 * dxgkrnl may reuse them as soon as the DDI returns. */
static VOID AdmissionScanoutHide(ADMISSION_CONTEXT *Context,
                                 ADMISSION_SCANOUT_RUNTIME *Runtime) {
  LARGE_INTEGER interval;
  BOOLEAN done = FALSE;
  ULONGLONG deadline;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutHideSync, Runtime,
          0u, &done)) ||
      !done)
    return;
  /* A 1 ms sleep lasts up to a clock tick (15.6 ms): the clock decides. */
  deadline = AdmissionScanoutTime100ns() +
             ADMISSION_SCANOUT_BLACK_WAIT_MS * 10000ULL;
  interval.QuadPart = -10000LL;
  while (!AdmissionScanoutHideDone(Runtime)) {
    if (AdmissionScanoutTime100ns() >= deadline) {
      InterlockedIncrement(&Context->HiddenSource.BlackTimeouts);
      return;
    }
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
  }
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueueDeferred(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  BOOLEAN done = FALSE;
  if (runtime == NULL)
    return STATUS_SUCCESS;
  return Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionScanoutSettleSync, runtime, 0u,
      &done);
}

typedef struct _ADMISSION_SCANOUT_FORGET_ARGS {
  ADMISSION_SCANOUT_RUNTIME *Runtime;
  HANDLE Allocation;
  BOOLEAN Destroyed;
} ADMISSION_SCANOUT_FORGET_ARGS;

/* Serialized with the vertical tick and the latch, which send the held
 * picture. */
_Use_decl_annotations_ static BOOLEAN AdmissionScanoutForgetSync(PVOID Opaque) {
  const ADMISSION_SCANOUT_FORGET_ARGS *args = Opaque;
  ADMISSION_SCANOUT_RUNTIME *runtime = args->Runtime;
  ADMISSION_CONTEXT *context = runtime->Adapter;
  const BOOLEAN planes =
      context->MpoPlanes[0].hAllocation == args->Allocation ||
              context->MpoPlanes[1].hAllocation == args->Allocation
          ? TRUE
          : FALSE;
  const BOOLEAN layers =
      InterlockedCompareExchange(&runtime->HeldCount, 0, 0) != 0 ? TRUE : FALSE;
  const BOOLEAN restored =
      InterlockedCompareExchange(&runtime->HeldRestored, 0, 0) != 0 ? TRUE
                                                                    : FALSE;
  if (!layers && !runtime->Panel.DeferredValid) {
    /* Destroyed on the panel: the next hide must not keep it for a show. */
    if (args->Destroyed &&
        (runtime->LastAllocation == args->Allocation ||
         (planes && InterlockedCompareExchange(&runtime->RetryKind, 0, 0) ==
                        ADMISSION_SCANOUT_RETRY_V3)))
      InterlockedExchange64(&runtime->LastPrimaryAddress, 0);
    return TRUE;
  }
  /* dxgkrnl programs a moved primary again; one it never programmed since
   * the hide has no such promise. */
  if (!args->Destroyed && !restored)
    return TRUE;
  if (runtime->HeldAllocation[0] != args->Allocation &&
      runtime->HeldAllocation[1] != args->Allocation &&
      (!layers || restored || !planes))
    return TRUE;
  AdmissionScanoutDropHeld(runtime);
  InterlockedIncrement(&context->HiddenSource.HeldDropped);
  return TRUE;
}

/* PASSIVE_LEVEL (DxgkDdiDestroyAllocation, DxgkDdiBuildPagingBuffer).  A
 * picture already sent is not taken back: dxgkrnl ends or moves a surface on
 * the panel only after it was hidden or replaced, as without a held one. */
_Use_decl_annotations_ VOID AdmissionScanoutForget(ADMISSION_CONTEXT *Context,
                                                   HANDLE Allocation,
                                                   BOOLEAN Destroyed) {
  ADMISSION_SCANOUT_FORGET_ARGS args;
  BOOLEAN done = FALSE;
  args.Runtime = AdmissionScanoutGet(Context);
  args.Allocation = Allocation;
  args.Destroyed = Destroyed;
  if (args.Runtime == NULL || Allocation == NULL)
    return;
  /* Every paging copy comes here; only a restored picture concerns it. */
  if (!Destroyed &&
      InterlockedCompareExchange(&args.Runtime->HeldRestored, 0, 0) == 0)
    return;
  /* Refused, no interrupt runs either. */
  if (!NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutForgetSync, &args,
          0u, &done)))
    (void)AdmissionScanoutForgetSync(&args);
}

/* IRQ_ERROR.  TRUE when it was the recorded asynchronous submission failing
 * (now armed for a retry); FALSE when the caller keeps today's fail-closed
 * path (a PASSIVE start/retire present, or a lost transport). */
static BOOLEAN AdmissionScanoutSwapError(ADMISSION_CONTEXT *Context,
                                         ADMISSION_SCANOUT_RUNTIME *Runtime) {
  APPLE_AGX_SCANOUT_U64 failed = 0ULL;
  APPLE_AGX_SCANOUT_U32 broker = 0u;
  APPLE_AGX_SCANOUT_RESULT result;
  if (InterlockedCompareExchange(&Runtime->BlackSwap, 0, 0) != 0) {
    /* The black swap holds the gate.  Failed: offered again by the next
     * vertical tick, at most ADMISSION_SCANOUT_BLACK_TRIES times. */
    result = AppleAgxScanoutTakePresentFailure(&Runtime->Panel.Scanout,
                                               &failed, &broker);
    if (result == AppleAgxScanoutOk &&
        failed == (APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
                      &Runtime->BlackSequence, 0, 0)) {
      InterlockedIncrement(&Context->HiddenSource.BlackFailures);
      InterlockedIncrement(&Runtime->BlackTries);
      InterlockedExchange(&Runtime->BlackShown, 0);
      InterlockedExchange(&Runtime->BlackSwap, 0);
      InterlockedExchange(&Runtime->PresentGate, 0);
      return TRUE;
    }
    if (result != AppleAgxScanoutNoInterrupt)
      return FALSE;
    InterlockedIncrement(&Context->Mpo.ForeignErrors);
    return TRUE;
  }
  if (InterlockedCompareExchange(&Runtime->BrightnessPending, 0, 0) != 0) {
    /* C1: the brightness swap holds the gate.  Failed: the panel keeps its
     * picture and level, and the next picture carries the new one. */
    result = AppleAgxScanoutTakePresentFailure(&Runtime->Panel.Scanout,
                                               &failed, &broker);
    if (result == AppleAgxScanoutOk &&
        failed == (APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
                      &Runtime->BrightnessSequence, 0, 0)) {
      InterlockedExchange64(&Runtime->BrightnessSequence, 0);
      InterlockedExchange(&Runtime->BrightnessPending, 0);
      InterlockedExchange(&Runtime->BrightnessOutcome,
                          ADMISSION_BRIGHTNESS_SWAP_FAILED);
      InterlockedExchange(&Runtime->PresentGate, 0);
      return TRUE;
    }
    if (result != AppleAgxScanoutNoInterrupt)
      return FALSE;
    InterlockedIncrement(&Context->Mpo.ForeignErrors);
    return TRUE;
  }
  if (InterlockedCompareExchange(&Runtime->DisplaySwap, 0, 0) ==
      (LONG)ADMISSION_DISPLAY_POWER_SWAP_PENDING) {
    /* The blank swap holds the gate, so no flip is outstanding.  Failed: the
     * broker is ON again and lights the panel; never retried as a flip. */
    result = AppleAgxScanoutTakePresentFailure(&Runtime->Panel.Scanout,
                                               &failed, &broker);
    if (result == AppleAgxScanoutOk &&
        failed == (APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
                      &Runtime->DisplaySwapSequence, 0, 0)) {
      InterlockedExchange(&Runtime->DisplaySwap,
                          (LONG)ADMISSION_DISPLAY_POWER_SWAP_FAILED);
      InterlockedExchange(&Runtime->PresentGate, 0);
      return TRUE;
    }
    if (result != AppleAgxScanoutNoInterrupt)
      return FALSE;
    InterlockedIncrement(&Context->Mpo.ForeignErrors);
    return TRUE;
  }
  if (InterlockedCompareExchange(&Runtime->PendingValid, 0, 0) == 0) {
    /* No present outstanding: a RELEASE failure or a stale error. */
    InterlockedIncrement(&Context->Mpo.ForeignErrors);
    return TRUE;
  }
  result = AppleAgxScanoutTakePresentFailure(&Runtime->Panel.Scanout, &failed,
                                             &broker);
  if (result == AppleAgxScanoutNoInterrupt) {
    InterlockedIncrement(&Context->Mpo.ForeignErrors);
    return TRUE;
  }
  if (result != AppleAgxScanoutOk ||
      failed != (APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
                    &Runtime->PendingSequence, 0, 0) ||
      failed != (APPLE_AGX_SCANOUT_U64)InterlockedCompareExchange64(
                    &Runtime->RetrySequence, 0, 0) ||
      InterlockedCompareExchange(&Runtime->RetryKind, 0, 0) ==
          ADMISSION_SCANOUT_RETRY_NONE)
    return FALSE;
  InterlockedIncrement(&Context->Mpo.SwapFailures);
  InterlockedExchange(&Context->Mpo.LastSwapFailureResult, (LONG)broker);
  InterlockedExchange(&Runtime->PendingValid, 0);
  InterlockedExchange64(&Runtime->PendingSequence, 0);
  InterlockedExchange(&Runtime->RetryArmed, 1);
  return TRUE;
}

/* Vertical tick with a retry armed: one re-submission per vsync; after
 * ADMISSION_SCANOUT_RETRY_TRIES the flip's PresentIds are reported at this
 * vsync as its latch would have (architect 2026-11-12, as Asahi completes a
 * failed swap with a fake vblank) and the gate is released. */
static VOID AdmissionScanoutSwapRetry(ADMISSION_CONTEXT *Context,
                                      ADMISSION_SCANOUT_RUNTIME *Runtime,
                                      ULONGLONG Now) {
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_RESULT result = AppleAgxScanoutBusy;
  ULONG index;
  LONG count;
  if (InterlockedCompareExchange(&Runtime->Stopping, 0, 0) != 0)
    return;
  /* A source hidden meanwhile gets no old picture: reported at once. */
  if (!Runtime->Panel.Visible ||
      InterlockedCompareExchange(&Runtime->RetryTries, 0, 0) >=
          ADMISSION_SCANOUT_RETRY_TRIES) {
    if (InterlockedCompareExchange(&Runtime->PlaneOffPending, 0, 0) != 0)
      return; /* a plane-off report is still due: next tick */
    count = InterlockedExchange(&Runtime->PendingMpoCount, 0);
    for (index = 0u; index < 2u; ++index) {
      InterlockedExchange(&Runtime->PlaneOffLayer[index],
                          InterlockedExchange(&Runtime->PendingMpoLayer[index], 0));
      InterlockedExchange64(
          &Runtime->PlaneOffPresentId[index],
          InterlockedExchange64(&Runtime->PendingMpoPresentId[index], 0));
    }
    InterlockedExchange(&Runtime->PendingMpoKind, ADMISSION_SCANOUT_MPO_KIND_V2);
    InterlockedExchange64(&Runtime->PendingPhysicalAddress, 0);
    InterlockedExchange64(&Runtime->PendingQueuedTime100ns, 0);
    if (count > 0) {
      InterlockedExchange(&Runtime->PlaneOffCount, count);
      InterlockedExchange(&Runtime->PlaneOffPending, 1);
    }
    InterlockedExchange(&Runtime->RetryArmed, 0);
    InterlockedExchange(&Runtime->RetryTries, 0);
    InterlockedExchange(&Runtime->RetryKind, ADMISSION_SCANOUT_RETRY_NONE);
    InterlockedExchange64(&Runtime->RetrySequence, 0);
    InterlockedIncrement(&Context->Mpo.SwapRetryExhaustedReported);
    InterlockedExchange(&Runtime->PresentGate, 0);
    return;
  }
  InterlockedIncrement(&Runtime->RetryTries);
  InterlockedIncrement(&Context->Mpo.SwapRetries);
  if (InterlockedCompareExchange(&Runtime->RetryKind, 0, 0) ==
      ADMISSION_SCANOUT_RETRY_V3) {
    result = AppleAgxScanoutQueueCommitLayers(&Runtime->Panel.Scanout,
                                              Runtime->RetryRecords,
                                              Runtime->RetryCount, &sequence);
  } else if (AppleAgxFixedPanelSetPresentFormat(
                 &Runtime->Panel, (APPLE_AGX_SCANOUT_U32)Runtime->RetryFormat) ==
                 AppleAgxFixedPanelOk &&
             AppleAgxFixedPanelQueuePresent(&Runtime->Panel,
                                            Runtime->RetrySegment,
                                            Runtime->RetryOffset,
                                            &sequence) == AppleAgxFixedPanelOk) {
    result = AppleAgxScanoutOk;
  }
  if (result != AppleAgxScanoutOk)
    return; /* counted as a try; the next tick tries again */
  InterlockedExchange(&Runtime->BlackShown, 0);
  InterlockedExchange64(&Runtime->RetrySequence, (LONG64)sequence);
  InterlockedExchange64(&Runtime->PendingQueuedTime100ns, (LONG64)Now);
  InterlockedExchange64(&Runtime->PendingSequence, (LONG64)sequence);
  InterlockedExchange(&Runtime->PendingValid, 1);
  InterlockedExchange(&Runtime->RetryArmed, 0);
}

/* EXP1106: a period's tick is armed this long after its predicted vblank,
 * so the hardware latch of that vblank (which re-anchors the grid) arrives
 * first and the period gets one vsync, not a tick and then a latch. */
#define ADMISSION_SCANOUT_TICK_MARGIN_100NS 5000ULL

static ULONGLONG AdmissionScanoutTime100ns(void) {
  ULONGLONG qpc = 0ULL;
  return KeQueryInterruptTimePrecise(&qpc);
}

static VOID AdmissionScanoutVsyncRecord(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                      ULONG Kind, NTSTATUS Status) {
  APPLE_AGX_VSYNC_QUERY *q = &Runtime->VsyncReceipt;
  APPLE_AGX_VSYNC_EVENT *e;
  ULONGLONG n = q->EventCount;
  if (n == APPLE_AGX_VSYNC_MAX)
    return;
  e = &q->Events[n < 32ULL ? (ULONG)n : 32u + (ULONG)((n - 32ULL) % 32ULL)];
  RtlZeroMemory(e, sizeof(*e));
  e->Sequence = n + 1ULL;
  /* Kind 8 is emitted retrospectively at the matched latch, so all ring
   * writes remain serialized at DIRQL. Its timestamp is queue entry, not
   * event insertion time; PendingSequence/Address identify the same flip. */
  e->Time100ns = Kind == 8u ? (ULONGLONG)InterlockedCompareExchange64(
      &Runtime->PendingQueuedTime100ns, 0, 0) : AdmissionScanoutTime100ns();
  e->Period = Runtime->Timeline.LastPeriod;
  e->PendingSequence = (ULONGLONG)InterlockedCompareExchange64(
      &Runtime->PendingSequence, 0, 0);
  e->PendingAddress = (ULONGLONG)InterlockedCompareExchange64(
      &Runtime->PendingPhysicalAddress, 0, 0);
  e->ActiveSequence = Runtime->Timeline.ActiveSequence;
  e->ActiveAddress = Runtime->Timeline.ActiveAddress;
  e->NotifyOrdinal = q->NotifyCount;
  e->Kind = Kind;
  e->Enabled = Runtime->Timeline.Enabled;
  e->Status = (ULONG)Status;
  e->Irql = KeGetCurrentIrql();
  q->EventCount = n + 1ULL;
}

static BOOLEAN AdmissionScanoutProcessInterrupt(ADMISSION_CONTEXT *Context,
                                               BOOLEAN VerticalTick) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  APPLE_AGX_SCANOUT_U32 irq_status = 0u;
  APPLE_AGX_SCANOUT_U64 latched_sequence = 0ULL;
  APPLE_AGX_SCANOUT_RESULT result;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  LONG64 pending_sequence;
  BOOLEAN matched = FALSE, notify_vsync = FALSE, mpo_flip = FALSE;
  ULONG mpo_count = 0u, mpo_index;
  LONG mpo_kind;
  DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 mpo_info[2];
  ULONGLONG now;
  if (runtime == NULL ||
      InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0 ||
      !Context->InterfaceValid ||
      Context->Interface.DxgkCbNotifyInterrupt == NULL ||
      Context->Interface.DxgkCbQueueDpc == NULL)
    return FALSE;
  RtlZeroMemory(mpo_info, sizeof(mpo_info));
  result = AppleAgxScanoutConsumeInterrupt(
      &runtime->Panel.Scanout, &irq_status, &latched_sequence);
  if (result == AppleAgxScanoutNoInterrupt && !VerticalTick)
    return FALSE;
  now = AdmissionScanoutTime100ns();
  if (result != AppleAgxScanoutNoInterrupt) {
    InterlockedExchange(&Context->LastInterruptStatus, (LONG)irq_status);
    InterlockedIncrement(&Context->InterruptCount);
    InterlockedIncrement(&Context->InterruptAckCount);
    /* RQ-1: a failed swap of the recorded submission is retried from the
     * vertical tick; only a lost transport or a failed PASSIVE present keeps
     * the fail-closed path. */
    if (result == AppleAgxScanoutOk &&
        (irq_status & APPLE_AGX_SCANOUT_IRQ_ERROR) != 0u) {
      AdmissionScanoutVsyncRecord(runtime, 7u, STATUS_DEVICE_HARDWARE_ERROR);
      if (AdmissionScanoutSwapError(Context, runtime))
        irq_status &= ~(APPLE_AGX_SCANOUT_U32)APPLE_AGX_SCANOUT_IRQ_ERROR;
    }
    if (result != AppleAgxScanoutOk ||
        (irq_status & APPLE_AGX_SCANOUT_IRQ_ERROR) != 0u) {
      InterlockedExchange(&runtime->Faulted, 1);
      runtime->Timeline.Running = APPLE_AGX_SCANOUT_FALSE;
      AdmissionScanoutVsyncRecord(runtime, 7u, STATUS_DEVICE_HARDWARE_ERROR);
      return TRUE;
    }
    pending_sequence = InterlockedCompareExchange64(
        &runtime->PendingSequence, 0, 0);
    if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u &&
        InterlockedCompareExchange(&runtime->BlackSwap, 0, 0) != 0 &&
        latched_sequence == (ULONGLONG)InterlockedCompareExchange64(
                                &runtime->BlackSequence, 0, 0)) {
      /* Black is on the panel and slot 1 is off; no flip completed. */
      InterlockedExchange(&runtime->Slot1Shown, 0);
      InterlockedExchange(&runtime->BlackTries, 0);
      InterlockedExchange(&runtime->BlackSwap, 0);
      InterlockedIncrement(&Context->HiddenSource.BlackLatches);
      /* No flip since the hide: no plane is on, a Set3 lists what it shows. */
      if (AppleAgxFixedPanelTwoLayers(&runtime->Panel) &&
          InterlockedCompareExchange(&runtime->HeldRestored, 0, 0) != 0)
        RtlZeroMemory(Context->MpoPlanes, sizeof(Context->MpoPlanes));
      InterlockedExchange(&runtime->PresentGate, 0);
      AdmissionScanoutSettle(Context, runtime);
      AdmissionMpoQueueCommit(Context, TRUE);
    } else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u &&
        InterlockedCompareExchange(&runtime->BrightnessPending, 0, 0) != 0 &&
        latched_sequence == (ULONGLONG)InterlockedCompareExchange64(
            &runtime->BrightnessSequence, 0, 0)) {
      /* C1: a brightness-only swap latched.  No flip completed, nothing is
       * reported to dxgkrnl and the vsync grid is not re-anchored; the gate
       * is free for the next flip (a held MPO set goes out now) and the
       * DPC completes the brightness request. */
      InterlockedExchange64(&runtime->BrightnessSequence, 0);
      InterlockedExchange(&runtime->BrightnessPending, 0);
      InterlockedExchange(&runtime->BrightnessOutcome,
                          ADMISSION_BRIGHTNESS_SWAP_LATCHED);
      InterlockedExchange(&runtime->PresentGate, 0);
      AdmissionScanoutSettle(Context, runtime);
      AdmissionMpoQueueCommit(Context, TRUE);
    } else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u &&
        InterlockedCompareExchange(&runtime->DisplaySwap, 0, 0) ==
            (LONG)ADMISSION_DISPLAY_POWER_SWAP_PENDING &&
        latched_sequence == (ULONGLONG)InterlockedCompareExchange64(
                                &runtime->DisplaySwapSequence, 0, 0)) {
      /* The blank swap latched: no flip completed, nothing is reported to
       * dxgkrnl, the vsync grid keeps its phase.  It removed slot 1 too. */
      InterlockedExchange(&runtime->Slot1Shown, 0);
      InterlockedExchange(&runtime->DisplaySwap,
                          (LONG)ADMISSION_DISPLAY_POWER_SWAP_LATCHED);
      InterlockedExchange(&runtime->PresentGate, 0);
    } else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u &&
        InterlockedCompareExchange(&runtime->PendingValid, 0, 0) != 0 &&
        latched_sequence == (ULONGLONG)pending_sequence &&
        latched_sequence > (ULONGLONG)InterlockedCompareExchange64(
            &runtime->LastNotifiedSequence, 0, 0)) {
      matched = AppleAgxVsyncLatch(&runtime->Timeline, latched_sequence,
          (ULONGLONG)InterlockedCompareExchange64(
              &runtime->PendingPhysicalAddress, 0, 0), now) != 0;
      if (matched) {
        /* RQ-1: a retried flip latched; its PresentIds are reported below. */
        if (InterlockedExchange(&runtime->RetryTries, 0) != 0)
          InterlockedIncrement(&Context->Mpo.SwapRetryLatched);
        RtlZeroMemory(mpo_info, sizeof(mpo_info));
        mpo_count = (ULONG)InterlockedExchange(&runtime->PendingMpoCount, 0);
        if (mpo_count > 2u)
          mpo_count = 2u;
        for (mpo_index = 0u; mpo_index < 2u; ++mpo_index) {
          mpo_info[mpo_index].LayerIndex = (ULONG)InterlockedExchange(
              &runtime->PendingMpoLayer[mpo_index], 0);
          mpo_info[mpo_index].PresentId = (ULONGLONG)InterlockedExchange64(
              &runtime->PendingMpoPresentId[mpo_index], 0);
        }
        mpo_flip = mpo_count != 0u;
        /* S2: both planes of a two-layer commit latch on this one swap;
         * the removal's latch takes slot 1 off the screen. */
        mpo_kind = InterlockedExchange(&runtime->PendingMpoKind,
                                       ADMISSION_SCANOUT_MPO_KIND_V2);
        if (mpo_kind == ADMISSION_SCANOUT_MPO_KIND_REMOVAL) {
          InterlockedExchange(&runtime->Slot1Shown, 0);
          InterlockedIncrement(&Context->Mpo.RemovalLatches);
        } else if (mpo_kind == ADMISSION_SCANOUT_MPO_KIND_TWO_LAYERS) {
          InterlockedIncrement(&Context->Mpo.TwoPlaneLatches);
        }
        if (InterlockedCompareExchange64(
                &runtime->PendingQueuedTime100ns, 0, 0) != 0)
          AdmissionScanoutVsyncRecord(runtime, 8u, STATUS_SUCCESS);
        AdmissionScanoutVsyncRecord(runtime, 3u, STATUS_SUCCESS);
        InterlockedExchange64(&runtime->PendingQueuedTime100ns, 0);
        InterlockedExchange64(&runtime->LastNotifiedSequence,
                              (LONG64)latched_sequence);
        InterlockedExchange(&runtime->PendingValid, 0);
        InterlockedExchange64(&runtime->PendingSequence, 0);
        InterlockedExchange64(&runtime->PendingPhysicalAddress, 0);
        InterlockedExchange(&runtime->PresentGate, 0);
        /* The source was hidden behind this flip: black follows it. */
        AdmissionScanoutSettle(Context, runtime);
        /* HOLD-1: the held set goes out on this latch (its vsync info,
         * already taken above, belongs to the swap that just latched). */
        AdmissionMpoNoteLatch(Context);
        AdmissionMpoTimingRecord(Context, ADMISSION_MPO_TIMING_LATCH,
                                 (ULONG)mpo_count,
                                 (ULONGLONG)mpo_info[0].PresentId);
        /* HOLD-3b: hand a held set to the deadline (same vblank, free gate). */
        AdmissionMpoQueueCommit(Context, TRUE);
      }
    } else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED) != 0u) {
      AdmissionScanoutVsyncRecord(runtime, 4u, STATUS_SUCCESS);
    }
  }
  if (VerticalTick) {
    /* RQ-1: a failed swap is re-submitted (or, after the bound, reported)
     * before the held set may go. */
    if (InterlockedCompareExchange(&runtime->RetryArmed, 0, 0) != 0)
      AdmissionScanoutSwapRetry(Context, runtime, now);
    AdmissionScanoutShowOverdue(Context, runtime, now);
    AdmissionScanoutSettle(Context, runtime);
    /* HOLD-3c: the software tick keeps the latch phase in frames without a
     * latch (tick - learned offset, mpo_hold.h). */
    AdmissionMpoNoteTick(Context);
    /* HOLD-1: a held set whose commit met an obstacle retries per tick. */
    if (InterlockedCompareExchange(&runtime->PresentGate, 0, 0) == 0)
      AdmissionMpoQueueCommit(Context, FALSE);
    notify_vsync = AppleAgxVsyncAdvance(&runtime->Timeline, now) != 0;
    AdmissionScanoutVsyncRecord(runtime, 5u, STATUS_SUCCESS);
  }
  if (matched && runtime->Timeline.Enabled)
    notify_vsync = TRUE;
  if (!mpo_flip && notify_vsync &&
      InterlockedCompareExchange(&runtime->PlaneOffPending, 0, 0) != 0) {
    /* A plane disable completes on the next vertical sync. */
    InterlockedExchange(&runtime->PlaneOffPending, 0);
    RtlZeroMemory(mpo_info, sizeof(mpo_info));
    mpo_count = (ULONG)InterlockedExchange(&runtime->PlaneOffCount, 0);
    if (mpo_count > 2u)
      mpo_count = 2u;
    for (mpo_index = 0u; mpo_index < 2u; ++mpo_index) {
      mpo_info[mpo_index].LayerIndex = (ULONG)InterlockedExchange(
          &runtime->PlaneOffLayer[mpo_index], 0);
      mpo_info[mpo_index].PresentId = (ULONGLONG)InterlockedExchange64(
          &runtime->PlaneOffPresentId[mpo_index], 0);
    }
    /* A zero-plane request (ForcePlanesOff) still reports layer 0. */
    if (mpo_count == 0u)
      mpo_count = 1u;
    mpo_flip = TRUE;
    AdmissionMpoTimingRecord(Context, ADMISSION_MPO_TIMING_REPORT_UNSCANNED,
                             mpo_count == 2u ? 3u
                                             : 1u << mpo_info[0].LayerIndex,
                             mpo_info[0].PresentId);
  }
  /* A hidden flip's address belongs to the vsync after the latch that came
   * with it; at the latter dxgkrnl still learns of the older flip. */
  if (notify_vsync && !matched) {
    const LONG64 hidden =
        InterlockedExchange64(&runtime->HiddenPrimaryAddress, 0);
    if (hidden != 0)
      runtime->Timeline.ActiveAddress = (ULONGLONG)hidden;
  }
  if (notify_vsync && runtime->Timeline.Running &&
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) == 0) {
    RtlZeroMemory(&data, sizeof(data));
    if (mpo_flip) {
      /* One DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 per plane that flipped:
       * its LayerIndex and PresentId (d3dkmddi.h CrtcVsyncWith
       * MultiPlaneOverlay2; MS Learn DXGK_MULTIPLANE_OVERLAY_PLANE3:
       * "per-plane identifier used by the driver to report completion"). */
      data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
      data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = 0u;
      data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount =
          mpo_count;
      data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo =
          mpo_info;
    } else {
      data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
      data.CrtcVsync.VidPnTargetId = 0u;
      data.CrtcVsync.PhysicalAddress.QuadPart =
          (LONGLONG)runtime->Timeline.ActiveAddress;
    }
    Context->Interface.DxgkCbNotifyInterrupt(
        Context->Interface.DeviceHandle, &data);
    if (mpo_flip) {
      /* HOLD-1 receipt: every PresentId reported, per layer. */
      for (mpo_index = 0u; mpo_index < mpo_count; ++mpo_index)
        InterlockedIncrement(mpo_info[mpo_index].LayerIndex != 0u
                                 ? &Context->Mpo.ReportedIds1
                                 : &Context->Mpo.ReportedIds0);
    }
    AdmissionMpoNoteNotify(Context);
    if (runtime->VsyncReceipt.NotifyCount != APPLE_AGX_VSYNC_MAX)
      runtime->VsyncReceipt.NotifyCount++;
    AdmissionScanoutVsyncRecord(runtime, 6u, STATUS_SUCCESS);
    InterlockedExchange(&Context->SchedulerDpcPending, 1);
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  } else if (matched && runtime->Timeline.Running) {
    /* Arm the source from DPC even when the first latch preceded OS enable. */
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  }
  /* C1: the brightness DPC completes a swap, and sends a value that met the
   * gate held. */
  if (InterlockedCompareExchange(&runtime->BrightnessOutcome, 0, 0) !=
          (LONG)ADMISSION_BRIGHTNESS_SWAP_NONE ||
      (InterlockedCompareExchange(&Context->Brightness.Owed, 0, 0) != 0 &&
       InterlockedCompareExchange(&runtime->PresentGate, 0, 0) == 0))
    (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
  return result != AppleAgxScanoutNoInterrupt || VerticalTick;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutInterrupt(
    ADMISSION_CONTEXT *Context) {
  return AdmissionScanoutProcessInterrupt(Context, FALSE);
}

static BOOLEAN AdmissionScanoutVsyncTick(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  if (InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
    return TRUE;
  if (runtime->TimerForShow) {
    /* Armed for the show alone, off the vsync grid: a tick would teach the
     * hold a false phase. */
    runtime->TimerForShow = FALSE;
    AdmissionScanoutShowOverdue(runtime->Adapter, runtime,
                                AdmissionScanoutTime100ns());
    AdmissionScanoutSettle(runtime->Adapter, runtime);
    return TRUE;
  }
  (void)AdmissionScanoutProcessInterrupt(runtime->Adapter, TRUE);
  return TRUE;
}

static BOOLEAN AdmissionScanoutVsyncDpcReceipt(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  if (runtime->VsyncReceipt.DpcCount != APPLE_AGX_VSYNC_MAX)
    runtime->VsyncReceipt.DpcCount++;
  runtime->VsyncReceipt.AcknowledgedNotifyCount =
      runtime->VsyncReceipt.NotifyCount;
  AdmissionScanoutVsyncRecord(runtime, 8u, STATUS_SUCCESS);
  return TRUE;
}

_Use_decl_annotations_ static BOOLEAN AdmissionScanoutVsyncControl(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  runtime->Timeline.Enabled = InterlockedCompareExchange(
      &runtime->VsyncNotifyEnabled, 0, 0) != 0
          ? APPLE_AGX_SCANOUT_TRUE : APPLE_AGX_SCANOUT_FALSE;
  if (InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
    runtime->Timeline.Running = APPLE_AGX_SCANOUT_FALSE;
  AdmissionScanoutVsyncRecord(runtime, 2u, STATUS_SUCCESS);
  return TRUE;
}

static BOOLEAN AdmissionScanoutVsyncNext(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  runtime->TimerDeadlineValid = AppleAgxVsyncDeadline(
      &runtime->Timeline, &runtime->TimerDeadline) != 0;
  /* With vertical syncs off the show still needs its moment. */
  runtime->TimerForShow = FALSE;
  if (!runtime->TimerDeadlineValid && runtime->Timeline.Running &&
      AdmissionScanoutShowDue(runtime, &runtime->TimerDeadline)) {
    runtime->TimerDeadlineValid = TRUE;
    runtime->TimerForShow = TRUE;
  }
  return TRUE;
}

static VOID AdmissionScanoutScheduleTimer(ADMISSION_SCANOUT_RUNTIME *Runtime) {
  ULONGLONG next, now;
  LARGE_INTEGER due;
  BOOLEAN done = FALSE;
  /* Timer scheduling is <=DISPATCH. State/deadline sampling is at DIRQL. */
  if (Runtime->TimerArmed ||
      InterlockedCompareExchange(&Runtime->Stopping, 0, 0) != 0 ||
      !NT_SUCCESS(Runtime->Adapter->Interface.DxgkCbSynchronizeExecution(
          Runtime->Adapter->Interface.DeviceHandle, AdmissionScanoutVsyncNext,
          Runtime, 0u, &done)) || !done || !Runtime->TimerDeadlineValid)
    return;
  next = Runtime->TimerDeadline + ADMISSION_SCANOUT_TICK_MARGIN_100NS;
  Runtime->TimerDue = next;
  now = AdmissionScanoutTime100ns();
  due.QuadPart = next > now && next - now <= (ULONGLONG)MAXLONGLONG
                    ? -(LONGLONG)(next - now) : -1LL;
  (void)KeSetTimer(&Runtime->VsyncTimer, due, &Runtime->VsyncDpc);
  Runtime->TimerArmed = TRUE;
}

_Use_decl_annotations_ static VOID AdmissionScanoutTimerDpc(KDPC *Dpc, PVOID Opaque,
                                   PVOID Arg1, PVOID Arg2) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  KIRQL oldIrql;
  BOOLEAN done = FALSE;
  NTSTATUS status;
  if (runtime == NULL || runtime->Adapter == NULL)
    return;
  UNREFERENCED_PARAMETER(Dpc);
  UNREFERENCED_PARAMETER(Arg1);
  UNREFERENCED_PARAMETER(Arg2);
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  runtime->TimerArmed = FALSE;
  if (InterlockedCompareExchange(&runtime->Stopping, 0, 0) == 0) {
    status = runtime->Adapter->Interface.DxgkCbSynchronizeExecution(
        runtime->Adapter->Interface.DeviceHandle, AdmissionScanoutVsyncTick,
        runtime, 0u, &done);
    if (NT_SUCCESS(status) && done)
      AdmissionScanoutScheduleTimer(runtime);
  }
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
}

_Use_decl_annotations_ VOID AdmissionScanoutDpc(ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  KIRQL oldIrql;
  BOOLEAN done = FALSE;
  if (runtime == NULL || !Context->InterfaceValid ||
      Context->Interface.DxgkCbNotifyDpc == NULL)
    return;
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  if (InterlockedCompareExchange(&runtime->Stopping, 0, 0) == 0 &&
      NT_SUCCESS(Context->Interface.DxgkCbSynchronizeExecution(
          Context->Interface.DeviceHandle, AdmissionScanoutVsyncDpcReceipt,
          runtime, 0u, &done)) && done)
    AdmissionScanoutScheduleTimer(runtime);
  /* A picture after a commit on a dark panel: the light needs PASSIVE_LEVEL. */
  if (AdmissionScanoutDisplayWakeAsked(runtime))
    (void)AdmissionScanoutDisplayWorkQueue(runtime);
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutControlInterrupt(
    ADMISSION_CONTEXT *Context, BOOLEAN Enable) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  KIRQL oldIrql;
  BOOLEAN done = FALSE;
  NTSTATUS status;
  if (runtime == NULL ||
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
    return STATUS_DEVICE_NOT_READY;
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  InterlockedExchange(&runtime->VsyncNotifyEnabled, Enable ? 1 : 0);
  status = Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionScanoutVsyncControl,
      runtime, 0u, &done);
  if (NT_SUCCESS(status) && done) {
    if (!Enable || runtime->TimerForShow) {
      (void)KeCancelTimer(&runtime->VsyncTimer);
      runtime->TimerArmed = FALSE;
    }
    /* Off: only a show still due arms it. */
    AdmissionScanoutScheduleTimer(runtime);
  }
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
  return NT_SUCCESS(status) && !done ? STATUS_UNSUCCESSFUL : status;
}

static BOOLEAN AdmissionScanoutVsyncPauseControl(PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (runtime == NULL)
    return FALSE;
  runtime->Timeline.Running =
      InterlockedCompareExchange(&runtime->TimelinePaused, 0, 0) == 0 &&
      InterlockedCompareExchange(&runtime->Stopping, 0, 0) == 0 &&
      InterlockedCompareExchange(&runtime->Faulted, 0, 0) == 0
          ? APPLE_AGX_SCANOUT_TRUE : APPLE_AGX_SCANOUT_FALSE;
  AdmissionScanoutVsyncRecord(runtime, 9u, STATUS_SUCCESS);
  return TRUE;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutSetTimelinePaused(
    ADMISSION_CONTEXT *Context, BOOLEAN Paused) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  KIRQL oldIrql;
  BOOLEAN done = FALSE;
  NTSTATUS status;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (runtime == NULL)
    return STATUS_SUCCESS;
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  InterlockedExchange(&runtime->TimelinePaused, Paused ? 1 : 0);
  status = Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionScanoutVsyncPauseControl,
      runtime, 0u, &done);
  if (Paused) {
    (void)KeCancelTimer(&runtime->VsyncTimer);
    (void)KeRemoveQueueDpc(&runtime->VsyncDpc);
    runtime->TimerArmed = FALSE;
  } else if (NT_SUCCESS(status) && done) {
    if (runtime->Timeline.Running)
      AdmissionScanoutScheduleTimer(runtime);
    else
      status = STATUS_DEVICE_NOT_READY;
  }
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
  if (Paused)
    KeFlushQueuedDpcs();
  return NT_SUCCESS(status) && !done ? STATUS_UNSUCCESSFUL : status;
}

typedef struct _ADMISSION_VSYNC_SNAPSHOT_ARGS {
  ADMISSION_SCANOUT_RUNTIME *Runtime;
  APPLE_AGX_VSYNC_QUERY *Query;
} ADMISSION_VSYNC_SNAPSHOT_ARGS;

static BOOLEAN AdmissionScanoutVsyncSnapshot(PVOID Opaque) {
  ADMISSION_VSYNC_SNAPSHOT_ARGS *args = Opaque;
  ADMISSION_SCANOUT_RUNTIME *runtime;
  APPLE_AGX_VSYNC_QUERY *q;
  if (args == NULL || args->Runtime == NULL || args->Query == NULL)
    return FALSE;
  runtime = args->Runtime;
  q = &runtime->VsyncReceipt;
  q->Phase100ns = runtime->Timeline.Phase100ns;
  q->ActiveSequence = runtime->Timeline.ActiveSequence;
  q->ActiveAddress = runtime->Timeline.ActiveAddress;
  q->LastPeriod = runtime->Timeline.LastPeriod;
  q->Enabled = runtime->Timeline.Enabled;
  q->Running = runtime->Timeline.Running;
  q->Paused = (ULONG)InterlockedCompareExchange(&runtime->TimelinePaused, 0, 0);
  q->Stopping = (ULONG)InterlockedCompareExchange(&runtime->Stopping, 0, 0);
  RtlCopyMemory(args->Query, q, sizeof(*q));
  return TRUE;
}

_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueryTimeline(
    ADMISSION_CONTEXT *Context, APPLE_AGX_VSYNC_QUERY *Query) {
  ADMISSION_VSYNC_SNAPSHOT_ARGS args;
  BOOLEAN done = FALSE;
  NTSTATUS status;
  if (Query == NULL || Query->Magic != APPLE_AGX_VSYNC_QUERY_MAGIC ||
      Query->Version != 1u || Query->Bytes != sizeof(*Query))
    return STATUS_INVALID_PARAMETER;
  args.Runtime = AdmissionScanoutGet(Context);
  if (args.Runtime == NULL)
    return STATUS_DEVICE_NOT_READY;
  /* EXP1091 0xD1: the escape's private-data buffer is pageable, while the
   * snapshot runs at DIRQL. Snapshot into nonpaged memory there and copy to
   * the caller's buffer at PASSIVE_LEVEL. */
  args.Query = ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(*args.Query), ADMISSION_SCANOUT_TAG);
  if (args.Query == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  status = Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionScanoutVsyncSnapshot,
      &args, 0u, &done);
  if (NT_SUCCESS(status) && done)
    RtlCopyMemory(Query, args.Query, sizeof(*Query));
  ExFreePoolWithTag(args.Query, ADMISSION_SCANOUT_TAG);
  return NT_SUCCESS(status) && !done ? STATUS_UNSUCCESSFUL : status;
}

/* ---- display power ---- */

#define ADMISSION_DISPLAY_POWER_GATE_WAIT_MS 100u
/* A quarter of the broker's lease: three renewals may be lost. */
#define ADMISSION_DISPLAY_LEASE_RENEW_MS (APPLE_AGX_SCANOUT_BLANK_LEASE_MS / 4u)

_Use_decl_annotations_ BOOLEAN AdmissionScanoutDisplayPowerEnabled(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL && runtime->DisplayPowerEnabled ? TRUE : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutDisplayPowerAdvertised(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL && runtime->DisplayPowerEnabled &&
                 runtime->Panel.Started &&
                 InterlockedCompareExchange(&runtime->Stopping, 0, 0) == 0 &&
                 runtime->BlackReady && /* what to light it with */
                 AppleAgxScanoutDisplayPowerAdvertised(&runtime->Panel.Scanout)
             ? TRUE
             : FALSE;
}

typedef struct _ADMISSION_SCANOUT_DISPLAY_ARGS {
  ADMISSION_SCANOUT_RUNTIME *Runtime;
  ULONG Argument;
  BOOLEAN Asked; /* FALSE: the gate was busy, the broker was not asked */
  APPLE_AGX_SCANOUT_BOOL Pending;
  APPLE_AGX_SCANOUT_RESULT Result;
} ADMISSION_SCANOUT_DISPLAY_ARGS;

/* One display-power command under the present gate, serialized with the
 * interrupt: the latch cannot come before the blank swap is recorded, and no
 * tick shows the source while the panel goes dark.  A blank swap keeps the
 * gate until its latch or failure. */
_Use_decl_annotations_ static BOOLEAN AdmissionScanoutDisplaySync(
    PVOID Opaque) {
  ADMISSION_SCANOUT_DISPLAY_ARGS *args = Opaque;
  ADMISSION_SCANOUT_RUNTIME *runtime = args->Runtime;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;

  args->Asked = FALSE;
  args->Pending = APPLE_AGX_SCANOUT_FALSE;
  args->Result = AppleAgxScanoutBusy;
  /* From the first try on flips are held, so the gate comes free.  What asked
   * for a picture before the monitor went off asks for none now. */
  if (args->Argument == APPLE_AGX_SCANOUT_DISPLAY_BLANK &&
      InterlockedExchange(&runtime->DisplayDark, 1) == 0) {
    runtime->DisplayShown = runtime->Panel.Visible ? TRUE : FALSE;
    AdmissionScanoutKeepShown(runtime->Adapter, runtime);
    InterlockedExchange(&runtime->DisplayOwesBlack, 0);
    runtime->DisplayBlankAsked = FALSE;
    (void)AppleAgxFixedPanelSetVisible(&runtime->Panel, 0u,
                                       APPLE_AGX_SCANOUT_FALSE);
    InterlockedExchange(&runtime->HiddenCommit, 0);
    InterlockedExchange64(&runtime->HiddenFlipTime, 0);
    InterlockedExchange(&runtime->DisplayPrimary, 0);
  }
  /* Without interrupts a blank swap's latch would never free the gate. */
  if (InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0 ||
      InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0 ||
      InterlockedCompareExchange(&runtime->PresentGate, 1, 0) != 0)
    return TRUE;
  args->Asked = TRUE;
  if (args->Argument == APPLE_AGX_SCANOUT_DISPLAY_BLANK)
    runtime->DisplayBlankAsked = TRUE;
  args->Result = AppleAgxScanoutQueueDisplayPower(
      &runtime->Panel.Scanout, (APPLE_AGX_SCANOUT_U32)args->Argument,
      &sequence, &args->Pending);
  if (args->Result == AppleAgxScanoutOk && args->Pending) {
    InterlockedExchange64(&runtime->DisplaySwapSequence, (LONG64)sequence);
    InterlockedExchange(&runtime->DisplaySwap,
                        (LONG)ADMISSION_DISPLAY_POWER_SWAP_PENDING);
  } else {
    InterlockedExchange(&runtime->PresentGate, 0);
  }
  return TRUE;
}

static APPLE_AGX_SCANOUT_RESULT AdmissionScanoutDisplayCommand(
    ADMISSION_SCANOUT_RUNTIME *Runtime, ULONG Argument, BOOLEAN *Asked,
    APPLE_AGX_SCANOUT_BOOL *Pending) {
  ADMISSION_SCANOUT_DISPLAY_ARGS args;
  BOOLEAN done = FALSE;

  args.Runtime = Runtime;
  args.Argument = Argument;
  args.Asked = FALSE;
  args.Pending = APPLE_AGX_SCANOUT_FALSE;
  args.Result = AppleAgxScanoutTransportFailed;
  if (!NT_SUCCESS(Runtime->Adapter->Interface.DxgkCbSynchronizeExecution(
          Runtime->Adapter->Interface.DeviceHandle,
          AdmissionScanoutDisplaySync, &args, 0u, &done)) ||
      !done)
    return AppleAgxScanoutTransportFailed;
  *Asked = args.Asked;
  *Pending = args.Pending;
  return args.Result;
}

/* Windows asked for a picture while the panel is dark: a source mode was
 * committed after the monitor went off and its primary or a flip followed. */
static BOOLEAN AdmissionScanoutDisplayWakeAsked(
    ADMISSION_SCANOUT_RUNTIME *Runtime) {
  return InterlockedCompareExchange(&Runtime->DisplayDark, 0, 0) != 0 &&
                 InterlockedCompareExchange(&Runtime->HiddenCommit, 0, 0) !=
                     0 &&
                 (InterlockedCompareExchange64(&Runtime->HiddenFlipTime, 0,
                                               0) != 0 ||
                  InterlockedCompareExchange(&Runtime->DisplayPrimary, 0, 0) !=
                      0)
             ? TRUE
             : FALSE;
}

_Use_decl_annotations_ BOOLEAN AdmissionScanoutDisplayWakeDue(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  return runtime != NULL && AdmissionScanoutDisplayWakeAsked(runtime) ? TRUE
                                                                      : FALSE;
}

/* The renewal is made by a system worker at PASSIVE_LEVEL, never by the timer
 * DPC itself: a Windows that still takes interrupts but runs no threads must
 * lose the lease.  A busy gate skips one renewal.  Returns TRUE when the
 * lease was lost (the broker lit the panel): renewals end, flips stay held
 * until Windows asks for the picture. */
_Use_decl_annotations_ BOOLEAN AdmissionScanoutDisplayPowerRenew(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  ADMISSION_DISPLAY_POWER_RECEIPT *receipt = &Context->DisplayPower.Receipt;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;
  APPLE_AGX_SCANOUT_RESULT result;
  BOOLEAN asked = FALSE;

  if (runtime == NULL ||
      InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) == 0)
    return FALSE;
  result = AdmissionScanoutDisplayCommand(
      runtime, APPLE_AGX_SCANOUT_DISPLAY_RENEW, &asked, &pending);
  if (result == AppleAgxScanoutOk) {
    InterlockedIncrement(&receipt->Renewals);
  } else if (result == AppleAgxScanoutBusy) {
    InterlockedIncrement(&receipt->RenewSkips);
  } else if (result == AppleAgxScanoutBrokerRejected &&
             runtime->Panel.Scanout.LastBrokerResult ==
                 APPLE_AGX_SCANOUT_BROKER_DISPLAY_LEASE_LOST) {
    InterlockedIncrement(&receipt->LeasesLost);
    (void)KeCancelTimer(&runtime->DisplayLeaseTimer);
    return TRUE;
  } else {
    InterlockedIncrement(&receipt->RenewFailures);
  }
  return FALSE;
}

_Use_decl_annotations_ static VOID AdmissionScanoutDisplayWorker(
    PDEVICE_OBJECT DeviceObject, PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  KIRQL oldIrql;

  UNREFERENCED_PARAMETER(DeviceObject);
  if (runtime == NULL)
    return;
  if (InterlockedExchange(&runtime->DisplayRenewDue, 0) != 0)
    AdmissionDisplayPowerRenew(runtime->Adapter);
  if (AdmissionScanoutDisplayWakeAsked(runtime))
    AdmissionDisplayPowerWake(runtime->Adapter);
  /* The last access to the runtime: the drain waits for the event and then
   * takes this lock. */
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  runtime->DisplayWorkQueued = FALSE;
  KeSetEvent(&runtime->DisplayWorkIdle, IO_NO_INCREMENT, FALSE);
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
}

/* TimerLock held.  Nothing is queued once Stopping is published. */
static BOOLEAN AdmissionScanoutDisplayWorkQueue(
    ADMISSION_SCANOUT_RUNTIME *Runtime) {
  if (Runtime->DisplayWork == NULL || Runtime->DisplayWorkQueued ||
      InterlockedCompareExchange(&Runtime->Stopping, 0, 0) != 0)
    return FALSE;
  Runtime->DisplayWorkQueued = TRUE;
  KeClearEvent(&Runtime->DisplayWorkIdle);
  IoQueueWorkItem(Runtime->DisplayWork, AdmissionScanoutDisplayWorker,
                  CriticalWorkQueue, Runtime);
  return TRUE;
}

/* PASSIVE_LEVEL, after Stopping was published and the DPCs were flushed. */
static VOID AdmissionScanoutDisplayWorkDrain(
    ADMISSION_SCANOUT_RUNTIME *Runtime) {
  PIO_WORKITEM work = Runtime->DisplayWork;
  KIRQL oldIrql;

  if (work == NULL)
    return;
  (void)KeWaitForSingleObject(&Runtime->DisplayWorkIdle, Executive, KernelMode,
                              FALSE, NULL);
  KeAcquireSpinLock(&Runtime->TimerLock, &oldIrql);
  Runtime->DisplayWork = NULL;
  KeReleaseSpinLock(&Runtime->TimerLock, oldIrql);
  IoFreeWorkItem(work);
}

/* While dark: asks the worker for one renewal.  A worker still queued since
 * the last period did not run: no renewal. */
_Use_decl_annotations_ static VOID AdmissionScanoutDisplayLeaseDpc(
    KDPC *Dpc, PVOID Opaque, PVOID Arg1, PVOID Arg2) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  KIRQL oldIrql;

  UNREFERENCED_PARAMETER(Dpc);
  UNREFERENCED_PARAMETER(Arg1);
  UNREFERENCED_PARAMETER(Arg2);
  if (runtime == NULL || runtime->Adapter == NULL ||
      InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) == 0)
    return;
  KeAcquireSpinLock(&runtime->TimerLock, &oldIrql);
  InterlockedExchange(&runtime->DisplayRenewDue, 1);
  if (!AdmissionScanoutDisplayWorkQueue(runtime))
    InterlockedIncrement(&runtime->Adapter->DisplayPower.Receipt.RenewSkips);
  KeReleaseSpinLock(&runtime->TimerLock, oldIrql);
}

/* Under TimerLock, so a stopping scan-out is never armed (Quiesce and Stop
 * publish Stopping and cancel under the same lock). */
static VOID AdmissionScanoutDisplayLeaseArm(ADMISSION_SCANOUT_RUNTIME *Runtime,
                                            BOOLEAN Arm) {
  LARGE_INTEGER due;
  KIRQL oldIrql;

  due.QuadPart = -10000LL * (LONGLONG)ADMISSION_DISPLAY_LEASE_RENEW_MS;
  KeAcquireSpinLock(&Runtime->TimerLock, &oldIrql);
  if (!Arm)
    (void)KeCancelTimer(&Runtime->DisplayLeaseTimer);
  else if (Runtime->DisplayLeaseRenew &&
           InterlockedCompareExchange(&Runtime->Stopping, 0, 0) == 0)
    (void)KeSetTimerEx(&Runtime->DisplayLeaseTimer, due,
                       (LONG)ADMISSION_DISPLAY_LEASE_RENEW_MS,
                       &Runtime->DisplayLeaseDpc);
  KeReleaseSpinLock(&Runtime->TimerLock, oldIrql);
}

_Use_decl_annotations_ ULONG AdmissionScanoutDisplayPowerSubmit(
    ADMISSION_CONTEXT *Context, ULONG Argument, ULONGLONG Deadline100ns) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  APPLE_AGX_SCANOUT_RESULT result;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;
  BOOLEAN asked = FALSE;
  LARGE_INTEGER interval;
  ULONGLONG gate_deadline;

  if (!AdmissionScanoutDisplayPowerAdvertised(Context) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      (Argument != APPLE_AGX_SCANOUT_DISPLAY_ON &&
       Argument != APPLE_AGX_SCANOUT_DISPLAY_BLANK) ||
      InterlockedCompareExchange(&runtime->Faulted, 0, 0) != 0)
    return ADMISSION_DISPLAY_POWER_SUBMIT_FAILED;
  if (InterlockedCompareExchange(&runtime->IrqEnabled, 0, 0) == 0)
    return ADMISSION_DISPLAY_POWER_SUBMIT_BUSY;
  if (Argument == APPLE_AGX_SCANOUT_DISPLAY_ON)
    AdmissionScanoutDisplayLeaseArm(runtime, FALSE);
  interval.QuadPart = -10000LL;
  /* The rest of the caller's budget is for the blank swap's latch. */
  gate_deadline = KeQueryInterruptTime() +
                  ADMISSION_DISPLAY_POWER_GATE_WAIT_MS * 10000ULL;
  if (gate_deadline > Deadline100ns)
    gate_deadline = Deadline100ns;
  for (;;) {
    result =
        AdmissionScanoutDisplayCommand(runtime, Argument, &asked, &pending);
    if (asked || result != AppleAgxScanoutBusy)
      break;
    if (KeQueryInterruptTime() >= gate_deadline ||
        InterlockedCompareExchange(&runtime->Stopping, 0, 0) != 0)
      return ADMISSION_DISPLAY_POWER_SUBMIT_BUSY;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
  }
  if (result == AppleAgxScanoutBusy)
    return ADMISSION_DISPLAY_POWER_SUBMIT_BUSY;
  if (result != AppleAgxScanoutOk)
    return ADMISSION_DISPLAY_POWER_SUBMIT_FAILED;
  if (Argument == APPLE_AGX_SCANOUT_DISPLAY_BLANK)
    AdmissionScanoutDisplayLeaseArm(runtime, TRUE);
  return pending ? ADMISSION_DISPLAY_POWER_SUBMIT_PENDING
                 : ADMISSION_DISPLAY_POWER_SUBMIT_STORED;
}

_Use_decl_annotations_ ULONG AdmissionScanoutDisplayPowerTakeSwap(
    ADMISSION_CONTEXT *Context, ULONGLONG Deadline100ns) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  LARGE_INTEGER interval;

  if (runtime == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return ADMISSION_DISPLAY_POWER_SWAP_NONE;
  interval.QuadPart = -10000LL;
  while (InterlockedCompareExchange(&runtime->DisplaySwap, 0, 0) ==
         (LONG)ADMISSION_DISPLAY_POWER_SWAP_PENDING) {
    if (KeQueryInterruptTime() >= Deadline100ns)
      return ADMISSION_DISPLAY_POWER_SWAP_PENDING;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
  }
  return (ULONG)InterlockedExchange(&runtime->DisplaySwap,
                                    (LONG)ADMISSION_DISPLAY_POWER_SWAP_NONE);
}

/* The light is on: the source as Windows last said, or as it was before.
 * Shown: the picture held for it, else black; hidden: black.  Never the
 * broker's last picture. */
_Use_decl_annotations_ static BOOLEAN AdmissionScanoutDisplayShowSync(
    PVOID Opaque) {
  ADMISSION_SCANOUT_RUNTIME *runtime = Opaque;
  if (InterlockedExchange(&runtime->DisplayDark, 0) == 0)
    return TRUE;
  if (runtime->DisplayShown)
    (void)AppleAgxFixedPanelSetVisible(&runtime->Panel, 0u,
                                       APPLE_AGX_SCANOUT_TRUE);
  /* BlackShown stays: then the broker's last picture is black already. */
  InterlockedExchange(&runtime->BlackTries, 0);
  InterlockedExchange(&runtime->DisplayOwesBlack,
                      runtime->DisplayBlankAsked ? 1 : 0);
  return TRUE;
}

_Use_decl_annotations_ VOID AdmissionScanoutDisplayPowerShow(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_SCANOUT_RUNTIME *runtime = AdmissionScanoutGet(Context);
  BOOLEAN done = FALSE;

  if (runtime == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  AdmissionScanoutDisplayLeaseArm(runtime, FALSE);
  if (InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) == 0)
    return;
  (void)Context->Interface.DxgkCbSynchronizeExecution(
      Context->Interface.DeviceHandle, AdmissionScanoutDisplayShowSync,
      runtime, 0u, &done);
  /* This picture or black lights the panel.  Only if neither goes out, the
   * broker shows its last one by itself (HV_AGX_SCANOUT_ON_LIGHT_MS). */
  (void)AdmissionScanoutQueueDeferred(Context);
  /* A show that waited for the light may need its timer. */
  (void)Context->Interface.DxgkCbQueueDpc(Context->Interface.DeviceHandle);
}
