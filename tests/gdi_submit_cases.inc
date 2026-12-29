/* DxgkDdiRenderGdi to DxgkDdiSubmitCommandVirtual, with the production bodies
 * of gdi_windows.c and gpuva_g3_windows.c (test_g4_submit_virtual_replay.py).
 *
 * WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * - RenderGdi returning anything but success or "buffer full" (bugcheck), or
 *   "buffer full" without progress (Windows would call it forever);
 * - drawing, or a GPU job, while the switch is off;
 * - a GDI submission that is refused: the device is Windows' own and a
 *   refusal there is bugcheck 0x119;
 * - a job, or one operation of it, that nobody draws: whatever the GPU cannot
 *   take goes whole to the CPU queue, and is not drawn twice;
 * - the bound or pending job pointing into DMA private data that Windows
 *   reuses once SubmitCommandVirtual has returned;
 * - an access through a surface that is no longer mapped. */
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001)
#define ADMISSION_OPEN_ALLOCATION_MAGIC 0x4f50454eu
#define CONST const
typedef struct { ULONGLONG Size; UINT Type, Pitch, Width, Height, BytesPerPixel; }
    ADMISSION_ALLOCATION_DESCRIPTION;
typedef struct { ADMISSION_ALLOCATION_DESCRIPTION Description; } REPLAY_ALLOCATION;
typedef struct {
  unsigned Magic; ADMISSION_DEVICE *Device; REPLAY_ALLOCATION *Allocation;
  BOOLEAN ReadOnly; unsigned NativeLayout;
} ADMISSION_OPEN_ALLOCATION;
typedef struct { HANDLE hDeviceSpecificAllocation; ULONGLONG VirtualAddress; }
    DXGK_ALLOCATIONLIST;
typedef struct {
  const void *pCommand; UINT CommandLength; void *pDmaBuffer;
  ULONGLONG DmaBufferGpuVirtualAddress; UINT DmaSize;
  void *pDmaBufferPrivateData; UINT DmaBufferPrivateDataSize;
  DXGK_ALLOCATIONLIST *pAllocationList; UINT AllocationListSize, MultipassOffset;
} DXGKARG_RENDERGDI;
enum { D3DKMDT_GDISURFACE_TEXTURE = 1, D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE = 2,
       D3DKMDT_GDISURFACE_EXISTINGSYSMEM = 7 };
static int AdmissionAllocationDescriptionValid(
    const ADMISSION_ALLOCATION_DESCRIPTION *d) { return d->Size != 0u; }
static int InterlockedExchangeAdd(volatile int *v, int a) { int o = *v; *v += a; return o; }
static int InterlockedOr(volatile int *v, int a) { int o = *v; *v |= a; return o; }
#include "gdi_render_functions.inc"

typedef struct {
  ULONGLONG Dma[8];
  ADMISSION_GDI_SUBMISSION Private;
} GDI_BUFFER;

static DXGK_ALLOCATIONLIST gdi_list[4];

static NTSTATUS gdi_render(ADMISSION_RENDER_CONTEXT *context, GDI_BUFFER *b,
    const void *commands, UINT bytes, UINT *offset) {
  DXGKARG_RENDERGDI a = {0};
  NTSTATUS status;
  memset(b, 0xa5, sizeof(*b));
  a.pCommand = commands; a.CommandLength = bytes;
  a.pDmaBuffer = b->Dma; a.DmaSize = sizeof(b->Dma);
  a.pDmaBufferPrivateData = &b->Private;
  a.DmaBufferPrivateDataSize = sizeof(b->Private);
  a.pAllocationList = gdi_list; a.AllocationListSize = 4u;
  a.MultipassOffset = *offset;
  status = AdmissionDdiRenderGdi(context, &a);
  assert(status == STATUS_SUCCESS ||
         status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
  assert(status == STATUS_SUCCESS || a.MultipassOffset > *offset);
  /* Windows takes the used sizes from the advanced pointers. */
  assert((char *)a.pDmaBuffer == (char *)b->Dma + 16);
  assert((char *)a.pDmaBufferPrivateData == (char *)(&b->Private + 1));
  assert(b->Private.Magic == ADMISSION_GDI_SUBMISSION_MAGIC &&
         b->Private.Bytes == sizeof(b->Private) &&
         b->Private.ContextToken == (ULONGLONG)(uintptr_t)context);
  *offset = a.MultipassOffset;
  return status;
}

static NTSTATUS gdi_submit(ADMISSION_CONTEXT *adapter,
    ADMISSION_RENDER_CONTEXT *context, GDI_BUFFER *b, unsigned fence) {
  DXGKARG_SUBMITCOMMANDVIRTUAL args = {0};
  args.hContext = context; args.DmaBufferVirtualAddress = 0x7000000ULL;
  args.DmaBufferSize = 16u; args.SubmissionFenceId = fence;
  args.pDmaBufferPrivateData = &b->Private;
  args.DmaBufferPrivateDataSize = sizeof(b->Private);
  return AdmissionDdiSubmitCommandVirtual(adapter, &args);
}

static void gdi_idle(ADMISSION_CONTEXT *adapter, ADMISSION_G3_STATE *state,
    ADMISSION_RENDER_CONTEXT *context) {
  state->ActiveProcess = NULL; state->ActiveFence = 0u; state->ActiveContext = NULL;
  state->PrivateCompletionFence = 0u;
  memset(&adapter->BackendImage, 0, sizeof(adapter->BackendImage));
  memset(&adapter->RenderPacket, 0, sizeof(adapter->RenderPacket));
  memset(adapter->G4Pending, 0, sizeof(adapter->G4Pending));
  adapter->G4PendingCount = adapter->G4PendingHead = adapter->G4PrebindFence = 0u;
  adapter->SchedulerFaulted = 0; adapter->SchedulerInitialized = 1;
  adapter->RuntimeReady = adapter->RuntimeQueueable = 1;
  context->Object.FenceOutstanding = context->GpuvaG3SecondFence = 0u;
  AppleAgxSchedulerInitialize(&adapter->Scheduler);
}

static void gdi_cases(ADMISSION_CONTEXT *adapter, ADMISSION_G3_STATE *state,
    ADMISSION_RENDER_CONTEXT *context) {
  static ADMISSION_DEVICE device;
  static REPLAY_ALLOCATION surface[3];
  static ADMISSION_OPEN_ALLOCATION opened[3];
  static GDI_BUFFER b, second;
  static APPLE_AGX_GDI_CMD cmd[40];
  static APPLE_AGX_GDI_JOB_RECT rects[300];
  APPLE_AGX_GDI_BUILT_JOB built;
  APPLE_AGX_GDI_ARENA arena;
  ADMISSION_G3_PROCESS *process = context->GpuvaG3Process;
  ADMISSION_RENDER_CONTEXT other;
  unsigned i, passes, drawn, before;
  UINT offset;
  int queued;

  device.Object.Adapter = &adapter->ObjectAdapter;
  adapter->Started = 1; state->Adapter = adapter;
  context->Object.Magic = ADMISSION_OBJECT_CONTEXT_MAGIC;
  context->Object.Device = &device.Object;
  context->Object.NodeOrdinal = 0u;
  context->Object.Flags = ADMISSION_CONTEXT_VIRTUAL_ADDRESSING | ADMISSION_CONTEXT_GDI;
  context->SchedulerContext.Active = 1u;
  /* as in the driver: the private window lies in the USC window */
  process->PrivateVa = APPLE_AGX_G4_USC_EXECUTION_BASE;
  process->GdiArena.VaOffset = 0x100000u;
  for (i = 0u; i < 3u; ++i) {
    surface[i].Description.Size = 256u * 64u;
    surface[i].Description.Type = D3DKMDT_GDISURFACE_TEXTURE;
    surface[i].Description.Pitch = 256u; surface[i].Description.Width = 64u;
    surface[i].Description.Height = 64u; surface[i].Description.BytesPerPixel = 4u;
    opened[i].Magic = ADMISSION_OPEN_ALLOCATION_MAGIC;
    opened[i].Device = &device; opened[i].Allocation = &surface[i];
    gdi_list[i].hDeviceSpecificAllocation = &opened[i];
    gdi_list[i].VirtualAddress = GDI_REPLAY_VA + i * 0x10000ULL;
  }
  gdi_mapped_bytes = 0x1000000ULL;
  for (i = 0u; i < 300u; ++i) {
    rects[i].Left = (int)(i % 64u); rects[i].Top = (int)(i % 60u);
    rects[i].Right = rects[i].Left + 1; rects[i].Bottom = rects[i].Top + 1;
  }
  for (i = 0u; i < 40u; ++i) {
    cmd[i].OpCode = APPLE_AGX_GDI_OP_COLORFILL;
    cmd[i].CommandSize = sizeof(cmd[i]);
    cmd[i].u.ColorFill.Dst.Right = 64; cmd[i].u.ColorFill.Dst.Bottom = 64;
    cmd[i].u.ColorFill.DstIndex = i % 3u;
    cmd[i].u.ColorFill.NumSubRects = 1u; cmd[i].u.ColorFill.SubRects = rects + i;
    cmd[i].u.ColorFill.Rop = 1u; /* DXGK_GDIROPCF_PATCOPY */
  }

  /* Switch off: nothing translated, nothing on the GPU, the fence ends. */
  gdi_idle(adapter, state, context);
  adapter->GdiAccel = 0u; offset = 0u;
  before = gdi_cpu_fences; queued = dispatches;
  assert(gdi_render(context, &b, cmd, sizeof(cmd), &offset) == STATUS_SUCCESS);
  assert(b.Private.Job.OpCount == 0u && offset == 0u);
  assert(gdi_submit(adapter, context, &b, 51u) == STATUS_SUCCESS);
  assert(gdi_cpu_fences == before + 1u && replay_nop.SubmissionFenceId == 51u &&
         replay_nop.hContext == context && dispatches == queued && gdi_arena_calls == 0);
  /* a job made while it was on: the CPU draws it once it is off */
  adapter->GdiAccel = 1u;
  assert(gdi_render(context, &b, cmd, sizeof(cmd[0]), &offset) == STATUS_SUCCESS &&
         b.Private.Job.OpCount == 1u);
  adapter->GdiAccel = 0u;
  assert(gdi_submit(adapter, context, &b, 52u) == STATUS_SUCCESS);
  assert(gdi_cpu_jobs == 1u && gdi_cpu_job.Job.OpCount == 1u && dispatches == queued);
  adapter->GdiAccel = 1u;

  /* Malformed calls and commands: success, and nothing drawn. */
  {
    DXGKARG_RENDERGDI bad = {0};
    assert(AdmissionDdiRenderGdi(NULL, &bad) == STATUS_SUCCESS);
    assert(AdmissionDdiRenderGdi(context, NULL) == STATUS_SUCCESS);
    assert(AdmissionDdiRenderGdi(context, &bad) == STATUS_SUCCESS);
    bad.pDmaBuffer = b.Dma; bad.DmaSize = 64u; bad.pDmaBufferPrivateData = &b.Private;
    bad.DmaBufferPrivateDataSize = sizeof(b.Private) - 1u;
    assert(AdmissionDdiRenderGdi(context, &bad) == STATUS_SUCCESS &&
           bad.pDmaBuffer == b.Dma && bad.pDmaBufferPrivateData == &b.Private);
  }
  for (i = 0u; i < 5u; ++i) {
    APPLE_AGX_GDI_CMD one = cmd[0];
    if (i == 0u) one.CommandSize = 0u;
    if (i == 1u) one.OpCode = 99u;
    if (i == 2u) one.u.ColorFill.DstIndex = 3u;        /* a null handle */
    if (i == 3u) one.u.ColorFill.DstIndex = 0xffffffffu;
    if (i == 4u) one.u.ColorFill.Rop = 77u;
    offset = 0u;
    before = (unsigned)adapter->GdiJobs[AdmissionGdiJobRefused];
    assert(gdi_render(context, &b, &one, sizeof(one), &offset) == STATUS_SUCCESS);
    assert(b.Private.Job.OpCount == 0u &&
           (unsigned)adapter->GdiJobs[AdmissionGdiJobRefused] > before);
  }
  opened[1].ReadOnly = TRUE; offset = 0u;
  assert(gdi_render(context, &b, &cmd[1], sizeof(cmd[1]), &offset) == STATUS_SUCCESS &&
         b.Private.Job.OpCount == 0u);
  opened[1].ReadOnly = FALSE; opened[1].NativeLayout = 1u; offset = 0u;
  assert(gdi_render(context, &b, &cmd[1], sizeof(cmd[1]), &offset) == STATUS_SUCCESS &&
         b.Private.Job.OpCount == 0u);
  opened[1].NativeLayout = 0u;

  /* A long list ends, and every rect is in exactly one pass. */
  cmd[5].u.ColorFill.NumSubRects = 300u; cmd[5].u.ColorFill.SubRects = rects;
  offset = 0u; passes = drawn = 0u;
  for (;;) {
    NTSTATUS status = gdi_render(context, &b, cmd, sizeof(cmd), &offset);
    drawn += b.Private.Job.RectCount; ++passes;
    assert(passes < 20u);
    if (status == STATUS_SUCCESS) break;
    assert(b.Private.Job.OpCount != 0u);
  }
  assert(drawn == 39u + 300u && passes > 2u);
  cmd[5].u.ColorFill.NumSubRects = 1u;

  /* No arena: the CPU draws it; next time it is asked again. */
  gdi_idle(adapter, state, context);
  offset = 0u; gdi_arena_ok = 0; gdi_arena_calls = 0;
  assert(gdi_render(context, &b, cmd, 2u * sizeof(cmd[0]), &offset) == STATUS_SUCCESS);
  before = gdi_cpu_jobs; queued = dispatches;
  assert(gdi_submit(adapter, context, &b, 53u) == STATUS_SUCCESS);
  assert(gdi_arena_calls == 1 && gdi_cpu_jobs == before + 1u &&
         !memcmp(&gdi_cpu_job, &b.Private, sizeof(gdi_cpu_job)) &&
         dispatches == queued && context->Object.FenceOutstanding == 0u &&
         adapter->GdiJobs[AdmissionGdiJobCpuWhy] == 6);

  /* The GPU job: bound by value. */
  gdi_arena_ok = 1;
  assert(gdi_submit(adapter, context, &b, 54u) == STATUS_SUCCESS);
  assert(gdi_cpu_jobs == before + 1u && dispatches == queued + 1);
  assert(adapter->RenderPacket.State == AdmissionRenderPacketQueued &&
         adapter->RenderPacket.Description.Kind == ADMISSION_RENDER_PACKET_KIND_COMPUTE &&
         adapter->BackendImage.PresentCompute && adapter->BackendImage.BoundFence == 54u &&
         adapter->BackendImage.Present.Gdi == &adapter->GdiBoundJob &&
         context->Object.FenceOutstanding == 54u);
  memset(&b, 0xee, sizeof(b)); /* Windows reuses the buffer */
  assert(adapter->GdiBoundJob.OpCount == 2u && !adapter->GdiBoundJob.Ops[0].Skip &&
         !adapter->GdiBoundJob.Ops[1].Skip);
  /* Surface 1 leaves the GPU's reach before the job starts. Behind a running
   * job it is refused, untouched: that job may still draw what it reads. */
  gdi_mapped_bytes = 0x10000ULL;
  before = (unsigned)adapter->GdiJobs[AdmissionGdiJobSkipped];
  state->ActiveProcess = process; state->ActiveFence = 50u;
  {
    ULONG refusal = 0u;
    assert(AdmissionGpuvaG3BeginJobAs(adapter, context, 54u, TRUE,
               &adapter->RenderPacket.Description, &refusal) != STATUS_SUCCESS &&
           refusal == 4u && gdi_drawn_here == 0u &&
           !adapter->GdiBoundJob.Ops[0].Skip && !adapter->GdiBoundJob.Ops[1].Skip);
  }
  state->ActiveProcess = NULL; state->ActiveFence = 0u;
  /* The CPU has no mappings it may use either: refused, nothing touched. */
  gdi_draw_refused = 1;
  assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) == STATUS_INVALID_ADDRESS &&
         state->ActiveProcess == NULL && !adapter->GdiBoundJob.Ops[0].Skip &&
         gdi_drawn_here == 0u);
  /* Every refusal of this job is its own (test_g4_refused_begin_ends_own_job.py
   * ends it): a poisoned process (3), a poisoned context (5). */
  process->Poisoned = TRUE;
  assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) == STATUS_INVALID_ADDRESS);
  process->Poisoned = FALSE; gdi_mapped_bytes = 0x1000000ULL; context->GpuvaG3Poisoned = TRUE;
  assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) == STATUS_INVALID_ADDRESS);
  context->GpuvaG3Poisoned = FALSE; gdi_mapped_bytes = 0x10000ULL; gdi_draw_refused = 0;
  assert(adapter->BackendImage.PresentCompute && adapter->BackendImage.Present.Gdi &&
         !adapter->GdiBoundJob.Ops[0].Skip && gdi_drawn_here == 0u);
  /* What the job was checked for may have changed while the CPU drew. */
  {
    static APPLE_AGX_GDI_JOB keep;
    keep = adapter->GdiBoundJob;
    gdi_draw_poisons = 1;
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) != STATUS_SUCCESS &&
           state->ActiveProcess == NULL && gdi_drawn_here == 1u);
    gdi_draw_poisons = 0; process->Poisoned = FALSE; gdi_drawn_here = 0u;
    adapter->GdiBoundJob = keep;
    before = (unsigned)adapter->GdiJobs[AdmissionGdiJobSkipped];
  }
  /* Alone, the CPU draws all of it, once, and the GPU job runs empty. */
  assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) == STATUS_SUCCESS);
  assert(gdi_drawn_here == 1u && adapter->GdiBoundJob.Ops[0].Skip == 1u &&
         adapter->GdiBoundJob.Ops[1].Skip == 1u &&
         (unsigned)adapter->GdiJobs[AdmissionGdiJobSkipped] == before + 1u);
  state->ActiveProcess = NULL; state->ActiveFence = 0u; state->ActiveContext = NULL;
  assert(AdmissionGpuvaG3BeginJob(adapter, context, 54u) == STATUS_SUCCESS &&
         gdi_drawn_here == 1u); /* a second start does not draw again */
  arena.Cpu = adapter->BackendImage.Present.Arena.Cpu;
  arena.Va = adapter->BackendImage.Present.Arena.Va;
  arena.Bytes = adapter->BackendImage.Present.Arena.Bytes;
  arena.UscBase = adapter->BackendImage.Present.Arena.UscBase;
  assert(AppleAgxGdiJobBuild(&arena, &adapter->GdiBoundJob, &built) &&
         built.Launches == 2u);
  gdi_mapped_bytes = 0x1000000ULL;

  /* The same with a bounce arena: a GPU job at once. */
  {
    static APPLE_AGX_GDI_JOB keep;
    const int gpu = dispatches;
    ULONG refusal = 0u;
    gdi_idle(adapter, state, context);
    gdi_bounce_arena = 1; gdi_mapped_bytes = 0x10000ULL;
    offset = 0u; before = gdi_cpu_jobs; drawn = gdi_drawn_here;
    assert(gdi_render(context, &b, cmd, 2u * sizeof(cmd[0]), &offset) == STATUS_SUCCESS);
    assert(gdi_submit(adapter, context, &b, 540u) == STATUS_SUCCESS);
    assert(gdi_cpu_jobs == before && dispatches == gpu + 1 &&
           adapter->BackendImage.BoundFence == 540u && gdi_bounce_in == 0u);
    keep = adapter->GdiBoundJob;
#define UNTOUCHED() (!memcmp(&keep, &adapter->GdiBoundJob, sizeof(keep)) && \
                     state->GdiBounce.Fence == 0u)
    /* behind a running job, whose results it may read: not even copied */
    state->ActiveProcess = process; state->ActiveFence = 50u;
    assert(AdmissionGpuvaG3BeginJobAs(adapter, context, 540u, TRUE,
               &adapter->RenderPacket.Description, &refusal) != STATUS_SUCCESS &&
           refusal == 4u && gdi_bounce_in == 0u && UNTOUCHED());
    state->ActiveProcess = NULL; state->ActiveFence = 0u;
    /* refused after the copy: it names its surfaces again */
    gdi_bounce_poisons = 1;
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) != STATUS_SUCCESS &&
           gdi_bounce_in == 1u && UNTOUCHED());
    gdi_bounce_poisons = 0; process->Poisoned = FALSE;
    /* a page that cannot be copied: the CPU draws */
    gdi_bounce_copy_fails = 1;
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) == STATUS_SUCCESS &&
           gdi_drawn_here == drawn + 1u && adapter->GdiBoundJob.Ops[1].Skip &&
           state->GdiBounce.Fence == 0u &&
           adapter->GdiBounce[AdmissionGdiBounceNoCopy] == 1);
    gdi_bounce_copy_fails = 0; adapter->GdiBoundJob = keep;
    state->ActiveProcess = NULL; state->ActiveFence = 0u;
    /* it runs in the arena; what the GPU reaches stays where it is */
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) == STATUS_SUCCESS &&
           gdi_drawn_here == drawn + 1u && gdi_bounce_in == 2u &&
           state->GdiBounce.Fence == 540u &&
           adapter->GdiBoundJob.Ops[0].Destination.Va == keep.Ops[0].Destination.Va &&
           adapter->GdiBoundJob.Ops[1].Destination.Va - process->BounceVa <
               APPLE_AGX_GDI_BOUNCE_BYTES &&
           !adapter->GdiBoundJob.Ops[0].Skip && !adapter->GdiBoundJob.Ops[1].Skip);
    /* nobody starts behind it before the results are back */
    assert(AdmissionGpuvaG3BeginJobAs(adapter, context, 541u, TRUE,
               &adapter->RenderPacket.Description, &refusal) != STATUS_SUCCESS &&
           refusal == 1u && state->GdiBounce.Fence == 540u);
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) != STATUS_SUCCESS &&
           state->GdiBounce.Fence == 540u);
    state->Lock = 1;
    AdmissionG3GdiBounceEnd(state, 541u); /* another job's end */
    assert(gdi_bounce_out == 0u && state->GdiBounce.Fence == 540u);
    AdmissionG3GdiBounceEnd(state, 540u);
    assert(gdi_bounce_out == 1u && state->GdiBounce.Fence == 0u);
    AdmissionG3GdiBounceEnd(state, 540u); /* a repeated completion */
    assert(gdi_bounce_out == 1u && adapter->GdiBounce[AdmissionGdiBounceLost] == 0);
    state->Lock = 0;
    /* after a reset the arena is not trusted */
    adapter->GdiBoundJob = keep;
    state->ActiveProcess = NULL; state->ActiveFence = 0u;
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) == STATUS_SUCCESS);
    context->GpuvaG3Poisoned = 1; state->Lock = 1;
    AdmissionG3GdiBounceEnd(state, 540u);
    context->GpuvaG3Poisoned = 0; state->Lock = 0;
    assert(gdi_bounce_out == 1u && state->GdiBounce.Fence == 0u &&
           adapter->GdiBounce[AdmissionGdiBounceLost] == 1 &&
           adapter->GdiJobs[AdmissionGdiJobLost] == 1);
    adapter->GdiJobs[AdmissionGdiJobLost] = 0;
    /* a job that a reset took away does not block the next one */
    adapter->GdiBoundJob = keep; state->GdiBounce.Fence = 99u;
    state->ActiveProcess = NULL; state->ActiveFence = 0u;
    gdi_mapped_bytes = 0x1000000ULL;
    assert(AdmissionGpuvaG3BeginJob(adapter, context, 540u) == STATUS_SUCCESS &&
           UNTOUCHED());
#undef UNTOUCHED
    gdi_bounce_arena = 0;
  }

  /* A second one waits in the pending queue with its own copy, and is bound
   * from there; dropped by a preemption, its private data still holds it. */
  gdi_idle(adapter, state, context);
  other = *context; other.Object.FenceOutstanding = 0u;
  ahead_run_a(adapter, context, 55u);
  offset = 0u;
  assert(gdi_render(&other, &second, &cmd[2], sizeof(cmd[2]), &offset) == STATUS_SUCCESS);
  assert(gdi_submit(adapter, &other, &second, 56u) == STATUS_SUCCESS);
  assert(adapter->G4PendingCount == 1u && adapter->G4Pending[0].Present &&
         adapter->G4Pending[0].PresentJob.Gdi == &adapter->G4Pending[0].GdiJob);
  b = second; memset(&second, 0xee, sizeof(second));
  assert(adapter->G4Pending[0].GdiJob.OpCount == 1u);
  ahead_complete_a(adapter, context, 55u);
  assert(AdmissionG4PendingBindHead(adapter));
  assert(adapter->BackendImage.BoundFence == 56u &&
         adapter->BackendImage.Present.Gdi == &adapter->GdiBoundJob &&
         adapter->GdiBoundJob.OpCount == 1u);
  gdi_idle(adapter, state, &other);
  ahead_run_a(adapter, context, 57u);
  assert(gdi_submit(adapter, &other, &b, 58u) == STATUS_SUCCESS);
  {
    KIRQL irql;
    KeAcquireSpinLock(&adapter->SchedulerLock, &irql);
    AdmissionG4PendingDropLocked(adapter, FALSE);
    KeReleaseSpinLock(&adapter->SchedulerLock, irql);
  }
  assert(adapter->G4PendingCount == 0u && other.Object.FenceOutstanding == 0u);
  gdi_idle(adapter, state, &other);
  assert(gdi_submit(adapter, &other, &b, 59u) == STATUS_SUCCESS &&
         adapter->BackendImage.BoundFence == 59u);

  /* A bind failure after the fence was claimed gives the fence back, with
   * the slot free, and the CPU draws the job. */
  gdi_idle(adapter, state, &other);
  bind_ok = 0;
  before = gdi_cpu_jobs;
  assert(gdi_submit(adapter, &other, &b, 60u) == STATUS_SUCCESS);
  bind_ok = 1;
  assert(gdi_cpu_jobs == before + 1u && replay_nop.SubmissionFenceId == 60u &&
         other.Object.FenceOutstanding == 0u &&
         adapter->RenderPacket.State == AdmissionRenderPacketEmpty &&
         adapter->Scheduler.LastSubmittedFence == 0u &&
         adapter->GdiJobs[AdmissionGdiJobCpuWhy] == 9);

  /* Nothing the GPU path meets is a refusal: the worker is busy, a surface
   * only the CPU can reach, a stopped or preempted scheduler, a dead process. */
  for (i = 0u; i < 6u; ++i) {
    static const int why[6] = {5, 7, 8, 9, 2, 1};
    gdi_idle(adapter, state, &other);
    if (i == 0u) adapter->RuntimeReady = adapter->RuntimeQueueable = 0;
    if (i == 1u) gdi_mapped_bytes = 0x20000ULL; /* the job draws in surface 2 */
    if (i == 2u) adapter->SchedulerFaulted = 1;
    if (i == 3u) adapter->Scheduler.PreemptionPhase = AppleAgxPreemptionReadyToNotify;
    if (i == 4u) other.GpuvaG3Poisoned = 1;
    if (i == 5u) adapter->GdiAccel = 0u;
    before = gdi_cpu_jobs;
    memset(&gdi_cpu_job, 0, sizeof(gdi_cpu_job));
    assert(gdi_submit(adapter, &other, &b, 61u + i) == STATUS_SUCCESS);
    assert(gdi_cpu_jobs == before + 1u &&
           !memcmp(&gdi_cpu_job, &b.Private, sizeof(gdi_cpu_job)) &&
           adapter->GdiJobs[AdmissionGdiJobCpuWhy] == why[i] &&
           adapter->RenderPacket.State == AdmissionRenderPacketEmpty &&
           other.Object.FenceOutstanding == 0u && adapter->G4PendingCount == 0u);
    other.GpuvaG3Poisoned = 0; adapter->GdiAccel = 1u;
    gdi_mapped_bytes = 0x1000000ULL;
  }
  assert(adapter->GdiJobs[AdmissionGdiJobLost] == 0 &&
         adapter->GdiJobs[AdmissionGdiJobRejected] == 0);

  /* A blit onto its own source: the kernels have no order, the CPU draws. */
  {
    static const APPLE_AGX_GDI_JOB_RECT to = {8, 8, 40, 40}, from = {0, 0, 32, 32};
    APPLE_AGX_GDI_CMD blit;
    memset(&blit, 0, sizeof(blit));
    blit.OpCode = APPLE_AGX_GDI_OP_BITBLT; blit.CommandSize = sizeof(blit);
    blit.u.BitBlt.Src = from; blit.u.BitBlt.Dst = to; blit.u.BitBlt.Rop = 1u;
    blit.u.BitBlt.SubRects = &to; blit.u.BitBlt.NumSubRects = 1u;
    blit.u.BitBlt.SrcPitch = blit.u.BitBlt.DstPitch = 256u;
    gdi_idle(adapter, state, &other);
    offset = 0u; before = gdi_cpu_jobs;
    assert(gdi_render(&other, &second, &blit, sizeof(blit), &offset) == STATUS_SUCCESS &&
           second.Private.Job.OpCount == 1u);
    assert(gdi_submit(adapter, &other, &second, 69u) == STATUS_SUCCESS &&
           gdi_cpu_jobs == before + 1u &&
           adapter->GdiJobs[AdmissionGdiJobCpuWhy] == 4);
  }

  /* Unknown private data on a GDI context: only the fence, and counted
   * unless Windows will repeat it. Another context keeps its refusal. */
  gdi_idle(adapter, state, &other);
  second = b; second.Private.Magic ^= 1u;
  before = gdi_cpu_fences;
  assert(gdi_submit(adapter, &other, &second, 70u) == STATUS_SUCCESS &&
         gdi_cpu_fences == before + 1u &&
         adapter->GdiJobs[AdmissionGdiJobLost] == 1 &&
         adapter->GdiJobs[AdmissionGdiJobLostWhy] == ADMISSION_GDI_LOST_OTHER);
  gdi_cpu_deferred = 1;
  assert(gdi_submit(adapter, &other, &second, 71u) == STATUS_SUCCESS &&
         adapter->GdiJobs[AdmissionGdiJobLost] == 1);
  gdi_cpu_deferred = 0;
  /* The switch is off: a GDI context gets the status it always got. */
  before = gdi_cpu_fences;
  adapter->GdiAccel = 0u;
  assert(gdi_submit(adapter, &other, &second, 72u) == STATUS_INVALID_PARAMETER &&
         gdi_cpu_fences == before && adapter->GdiJobs[AdmissionGdiJobLost] == 1);
  adapter->GdiAccel = 1u;
  other.Object.Flags = ADMISSION_CONTEXT_VIRTUAL_ADDRESSING;
  assert(gdi_submit(adapter, &other, &second, 72u) == STATUS_INVALID_PARAMETER &&
         gdi_cpu_fences == before);
}
