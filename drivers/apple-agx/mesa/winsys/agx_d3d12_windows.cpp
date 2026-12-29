#include <windows.h>
#include <string.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)
extern "C" {
#include "umd_internal.h"
#include "umd_asahi_owner.h"
#include "umd_asahi_batch_adapter.h"
#include "render_win32_transport.h"
}
#include "agx_win32_asahi_scene.h"
#include "agx_win32_resolve_range.h" /* GPU-COLD-3 §9 (T) */
#include "agx_win32_query_timestamp.h"
#include "agx_d3d12_windows.h"
#include "../../d3d12/agx_d3d12_shared_open.h"
#include "../../d3d12/agx_d3d12_queue_sync.h"
#include "../../d3d12/agx_d3d12_worker.h"
#include "../../d3d12/agx_d3d12_job_barriers.h"
#include "../../d3d12/agx_d3d12_ta_proof.h"
#if defined(APPLE_AGX_D3D12_PREPARED_NIR_OWNER) && APPLE_AGX_D3D12_PREPARED_NIR_OWNER
#include "../dxil/agx_owned_nir_handoff.h"
#endif
#include "agx_d3d12_view_mapping.h"
#include "agx_win32_sampler_border.h"
#include "agx_win32_asahi_layout.h"
#include "agx_win32_asahi_level_upload.h"
#include "agx_win32_tile_cached.h"
#include "agx_d3d12_level_ring.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "../dxbc/dxbc_to_nir.h"
#include "../dxbc/dxbc_tir_gs.h"
#include "../dxbc/dxbc_minmax_bits.h"
#ifdef APPLE_AGX_D3D12_DXIL
#include "../dxil/agx_dxil_to_nir.h"
#endif
#include "../dxbc/dxbc_translation_cache.h"
#include "util/format/u_format.h"
#include "util/u_surface.h"
#include "util/u_simple_shaders.h"
#include "agx_win32_shader_stats.h"
#include "agx_win32_disk_cache.h"
#include "util/blob.h"
#include "util/mesa-blake3.h"
#include "util/u_debug.h"
/* OV3 (agx_d3d12_windows.h AgxD3d12OwnerResolve*): host tests that slice
 * single owner functions compile them without this switch */
#define AGX_D3D12_OWNER_OV3 1
/* OV3 drain reasons (bit numbers of ResolveDrainReasons) */
enum : unsigned { kResolveDrainEnd = 0u, kResolveDrainNative = 1u, kResolveDrainBarrier = 2u, kResolveDrainQuery = 3u,
                  kResolveDrainRefused = 4u, kResolveDrainPresent = 5u, kResolveDrainUnflushed = 6u,
                  /* OCCLUSION-DEFER only: a command uses the destination, no room, something is destroyed */
                  kResolveDrainUse = 7u, kResolveDrainFull = 8u, kResolveDrainDestroy = 9u };
/* declared ahead of its first use in AgxD3d12OwnerDestroy (x86 clang build) */
static void owner_resolve_drain /* forward */ (AGX_D3D12_OWNER *, unsigned);
/* OCCLUSION-DEFER (agx_d3d12_windows.h AgxD3d12OwnerOcclusionDefer): the copies one execution may keep waiting. A slow
 * Portal 2 frame has 21 queries (EXP3398); a full queue is copied and starts again, one render restart per
 * AGX_D3D12_OCCLUSION_RESOLVES queries instead of one per query. */
#define AGX_D3D12_OCCLUSION_RESOLVES 256u
static void owner_occlusion_drain /* forward */ (AGX_D3D12_OWNER *, unsigned);
static void owner_occlusion_order /* forward */ (AGX_D3D12_OWNER *, const void *, unsigned long long, unsigned long long,
                                                 unsigned);

/* The D3D10 frontend's DXGI -> pipe format table (gallium/frontends/d3d10umd
 * Format.cpp, linked in the native runtime archive). */
enum pipe_format FormatTranslate(DXGI_FORMAT Format, BOOL depth);
static_assert(AGX_D3D12_SRV_SLOTS == DXBC_RESOURCE_SLOTS, "NIR SRV dimension metadata capacity");

/* D3D12 C4b owner. Construction mirrors agx_d3d10_windows.cpp
 * (AdmissionUmdRuntimeDeviceInitialize -> AgxWin32AsahiScreenCreateForWindows
 * -> AgxWin32AsahiContextCreate) with two differences: the UMD device storage
 * sits on a GPU-VA kernel context this owner creates for the D3D12 device
 * (AdmissionUmdRuntimeDeviceInitializeForQueue borrows it), and errors go to
 * the D3D12 runtime through the caller's callback. */
struct AGX_D3D12_OWNER {
  ADMISSION_UMD_ADAPTER Adapter;
  ADMISSION_UMD_DEVICE Runtime;
  ADMISSION_UMD_ASAHI_OWNER Owner;
  AGX_WIN32_ASAHI_BACKEND Backend;
  AGX_WIN32_ASAHI_OWNER_OPS OwnerOperations;
  struct pipe_screen *Screen;
  struct pipe_context *Context;
  const D3DDDI_DEVICECALLBACKS *Kernel;
  HANDLE RuntimeDevice;
  HANDLE KernelContext;
  bool QueueWaitCompleted;
  volatile LONG CreatesOutside; /* creations that left Lock for a wait */
  AgxD3d12Worker *SpareThread; /* APPLE_AGX_D3D12_CODE_SPARES; NULL: none */
  HANDLE SpareWake;
  volatile LONG SpareStop;
  AGX_D3D12_ERROR_CALLBACK Error;
  void *ErrorContext;
  UINT PendingCopies;
  UINT PendingDispatches;
  /* OV3: pipeline-statistics resolves whose copies wait for the next draw's
   * render batch (AgxD3d12OwnerResolveAfterDraw). Only inside one
   * ExecuteCommandLists whose barriers are all logged; the replay keeps the
   * destinations alive. Counters are receipt-only. */
  struct {
    struct pipe_query *Query;
    struct pipe_resource *Resource;
    unsigned Offset;
  } DeferredResolve[64];
  UINT DeferredResolves;
  bool ResolveDefer;
  UINT ResolveDeferred, ResolveIntoRender, ResolveDrained, ResolveDrainReasons;
  /* OCCLUSION-DEFER: occlusion resolves of this execution not yet copied, in their order (Query NULL: never used, a
   * zero), and the distinct resources they write. Empty between executions. */
  struct {
    struct pipe_query *Query;
    struct pipe_resource *Resource;
    unsigned Offset;
  } Occlusion[AGX_D3D12_OCCLUSION_RESOLVES];
  struct pipe_resource *OcclusionTarget[AGX_D3D12_OCCLUSION_TARGET_SLOTS];
  UINT OcclusionResolves, OcclusionTargets;
  bool OcclusionAllowed; /* the replay's word for the next resolve only */
  unsigned long long OcclusionHeapSerial[2]; /* a whole heap whose reads, whose writes reach none of the targets */
  UINT OcclusionDeferred, OcclusionDrained, OcclusionDrainReasons, OcclusionMost;
  LONGLONG DispatchTicks[4];
  UINT TimedDispatches;
  /* Immutable CPU descriptors only. Bindings and batch handles are never cached. */
  AGX_D3D12_SAMPLER ComputeSamplerDesc[AGX_D3D12_SAMPLER_SLOTS];
  void *ComputeSamplers[AGX_D3D12_SAMPLER_SLOTS];
  UINT TileCachedSeen, TileCachedLevels, TileCachedFailed; /* TILE-CACHED receipt */
  /* STREAM_KEEP receipt: reported, most outputs held, released, refused */
  UINT StreamKeepSeen, StreamKeepHeld, StreamKeepDropped, StreamKeepFailed;
  UINT PendingDraws; /* C6b: draws whose framebuffer/vertex bindings the submit drops */
  /* the framebuffer the last draw bound: Asahi's set_framebuffer_state
   * leaves the batch and dirties every state, so an unchanged framebuffer
   * is not set again (EXP1835 Multithreading: ~2050 draws a frame each
   * re-emitted all state). Clears and the submit bind their own and
   * invalidate it; u_blitter restores it. */
  struct pipe_framebuffer_state DrawFramebuffer;
  bool DrawFramebufferValid;
  /* rc76: the clears AgxD3d12OwnerDrawWithClears hands to the draw it runs
   * (NULL once the draw consumed them), and the outcome */
  const AGX_D3D12_DRAW_CLEAR *DrawClears;
  unsigned DrawClearCount, DrawClearsAbsorbed, DrawClearReason;
  /* receipt-only: QPC ticks of the draws' binding, draw_vbo and unbinding
   * and of the submit's flush and retire, reported and reset per submit
   * (measure-d3d12-owner-time) */
  LONGLONG TimeBind, TimeDrawVbo, TimeUnbind;
  UINT TimedDraws;
  /* C82 receipt-only: draw_vbo ticks of the indirect draws, the longest
   * single draw_vbo and the draws whose draw_vbo took at least 1 ms */
  LONGLONG TimeDrawVboIndirect, MaxDrawVbo;
  UINT SlowDraws;
  /* receipt-only (measure-d3d12-owner-fences): the newest submission fence
   * the previous submit reported */
  unsigned long long ReportedFence;
  unsigned long long CompletionCursor;
  /* C47: the heap bindings the next draw or dispatch uses (AgxD3d12OwnerSetHeap)
   * and their constant buffer DXBC_HEAP_TABLE_CB (range table + sampler map) */
  AGX_D3D12_HEAP_BINDING PendingHeaps[AGX_D3D12_HEAP_STAGES];
  /* the whole heap (AGX_D3D12_HEAP_BINDING::WholeSerial) the open render [0]
   * and compute [1] batch hold, as reads or also as writes */
  struct { unsigned long long Batch, Serial; bool Writes; } HeldHeap[2];
  /* PASS-JOIN: the whole heap of a stage that reaches no target of this batch */
  struct { unsigned long long Batch, Serial; bool Writes; } JoinHeap[AGX_D3D12_HEAP_CS];
  /* C61C: + the TIR/CR viewport of a wrapped GS that reads heap ranges */
  uint32_t HeapTables[AGX_D3D12_HEAP_STAGES][4 * AGX_D3D12_HEAP_RANGES + DXBC_HEAP_SAMPLER_MAP_MAX + 4];
  /* the whole table of a stage with more than AGX_D3D12_HEAP_RANGES ranges */
  uint32_t *HeapTableMore[AGX_D3D12_HEAP_STAGES];
  unsigned HeapTableMoreBytes[AGX_D3D12_HEAP_STAGES];
  float TirViewport[4];
  bool TirViewportValid;
  UINT MoreViewports; /* viewports 1..n the context holds from the last draw */
  /* EXP1829 (Multithreading's shadow pass): a PSO without a pixel shader
   * draws with this empty one -- Asahi always reads the bound FS */
  void *EmptyFs;
  unsigned SampleCount, SampleWord; /* SetSamplePositions: what the context holds */
  void *ResolveFs[2][3][2][2]; /* max; float, uint, sint; 2 or 4 samples; array */
  /* EXP1891B: a PSO without an input layout draws with this empty vertex
   * elements state -- Asahi's agx_update_vs always reads the bound one */
  void *EmptyVelems;
  /* 16-bit zeros: the indices of a draw without an index buffer */
  struct pipe_resource *ZeroIndices, *ZeroConstants; /* zero_buffer */
  /* depth and stencil tests off: every draw without a depth-stencil view */
  void *NoDepthDsa;
  UINT StripReceipts; /* strip_receipt lines since the last present */
  UINT TagReceipts;   /* tag_receipt lines since the last present */
  struct AGX_D3D12_PRESENTATION *PendingPresentations; /* C7b: released, kernel allocation still registered */
  struct AGX_D3D12_BLT *Blts; /* GDI-2: one per presentation and context that a blt present named together */
  /* C70 (EXP1905/1906 GravityMark D3D12): the linear texture every upload
   * into a compressed texture stages through. Asahi's texture_map made a
   * new staging texture per map; hundreds of mip uploads in a burst held
   * hundreds of MiB (released granules stay committed for the release
   * delay) and failed at E_OUTOFMEMORY once the app's heaps filled the
   * segment. Reused while the format matches and it is large enough. */
  struct pipe_resource *UploadStaging;
  /* C80 (EXP1899N): texture -> buffer readbacks of an imported presentation
   * surface go through this linear staging texture (GPU copy, then a CPU
   * copy from its map); reused like UploadStaging. */
  struct pipe_resource *DownloadStaging;
  /* rc103: whole-level uploads (level_upload, agx_d3d12_level_ring.h): the
   * ring buffer the compute copies read, its used bytes, the cached CPU
   * scratch the level is tiled into, a failed ring creation (not retried),
   * and receipt counters */
  AGX_D3D12_BUFFER LevelRing;
  /* K48G diagnostic (AgxD3d12OwnerDiagIndirectArgs): eight 16-byte
   * READBACK-class buffers, the call index + 1 that each one holds (0:
   * none), the next call index, and 0 unused / 1 ready / 2 failed */
  AGX_D3D12_BUFFER DiagArgs[AGX_D3D12_DIAG_ARGS_SLOTS];
  unsigned long long DiagArgsWritten[AGX_D3D12_DIAG_ARGS_SLOTS];
  unsigned long long DiagArgsNext;
  UINT DiagArgsState;
  unsigned long long LevelRingUsed;
  void *LevelScratch;
  unsigned long long LevelScratchBytes;
  void *LevelLinear; /* rc113: cached copy of the linear source */
  unsigned long long LevelLinearBytes;
  bool LevelRingFailed;
  UINT LevelUploads, LevelRingDrains;
  /* LVL-GPU: per-present counters of measure-d3d12-level-path (owner_level_path_receipt); LevelUploadsSeen = LevelUploads at
   * the previous receipt, so cpu-ring levels = new LevelUploads - new GPU levels */
  UINT LevelPath[4], LevelUploadsSeen;
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* RC65: the native-staged upload ring BO, its slice metadata, the
   * persistent CPU-visible buffers whose dirty runs may go through it, and
   * the GPU copies one Execute records from it (AgxD3d12OwnerStageUploads). */
  struct pipe_resource *UploadRingResource;
  ADMISSION_UMD_UPLOAD_RING UploadRing;
  struct AGX_D3D12_UPLOAD_TARGET { struct pipe_resource *Resource; unsigned long long Token; } *UploadTargets;
  UINT UploadTargetCount, UploadTargetCapacity;
  ADMISSION_UMD_UPLOAD_COPY UploadCopies[ADMISSION_UMD_UPLOAD_RING_COPIES];
  /* rc94: copies AgxD3d12OwnerStageUploads recorded that wait in the
   * context's compute batch for the Execute's leading dispatches
   * (AgxD3d12OwnerUploadBoundary): their count in UploadCopies, the
   * dispatches that joined them, the stage time and the context's newest
   * fence before them */
  UINT UploadDeferred, UploadDeferredCopies, UploadDeferredJoined, UploadDeferredStageUs;
  unsigned long long UploadDeferredBefore;
#endif
  /* EXP1822: D3D12 queues and lists are used from several threads (nBody's
   * async compute thread next to its render thread). The pipe_context is not
   * thread-safe, so every entry point holds this recursive lock, and
   * ExecuteCommandLists holds it across a whole replay and submission. */
  CRITICAL_SECTION Lock;
};
namespace {
struct OwnerLock {
  AGX_D3D12_OWNER *owner;
  explicit OwnerLock(AGX_D3D12_OWNER *o) : owner(o) { if (owner) EnterCriticalSection(&owner->Lock); }
  ~OwnerLock() { if (owner) LeaveCriticalSection(&owner->Lock); }
  OwnerLock(const OwnerLock &) = delete;
  OwnerLock &operator=(const OwnerLock &) = delete;
};
} // namespace
/* ASYNC_PSO: a compile outside a replay leaves the owner's lock for the parts
 * that touch nothing shared (the NIR passes and the compiler itself,
 * tests/test_compile_threads.py) and holds it again for buffers, statistics
 * and receipts. The projected agx_state.c brackets those parts with the hook.
 * Set per thread, by a caller that does not hold the lock: a compile inside a
 * replay keeps it, whoever asks. */
static thread_local AGX_D3D12_OWNER *t_compile_outside;
static bool owner_lock_mine(const AGX_D3D12_OWNER *owner) {
  return owner->Lock.OwningThread == reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetCurrentThreadId()));
}
extern "C" void AgxD3d12OwnerCompileOutside(AGX_D3D12_OWNER *owner) {
  t_compile_outside = owner && !owner_lock_mine(owner) ? owner : NULL;
}
static void owner_outside(AGX_D3D12_OWNER *owner, int leave) {
  static thread_local LONG depth;
  if (!owner) return;
  if (leave) {
    depth = owner_lock_mine(owner) ? owner->Lock.RecursionCount : 0;
    for (LONG i = 0; i < depth; ++i) LeaveCriticalSection(&owner->Lock);
  } else {
    for (; depth; --depth) EnterCriticalSection(&owner->Lock);
  }
}
static void owner_compile_outside(int leave) { owner_outside(t_compile_outside, leave); }
extern "C" void (*AgxWin32CompileOutsideHook)(int leave);
extern "C" void AgxD3d12OwnerLock(AGX_D3D12_OWNER *owner) { if (owner) EnterCriticalSection(&owner->Lock); }
extern "C" void AgxD3d12OwnerUnlock(AGX_D3D12_OWNER *owner) {
  if (!owner) return;
  /* the end of an execution that used spares; not in the pause after a refusal */
  const HANDLE wake = owner->Lock.RecursionCount == 1 && owner->Backend.CodeSpareCount < owner->Backend.CodeSpareWanted &&
      os_time_get_nano() >= owner->Backend.CodeSpareUntil ? owner->SpareWake : NULL;
  LeaveCriticalSection(&owner->Lock);
  if (wake) SetEvent(wake);
}
/* A resource creation between executions: its kernel call and its waits after a
 * refusal leave the lock too. Set only by OwnerCreateOutside. */
static thread_local AGX_D3D12_OWNER *t_create_outside;
static void owner_create_outside(int leave) {
  AGX_D3D12_OWNER *const owner = t_create_outside;
  if (owner && leave) InterlockedIncrement(&owner->CreatesOutside);
  owner_outside(owner, leave);
  if (owner && !leave) InterlockedDecrement(&owner->CreatesOutside);
}
/* The paging waits and the lock of a new buffer, for the thread of the spares
 * only: its buffer is in no list yet. */
static thread_local bool t_wait_outside;
static int owner_wait_outside(int leave) {
  if (t_wait_outside && leave >= 0) owner_create_outside(leave);
  return t_wait_outside;
}
/* Around one resource_create, with the lock held. The thread entered the lock
 * only for this creation: then the context is between two DDI calls and nothing
 * but the new resource is half made. A caller that already held it (a replay, a
 * READBACK heap with its intent set) keeps it. */
struct OwnerCreateOutside {
  explicit OwnerCreateOutside(AGX_D3D12_OWNER *owner) {
    t_create_outside = owner->Lock.RecursionCount == 1 ? owner : NULL;
  }
  ~OwnerCreateOutside() { t_create_outside = NULL; }
  OwnerCreateOutside(const OwnerCreateOutside &) = delete;
  OwnerCreateOutside &operator=(const OwnerCreateOutside &) = delete;
};
/* SPARES: keeps the spare shader buffers (agx_win32_shader_code.h) full. It
 * leaves the lock in a creation, a paging wait and pfnLockCb. The proof of a
 * map ends with a GPU wait that must keep it (the next render fence is written
 * after that wait), so it maps only while no submission is unfinished: then an
 * execution waits at most for one empty packet. Receipt measure-code-spares-wait {taken, missed,
 * refilled, dropped, refused, there now, wanted}, totals of this owner, when
 * one changed: once a second and at the end. */
static int owner_spare_idle(const void *context) {
  return AdmissionUmdGpuvaRenderIdle(&static_cast<const AGX_D3D12_OWNER *>(context)->Runtime);
}
static void owner_spare_thread(void *context) {
  auto *owner = static_cast<AGX_D3D12_OWNER *>(context);
  AGX_WIN32_ASAHI_BACKEND *const b = &owner->Backend;
  UINT values[AgxWin32CodeSpareStats + 2u] = {}, told[AgxWin32CodeSpareStats + 2u] = {};
  ULONGLONG next = 0;
  for (bool stop = false; !stop;) {
    stop = InterlockedCompareExchange(&owner->SpareStop, 0, 0) != 0;
    int more = 0;
    EnterCriticalSection(&owner->Lock);
    if (!stop) {
      OwnerCreateOutside outside(owner);
      t_wait_outside = true;
      more = AgxWin32AsahiCodeSpareFill(b);
      t_wait_outside = false;
    }
    memcpy(values, b->CodeSpareStats, sizeof(b->CodeSpareStats));
    values[AgxWin32CodeSpareStats] = b->CodeSpareCount;
    values[AgxWin32CodeSpareStats + 1u] = b->CodeSpareWanted;
    LeaveCriticalSection(&owner->Lock);
    const bool changed = memcmp(values, told, sizeof(values)) != 0;
    if (changed && (stop || GetTickCount64() >= next)) {
      AdmissionUmdDiagnostic("measure-code-spares-wait", S_OK, values, ARRAYSIZE(values));
      memcpy(told, values, sizeof(told));
      next = GetTickCount64() + 1000u;
    }
    if (!stop && more <= 0)
      (void)WaitForSingleObject(owner->SpareWake, more ? 10u : memcmp(values, told, sizeof(values)) ? 1000u : INFINITE);
  }
}
static void owner_spares_stop(AGX_D3D12_OWNER *owner) {
  if (owner->SpareThread) {
    InterlockedExchange(&owner->SpareStop, 1);
    SetEvent(owner->SpareWake);
    (void)AgxD3d12WorkerStop(owner->SpareThread);
    owner->SpareThread = NULL;
  }
  if (owner->SpareWake) CloseHandle(owner->SpareWake);
  owner->SpareWake = NULL;
}
static void owner_spares_start(AGX_D3D12_OWNER *owner) {
  char text[4] = {};
  const DWORD n = GetEnvironmentVariableA("APPLE_AGX_D3D12_CODE_SPARES", text, sizeof(text));
  unsigned wanted = 0;
  if (!n || n >= sizeof(text)) return;
  for (const char *c = text; *c; ++c) {
    if (*c < '0' || *c > '9') return;
    wanted = wanted * 10u + static_cast<unsigned>(*c - '0');
  }
  if (!wanted) return;
  owner->SpareWake = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (!owner->SpareWake) return;
  owner->Backend.CodeSpareIdle = owner_spare_idle;
  owner->Backend.CodeSpareContext = owner;
  owner->Backend.CodeSpareWanted = wanted < AGX_WIN32_CODE_SPARES_MAX ? wanted : AGX_WIN32_CODE_SPARES_MAX;
  owner->SpareThread = AgxD3d12WorkerStart(owner_spare_thread, owner);
  if (!owner->SpareThread) {
    owner->Backend.CodeSpareWanted = 0;
    owner_spares_stop(owner);
  }
}
/* SPARES end */
static struct pipe_resource *owner_resource_create(AGX_D3D12_OWNER *owner, const struct pipe_resource *templ) {
  OwnerCreateOutside outside(owner);
  return owner->Screen->resource_create(owner->Screen, templ);
}
static struct pipe_resource *owner_resource_create(AGX_D3D12_OWNER *owner, const struct pipe_resource *templ,
                                                   uint64_t modifier) {
  OwnerCreateOutside outside(owner);
  return owner->Screen->resource_create_with_modifiers(owner->Screen, templ, &modifier, 1);
}

/* RC22: identify the actual CPU storage, not an environment setting. Only
 * an active mapped T13 allocation proves this pointer is cached process RAM.
 * The caller owns the resource for the lifetime of its descriptor heap. */
extern "C" BOOL AgxD3d12OwnerCpuMapIsPrivate(AGX_D3D12_OWNER *owner, const void *cpu) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!owner || !cpu) return FALSE;
  auto *runtime = &owner->Runtime;
  BOOL found = FALSE;
  AcquireSRWLockShared(&runtime->ScreenBufferLock);
  for (UINT i = 0; i < ADMISSION_UMD_SCREEN_BUFFER_SCAN(runtime); ++i) {
    const auto *slot = &runtime->ScreenBuffers[i];
    if (slot->Active && !slot->Transition && slot->HeapStaging && slot->Mapped &&
        slot->PrivateStaging == cpu && slot->LockedBase == cpu) {
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&runtime->ScreenBufferLock);
  return found;
#else
  (void)cpu;
  return FALSE;
#endif
}

/* Called under the owner lock around one Execute, including intermediate
 * flushes during replay. Counts checked-copy bytes, not GPU-blitter bytes. */
extern "C" void AgxD3d12OwnerMeasureHeapStaging(AGX_D3D12_OWNER *owner, BOOL begin) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!owner || !owner->Runtime.HeapStaging) return;
  auto *runtime = &owner->Runtime;
  if (!begin) {
    const UINT values[] = {1u,
      static_cast<UINT>(runtime->HeapStagingDirtyBytes), static_cast<UINT>(runtime->HeapStagingDirtyBytes >> 32),
      static_cast<UINT>(runtime->HeapStagingUploadBytes), static_cast<UINT>(runtime->HeapStagingUploadBytes >> 32),
      static_cast<UINT>(runtime->HeapStagingDownloadBytes), static_cast<UINT>(runtime->HeapStagingDownloadBytes >> 32)};
    AdmissionUmdDiagnostic("measure-d3d12-heap-staging", S_OK, values, 7u);
    /* RC64 measure-copy-escape-class {1, 12 x (count << 20 | us) for query,
     * upload, download x slot <=64 KiB, <=1 MiB, <=16 MiB, larger, the same
     * for escapes outside a slot transfer, total count, total us}. Count and
     * us saturate at 12 and 20 bits; the totals at 32 bits. */
    UINT classes[16] = {1u};
    unsigned long long count = 0, micros = 0;
    for (UINT i = 0; i < 13u; ++i) {
      const UINT n = runtime->CopyEscapeCount[i] < 0xfffu ? runtime->CopyEscapeCount[i] : 0xfffu;
      const unsigned long long us = runtime->CopyEscapeMicros[i];
      classes[1u + i] = (n << 20) | static_cast<UINT>(us < 0xfffffull ? us : 0xfffffull);
      count += runtime->CopyEscapeCount[i];
      micros += us;
    }
    classes[14] = static_cast<UINT>(count < 0xffffffffull ? count : 0xffffffffull);
    classes[15] = static_cast<UINT>(micros < 0xffffffffull ? micros : 0xffffffffull);
    if (count) AdmissionUmdDiagnostic("measure-copy-escape-class", S_OK, classes, 16u);
    /* RC68 measure-copy-escape-gate {1, then for query, upload, download:
     * escapes sent with the no-reference proof, run beside this device's
     * own job, waited for a job, us spent in the waited ones}. */
    UINT gate[13] = {1u};
    unsigned long long gated = 0;
    for (UINT op = 0; op < 3u; ++op) {
      for (UINT k = 0; k < 3u; ++k) gate[1u + op * 4u + k] = runtime->CopyEscapeGate[op][k];
      const unsigned long long us = runtime->CopyEscapeGateWaitMicros[op];
      gate[4u + op * 4u] = static_cast<UINT>(us < 0xffffffffull ? us : 0xffffffffull);
      gated += runtime->CopyEscapeGate[op][0] + runtime->CopyEscapeGate[op][1] +
               runtime->CopyEscapeGate[op][2];
    }
    if (gated) AdmissionUmdDiagnostic("measure-copy-escape-gate", S_OK, gate, 13u);
  }
  runtime->HeapStagingDirtyBytes = runtime->HeapStagingUploadBytes = runtime->HeapStagingDownloadBytes = 0;
  for (UINT i = 0; i < 13u; ++i) {
    runtime->CopyEscapeCount[i] = 0u;
    runtime->CopyEscapeMicros[i] = 0ull;
  }
  for (UINT op = 0; op < 3u; ++op) {
    for (UINT k = 0; k < 3u; ++k) runtime->CopyEscapeGate[op][k] = 0u;
    runtime->CopyEscapeGateWaitMicros[op] = 0ull;
  }
#else
  (void)owner; (void)begin;
#endif
}

/* GDI-2: the kernel may still copy for a blt present on Context that named Presentation */
struct AGX_D3D12_BLT {
  struct AGX_D3D12_BLT *Next;
  const void *Presentation;
  HANDLE Context;
};
/* C7b: a presentation texture (agx_d3d10_windows.cpp
 * AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE) */
struct AGX_D3D12_PRESENTATION {
  ADMISSION_UMD_RESOURCE Resource;
  AGX_WIN32_SCREEN_BUFFER RenderBuffer;
  struct pipe_resource *RenderResource;
  /* C40: a swapchain format the presentation path does not store (10-bit):
   * the application renders this texture, PreparePresent converts it into
   * RenderResource (NULL: RenderResource is the application's texture) */
  struct pipe_resource *Converted;
  struct AGX_D3D12_PRESENTATION *Next;
};

/* Destroys released presentations whose kernel allocation the screen no
 * longer tracks (agx_d3d10_windows.cpp collect_presentations). */
static BOOL collect_presentations(AGX_D3D12_OWNER *owner) {
  struct AGX_D3D12_PRESENTATION **link = &owner->PendingPresentations;
  while (*link) {
    struct AGX_D3D12_PRESENTATION *record = *link;
    (void)AgxWin32AsahiCollect(&owner->Backend);
    if (AdmissionUmdScreenAllocationRegistered(&owner->Runtime, record->Resource.KernelAllocation)) {
      link = &record->Next;
      continue;
    }
    D3D10DDI_HDEVICE device = {};
    D3D10DDI_HRESOURCE resource = {};
    device.pDrvPrivate = &owner->Runtime;
    resource.pDrvPrivate = &record->Resource;
    AdmissionUmdDestroyResource(device, resource);
    *link = record->Next;
    HeapFree(GetProcessHeap(), 0, record);
  }
  return owner->PendingPresentations == NULL;
}

/* The GPUVA transport returns bool to Mesa, but retains the callback cause.
 * Accepted work with uncertain completion is never a recoverable OOM.
 * E_INVALIDARG and E_NOTIMPL are the codes of a refused command, which the
 * replay leaves out: a failed submission or wait never returns them. */
static HRESULT owner_failure(AGX_D3D12_OWNER *owner, HRESULT fallback) {
  const HRESULT cause = owner->Runtime.GpuvaFailure;
  if (cause == E_OUTOFMEMORY && owner->Runtime.DrawTerminal)
    return DXGI_ERROR_DEVICE_HUNG;
  if (cause == E_INVALIDARG || cause == E_NOTIMPL) return DXGI_ERROR_DEVICE_HUNG;
  return FAILED(cause) ? cause : fallback;
}

extern "C" void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER *owner, HRESULT error) {
  OwnerLock lock(owner);
  /* {no more work is accepted, the kernel's refusal, the buffer table's, the batch context is faulted}: what an
   * error rests on, the first 16 of a process */
  static volatile LONG records;
  if (owner && InterlockedIncrement(&records) <= 16) {
    const UINT state[] = {owner->Runtime.DrawTerminal ? 1u : 0u, static_cast<UINT>(owner->Runtime.GpuvaFailure),
                          static_cast<UINT>(owner->Runtime.LastScreenError),
                          owner->Context && AgxWin32AsahiContextFaulted(owner->Context) ? 1u : 0u};
    AdmissionUmdDiagnostic("reject-d3d12-owner-state", error, state, 4u);
  }
  if (owner && (error == DXGI_ERROR_DEVICE_REMOVED || error == DXGI_ERROR_DEVICE_HUNG ||
                owner->Runtime.DrawTerminal))
    AdmissionUmdScreenCpuAccessSnapshot(&owner->Runtime, error, 2u);
}

static void owner_cpu_pointer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer, UINT event) {
  if (!owner || !buffer || !buffer->Resource || !buffer->Cpu || buffer->Bytes <= (16ULL << 20)) return;
  AGX_WIN32_RELOC_ALLOCATION identity = {};
  if (AgxWin32AsahiResourceIdentity(static_cast<struct pipe_resource *>(buffer->Resource), &identity))
    AdmissionUmdScreenCpuAccessEvent(&owner->Runtime, identity.Token, event);
}

extern "C" void AgxD3d12OwnerRecordHeapMap(AGX_D3D12_OWNER *owner,
    const AGX_D3D12_BUFFER *buffer, BOOL map) {
  OwnerLock lock(owner);
  owner_cpu_pointer(owner, buffer, map ? AdmissionCpuHeapMap : AdmissionCpuHeapUnmap);
}

static VOID APIENTRY owner_error(D3D10DDI_HRTCORELAYER handle, HRESULT error) {
  AGX_D3D12_OWNER *owner = static_cast<AGX_D3D12_OWNER *>(handle.handle);
  AgxD3d12OwnerRecordError(owner, error);
  if (owner && owner->Error) owner->Error(owner->ErrorContext, error);
}

#define ADMISSION_UMD_WATCH_WINDOWS
#include "umd_va_watch.h"
extern "C" void (*AgxWin32BoIdentityHook)(unsigned, unsigned,
    unsigned long long, unsigned long long, unsigned, const char *);
static void owner_bo_identity(unsigned event, unsigned token,
    unsigned long long va, unsigned long long bytes, unsigned flags, const char *label) {
  if(!AdmissionUmdWatchVa()) return;
  UINT v[16]={event,token,0u,(UINT)va,(UINT)(va>>32),(UINT)bytes,(UINT)(bytes>>32),flags};
  /* Fixed 32-byte label, zero-filled, no borrowed pointer in the log. */
  if(label) for(unsigned i=0;i<32u && label[i];++i)
    reinterpret_cast<char *>(&v[8])[i]=label[i];
  AdmissionUmdDiagnostic("measure-watch-bo",S_OK,v,ARRAYSIZE(v));
}
static void owner_watch_resource(AGX_D3D12_OWNER *owner,struct pipe_resource *resource,UINT kind) {
  if(!AdmissionUmdWatchVa() || !resource) return;
  AGX_WIN32_RELOC_ALLOCATION identity={};
  if(!AgxWin32AsahiResourceIdentity(resource,&identity)) return;
  auto *device=&owner->Runtime;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  for(UINT i=0;i<ADMISSION_UMD_SCREEN_BUFFER_SCAN(device);++i) {
    const auto *slot=&device->ScreenBuffers[i];
    if(!slot->Active || slot->Token!=identity.Token) continue;
    const ULONGLONG ptr=(ULONGLONG)(ULONG_PTR)resource;
    UINT v[]={kind,(UINT)ptr,(UINT)(ptr>>32),(UINT)slot->Token,(UINT)(slot->Token>>32),
        slot->KernelAllocation,(UINT)slot->CanonicalGpuVa,(UINT)(slot->CanonicalGpuVa>>32),
        (UINT)slot->Bytes,(UINT)(slot->Bytes>>32),(UINT)resource->target,(UINT)resource->format,
        resource->width0,resource->height0,resource->depth0,resource->array_size};
    AdmissionUmdDiagnostic("measure-watch-resource",S_OK,v,ARRAYSIZE(v));
    break;
  }
  ReleaseSRWLockShared(&device->ScreenBufferLock);
}

static void receipt(PCSTR stage, HRESULT status, UINT a, UINT b, UINT c) {
  const UINT values[] = {a, b, c};
  AdmissionUmdDiagnostic(stage, status, values, 3u);
}
static void receipt(PCSTR stage, HRESULT status, UINT a, UINT b, UINT c, UINT d, UINT e) {
  const UINT values[] = {a, b, c, d, e};
  AdmissionUmdDiagnostic(stage, status, values, 5u);
}
static void receipt(PCSTR stage, HRESULT status, UINT a, UINT b, UINT c, UINT d, UINT e, UINT f) {
  const UINT values[] = {a, b, c, d, e, f};
  AdmissionUmdDiagnostic(stage, status, values, 6u);
}

/* T5b switches, each exactly "1", read once per process, default off:
 * APPLE_AGX_D3D12_CRAWL_BINDFUL (step A, the screen's backend flag
 * D3dCrawlBindful) and APPLE_AGX_D3D12_SRV_STATIC_FIRST (step B2, the DXIL
 * frontend's DXBC_BINDING_SRV_STATIC_FIRST limit flag). */
static bool t5b_switch(const char *name) {
  char value[2] = {};
  return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
}
static bool t5b_crawl_bindful() {
  static const bool on = t5b_switch("APPLE_AGX_D3D12_CRAWL_BINDFUL");
  return on;
}
static bool t5b_srv_static_first() {
  static const bool on = t5b_switch("APPLE_AGX_D3D12_SRV_STATIC_FIRST");
  return on;
}
/* SRV-1 (investigation/analysis/D3D12-SRV1-buffer-srv-loads.md): raw/
 * structured SRV slots below DXBC_NIR_MAX_SRV_SSBOS are read as read-only
 * shader buffers (DXBC_BINDING_SRV_SSBO); APPLE_AGX_D3D12_SRV_SSBO=0 goes
 * back to texel fetches. bind_stage binds those buffers whatever the
 * switch, so a pipeline compiled either way reads its views. */
static bool srv1_ssbo() {
  char value[2] = {};
  static const bool on = GetEnvironmentVariableA("APPLE_AGX_D3D12_SRV_SSBO", value, sizeof(value)) != 1 || value[0] != '0';
  return on;
}
/* projected agx_state.c (native-asahi-batch-lifecycle.py
 * project_crawl_bindful): the samples step A moved on this thread since
 * the last call */
extern "C" unsigned agx_win32_crawl_bindful_take(void);
/* T5b compile receipt "measure-d3d12-bindful" (only while a T5b switch is
 * set): hash hi, hash lo, stage | SRV slots that B2 moved off their
 * (space, register) rank << 8, samples step A moved, switches (1 A, 2 B2).
 * Takes the step A count of the create call it follows. */
static void t5b_receipt(const UINT *tokens, mesa_shader_stage stage, const struct dxbc_binding_map *map) {
  const unsigned moved = agx_win32_crawl_bindful_take();
  const UINT switches = (t5b_crawl_bindful() ? 1u : 0u) | (t5b_srv_static_first() ? 2u : 0u);
  if (!switches) return;
  UINT reordered = 0;
  if (map && dxbc_binding_map_whole(map)) {
    for (uint32_t i = 0; i < map->count; ++i) {
      const struct dxbc_binding &b = *dxbc_binding_at(map, i);
      if (b.kind != DXBC_BINDING_SRV || (b.flags & DXBC_BINDING_HEAP)) continue;
      UINT rank = 0;
      for (uint32_t j = 0; j < map->count; ++j) {
        const struct dxbc_binding &o = *dxbc_binding_at(map, j);
        if (o.kind == DXBC_BINDING_SRV && !(o.flags & DXBC_BINDING_HEAP) &&
            (o.space < b.space || (o.space == b.space && o.reg < b.reg)))
          ++rank;
      }
      if (rank != b.slot) ++reordered;
    }
  }
  unsigned long long hash = 0;
  if (tokens && tokens[1] >= 2 && tokens[1] < 0x4000000u) hash = agx_win32_shader_hash(tokens, tokens[1] * 4u);
  receipt("measure-d3d12-bindful", S_OK, static_cast<UINT>(hash >> 32), static_cast<UINT>(hash),
          static_cast<UINT>(stage) | (reordered & 0xffffffu) << 8, moved, switches);
}
/* RC74 receipt-only: the AGX statistics of every compiled shader part
 * (agx_win32_shader_stats.h), tagged with the D3D shader being compiled:
 * the compute shader around create_compute_state, the pipeline's stages
 * around draw_vbo (Asahi compiles graphics variants there). A part compiled
 * outside a tag (meta shaders, a draw's GS/tessellation helpers) carries
 * stage | 0x100 and hash 0. */
struct ShaderStatsTag {
  unsigned long long Hash;
  UINT Bytes, Block, Shared;
};
static thread_local const ShaderStatsTag *t_stats_tag[MESA_SHADER_COMPUTE + 1];
/* N6: prefix-cut diagnostic of the projected compiler (agx_compile.c,
 * mesa/scripts/native-asahi-latency-schedule.py) */
extern "C" void agx_win32_diag_cut_begin(uint32_t tag);
extern "C" int agx_win32_diag_cut_end(uint32_t out[4]);
/* L1 r2 (SHARED-LOAD-CSE-L1-R2.md): the kernel's tag for APPLE_AGX_SHARED_LOAD_CSE_TAGS and the keep receipt */
extern "C" void agx_win32_l1_begin(uint32_t tag);
extern "C" int agx_win32_l1_end(uint32_t out[9]);
extern "C" int agx_win32_order_end(uint32_t out[8]);
/* SHARED-NARROW: threadgroup accesses made 16 bits wide by the compile just done on this thread */
extern "C" uint32_t agx_win32_narrow_end(uint32_t *code);
extern "C" uint32_t agx_win32_index_end(void);
extern "C" uint32_t agx_win32_nest_end(void);
extern "C" uint32_t agx_win32_store_direct_end(void);
static ShaderStatsTag shader_stats_tag(const UINT *tokens) {
  ShaderStatsTag tag = {};
  if (tokens && tokens[1] >= 2 && tokens[1] < 0x4000000u) {
    tag.Bytes = tokens[1] * 4u;
    tag.Hash = agx_win32_shader_hash(tokens, tag.Bytes);
  }
  return tag;
}
static void shader_stats_message(void *data, unsigned *id, enum util_debug_type type, const char *fmt, va_list args) {
  (void)data;
  (void)id;
  if (type != UTIL_DEBUG_TYPE_SHADER_INFO || !fmt) return;
  char text[512];
  const int length = vsnprintf(text, sizeof(text), fmt, args);
  struct agx_win32_shader_stats stats;
  if (length <= 0 || length >= static_cast<int>(sizeof(text)) || !agx_win32_parse_shader_stats(text, &stats)) return;
  const int stage = agx_win32_shader_stats_stage(stats.stage);
  const ShaderStatsTag *tag = stage >= 0 ? t_stats_tag[stage] : NULL;
  UINT v[AGX_WIN32_STATS_COUNT] = {};
  v[AGX_WIN32_STATS_HASH_HI] = tag ? static_cast<UINT>(tag->Hash >> 32) : 0u;
  v[AGX_WIN32_STATS_HASH_LO] = tag ? static_cast<UINT>(tag->Hash) : 0u;
  v[AGX_WIN32_STATS_STAGE] = (stage >= 0 ? static_cast<UINT>(stage) : 0xffu) | (tag ? 0u : 0x100u);
  v[AGX_WIN32_STATS_BYTES] = tag ? tag->Bytes : 0u;
  v[AGX_WIN32_STATS_INSTRS] = stats.instrs;
  v[AGX_WIN32_STATS_ALU] = stats.alu;
  v[AGX_WIN32_STATS_GPRS] = stats.gprs;
  v[AGX_WIN32_STATS_THREADS] = stats.threads;
  v[AGX_WIN32_STATS_SCRATCH] = stats.scratch;
  v[AGX_WIN32_STATS_SPILLS] = stats.spills;
  v[AGX_WIN32_STATS_FILLS] = stats.fills;
  v[AGX_WIN32_STATS_LOOPS] = stats.loops;
  v[AGX_WIN32_STATS_CODE] = stats.code;
  v[AGX_WIN32_STATS_PREAMBLE] = stats.preamble;
  v[AGX_WIN32_STATS_BLOCK] = tag ? tag->Block : 0u;
  v[AGX_WIN32_STATS_SHARED] = tag ? tag->Shared : 0u;
  AdmissionUmdDiagnostic("measure-d3d12-shader-stats", S_OK, v, AGX_WIN32_STATS_COUNT);
}
/* the tags of one compile (compute) or one draw (graphics), restored after */
struct ShaderStatsScope {
  const ShaderStatsTag *saved[MESA_SHADER_COMPUTE + 1];
  explicit ShaderStatsScope(const ShaderStatsTag *const tags[MESA_SHADER_COMPUTE + 1]) {
    memcpy(saved, t_stats_tag, sizeof(saved));
    memcpy(t_stats_tag, tags, sizeof(saved));
  }
  ~ShaderStatsScope() { memcpy(t_stats_tag, saved, sizeof(saved)); }
  ShaderStatsScope(const ShaderStatsScope &) = delete;
  ShaderStatsScope &operator=(const ShaderStatsScope &) = delete;
};
/* a draw's stage tags (Asahi compiles graphics variants in draw_vbo) */
struct ShaderStatsDraw {
  ShaderStatsTag tags[5];
  const ShaderStatsTag *saved[MESA_SHADER_COMPUTE + 1];
  explicit ShaderStatsDraw(const AGX_D3D12_GRAPHICS *graphics) : tags() {
    static const mesa_shader_stage stages[5] = {MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
                                                MESA_SHADER_GEOMETRY, MESA_SHADER_FRAGMENT};
    memcpy(saved, t_stats_tag, sizeof(saved));
    memset(t_stats_tag, 0, sizeof(saved));
    for (unsigned i = 0; graphics && i < 5; ++i) {
      tags[i].Hash = graphics->StatsHash[i];
      tags[i].Bytes = graphics->StatsBytes[i];
      if (tags[i].Bytes) t_stats_tag[stages[i]] = &tags[i];
    }
  }
  ~ShaderStatsDraw() { memcpy(t_stats_tag, saved, sizeof(saved)); }
  ShaderStatsDraw(const ShaderStatsDraw &) = delete;
  ShaderStatsDraw &operator=(const ShaderStatsDraw &) = delete;
};
/* RC75: with any trace (refusals-only included; "measure-" receipts pass
 * its filter, AdmissionUmdMeasureEnabled). One receipt per compiled part,
 * at creation (compute) or at the first draw of a variant (graphics):
 * EXP2000 (APPLE_AGX_UMD_REFUSALS_ONLY=1) had none. Asahi computes the
 * statistics on every compile (agx_state.c agx_compile_nir); the callback
 * only formats them. */
static void install_shader_stats(struct pipe_context *pipe) {
  if (!pipe || !pipe->set_debug_callback || !AdmissionUmdMeasureEnabled()) return;
  struct util_debug_callback callback = {};
  callback.debug_message = shader_stats_message;
  pipe->set_debug_callback(pipe, &callback);
}

/* EXP1851: a refused batch faults the backend and Asahi's next BO allocation
 * fails silently; report refusals as the D3D10 owner does (reject-batch
 * {kind, site, detail0, detail1}; kind 4 = backend failure). */
extern "C" void (*AgxWin32BatchRefusalHook)(unsigned kind, unsigned site, unsigned detail0, unsigned detail1);
extern "C" void (*AgxWin32BackendFailHook)(unsigned site);
static void owner_batch_refusal(unsigned kind, unsigned site, unsigned detail0, unsigned detail1) {
  const UINT values[] = {kind, site, detail0, detail1};
  AdmissionUmdDiagnostic("reject-batch", E_FAIL, values, 4u);
}
/* Private scenes in use: agx_win32_gpuva_batch.c AgxWin32SceneUseHook names
 * the words. A wait's time is this line's qpc minus the qpc of the
 * reject-private-escape line before it on the same thread. */
extern "C" void (*AgxWin32SceneUseHook)(const unsigned *values, unsigned count);
static void owner_scene_use(const unsigned *values, unsigned count) {
  AdmissionUmdDiagnostic("measure-d3d12-scene-wait", S_OK, values, count);
}
static void owner_backend_fail(unsigned site) { owner_batch_refusal(4u, site, 0u, 0u); }
/* C82 (EXP1899N Night Raid: ~50-80 ms of draw_vbo per frame in ~540
 * GBuffer draws, 1.2 us per draw elsewhere): the Asahi perf_debug reasons
 * (variant compiles, flush and sync causes) reach AgxWin32PerfNote on
 * Windows, but only the D3D10 owner listened. The same receipt as
 * agx_d3d10_windows.cpp AgxD3d10PerfNote: per-process counts, digits folded
 * to '#', one "measure-perf-reason" line per changed entry {serial, new
 * count, total, presents, text}. The text carries 40 characters (EXP1914:
 * 23 cut the cause off, "Flush reader due to: Wri"), and the table is
 * reported every 512 messages, every 64 presents and at owner destruction,
 * so a short run (GravityMark D3D12: 29 frames) keeps its tail. */
extern "C" void (*AgxWin32PerfHook)(const char *message);
#ifdef APPLE_AGX_GPUVA_WINSYS
/* Q20/EXP2108-2109: sixteen tracked submissions by default, exact "0"
 * restores four. Configure both owners together before D3D12 submission.
 * this does not change GPU execution depth or other frontends' defaults. */
static void configure_submission_window(AGX_D3D12_OWNER *owner) {
  static_assert(AGX_GPUVA_IN_FLIGHT == AGX_SUBMISSION_WINDOW_DEFAULT,
                "winsys default submission window");
  static_assert(ADMISSION_UMD_IN_FLIGHT_SETS == AGX_SUBMISSION_WINDOW_DEFAULT,
                "runtime default submission window");
  char value[2] = {};
  const unsigned limit =
      GetEnvironmentVariableA("APPLE_AGX_D3D12_SUBMISSION_WINDOW", value, sizeof(value)) == 1 && value[0] == '0'
          ? AGX_SUBMISSION_WINDOW_DEFAULT : AGX_SUBMISSION_WINDOW_MAX;
  owner->Backend.Gpuva.SubmissionWindow = limit;
  owner->Runtime.SubmissionWindow = limit;
}
/* Q21: reclaim completed native batches before allocating the next one's
 * pools/encoder. A fresh residency operation can otherwise wait for a newer
 * job even though reusable completed storage is still held by old batches. */
static void configure_batch_reclaim(AGX_D3D12_OWNER *owner) {
  char value[2] = {};
  owner->Backend.ReclaimBeforeBatch =
      GetEnvironmentVariableA("APPLE_AGX_D3D12_RECLAIM_BEFORE_BATCH", value, sizeof(value)) == 1 && value[0] == '1';
}
#endif

/* Publish the immutable diagnostic bridge before the first owner can
 * Execute. Later owner creation must not race active native hook readers. */
static INIT_ONCE owner_wait_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK owner_wait_init(PINIT_ONCE, PVOID, PVOID *) {
  AgxWin32WaitBeginHook = AdmissionUmdWaitBegin;
  AgxWin32WaitEndHook = AdmissionUmdWaitEnd;
  AgxWin32CompileOutsideHook = owner_compile_outside;
  AgxWin32CreateOutsideHook = owner_create_outside;
  return TRUE;
}
static SRWLOCK owner_perf_lock = SRWLOCK_INIT;
static struct { UINT Hash, Count, Reported; char Text[40]; } owner_perf_table[48];
static UINT owner_perf_total, owner_perf_serial, owner_perf_lines, owner_perf_reported_presents;
static volatile LONG owner_presents;
/* under owner_perf_lock */
static void owner_perf_report() {
  /* Keep the startup detail budget, then one aggregate sample per 64
   * presents for the rest of the process lifetime (at most 48 rows/sample). */
  if (owner_perf_lines >= 4096u &&
      static_cast<UINT>(owner_presents) - owner_perf_reported_presents < 64u) return;
  ++owner_perf_serial;
  owner_perf_reported_presents = static_cast<UINT>(owner_presents);
  for (UINT i = 0; i < ARRAYSIZE(owner_perf_table) && owner_perf_table[i].Count; ++i) {
    if (owner_perf_table[i].Count == owner_perf_table[i].Reported) continue;
    UINT values[14] = {owner_perf_serial, owner_perf_table[i].Count - owner_perf_table[i].Reported, owner_perf_total,
                       static_cast<UINT>(owner_presents)};
    memcpy(&values[4], owner_perf_table[i].Text, sizeof(owner_perf_table[i].Text));
    owner_perf_table[i].Reported = owner_perf_table[i].Count;
    ++owner_perf_lines;
    AdmissionUmdDiagnostic("measure-perf-reason", S_OK, values, ARRAYSIZE(values));
  }
}
static void owner_perf_note(const char *message) {
  char text[40] = {0};
  UINT hash = 2166136261u, index;
  for (UINT i = 0; message && message[i] && message[i] != '\n' && i < 63u; ++i) {
    const char c = message[i] >= '0' && message[i] <= '9' ? '#' : message[i];
    hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    if (i < sizeof(text)) text[i] = c;
  }
  AcquireSRWLockExclusive(&owner_perf_lock);
  for (index = 0; index + 1u < ARRAYSIZE(owner_perf_table); ++index)
    if (!owner_perf_table[index].Count || owner_perf_table[index].Hash == hash) break;
  if (!owner_perf_table[index].Count) {
    static const char other[40] = "(other)";
    owner_perf_table[index].Hash = hash;
    memcpy(owner_perf_table[index].Text, index + 1u < ARRAYSIZE(owner_perf_table) ? text : other, sizeof(text));
  }
  ++owner_perf_table[index].Count;
  if ((++owner_perf_total & 511u) == 0u || static_cast<UINT>(owner_presents) - owner_perf_reported_presents >= 64u)
    owner_perf_report();
  ReleaseSRWLockExclusive(&owner_perf_lock);
}
static void owner_perf_flush() {
  AcquireSRWLockExclusive(&owner_perf_lock);
  owner_perf_report();
  ReleaseSRWLockExclusive(&owner_perf_lock);
}
/* C85 (EXP1916 GravityMark D3D12: heap creation ~4 ms per MiB):
 * measure-bo-create {MiB, class, allocation us, GPU VA bind us, association
 * us} of each BO creation of at least 10 ms (agx_win32_asahi_bo.c) */
extern "C" void (*AgxWin32BoTimeHook)(unsigned mib, unsigned cls, unsigned create_us, unsigned bind_us,
                                      unsigned associate_us);
/* measure-bo-pressure-wait {retries, own submissions waited for, us, 4 KiB pages, served}: a refused BO creation that was
 * tried again */
extern "C" void (*AgxWin32BoPressureHook)(unsigned attempts, unsigned waits, unsigned us, unsigned pages, unsigned served);
static void owner_bo_pressure(unsigned attempts, unsigned waits, unsigned us, unsigned pages, unsigned served) {
  const UINT values[] = {attempts, waits, us, pages, served};
  AdmissionUmdDiagnostic("measure-bo-pressure-wait", S_OK, values, 5u);
}
/* measure-bo-kinds {KiB, idle KiB} of each AgxWin32Kind*, at a refused creation before memory is given back
 * (tools/decode_umd_memory.py) */
static void owner_bo_kinds(const unsigned values[2 * AgxWin32KindCount]) {
  AdmissionUmdDiagnostic("measure-bo-kinds", E_OUTOFMEMORY, values, 2u * AgxWin32KindCount);
}
extern "C" void (*AgxWin32GpuOnlyMapHook)(unsigned token, unsigned flags);
static void owner_gpu_only_map(unsigned token, unsigned flags) {
  const UINT values[] = {token, 0u, flags};
  AdmissionUmdDiagnostic("measure-gpu-only-map", E_INVALIDARG, values, 3u);
}
/* EXP3199 receipt: "measure-variant-cache" {lookups, hits, misses, stores,
 * evictions, entries, bytes, miss_blake3_lo, miss_blake3_hi, presents}
 * every 64 lookups of the process-lifetime shader variant store
 * (agx_win32_variant_cache.h), as the D3D10 owner reports it. */
extern "C" void (*AgxWin32VariantCacheHook)(const uint32_t *values, unsigned count);
static void owner_variant_cache(const uint32_t *values, unsigned count) {
  static volatile LONG lines;
  UINT words[10] = {0};
  if (!values || count != 9u || InterlockedIncrement(&lines) > 4096) return;
  for (UINT i = 0; i < 9u; ++i) words[i] = values[i];
  words[9] = static_cast<UINT>(owner_presents);
  AdmissionUmdDiagnostic("measure-variant-cache", S_OK, words, ARRAYSIZE(words));
}
extern "C" void (*AgxWin32PassStoreHook)(const uint32_t *values, unsigned count); /* AdmissionUmdPassStoreReceipt */
extern "C" void agx_win32_pass_store_last(void);
/* EXP3205 receipt: "measure-d3d12-cache-hit" {shader hi, lo, source hi, lo,
 * stage (| 0x100 untagged, as in the shader statistics), nir_blake3 lo, hi,
 * binary bytes, code hash of this hit, code hash of the source's compile}, one
 * per variant-store hit. A hit compiles nothing and has no
 * measure-d3d12-shader-stats row: that row is the source shader's. */
extern "C" uint64_t (*AgxWin32VariantCacheShaderHook)(unsigned stage);
extern "C" void (*AgxWin32VariantCacheHitHook)(const uint32_t *values, unsigned count);
static uint64_t owner_variant_shader(unsigned stage) {
  const ShaderStatsTag *tag = stage <= MESA_SHADER_COMPUTE ? t_stats_tag[stage] : NULL;
  return tag ? tag->Hash : 0u;
}
static void owner_variant_hit(const uint32_t *values, unsigned count) {
  UINT words[10] = {0};
  if (!values || count != ARRAYSIZE(words)) return;
  for (UINT i = 0; i < ARRAYSIZE(words); ++i) words[i] = values[i];
  if (!words[0] && !words[1]) words[4] |= 0x100u;
  AdmissionUmdDiagnostic("measure-d3d12-cache-hit", S_OK, words, ARRAYSIZE(words));
}
#ifdef APPLE_AGX_GPUVA_WINSYS
/* TRI-MERGE receipt (agx_win32_tri_merge.h), not with
 * APPLE_AGX_D3D12_TRI_MERGE=0: "measure-d3d12-tri-merge" {outcome of this link
 * (0 bit not set by Asahi, 1 cleared, 2 kept for the shader, 3 for another part,
 * 4 for multisampling, 5 for the sample mask), 1 when it counts invocations,
 * pixel shader hash hi, lo, main code bytes, then the process totals: links,
 * links that Asahi would link with the bit set, cleared, cleared and counting,
 * kept by reason 2, 3, 4, 5, presents}, one row per linked pixel program. */
extern "C" void (*AgxWin32TriMergeHook)(const uint32_t *values, unsigned count);
static void owner_tri_merge(const uint32_t *values, unsigned count) {
  static const UINT OUTCOMES = 6u; /* AGX_WIN32_TRI_MERGE_OUTCOMES */
  static SRWLOCK lock = SRWLOCK_INIT;
  static UINT totals[OUTCOMES], links, cleared_counting;
  UINT words[14] = {0};
  if (!values || count != 3u || values[0] >= OUTCOMES) return;
  const uint64_t shader = owner_variant_shader(MESA_SHADER_FRAGMENT);
  words[0] = values[0];
  words[1] = values[1];
  words[2] = static_cast<UINT>(shader >> 32);
  words[3] = static_cast<UINT>(shader);
  words[4] = values[2];
  AcquireSRWLockExclusive(&lock);
  ++totals[values[0]];
  if (values[0] == 1u && values[1]) ++cleared_counting;
  words[5] = ++links;
  words[6] = links - totals[0];
  words[7] = totals[1];
  words[8] = cleared_counting;
  for (UINT i = 2; i < OUTCOMES; ++i) words[7 + i] = totals[i];
  ReleaseSRWLockExclusive(&lock);
  words[13] = static_cast<UINT>(owner_presents);
  if (words[5] <= 4096u) AdmissionUmdDiagnostic("measure-d3d12-tri-merge", S_OK, words, ARRAYSIZE(words));
}
#endif
/* rc110 receipt-only: measure-render-tile-layout {sample bytes, samples,
 * utile width, utile height, render width, render height}, once per distinct
 * render layout of the process (agx_win32_gpuva_batch.c note_tile_layout):
 * the utile that APPLE_AGX_TILE_BUFFER_BYTES selected. */
extern "C" void (*AgxWin32TileLayoutHook)(const uint32_t *values, unsigned count);
static void owner_tile_layout(const uint32_t *values, unsigned count) {
  AdmissionUmdDiagnostic("measure-render-tile-layout", S_OK, values, count);
}
/* rc118 receipt-only: measure-batch-deps {kind (1 render, 2 compute),
 * conflict mask (agx_win32_batch_deps.h), reads, writes} per batch. */
extern "C" void (*AgxWin32BatchDepsHook)(const uint32_t *values, unsigned count);
/* N4c-v4 receipt-only (winsys, only with the cross-lead feature): the exact
 * conflicts of every submitted batch with the previous one
 * (AgxWin32BatchExactCommit); owner_batch_deps_exact keeps the
 * execution-first compute batch's row. */
extern "C" void (*AgxWin32BatchDepsExactHook)(const uint32_t *values, unsigned count);
/* OV1 receipt-only (agx_d3d12_job_barriers.h): measure-d3d12-job-barriers
 * per submitted batch, the ResourceBarrier calls between it and the previous
 * job. Off unless APPLE_AGX_D3D12_JOB_BARRIERS=1 and the UMD trace file is
 * set; the replay then feeds the recorded barriers (ReplayAndSubmit). */
static SRWLOCK owner_job_barriers_lock = SRWLOCK_INIT;
static AGX_D3D12_JOB_BARRIERS owner_job_barriers;
static INIT_ONCE owner_job_barriers_once = INIT_ONCE_STATIC_INIT;
/* ACCESS-SET (GPU-COLD-3 §4, receipt only): exactly APPLE_AGX_D3D12_ACCESS_SET=1 turns the policy simulation on
 * (it runs only where the job tracker runs: APPLE_AGX_D3D12_JOB_BARRIERS=1 or the OV2 features) */
static BOOL owner_access_set_enabled(void) {
  char value[3] = {};
  return GetEnvironmentVariableA("APPLE_AGX_D3D12_ACCESS_SET", value, sizeof(value)) == 1 && value[0] == '1' ? TRUE
                                                                                                              : FALSE;
}
static BOOL CALLBACK owner_job_barriers_init(PINIT_ONCE, PVOID, PVOID *) {
  owner_job_barriers.Access.Enabled = owner_access_set_enabled() ? 1u : 0u;
  AgxD3d12JobBarriersInit(&owner_job_barriers);
  return TRUE;
}
/* OV2: set by the screen when the KMD reports
 * AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE (agx_win32_asahi_scene.c) */
extern "C" volatile unsigned AgxWin32Ov2Feature;
/* N4c-v2: AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD (Wom1Ov2CrossLead): the
 * cross-execution verdict alone decides; OV3 deferral, the OV4 split, the
 * OV5 receipts and the same-execution verdict stay with the OV2 feature. */
extern "C" volatile unsigned AgxWin32Ov2CrossFeature;
static BOOL owner_job_receipt_enabled(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_JOB_BARRIERS", value, sizeof(value)) == 1 && value[0] == '1' &&
                   AdmissionUmdMeasureEnabled()
               ? TRUE
               : FALSE;
  }();
  return enabled;
}
/* OV1 receipt, OV2 pairing or the OV5 TA waiver: barriers are logged and fed. Without the OV5 term a device that
 * published RENDER_TA_INDEPENDENT alone (Wom1Ov5TaWaiver = 1) never ran the tracker, so owner_render_ta refused
 * every render and the waiver was dead. */
extern "C" volatile unsigned AgxWin32Ov5Feature;
extern "C" BOOL AgxD3d12OwnerJobBarriersEnabled(void) {
  InitOnceExecuteOnce(&owner_job_barriers_once, owner_job_barriers_init, NULL, NULL);
  return owner_job_receipt_enabled() || AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature || AgxWin32Ov5Feature ? TRUE
                                                                                                            : FALSE;
}
/* R5 overlap (agx_d3d12_ta_proof.h): the exact proof behind the OV5 verdict and the B-E hoist. The device feature
 * (Wom1Ov5TaWaiver, read when the process creates its screen) turns the whole lever on; APPLE_AGX_D3D12_EXPAND_BEFORE=1
 * alone, a diagnostic, the hoist and the proof's receipts. Off, none of it runs. Under owner_job_barriers_lock. */
static AGX_D3D12_TA_PROOF owner_ta;
static AGX_D3D12_TA_COUNTS owner_ta_counts;
static unsigned owner_ta_known;
static unsigned (*owner_ta_heap_alias)(const void *);
static BOOL owner_expand_before_env(void);
static BOOL owner_expand_before_on(void) { return AgxWin32Ov5Feature || owner_expand_before_env() ? TRUE : FALSE; }
static unsigned owner_ta_alias(const void *heap) {
  return heap && owner_ta_heap_alias ? owner_ta_heap_alias(heap) : 0u;
}
/* CROSS-FOLD, only with the cross-lead feature: the identity under which the tracker takes an access of heap. The
 * mark is taken now: the heap may be gone when the next execution compares the range. A command that only names
 * buffers (copy, resolve; flags NULL) has no use for a shareable surface: unplaced too. */
static const void *owner_job_identity(const void *heap, unsigned *flags) {
  if (!AgxWin32Ov2CrossFeature) return heap;
  const unsigned alias = owner_ta_alias(heap);
  if ((alias & AGX_D3D12_TA_HEAP_TILED) || (alias && !flags)) return NULL;
  if (alias) *flags |= AGX_D3D12_JOB_SHARED;
  return heap;
}
extern "C" void AgxD3d12OwnerJobHeapAlias(unsigned (*alias)(const void *Heap)) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_ta_heap_alias = alias;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobTaRange(unsigned dispatch, const void *heap, unsigned long long lo,
                                        unsigned long long hi, unsigned flags) {
  if (!owner_expand_before_on()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  if (dispatch) AgxD3d12TaCompute(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));
  else AgxD3d12TaDraw(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobResolveWrite(const void *heap, unsigned long long lo, unsigned long long hi) {
  AgxD3d12OwnerJobTaRange(1u, heap, lo, hi, 1u | AGX_D3D12_JOB_SRC_VIEW);
}
extern "C" void AgxD3d12OwnerJobTaTableReads(void) {
  if (!owner_expand_before_on()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_ta.TableNoStore = 1u;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* ACCESS-SET receipt: {dispatches, no-barrier, emit global, emit unknown, emit hit, skip, skip held, barrier events}
 * since the last submit, only with APPLE_AGX_D3D12_ACCESS_SET=1 and the job tracker on */
static void owner_access_set_receipt(void) {
  UINT access_set[AGX_D3D12_ACCESS_VALUES];
  unsigned access_on;
  if (!AgxD3d12OwnerJobBarriersEnabled()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  access_on = owner_job_barriers.Access.Enabled;
  if (access_on) AgxD3d12AccessSetValues(&owner_job_barriers.Access, access_set);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  if (access_on) AdmissionUmdDiagnostic("measure-d3d12-access-set", S_OK, access_set, AGX_D3D12_ACCESS_VALUES);
}
extern "C" void AgxD3d12OwnerJobDrawUav(void) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierDrawUav(&owner_job_barriers);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* OV2 receipt (EXP2198): per ExecuteCommandLists, the refusal reasons
 * (AgxD3d12JobBarrierRefusal) of its compute batches: values {count of each
 * reason 0..7, the reasons of its first eight compute batches after a render
 * as nibbles (low nibble first), compute batches after a render}. Written by
 * the next execution (only with the OV2 feature and measuring on). */
/* OV2 ranges rule (opt-in APPLE_AGX_D3D12_OV2_RANGES=1, only with the OV2
 * feature): AgxD3d12JobBarrierRefusalRanges decides independence */
static BOOL owner_ov2_ranges(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_OV2_RANGES", value, sizeof(value)) == 1 && value[0] == '1'
               ? TRUE
               : FALSE;
  }();
  return enabled;
}
static UINT owner_ov2_reason[8], owner_ov2_sequence, owner_ov2_pairs, owner_ov2_range_sequence;
/* EXP2200 follow-up, per the first four compute-after-render batches: the
 * dispatches before the first barrier ordering the render's accesses << 16
 * | its dispatches, and the foreign command kinds (bit kind, 31 driver
 * work) between the render and that batch */
static UINT owner_ov2_prefix[4], owner_ov2_kinds[4];
/* OV5 receipt: per execution, AgxD3d12JobRenderTaRefusal of its first eight
 * render-after-compute batches as nibbles, and their count */
static UINT owner_ov5_sequence, owner_ov5_renders;
static UINT owner_ov5_flagged; /* renders sent with the OV5 flag */
/* OV5 receipt: the same verdict as if the render had no CDM prelude (reason 9
 * hides the range check behind it): do the vertex-stage accesses of a prelude
 * render, ExecuteIndirect arguments included, conflict with the compute batch. */
static UINT owner_ov5_noprelude_sequence;
/* OV8 receipt: per render after a compute batch, the range, barrier and prelude verdicts */
static UINT owner_ov8_sequence[3];
/* OV6 receipt: per render-after-compute, why its ranges were unplaceable --
 * nibble = render set Overflow bits | compute set Overflow bits << 2
 * (AGX_D3D12_JOB_RANGE_FULL 1, _NULL 2), 0 = both sets placeable. */
static UINT owner_ov5_overflow_sequence;
/* R6-ADMIT receipt (agx_d3d12_job_barriers.h AGX_D3D12_JOB_ADMISSION): per
 * position of a render-after-compute batch, the OV5 verdict buckets with and
 * without the prelude flag, under any job tracker (no OV2 feature needed) */
static AGX_D3D12_JOB_ADMISSION owner_admission;
extern "C" volatile unsigned AgxWin32Ov5Feature;
/* OV4 (opt-in APPLE_AGX_D3D12_OV4=1, only with the OV2 feature) */
static BOOL owner_ov4(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_OV4", value, sizeof(value)) == 1 && value[0] == '1' ? TRUE
                                                                                                         : FALSE;
  }();
  return enabled;
}
static UINT owner_ov4_splits;
/* OV7 (opt-in APPLE_AGX_D3D12_COMPUTE_FIRST=1, EXP2278): Mesa flushes the open
 * batches at the end of an execution in slot order, so an independent compute
 * batch recorded before a render could be submitted after it. Submit the open
 * compute batch before the first draw of the render batch. */
static BOOL owner_compute_first_enabled(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_COMPUTE_FIRST", value, sizeof(value)) == 1 && value[0] == '1' ? TRUE
                                                                                                                  : FALSE;
  }();
  return enabled;
}
static UINT owner_compute_first_flushes;
/* OV2 cross-execution (receipt; agx_d3d12_job_barriers.h AgxD3d12JobCross*):
 * the owner, queue and thread of the execution being replayed and the
 * owner's newest fence when the previous one ended; per execution the
 * histogram of the shadow verdict of its first compute batch, that verdict
 * with its detail, and the render batches submitted (and of them those that
 * left no other render batch open). Under owner_job_barriers_lock. */
static AGX_D3D12_OWNER *owner_cross_owner;
static const void *owner_cross_queue;
static DWORD owner_cross_thread;
static UINT owner_cross_depth, owner_cross_nested, owner_cross_valid;
static unsigned long long owner_cross_fence;
static UINT owner_cross_histogram, owner_cross_last, owner_cross_renders, owner_cross_clean;
/* OV2 cross-execution apply (opt-in APPLE_AGX_D3D12_OV2_CROSS_EXECUTION=1,
 * only with the OV2 feature): the shadow verdict is the verdict of the
 * execution-first compute batch (AgxD3d12JobCrossApply). Off, nothing the
 * owner submits changes. */
static BOOL owner_ov2_cross_execution(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_OV2_CROSS_EXECUTION", value, sizeof(value)) == 1 && value[0] == '1'
               ? TRUE
               : FALSE;
  }();
  return enabled;
}
static UINT owner_cross_applied; /* execution-first compute batches made independent by it */
/* CROSS-FOLD: APPLE_AGX_D3D12_OV2_CROSS_EXECUTION exactly "0" leaves the cross
 * lead out of this process although the device offers it (Wom1Ov2CrossLead = 1):
 * no tracker, no receipts, today's submissions. So one boot compares off ("0"),
 * tracking alone (unset) and applied ("1"). */
static BOOL owner_ov2_cross_off(void) {
  char value[2] = {};
  return GetEnvironmentVariableA("APPLE_AGX_D3D12_OV2_CROSS_EXECUTION", value, sizeof(value)) == 1 && value[0] == '0'
             ? TRUE
             : FALSE;
}
/* measure-d3d12-ov2-cross-lead, run totals, every 64 execution-first compute
 * batches and when the owner is destroyed: {such batches, apply switch, sent
 * independent, refused by the ranges verdict (AgxD3d12JobCrossRefusal), then
 * refused by AgxD3d12JobCrossFold 1 (input not placed), 2 (the kept render may
 * write an input), 3 (unnamed driver launches), batches with folded kernels,
 * batches both verdicts would let lead, and refused by 4 (a shareable surface
 * on both sides)}. */
static UINT owner_cross_lead[10];
static void owner_cross_lead_note(unsigned shadow, unsigned fold, unsigned folded, unsigned sent) {
  ++owner_cross_lead[0];
  owner_cross_lead[1] = owner_ov2_cross_execution() ? 1u : 0u;
  if (sent) ++owner_cross_lead[2];
  if (shadow) ++owner_cross_lead[3];
  else if (fold && fold < AGX_D3D12_JOB_CROSS_FOLD_REASONS) ++owner_cross_lead[fold == 4u ? 9u : 3u + fold];
  if (folded) ++owner_cross_lead[7];
  if (!shadow && !fold) ++owner_cross_lead[8];
}
static void owner_cross_lead_receipt(void) {
  if (owner_cross_lead[0] && AdmissionUmdMeasureEnabled())
    AdmissionUmdDiagnostic("measure-d3d12-ov2-cross-lead", S_OK, owner_cross_lead, ARRAYSIZE(owner_cross_lead));
}
/* N4c-v2 copy rule receipt (only with the cross-lead feature), of the
 * execution-first compute batch: copies placed before it; their ranges |
 * range-set overflow << 16; copy ranges conflicting with the kept render;
 * shadow reason | detail << 8; the first conflicting pair as copy {writes,
 * heap id, offset lo, hi, bytes} and render {Uav, heap id, offset lo, hi,
 * bytes}. Written with measure-d3d12-ov2-refusal as measure-d3d12-ov2-copy. */
static UINT owner_cross_copy[14], owner_cross_copy_valid;
/* N4c-v3 refusal mask receipt (only with the cross-lead feature), of the
 * execution-first compute batch (AgxD3d12JobCrossMask, every condition at
 * once; the verdict stays AgxD3d12JobCrossRefusal's). Taken when that batch
 * is submitted (its heaps are live then), written with measure-d3d12-ov2-copy:
 * measure-d3d12-ov2-mask {mask, conflicting pairs 8/1, 8/2, 8/5, 8/6, kept
 * LastForeign, LastPlaced, LastForeignKinds, current Foreign, Copies,
 * ForeignKinds, ShadowRender count, Cross.Compute count, RangeCompute count,
 * Copy count, overflow bits (ShadowRender | Cross.Compute << 4 |
 * RangeCompute << 8 | Copy << 12 | ShadowPost << 16), shadow reason | detail
 * << 8} and, per class with a conflict, measure-d3d12-ov2-mask-pair {class
 * (1, 2, 5, 6), pairs, then for each of the first two: heap id, heap bytes,
 * current {flags, offset, bytes}, kept {flags, offset, bytes}} (offsets and
 * bytes saturate at 0xffffffff). Summary over the run (every 64 masked
 * executions and when the owner is destroyed): measure-d3d12-ov2-mask-summary
 * {masked executions, OR of the masks, executions with bit 0 .. bit 22}. */
static AGX_D3D12_JOB_CROSS_MASK owner_cross_mask;
static UINT owner_cross_mask_values[17], owner_cross_mask_pairs[AGX_D3D12_JOB_MASK_CLASSES][18];
static UINT owner_cross_mask_valid;
static UINT owner_cross_mask_executions, owner_cross_mask_or, owner_cross_mask_bits[AGX_D3D12_JOB_MASK_BITS];
/* N4c-v4 receipts of the same execution-first compute batch, written with
 * measure-d3d12-ov2-mask:
 * measure-d3d12-ov2-vb-skip {draws in the kept render, bound vertex-buffer
 * slots skipped as unreferenced by the input layout, the first skipped
 * slot's heap id, that slot, that draw's input element count, 1 when that
 * slot is below the draw's Gallium vertex-buffer count} (Cross.VbShadow);
 * measure-d3d12-ov2-mask-barrier {where (0 ShadowPost, 1 Pre), heap id,
 * lo low, lo high, hi low, hi high, kind (the range's Uav: 0 transition or
 * aliasing, 1 UAV barrier), 1 when the kept render set overlaps it, barriers
 * setting bit 23} for the first barrier setting mask bit 23, only when set.
 * owner_cross_exact_next: the next measure-batch-deps-exact row is that
 * batch's (taken by owner_batch_deps_exact). */
static UINT owner_cross_vb_values[6], owner_cross_barrier_values[9], owner_cross_exact_next;
/* N4c-v3: the byte size of a tracker heap identity (the replay's
 * AgxD3d12Heap), set by the replay */
static unsigned long long (*owner_job_heap_bytes)(const void *);
extern "C" void AgxD3d12OwnerJobHeapBytes(unsigned long long (*bytes)(const void *Heap)) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_job_heap_bytes = bytes;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
static UINT owner_mask_word(unsigned long long value) {
  return value > 0xffffffffull ? 0xffffffffu : static_cast<UINT>(value);
}
/* the execution-first compute batch's mask into the receipt values (under
 * owner_job_barriers_lock, before the batch is accounted) */
static void owner_cross_mask_take(unsigned shadow, unsigned detail) {
  const AGX_D3D12_JOB_CROSS_MASK &m = owner_cross_mask;
  const AGX_D3D12_JOB_CROSS &c = owner_job_barriers.Cross;
  static const UINT classes[AGX_D3D12_JOB_MASK_CLASSES] = {1u, 2u, 5u, 6u};
  const unsigned mask = AgxD3d12JobCrossMask(&owner_job_barriers, &owner_cross_mask);
  owner_cross_mask_values[0] = mask;
  for (unsigned i = 0; i < AGX_D3D12_JOB_MASK_CLASSES; ++i) owner_cross_mask_values[1 + i] = m.Pairs[i];
  owner_cross_mask_values[5] = m.KeptLastForeign;
  owner_cross_mask_values[6] = m.KeptLastPlaced;
  owner_cross_mask_values[7] = m.KeptLastForeignKinds;
  owner_cross_mask_values[8] = m.Foreign;
  owner_cross_mask_values[9] = m.Copies;
  owner_cross_mask_values[10] = m.ForeignKinds;
  owner_cross_mask_values[11] = m.ShadowRender;
  owner_cross_mask_values[12] = m.Compute;
  owner_cross_mask_values[13] = m.RangeCompute;
  owner_cross_mask_values[14] = m.Copy;
  owner_cross_mask_values[15] = (c.ShadowRender.Overflow & 0xfu) | ((c.Compute.Overflow & 0xfu) << 4) |
                                ((owner_job_barriers.RangeCompute.Overflow & 0xfu) << 8) |
                                ((c.Copy.Overflow & 0xfu) << 12) | ((c.ShadowPost.Overflow & 0xfu) << 16);
  owner_cross_mask_values[16] = (shadow & 0xffu) | ((detail & 0xffu) << 8);
  for (unsigned i = 0; i < AGX_D3D12_JOB_MASK_CLASSES; ++i) {
    UINT *row = owner_cross_mask_pairs[i];
    memset(row, 0, sizeof(owner_cross_mask_pairs[i]));
    row[0] = classes[i];
    row[1] = m.Pairs[i];
    for (unsigned k = 0; k < 2u && k < m.Pairs[i]; ++k) {
      const AGX_D3D12_JOB_RANGE &x = m.First[i][k].Current, &y = m.First[i][k].Kept;
      UINT *at = row + 2u + 8u * k;
      at[0] = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(x.Heap));
      /* the current range's heap is referenced by this execution: live */
      at[1] = owner_job_heap_bytes && x.Heap ? owner_mask_word(owner_job_heap_bytes(x.Heap)) : 0u;
      at[2] = x.Uav;
      at[3] = owner_mask_word(x.Lo);
      at[4] = owner_mask_word(x.Hi - x.Lo);
      at[5] = y.Uav;
      at[6] = owner_mask_word(y.Lo);
      at[7] = owner_mask_word(y.Hi - y.Lo);
    }
  }
  const AGX_D3D12_JOB_VB_SKIP &vb = c.VbShadow;
  owner_cross_vb_values[0] = vb.Draws;
  owner_cross_vb_values[1] = vb.Skipped;
  owner_cross_vb_values[2] = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(vb.Heap));
  owner_cross_vb_values[3] = vb.Slot;
  owner_cross_vb_values[4] = vb.Elements;
  owner_cross_vb_values[5] = vb.Below;
  owner_cross_barrier_values[0] = m.BarrierWhere;
  owner_cross_barrier_values[1] = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(m.Barrier.Heap));
  owner_cross_barrier_values[2] = static_cast<UINT>(m.Barrier.Lo);
  owner_cross_barrier_values[3] = static_cast<UINT>(m.Barrier.Lo >> 32);
  owner_cross_barrier_values[4] = static_cast<UINT>(m.Barrier.Hi);
  owner_cross_barrier_values[5] = static_cast<UINT>(m.Barrier.Hi >> 32);
  owner_cross_barrier_values[6] = m.Barrier.Uav;
  owner_cross_barrier_values[7] = m.BarrierKept;
  owner_cross_barrier_values[8] = m.BarrierNamed;
  owner_cross_mask_valid = 1u;
  ++owner_cross_mask_executions;
  owner_cross_mask_or |= mask;
  for (unsigned b = 0; b < AGX_D3D12_JOB_MASK_BITS; ++b)
    if (mask & (1u << b)) ++owner_cross_mask_bits[b];
}
/* N4c-v4 receipt (only with the cross-lead feature): measure-d3d12-ov2-heap-bo
 * {heap id, Mesa BO handle, heap bytes (saturated)} once per distinct {heap,
 * BO} a draw or dispatch range names, so measure-batch-deps-exact handles
 * join to tracker heap ids offline. An open-addressed table under
 * owner_job_barriers_lock; a {heap, BO} that finds no free entry (more than
 * kOwnerHeapBoLimit distinct ones) is not reported and counted in
 * measure-d3d12-ov2-heap-bo-summary {rows written, lookups dropped}, written
 * with the mask summary. The replay names the resource of a tracker heap
 * identity (AgxD3d12OwnerJobHeapResource). */
static constexpr unsigned kOwnerHeapBoSlots = 1024u, kOwnerHeapBoLimit = 768u;
static struct { const void *heap; unsigned bo; } owner_heap_bo[kOwnerHeapBoSlots];
static UINT owner_heap_bo_rows, owner_heap_bo_dropped;
static void *(*owner_job_heap_resource)(const void *);
extern "C" void AgxD3d12OwnerJobHeapResource(void *(*resource)(const void *Heap)) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_job_heap_resource = resource;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
static void owner_heap_bo_locked(const void *heap) {
  if (!heap || !owner_job_heap_resource || !AgxWin32Ov2CrossFeature) return;
  const unsigned bo = AgxWin32AsahiResourceBoHandle(static_cast<struct pipe_resource *>(owner_job_heap_resource(heap)));
  unsigned slot = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(heap)) & (kOwnerHeapBoSlots - 1u);
  for (unsigned probe = 0; probe < kOwnerHeapBoSlots; ++probe, slot = (slot + 1u) & (kOwnerHeapBoSlots - 1u)) {
    if (owner_heap_bo[slot].heap == heap) {
      if (owner_heap_bo[slot].bo == bo) return;
      owner_heap_bo[slot].bo = bo; /* the identity now names another BO */
      break;
    }
    if (!owner_heap_bo[slot].heap) {
      if (owner_heap_bo_rows >= kOwnerHeapBoLimit) {
        ++owner_heap_bo_dropped;
        return;
      }
      owner_heap_bo[slot].heap = heap;
      owner_heap_bo[slot].bo = bo;
      break;
    }
  }
  ++owner_heap_bo_rows;
  if (!AdmissionUmdMeasureEnabled()) return;
  const UINT values[3] = {AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(heap)), bo,
                          owner_job_heap_bytes ? owner_mask_word(owner_job_heap_bytes(heap)) : 0u};
  AdmissionUmdDiagnostic("measure-d3d12-ov2-heap-bo", S_OK, values, 3u);
}
static void owner_cross_mask_summary_locked(void) {
  UINT values[2u + AGX_D3D12_JOB_MASK_BITS];
  if (!owner_cross_mask_executions || !AdmissionUmdMeasureEnabled()) return;
  values[0] = owner_cross_mask_executions;
  values[1] = owner_cross_mask_or;
  for (unsigned b = 0; b < AGX_D3D12_JOB_MASK_BITS; ++b) values[2u + b] = owner_cross_mask_bits[b];
  AdmissionUmdDiagnostic("measure-d3d12-ov2-mask-summary", S_OK, values, 2u + AGX_D3D12_JOB_MASK_BITS);
  const UINT heap_bo[2] = {owner_heap_bo_rows, owner_heap_bo_dropped};
  AdmissionUmdDiagnostic("measure-d3d12-ov2-heap-bo-summary", S_OK, heap_bo, 2u);
}
static void owner_ov2_receipt_locked(void) {
  UINT any = 0;
  for (unsigned i = 0; i < 8u; ++i) any |= owner_ov2_reason[i];
  if (any && AdmissionUmdMeasureEnabled()) {
    UINT values[32];
    for (unsigned i = 0; i < 8u; ++i) values[i] = owner_ov2_reason[i];
    values[8] = owner_ov2_sequence;
    values[9] = owner_ov2_pairs;
    values[10] = owner_ov2_range_sequence;
    values[11] = owner_ov2_ranges() ? 1u : 0u;
    for (unsigned i = 0; i < 4u; ++i) {
      values[12 + i] = owner_ov2_prefix[i];
      values[16 + i] = owner_ov2_kinds[i];
    }
    values[20] = owner_ov4_splits;
    values[21] = owner_ov4() ? 1u : 0u;
    values[22] = owner_ov5_sequence;
    values[23] = owner_ov5_renders;
    values[24] = owner_ov5_flagged;
    values[25] = AgxWin32Ov5Feature ? 1u : 0u;
    if (owner_ov5_renders && AdmissionUmdMeasureEnabled()) {
      const UINT ov8[4] = {owner_ov5_renders, owner_ov8_sequence[0], owner_ov8_sequence[1], owner_ov8_sequence[2]};
      AdmissionUmdDiagnostic("measure-d3d12-ov8", S_OK, ov8, 4u);
    }
    values[26] = owner_ov5_noprelude_sequence;
    values[27] = owner_ov5_overflow_sequence;
    values[28] = owner_compute_first_flushes;
    /* OV2 cross-execution: shadow reasons of the execution-first compute as
     * saturating nibbles (independent, 1, 2, 6, 8, other); its last shadow
     * reason | detail << 8 | foreign command kinds << 16 (bit 15 driver
     * work); the apply switch | batches it made independent << 1 | render
     * batches << 8 | clean ones << 20 */
    values[29] = owner_cross_histogram;
    values[30] = owner_cross_last;
    values[31] = (owner_ov2_cross_execution() ? 1u : 0u) | (owner_cross_applied << 1) |
                 ((owner_cross_renders > 0xfffu ? 0xfffu : owner_cross_renders) << 8) |
                 ((owner_cross_clean > 0xfffu ? 0xfffu : owner_cross_clean) << 20);
    AdmissionUmdDiagnostic("measure-d3d12-ov2-refusal", S_OK, values, 32u);
    if (AgxWin32Ov2CrossFeature && owner_cross_copy_valid)
      AdmissionUmdDiagnostic("measure-d3d12-ov2-copy", S_OK, owner_cross_copy, 14u);
    if (AgxWin32Ov2CrossFeature && owner_cross_mask_valid) {
      AdmissionUmdDiagnostic("measure-d3d12-ov2-mask", S_OK, owner_cross_mask_values, 17u);
      AdmissionUmdDiagnostic("measure-d3d12-ov2-vb-skip", S_OK, owner_cross_vb_values, 6u);
      if (owner_cross_mask_values[0] & AGX_D3D12_JOB_MASK_NAMED)
        AdmissionUmdDiagnostic("measure-d3d12-ov2-mask-barrier", S_OK, owner_cross_barrier_values, 9u);
      for (unsigned i = 0; i < AGX_D3D12_JOB_MASK_CLASSES; ++i)
        if (owner_cross_mask_pairs[i][1])
          AdmissionUmdDiagnostic("measure-d3d12-ov2-mask-pair", S_OK, owner_cross_mask_pairs[i], 18u);
      if (!(owner_cross_mask_executions & 63u)) owner_cross_mask_summary_locked();
    }
  }
  owner_cross_copy_valid = 0;
  owner_cross_mask_valid = 0;
  owner_cross_histogram = owner_cross_last = owner_cross_renders = owner_cross_clean = owner_cross_applied = 0;
  for (unsigned i = 0; i < 8u; ++i) owner_ov2_reason[i] = 0;
  owner_ov2_sequence = owner_ov2_pairs = owner_ov2_range_sequence = 0;
  for (unsigned i = 0; i < 4u; ++i) owner_ov2_prefix[i] = owner_ov2_kinds[i] = 0;
  owner_ov4_splits = 0;
  owner_ov5_sequence = owner_ov5_renders = owner_ov5_flagged = owner_ov5_noprelude_sequence = 0;
  owner_ov5_overflow_sequence = 0;
  owner_ov8_sequence[0] = owner_ov8_sequence[1] = owner_ov8_sequence[2] = 0;
  owner_compute_first_flushes = 0;
}
extern "C" void AgxD3d12OwnerJobDrawRange(const void *heap, unsigned long long lo, unsigned long long hi,
                                          unsigned uav) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  unsigned flags = uav;
  const void *const identity = owner_job_identity(heap, &flags);
  AgxD3d12JobBarrierDrawRange(&owner_job_barriers, identity, lo, hi, flags);
  if (owner_expand_before_on()) AgxD3d12TaDraw(&owner_ta, heap, lo, hi, uav, owner_ta_alias(heap));
  owner_heap_bo_locked(heap); /* N4c-v4 receipt */
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobBarrierRange(unsigned type, unsigned id, const void *heap, unsigned long long lo,
                                             unsigned long long hi) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierRange(&owner_job_barriers, type, id, heap, lo, hi);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobDispatchRange(const void *heap, unsigned long long lo, unsigned long long hi,
                                              unsigned flags) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  unsigned marked = flags;
  const void *const identity = owner_job_identity(heap, &marked);
  AgxD3d12JobBarrierDispatchRange(&owner_job_barriers, identity, lo, hi, marked);
  if (owner_expand_before_on()) AgxD3d12TaCompute(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));
  owner_heap_bo_locked(heap); /* N4c-v4 receipt */
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobResolveRange(const void *heap, unsigned long long lo, unsigned long long hi) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierResolveRange(&owner_job_barriers, owner_job_identity(heap, NULL), lo, hi);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* N4c-v2 copy rule: only with the cross-lead feature */
extern "C" void AgxD3d12OwnerJobCopyRange(const void *dst_heap, unsigned long long dlo, unsigned long long dhi,
                                          const void *src_heap, unsigned long long slo, unsigned long long shi) {
  if (!AgxWin32Ov2CrossFeature) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobCrossCopy(&owner_job_barriers, owner_job_identity(dst_heap, NULL), dlo, dhi,
                       owner_job_identity(src_heap, NULL), slo, shi);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* N4c-v3 table placement: only with the cross-lead feature (like the copy
 * rule); the replay then feeds a descriptor-table access of the active draw
 * or dispatch here instead of reporting the stage unplaced */
extern "C" BOOL AgxD3d12OwnerJobTablePlacement(void) {
  return AgxWin32Ov2CrossFeature && AgxD3d12OwnerJobBarriersEnabled() ? TRUE : FALSE;
}
/* TABLE-FEED (observation only; architect 2026-12-06, the B-E receipt arm): APPLE_AGX_D3D12_TABLE_FEED=1 with the
 * receipt environment feeds the heap walk's descriptor-table accesses into the tracker (TableDrawSet /
 * TableDispatchSet -> Cross.Render / Cross.Compute) without the cross-lead feature, so the B-E gate can prove a
 * table-reaching compute batch. The walk's sink only records (SetStageHeapWalk: every use is "if (table) Job*Range
 * (table, ...)"), Cross.* reaches a submission only through the OV2 cross shadow verdict (feature-gated) and the
 * B-E gate (APPLE_AGX_D3D12_EXPAND_BEFORE), and the N4c-v4 vertex-buffer layout rule stays on the cross-lead
 * feature (AgxD3d12OwnerJobTablePlacement). Off (the default), nothing changes. */
static BOOL owner_table_feed_env(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_TABLE_FEED", value, sizeof(value)) == 1 && value[0] == '1'
               ? TRUE
               : FALSE;
  }();
  return enabled;
}
extern "C" BOOL AgxD3d12OwnerJobTableFeed(void) {
  return owner_table_feed_env() && owner_job_receipt_enabled() ? TRUE : FALSE;
}
/* the heap walk's table sink: cross-lead placement, the observation-only feed or the R5-overlap proof */
extern "C" BOOL AgxD3d12OwnerJobTableSink(void) {
  return AgxD3d12OwnerJobTablePlacement() || AgxD3d12OwnerJobTableFeed() || AgxWin32Ov5Feature ? TRUE : FALSE;
}
/* B-E (agx_win32_expand_ahead.h; APPLE_AGX_D3D12_EXPAND_BEFORE=1, default off, read once): at a counted draw, the
 * per-draw gate AgxD3d12JobExpandBeforeRefusal on the open compute batch (RangeCompute + Cross.Compute) against the
 * draw's argument / count / index ranges (RangeDraw). HOIST lets the winsys launch the draw's expansion kernels in
 * their own batch ahead of the open compute batch; every other outcome keeps today's fold. Outcomes are counted for
 * measure-d3d12-expand-before {hoist, wb writes an input, unproven}. Off, or without the tracker: 0, nothing counted. */
static BOOL owner_expand_before_env(void) {
  static const BOOL enabled = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_EXPAND_BEFORE", value, sizeof(value)) == 1 && value[0] == '1'
               ? TRUE
               : FALSE;
  }();
  return enabled;
}
static UINT owner_expand_before_counts[3];
static int owner_expand_before_verdict(void) {
  if (!owner_expand_before_on() || !AgxD3d12OwnerJobBarriersEnabled()) return 0;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  unsigned eb = AgxD3d12JobExpandBeforeRefusal(&owner_job_barriers);
  /* the tracker does not see a copy or a driver launch in the open compute batch; the exact proof does */
  if (eb == AGX_D3D12_JOB_EB_HOIST)
    eb = AgxD3d12TaExpandRefusal(&owner_ta, !owner_cross_owner || !owner_cross_owner->Context ||
                                                AgxWin32AsahiContextUnexplained(owner_cross_owner->Context) ? 1u : 0u);
  const unsigned slot = eb == AGX_D3D12_JOB_EB_HOIST ? 0u : eb == AGX_D3D12_JOB_EB_WB_WRITES_INPUT ? 1u : 2u;
  if (owner_expand_before_counts[slot] != 0xffffffffu) ++owner_expand_before_counts[slot];
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  return eb == AGX_D3D12_JOB_EB_HOIST ? 1 : 0;
}
extern "C" void AgxD3d12OwnerJobDrawTableRange(const void *heap, unsigned long long lo, unsigned long long hi,
                                               unsigned flags) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  unsigned marked = flags;
  const void *const identity = owner_job_identity(heap, &marked);
  AgxD3d12JobCrossTableRange(&owner_job_barriers, 0u, identity, lo, hi, marked);
  if (owner_expand_before_on()) AgxD3d12TaDraw(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));
  owner_heap_bo_locked(heap); /* N4c-v4 receipt */
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobDispatchTableRange(const void *heap, unsigned long long lo, unsigned long long hi,
                                                   unsigned flags) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  unsigned marked = flags;
  const void *const identity = owner_job_identity(heap, &marked);
  AgxD3d12JobCrossTableRange(&owner_job_barriers, 1u, identity, lo, hi, marked);
  if (owner_expand_before_on()) AgxD3d12TaComputeTable(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));
  owner_heap_bo_locked(heap); /* N4c-v4 receipt */
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* N4c-v4 (the replay calls it only with the cross-lead feature): the active
 * draw's skipped vertex-buffer slots (AgxD3d12JobCrossVbDraw) */
extern "C" void AgxD3d12OwnerJobVbDraw(unsigned skipped, const void *heap, unsigned slot, unsigned elements,
                                       unsigned below) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobCrossVbDraw(&owner_job_barriers, skipped, heap, slot, elements, below);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* N4c-v3 placed resolve: only with the cross-lead feature; the replay names
 * the tracker identity of the next resolve's destination, which
 * AgxD3d12OwnerResolveQueries takes (and forgets) on entry */
static const void *owner_job_resolve_heap;
extern "C" void AgxD3d12OwnerJobResolveHeap(const void *heap) {
  if (!AgxWin32Ov2CrossFeature) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_job_resolve_heap = heap;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobSplit(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  if (!owner || !AgxWin32Ov2Feature || !owner_ov4()) return;
  if (!owner->Context || AgxWin32AsahiContextFaulted(owner->Context)) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  const unsigned split = AgxD3d12JobSplitHere(&owner_job_barriers);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  /* the submission re-enters the accounting (owner_batch_kind): the
   * prefix is judged without the barrier just fed */
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (split && AgxWin32AsahiFlushComputeBatch(owner->Context)) {
    AcquireSRWLockExclusive(&owner_job_barriers_lock);
    ++owner_ov4_splits;
    ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  }
#else
  (void)split;
#endif
}
/* R6-ADMIT: cumulative rows, one per position, every 64th execution that
 * held a render-after-compute batch (the last block of a log is the total):
 * the tracker's verdict (before) and, with the R5-overlap proof on, its
 * verdict (after, the one the winsys uses). No row above 32 values. */
static void owner_admission_receipt_locked(void) {
  owner_ta_counts.Position = 0u;
  if (!AgxD3d12JobAdmitExecution(&owner_admission) || (owner_admission.Executions & 63u) ||
      !AdmissionUmdMeasureEnabled())
    return;
  for (unsigned p = 0; p < AGX_D3D12_JOB_ADMIT_POSITIONS; ++p) {
    UINT values[AGX_D3D12_JOB_ADMIT_VALUES];
    AgxD3d12JobAdmitValues(&owner_admission, p, values);
    AdmissionUmdDiagnostic("measure-d3d12-r6-admission", S_OK, values, AGX_D3D12_JOB_ADMIT_VALUES);
    if (owner_admission.Real[p][AGX_D3D12_JOB_ADMIT_FOLDED_BUCKET]) {
      UINT seal[AGX_D3D12_JOB_SEAL_VALUES];
      AgxD3d12JobSealValues(&owner_admission, p, seal);
      AdmissionUmdDiagnostic("measure-d3d12-r6-seal", S_OK, seal, AGX_D3D12_JOB_SEAL_VALUES);
    }
    if (owner_expand_before_on()) {
      UINT proof[AGX_D3D12_TA_VALUES];
      AgxD3d12TaValues(&owner_ta_counts, p, owner_admission.Executions, owner_admission.Renders, proof);
      AdmissionUmdDiagnostic("measure-d3d12-ta-proof", S_OK, proof, AGX_D3D12_TA_VALUES);
    }
  }
  /* B-E: cumulative per-draw gate outcomes, same cadence (receipt only) */
  if (owner_expand_before_on())
    AdmissionUmdDiagnostic("measure-d3d12-expand-before", S_OK, owner_expand_before_counts, 3u);
}
extern "C" void AgxD3d12OwnerJobExecution(unsigned known) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  owner_ov2_receipt_locked();
  owner_admission_receipt_locked();
  AgxD3d12JobBarrierExecution(&owner_job_barriers, known);
  owner_ta_known = known;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* OV2 cross-execution (receipt): the replay of an ExecuteCommandLists of
 * queue begins (after AgxD3d12OwnerJobExecution). The previous execution's
 * last render stays comparable only when it was this owner's and queue's,
 * nothing was submitted on the context since it ended and no owner work is
 * pending that would join this execution's first batch. */
extern "C" void AgxD3d12OwnerJobCrossBegin(AGX_D3D12_OWNER *owner, const void *queue) {
  OwnerLock lock(owner);
  if (!AgxD3d12OwnerJobBarriersEnabled()) return;
  unsigned cause = 0u;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  /* R5 overlap: nothing of an earlier or a second replay may join this execution's batches */
  if (owner_expand_before_on())
    AgxD3d12TaBegin(&owner_ta, !owner_cross_depth && owner_ta_known && owner && owner->Context && !owner->PendingDraws &&
                                   !owner->PendingCopies && !owner->PendingDispatches && !owner->UploadDeferred &&
                                   !owner->DeferredResolves && !AgxWin32AsahiContextOpenRenders(owner->Context) &&
                                   !AgxWin32AsahiContextUnexplained(owner->Context) ? 1u : 0u);
  if (owner_cross_depth++) {
    owner_cross_nested = 1u;
    cause = 8u;
  } else if (!owner || !owner->Context || !owner_cross_valid || owner != owner_cross_owner ||
             queue != owner_cross_queue) {
    cause = 7u;
  } else if (AgxWin32AsahiContextNewestFence(owner->Context) != owner_cross_fence) {
    cause = 3u;
  } else if (owner->PendingDraws || owner->PendingCopies || owner->PendingDispatches) {
    cause = 4u;
  } else if (owner->UploadDeferred) {
    cause = 5u;
  } else if (owner->DeferredResolves) {
    cause = 6u;
  }
  owner_cross_owner = owner;
  owner_cross_queue = queue;
  owner_cross_thread = GetCurrentThreadId();
  AgxD3d12JobCrossBegin(&owner_job_barriers, cause);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* ... and ends, after its submission (ok = 0: the replay or the submission
 * failed) */
extern "C" void AgxD3d12OwnerJobCrossEnd(AGX_D3D12_OWNER *owner, const void *queue, unsigned ok) {
  OwnerLock lock(owner);
  if (!AgxD3d12OwnerJobBarriersEnabled()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  if (owner_cross_depth) --owner_cross_depth;
  if (owner_expand_before_on()) AgxD3d12TaReset(&owner_ta);
  if (owner_cross_depth || owner_cross_nested || owner != owner_cross_owner || queue != owner_cross_queue ||
      GetCurrentThreadId() != owner_cross_thread)
    AgxD3d12JobCrossBreak(&owner_job_barriers, 8u);
  if (!owner_cross_depth) {
    owner_cross_nested = 0u;
    /* a render batch still open after the final flush is pending owner work */
    if (!owner || !owner->Context || AgxWin32AsahiContextOpenRenders(owner->Context))
      AgxD3d12JobCrossBreak(&owner_job_barriers, 4u);
    AgxD3d12JobCrossEnd(&owner_job_barriers, ok);
    owner_cross_valid = 1u;
    owner_cross_fence = owner && owner->Context ? AgxWin32AsahiContextNewestFence(owner->Context) : 0ull;
  }
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* the active draw (dispatch 0) or dispatch (1) binds a descriptor-heap table */
extern "C" void AgxD3d12OwnerJobUnplaced(unsigned dispatch) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobCrossUnplaced(&owner_job_barriers, dispatch);
  if (owner_expand_before_on()) AgxD3d12TaUnplaced(&owner_ta, dispatch);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobBarrier(unsigned type, unsigned flags, unsigned before, unsigned after,
                                        unsigned id) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierAdd(&owner_job_barriers, type, flags, before, after, id);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
extern "C" void AgxD3d12OwnerJobCommand(unsigned kind) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  if (kind) AgxD3d12JobBarrierBegin(&owner_job_barriers, kind);
  else AgxD3d12JobBarrierEnd(&owner_job_barriers);
  if (owner_expand_before_on()) {
    if (kind)
      AgxD3d12TaCommandBegin(&owner_ta, kind, owner_cross_owner ?
                             AgxWin32AsahiContextLaunches(owner_cross_owner->Context) : 0u);
    else AgxD3d12TaCommandEnd(&owner_ta);
  }
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* OV3 accounting (agx_d3d12_job_barriers.h) */
static void owner_job_local(void) {
  if (!AgxD3d12OwnerJobBarriersEnabled()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierLocal(&owner_job_barriers);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
#if defined(AGX_D3D12_OWNER_OV3)
static const void *owner_job_resolve_take(void) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  const void *heap = owner_job_resolve_heap;
  owner_job_resolve_heap = NULL;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  return heap;
}
/* N4c-v3: the active resolve's only work is the native copy into the compute
 * batch (or the CPU) writing [lo, hi) of heap (AgxD3d12JobCrossPlace) */
static void owner_job_place(const void *heap, unsigned long long lo, unsigned long long hi) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobCrossPlace(&owner_job_barriers, owner_job_identity(heap, NULL), lo, hi);
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
#endif
static void owner_job_foreign(void) {
  if (!AgxD3d12OwnerJobBarriersEnabled()) return;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  AgxD3d12JobBarrierForeign(&owner_job_barriers);
  if (!owner_cross_depth) AgxD3d12JobCrossBreak(&owner_job_barriers, 2u); /* e.g. a drain at Present */
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
}
/* OV1/OV2: every submitted batch (winsys AgxWin32BatchKindHook, before a
 * compute envelope is composed): the accounting advances; for a compute
 * batch the result says whether it is independent of the render before it
 * (only with the device feature). The receipt values wait for the
 * measure-batch-deps hook of the same batch. */
static UINT owner_job_values[AGX_D3D12_JOB_BARRIER_VALUES];
static unsigned owner_job_values_valid;
extern "C" unsigned (*AgxWin32BatchKindHook)(unsigned kind);
extern "C" unsigned (*AgxWin32RenderTaHook)(unsigned prelude);
/* a batch submitted outside the one followed replay, or by another thread */
static bool owner_ta_strange(void) {
  return owner_cross_depth != 1u || GetCurrentThreadId() != owner_cross_thread;
}
/* OV5 (winsys AgxWin32RenderTaHook): the render about to be submitted may
 * run its TA while the compute batch before it runs (read-only): the exact
 * proof of agx_d3d12_ta_proof.h */
/* PF1 (agx_d3d12_job_barriers.h AGX_D3D12_JOB_FOLDED): verdicts the fold
 * mark refused, for measure-d3d12-counted-fold (OV5 renders, OV2 computes) */
static UINT owner_fold_refused[2];
static unsigned owner_render_ta(unsigned prelude) {
  unsigned ta = 0u;
  if (!AgxWin32Ov5Feature || !AgxD3d12OwnerJobBarriersEnabled()) return 0u;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  ta = !owner_ta_strange() && AgxD3d12TaRefusal(&owner_ta, prelude, NULL, NULL) == 0u ? 1u : 0u;
  if (AgxD3d12JobFoldRefusal(prelude)) ++owner_fold_refused[0];
  if (ta) ++owner_ov5_flagged;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  return ta;
}
/* OV6b receipt: the first conflicting pair behind verdict 10, for the first 64
 * executions that have one (under owner_job_barriers_lock) */
static UINT owner_ov6b_executions, owner_ov6b_seen_renders;
/* OV8 1b receipt: for the first 64 executions, per render after a compute batch the
 * first range pair (any stage) and the first barrier before the first draw that names
 * a compute write. Heap ids and offsets show whether a resource alternates per frame. */
static UINT owner_ov8_pair_executions, owner_ov8_pair_seen;
static void owner_ov8_pair_receipt(void) {
  AGX_D3D12_JOB_RANGE x, y;
  UINT states = 0;
  if (!AdmissionUmdMeasureEnabled()) return;
  if (!owner_ov8_pair_seen || owner_ov5_renders < owner_ov8_pair_seen) ++owner_ov8_pair_executions;
  owner_ov8_pair_seen = owner_ov5_renders + 1u;
  if (owner_ov8_pair_executions > 64u) return;
  if (AgxD3d12JobOv8RangePair(&owner_job_barriers, &x, &y)) {
    const UINT values[10] = {owner_ov5_renders, AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(x.Heap)),
                             static_cast<UINT>(x.Lo), static_cast<UINT>(x.Hi - x.Lo), x.Uav,
                             AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(y.Heap)),
                             static_cast<UINT>(y.Lo), static_cast<UINT>(y.Hi - y.Lo), y.Uav,
                             owner_ov8_pair_executions};
    AdmissionUmdDiagnostic("measure-d3d12-ov8-range", S_OK, values, 10u);
  }
  if (AgxD3d12JobOv8BarrierPair(&owner_job_barriers, &x, &y, &states)) {
    const UINT values[8] = {owner_ov5_renders, x.Uav & 3u, x.Uav >> 12, states & 0xffffu, states >> 16,
                            static_cast<UINT>(x.Lo), static_cast<UINT>(y.Lo), owner_ov8_pair_executions};
    AdmissionUmdDiagnostic("measure-d3d12-ov8-barrier", S_OK, values, 8u);
  }
}
static void owner_ov6b_conflict_receipt(void) {
  AGX_D3D12_JOB_RANGE x, y;
  if (!AdmissionUmdMeasureEnabled() || AgxD3d12JobRenderTaRefusal(&owner_job_barriers, 0u) != 10u) return;
  if (!AgxD3d12JobRenderTaConflict(&owner_job_barriers, &x, &y)) return;
  if (!owner_ov6b_seen_renders || owner_ov5_renders < owner_ov6b_seen_renders) ++owner_ov6b_executions;
  owner_ov6b_seen_renders = owner_ov5_renders + 1u;
  if (owner_ov6b_executions > 64u) return;
  const UINT values[12] = {owner_ov5_renders,
                           AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(x.Heap)),
                           static_cast<UINT>(x.Lo), static_cast<UINT>(x.Lo >> 32), static_cast<UINT>(x.Hi),
                           static_cast<UINT>(x.Hi >> 32), x.Uav,
                           AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(y.Heap)),
                           static_cast<UINT>(y.Lo), static_cast<UINT>(y.Hi), static_cast<UINT>(y.Hi >> 32), y.Uav};
  AdmissionUmdDiagnostic("measure-d3d12-ov2-conflict", S_OK, values, 12u);
}
static unsigned owner_batch_kind(unsigned kind) {
  unsigned independent = 0u;
  unsigned cross_fold = 0u; /* CROSS-FOLD: this batch leads by both cross-execution verdicts */
  unsigned cross_clean = 0u;
  /* winsys: kind | 0x100 for a render batch with a CDM prelude, | 0x200
   * (PF1, AGX_D3D12_JOB_FOLDED << 8) for a batch that took part in a fold */
  const unsigned prelude = (kind >> 8) & 1u;
  const unsigned folded = (kind >> 8) & AGX_D3D12_JOB_FOLDED;
  /* FOLD-SEAL receipt bits (agx_win32_expand_ahead.h AGX_WIN32_FOLD_SEAL_*
   * << AGX_WIN32_FOLD_SEAL_KIND_SHIFT): args BO, count BO, bound target */
  const unsigned seal = (kind >> 10) & 7u;
  /* R5 overlap: agx_win32_expand_ahead.h AGX_WIN32_BATCH_KIND_* */
  const unsigned expansion = kind & 0x2000u, unexplained = kind & 0x4000u;
  const unsigned unnamed = kind & 0x8000u; /* CROSS-FOLD */
  kind &= 0xffu;
  if (!AgxD3d12OwnerJobBarriersEnabled()) return 0u;
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  if (owner_expand_before_on()) {
    if (owner_ta_strange() || !owner_cross_owner || !owner_cross_owner->Context) AgxD3d12TaReset(&owner_ta);
    if (kind == 1u && owner_job_barriers.PreviousKind == 2u) { /* the renders of owner_admission */
      AGX_D3D12_TA_RANGE x = {}, y = {};
      const unsigned reason = AgxD3d12TaRefusal(&owner_ta, prelude | folded, &x, &y);
      AgxD3d12TaNote(&owner_ta_counts, reason, &x, &y);
    }
    if (owner_ta.Open) {
      struct pipe_context *pipe = owner_cross_owner->Context;
      AgxD3d12TaSubmit(&owner_ta, kind, expansion, unexplained, AgxWin32AsahiContextLaunches(pipe),
                       kind == 1u && AgxWin32AsahiContextOpenRenders(pipe) == 1u ? 1u : 0u);
    }
    /* a hoisted expansion is driver work of the render behind it: the application compute batch it was hoisted over
     * keeps its accounting, and it never takes an independence verdict */
    if (expansion) {
      ReleaseSRWLockExclusive(&owner_job_barriers_lock);
      return 0u;
    }
  }
  owner_cross_exact_next = 0u; /* N4c-v4: set again below for an execution-first compute */
  /* R6-ADMIT (receipt only): every render-after-compute batch, OV2 feature or not */
  if (kind == 1u && owner_job_barriers.PreviousKind == 2u)
    AgxD3d12JobAdmitNote(&owner_admission, AgxD3d12JobRenderTaRefusal(&owner_job_barriers, prelude | folded),
                         AgxD3d12JobRenderTaRefusal(&owner_job_barriers, folded), seal,
                         AgxD3d12JobArgsOverlap(&owner_job_barriers));
  if (kind == 1u && AgxWin32Ov2Feature && owner_job_barriers.PreviousKind == 2u) {
    const unsigned ta = AgxD3d12JobRenderTaRefusal(&owner_job_barriers, prelude | folded);
    if (owner_ov5_renders < 8u) {
      owner_ov5_sequence |= (ta & 0xfu) << (4u * owner_ov5_renders);
      owner_ov5_noprelude_sequence |= (AgxD3d12JobRenderTaRefusal(&owner_job_barriers, 0u) & 0xfu) << (4u * owner_ov5_renders);
      owner_ov6b_conflict_receipt();
      owner_ov8_pair_receipt();
      owner_ov8_sequence[0] |= (AgxD3d12JobOv8Range(&owner_job_barriers) & 0xfu) << (4u * owner_ov5_renders);
      owner_ov8_sequence[1] |= (AgxD3d12JobOv8Barrier(&owner_job_barriers) & 0xfu) << (4u * owner_ov5_renders);
      owner_ov8_sequence[2] |= (AgxD3d12JobOv8Prelude(&owner_job_barriers, prelude) & 0xfu) << (4u * owner_ov5_renders);
      owner_ov5_overflow_sequence |= ((owner_job_barriers.RangeRender.Overflow & 3u) |
                                      ((owner_job_barriers.RangeLastCompute.Overflow & 3u) << 2u)) << (4u * owner_ov5_renders);
    }
    ++owner_ov5_renders;
  }
  /* OV2 cross-execution (receipt): a batch nobody replays (Present, a
   * destroy, another thread) ends what is kept; a render batch is clean
   * when it is the only render batch holding work */
  if (!owner_cross_depth) {
    AgxD3d12JobCrossBreak(&owner_job_barriers, 1u);
  } else if (GetCurrentThreadId() != owner_cross_thread) {
    AgxD3d12JobCrossBreak(&owner_job_barriers, 9u);
  } else if (kind == 1u && owner_cross_owner && owner_cross_owner->Context) {
    cross_clean = AgxWin32AsahiContextOpenRenders(owner_cross_owner->Context) == 1u ? 1u : 0u;
  }
  if (kind == 1u) {
    ++owner_cross_renders;
    owner_cross_clean += cross_clean;
  }
  if (kind == 2u && (AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature)) {
    const unsigned reason = AgxD3d12JobBarrierRefusal(&owner_job_barriers);
    const unsigned ranged = AgxD3d12JobBarrierRefusalRanges(&owner_job_barriers);
    independent = (owner_ov2_ranges() ? ranged : reason) == 0u ? 1u : 0u;
    /* N4c-v2: the cross lead alone never uses the same-execution verdict */
    if (!AgxWin32Ov2Feature) independent = 0u;
    ++owner_ov2_reason[reason & 7u];
    /* OV2 cross-execution: the shadow verdict of the execution-first compute */
    if (AgxD3d12JobCrossFirst(&owner_job_barriers)) {
      unsigned detail = 0u;
      const unsigned shadow = AgxD3d12JobCrossRefusal(&owner_job_barriers, &detail);
      const unsigned kinds = owner_job_barriers.Cross.KeptKinds | owner_job_barriers.Cross.ForeignKinds |
                             owner_job_barriers.ForeignKinds;
      owner_cross_histogram = AgxD3d12JobCrossCount(owner_cross_histogram, shadow);
      owner_cross_last = (shadow & 0xffu) | ((detail & 0xffu) << 8) | ((kinds & 0x7fffu) << 16) |
                         ((kinds >> 31) << 31);
      /* apply (opt-in): this batch takes the shadow verdict */
      independent = AgxD3d12JobCrossApply(owner_ov2_cross_execution() ? 1u : 0u, 1u, shadow, independent);
      /* CROSS-FOLD: the expansion kernels' own inputs against the kept render */
      const unsigned fold = AgxD3d12JobCrossFold(&owner_job_barriers, folded, unnamed);
      if (owner_ov2_cross_execution()) {
        if (fold) independent = 0u;
        cross_fold = independent;
      }
      owner_cross_lead_note(shadow, fold, AgxD3d12JobFoldRefusal(folded), cross_fold);
      if (!(owner_cross_lead[0] & 63u)) owner_cross_lead_receipt();
      if (owner_ov2_cross_execution() && independent && owner_cross_applied < 0x7fu) ++owner_cross_applied;
      /* receipts only: nothing below reaches a submission */
      if (AgxWin32Ov2CrossFeature && AdmissionUmdMeasureEnabled()) {
        const AGX_D3D12_JOB_RANGE *copy, *render;
        memset(owner_cross_copy, 0, sizeof(owner_cross_copy));
        owner_cross_copy[0] = owner_job_barriers.Cross.Copies;
        owner_cross_copy[1] = (owner_job_barriers.Cross.Copy.Count & 0xffffu) |
                              ((owner_job_barriers.Cross.Copy.Overflow & 0xffffu) << 16);
        owner_cross_copy[2] = AgxD3d12JobCrossCopyConflicts(&owner_job_barriers, &copy, &render);
        owner_cross_copy[3] = (shadow & 0xffu) | ((detail & 0xffu) << 8);
        if (copy && render) {
          owner_cross_copy[4] = copy->Uav & 1u;
          owner_cross_copy[5] = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(copy->Heap));
          owner_cross_copy[6] = static_cast<UINT>(copy->Lo);
          owner_cross_copy[7] = static_cast<UINT>(copy->Lo >> 32);
          owner_cross_copy[8] = static_cast<UINT>(copy->Hi - copy->Lo);
          owner_cross_copy[9] = render->Uav;
          owner_cross_copy[10] = AgxD3d12JobBarrierId(reinterpret_cast<unsigned long long>(render->Heap));
          owner_cross_copy[11] = static_cast<UINT>(render->Lo);
          owner_cross_copy[12] = static_cast<UINT>(render->Lo >> 32);
          owner_cross_copy[13] = static_cast<UINT>(render->Hi - render->Lo);
        }
        owner_cross_copy_valid = 1u;
        /* N4c-v3 (receipt only): every refusal condition at once */
        owner_cross_mask_take(shadow, detail);
        owner_cross_exact_next = 1u; /* N4c-v4: this batch's measure-batch-deps-exact */
      }
    }
    /* PF1: a compute batch holding folded stream kernels never leads the
     * render before it (OV2, ranges rule), except an execution-first one
     * whose kernels' inputs AgxD3d12JobCrossFold compared with that render */
    if (AgxD3d12JobFoldRefusal(folded) && !cross_fold) {
      if (independent) ++owner_fold_refused[1];
      independent = 0u;
    }
    if (owner_job_barriers.PreviousKind == 1u) {
      if (owner_ov2_pairs < 8u) {
        owner_ov2_sequence |= (reason & 0xfu) << (4u * owner_ov2_pairs);
        owner_ov2_range_sequence |= (ranged & 0xfu) << (4u * owner_ov2_pairs);
        if (owner_ov2_pairs < 4u) {
          const unsigned prefix = AgxD3d12JobRangePrefix(&owner_job_barriers);
          const unsigned total = owner_job_barriers.DispatchesSince;
          owner_ov2_prefix[owner_ov2_pairs] = ((prefix > 0xffffu ? 0xffffu : prefix) << 16) |
                                              (total > 0xffffu ? 0xffffu : total);
          owner_ov2_kinds[owner_ov2_pairs] = owner_job_barriers.ForeignKinds;
        }
      }
      ++owner_ov2_pairs;
    }
  }
  AgxD3d12JobCrossBatch(&owner_job_barriers, kind, cross_clean);
  AgxD3d12JobBarrierBatch(&owner_job_barriers, kind, owner_job_values);
  owner_job_values_valid = 1u;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  return independent;
}
static void owner_batch_deps(const uint32_t *values, unsigned count) {
  AdmissionUmdDiagnostic("measure-batch-deps", S_OK, values, count);
  if (!count || !owner_job_receipt_enabled()) return;
  UINT job[AGX_D3D12_JOB_BARRIER_VALUES];
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  const unsigned valid = owner_job_values_valid;
  memcpy(job, owner_job_values, sizeof(job));
  owner_job_values_valid = 0u;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  if (valid) AdmissionUmdDiagnostic("measure-d3d12-job-barriers", S_OK, job, AGX_D3D12_JOB_BARRIER_VALUES);
}
/* PASS-END: measure-d3d12-pass-end per submitted render batch (agx_win32_pass_end.h), only with
 * APPLE_AGX_D3D12_JOB_BARRIERS=1 and a trace file, like the per-batch lines above */
extern "C" void (*AgxWin32PassEndHook)(const uint32_t *values, unsigned count);
static void owner_pass_end(const uint32_t *values, unsigned count) {
  AdmissionUmdDiagnostic("measure-d3d12-pass-end", S_OK, values, count);
}
/* N4c-v4: the measure-batch-deps-exact row of the execution-first compute
 * batch (the winsys reports every batch; the hook of a batch follows its
 * AgxWin32BatchKindHook) */
static void owner_batch_deps_exact(const uint32_t *values, unsigned count) {
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  const UINT keep = owner_cross_exact_next;
  owner_cross_exact_next = 0u;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  if (keep && count && values[0] == 2u) AdmissionUmdDiagnostic("measure-batch-deps-exact", S_OK, values, count);
}
static void owner_bo_time(unsigned mib, unsigned cls, unsigned create_us, unsigned bind_us, unsigned associate_us) {
  const UINT values[] = {mib, cls, create_us, bind_us, associate_us};
  AdmissionUmdDiagnostic("measure-bo-create", S_OK, values, 5u);
}
/* BO census (receipt-only; agx_win32_asahi_bo.c census_born and
 * AgxWin32AsahiCensusRefs; tools/agx_bo_life.py). Set only while
 * AdmissionUmdMeasureEnabled (APPLE_AGX_UMD_TRACE_FILE) and the process has
 * APPLE_AGX_D3D12_BO_CENSUS exactly "1" (default off: a traced launch
 * without it writes the same lines as before the census existed, so scored
 * arms stay comparable across packages). Values (hex words):
 *   measure-bo-born {serial, handle, size/64K, VA>>16 (low 32 bits),
 *     VA>>32, winsys class (measure-bo-create's: 1 General, 2 Shader,
 *     3 Encoder), origin (1 new allocation, 2 BO cache reuse), Mesa BO
 *     flags, ms since process creation}
 *     -- one per birth of a BO of at least 1 MiB (AGX_WIN32_CENSUS_LINE_BYTES)
 *   measure-bo-first-ref {serial, handle, size/64K, batch kind (1 render,
 *     2 compute), ms since process creation}
 *     -- at most one per born line: the first batch AgxWin32GpuvaSubmit
 *        accepted that names the BO; none = never referenced while it lived
 *   measure-bo-census {BOs under 1 MiB born, their size/64K, those of them
 *     first referenced, their size/64K, 1 MiB+ BOs born, 1 MiB+ BOs first
 *     referenced, ms since process creation}
 *     -- one per completed backend teardown (AgxWin32AsahiDetach), absent
 *        when the process exits without destroying its device
 * serial: per process, from 1, unique across the process's devices; the
 * (pid, serial) pair joins born and first-ref. The class of the D3D12
 * object is not known at this layer: the tool joins a born line to the
 * measure-d3d12-heap/-heap-backing row with the same VA and to the
 * measure-d3d12-create-heap-resource row open on the same thread. */
extern "C" unsigned (*AgxWin32BoCensusHook)(unsigned event, uint32_t *values, unsigned count);
static UINT owner_process_ms() {
  static const ULONGLONG created = [] {
    FILETIME creation = {}, exited = {}, kernel = {}, user = {};
    return GetProcessTimes(GetCurrentProcess(), &creation, &exited, &kernel, &user)
               ? (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime
               : 0ull;
  }();
  FILETIME now = {};
  GetSystemTimePreciseAsFileTime(&now);
  const ULONGLONG t = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
  return created && t > created ? static_cast<UINT>((t - created) / 10000ull) : 0u;
}
static unsigned owner_bo_census(unsigned event, uint32_t *values, unsigned count) {
  static volatile LONG serials;
  static const char *const names[] = {"measure-bo-born", "measure-bo-first-ref", "measure-bo-census"};
  if (event < 1u || event > 3u || !values || !count || count > 15u) return 0u;
  UINT v[16];
  unsigned serial = 0u;
  if (event == 1u) values[0] = serial = static_cast<unsigned>(InterlockedIncrement(&serials));
  memcpy(v, values, count * sizeof(UINT));
  v[count] = owner_process_ms();
  AdmissionUmdDiagnostic(names[event - 1u], S_OK, v, count + 1u);
  return serial;
}
/* EXP1875: a D3D9On12 batch reported faulted without a submission and
 * nothing named the Asahi site that marked the context (kind << 16 | line). */
extern "C" void (*AgxWin32FirstFaultHook)(unsigned site, uintptr_t context, unsigned flags, unsigned draws);
static void owner_first_fault(unsigned site, uintptr_t context, unsigned flags, unsigned draws) {
  static volatile LONG records;
  const LONG count = InterlockedIncrement(&records);
  if (count > 64) return;
  const UINT values[] = {site, flags, draws, static_cast<UINT>(context), static_cast<UINT>(count)};
  AdmissionUmdDiagnostic("measure-d3d12-first-fault", E_FAIL, values, 5u);
}

static HRESULT destroy_kernel_context(AGX_D3D12_OWNER *owner) {
  if (!owner->KernelContext) return S_OK;
  D3DDDICB_DESTROYCONTEXT destroy = {};
  destroy.hContext = owner->KernelContext;
  HRESULT hr = owner->Kernel->pfnDestroyContextCb(owner->RuntimeDevice, &destroy);
  if (SUCCEEDED(hr)) owner->KernelContext = NULL;
  return hr;
}

static void release_compute_samplers(AGX_D3D12_OWNER *owner) {
  for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS; ++i) {
    if (owner->ComputeSamplers[i]) {
      owner->Context->delete_sampler_state(owner->Context, owner->ComputeSamplers[i]);
      owner->ComputeSamplers[i] = NULL;
    }
  }
}

static void owner_one_launch_receipt(AGX_D3D12_OWNER *owner, bool at_end);
extern "C" HRESULT AgxD3d12OwnerDestroy(AGX_D3D12_OWNER *owner) {
  if (!owner) return S_OK;
  owner_spares_stop(owner); /* the caller does not hold the lock */
  if (owner->CreatesOutside) return HRESULT_FROM_WIN32(ERROR_BUSY); /* a creation is still in the kernel */
  /* OV2 cross-execution: nothing is kept past its owner (the address of a
   * destroyed owner can be the next one's) */
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  if (owner == owner_cross_owner) {
    owner_cross_owner = NULL;
    owner_cross_valid = 0u;
    owner_cross_mask_summary_locked(); /* N4c-v3: the end of the run */
    owner_cross_lead_receipt();
  }
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  AdmissionUmdScreenCpuAccessSnapshot(&owner->Runtime, S_OK, 3u);
  owner_perf_flush(); /* C82: the tail of a short run */
  agx_win32_pass_store_last();
  BOOL consumed = FALSE;
  HRESULT hr = S_OK;
  if (owner->Context) {
#if defined(AGX_D3D12_OWNER_OV3)
    owner_resolve_drain(owner, kResolveDrainUnflushed); /* OV3 */
    owner_occlusion_drain(owner, kResolveDrainUnflushed);
#endif
    owner->Context->flush(owner->Context, NULL, 0);
    if (!AgxWin32AsahiContextRetire(owner->Context, 5000u)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    if (owner->PendingPresentations) (void)collect_presentations(owner);
    owner_one_launch_receipt(owner, true); /* ONE-LAUNCH: the tail since the last present (suite steps never present) */
#ifdef APPLE_AGX_GPUVA_WINSYS
    AdmissionUmdGpuCompletionDrain(&owner->Runtime, &owner->CompletionCursor);
#endif
  }
  owner->Backend.Closing = 1;
  if (owner->UploadStaging) AgxWin32AsahiResourceRelease(&owner->UploadStaging);
  if (owner->ZeroIndices) AgxWin32AsahiResourceRelease(&owner->ZeroIndices);
  if (owner->ZeroConstants) AgxWin32AsahiResourceRelease(&owner->ZeroConstants);
  if (owner->DownloadStaging) AgxWin32AsahiResourceRelease(&owner->DownloadStaging);
  if (owner->LevelRing.Resource) AgxD3d12OwnerDestroyBuffer(owner, &owner->LevelRing);
  for (UINT i = 0; i < AGX_D3D12_DIAG_ARGS_SLOTS; ++i) /* K48G */
    if (owner->DiagArgs[i].Resource) AgxD3d12OwnerDestroyBuffer(owner, &owner->DiagArgs[i]);
  for (unsigned i = 0; i < AGX_D3D12_HEAP_STAGES; ++i)
    if (owner->HeapTableMore[i]) HeapFree(GetProcessHeap(), 0, owner->HeapTableMore[i]);
  if (owner->LevelScratch) HeapFree(GetProcessHeap(), 0, owner->LevelScratch);
  owner->LevelScratch = NULL;
  owner->LevelScratchBytes = 0;
  if (owner->LevelLinear) HeapFree(GetProcessHeap(), 0, owner->LevelLinear);
  owner->LevelLinear = NULL;
  owner->LevelLinearBytes = 0;
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (owner->UploadRingResource) AgxWin32AsahiResourceRelease(&owner->UploadRingResource);
  if (owner->UploadRing.Scratch) HeapFree(GetProcessHeap(), 0, owner->UploadRing.Scratch);
  if (owner->UploadTargets) HeapFree(GetProcessHeap(), 0, owner->UploadTargets);
  owner->UploadRing.Scratch = NULL;
  owner->UploadTargets = NULL;
  owner->UploadTargetCount = owner->UploadTargetCapacity = 0;
#endif
  if (owner->Context && owner->EmptyFs) {
    owner->Context->bind_fs_state(owner->Context, NULL);
    owner->Context->delete_fs_state(owner->Context, owner->EmptyFs);
    owner->EmptyFs = NULL;
  }
  for (void **fs = &owner->ResolveFs[0][0][0][0], **end = fs + sizeof(owner->ResolveFs) / sizeof(*fs); owner->Context && fs < end; ++fs) {
    if (*fs) owner->Context->delete_fs_state(owner->Context, *fs);
    *fs = NULL;
  }
  if (owner->Context && owner->NoDepthDsa) {
    owner->Context->bind_depth_stencil_alpha_state(owner->Context, NULL);
    owner->Context->delete_depth_stencil_alpha_state(owner->Context, owner->NoDepthDsa);
    owner->NoDepthDsa = NULL;
  }
  if (owner->Context && owner->EmptyVelems) {
    owner->Context->bind_vertex_elements_state(owner->Context, NULL);
    owner->Context->delete_vertex_elements_state(owner->Context, owner->EmptyVelems);
    owner->EmptyVelems = NULL;
  }
  if (owner->Context) {
    release_compute_samplers(owner);
    if (!AgxWin32AsahiContextDestroy(owner->Context)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    owner->Context = NULL;
  }
  if (owner->Screen) {
    if (!AgxWin32AsahiScreenDestroy(owner->Screen)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    owner->Screen = NULL;
  }
  if (owner->Runtime.Magic == ADMISSION_UMD_DEVICE_MAGIC) {
    hr = AdmissionUmdScreenBeginClose(&owner->Runtime);
    if (FAILED(hr)) return hr;
    hr = AdmissionUmdRuntimeDeviceFinalize(&owner->Runtime, &consumed);
    if (!consumed) return FAILED(hr) ? hr : E_FAIL;
  }
  hr = destroy_kernel_context(owner);
  if (FAILED(hr)) return hr;
  DeleteCriticalSection(&owner->Lock);
  while (struct AGX_D3D12_BLT *b = owner->Blts) {
    owner->Blts = b->Next;
    HeapFree(GetProcessHeap(), 0, b);
  }
  HeapFree(GetProcessHeap(), 0, owner);
  return S_OK;
}

#ifdef APPLE_AGX_GPUVA_WINSYS
static void owner_ref_violation(void *, const AGX_WIN32_REF *r, unsigned reason) {
  const UINT v[]={1u|(reason<<8)|(r->Kind<<16)|(r->Stage<<24),r->Slot,r->Root,r->List,r->Command,
      (UINT)r->Execute,(UINT)(r->Execute>>32),(UINT)r->Object,(UINT)(r->Object>>32),
      (UINT)r->Va,(UINT)(r->Va>>32),(UINT)r->Bytes,(UINT)(r->Bytes>>32),
      (UINT)r->Allocation,(UINT)(r->Allocation>>32),r->Path};
  AdmissionUmdDiagnostic("measure-ref-violation",E_FAIL,v,ARRAYSIZE(v));
  AdmissionUmdDiagnostic("reject-ref-validation",E_FAIL,v,ARRAYSIZE(v));
}
#endif
extern "C" void AgxD3d12OwnerRefRoots(AGX_D3D12_OWNER *owner, unsigned stage,
    const uint8_t *cbv, const uint8_t *srv, const uint8_t *uav) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if(!owner || !owner->Backend.ValidateRefs || stage>=AGX_D3D12_HEAP_STAGES) return;
  const unsigned native[]={MESA_SHADER_VERTEX,MESA_SHADER_FRAGMENT,MESA_SHADER_GEOMETRY,
      MESA_SHADER_TESS_CTRL,MESA_SHADER_TESS_EVAL,MESA_SHADER_COMPUTE};
  auto &roots=owner->Backend.RefRoots[native[stage]];
  memset(roots,0,sizeof(roots));
  if(cbv) memcpy(roots[0],cbv,AGX_D3D12_CBV_SLOTS);
  if(srv) memcpy(roots[1],srv,AGX_D3D12_SRV_SLOTS);
  if(uav) memcpy(roots[2],uav,AGX_D3D12_UAV_SLOTS);
#else
  (void)stage;(void)cbv;(void)srv;(void)uav;
#endif
}
/* Execute sequence is device-local and command ordinal is one-based per list.
 * Native internal work inherits the triggering API command; Path distinguishes it. */
extern "C" void AgxD3d12OwnerRefCommand(AGX_D3D12_OWNER *owner, UINT list, UINT command) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if(!owner || !owner->Backend.ValidateRefs) return;
  if(!command) ++owner->Backend.RefOrigin.Execute;
  owner->Backend.RefOrigin.Command=command;
  owner->Backend.RefOrigin.List=list;
  owner->Backend.RefOrigin.Root=~0u;
#else
  (void)owner;(void)list;(void)command;
#endif
}

#ifdef APPLE_AGX_GPUVA_WINSYS
/* RC65: the upload ring BO is created with the owner, before an
 * application's scene load fills the large native arena (RC64/EXP1985: it
 * was 60/60 MiB full from frame 55). It is used only when native staging
 * holds it: with private staging the ring itself would pay the copy escapes
 * it removes. Only private-staging heaps (APPLE_AGX_D3D12_CPU_POOL_MAP=0)
 * have write-watched dirty runs; canonical pool maps need no ring.
 * APPLE_AGX_D3D12_UPLOAD_RING=0 keeps the escape path for comparison.
 * Receipt measure-d3d12-upload-ring-init {status: 0 ready, 1 disabled,
 * 2 no private staging, 3 create, 4 map, 5 not native; bytes; token}. */
static void create_upload_ring(AGX_D3D12_OWNER *owner) {
  char option[2] = {};
  UINT status = 0u;
  unsigned long long token = 0ull;
  owner->UploadRing.Disabled = 1u;
  if (GetEnvironmentVariableA("APPLE_AGX_D3D12_UPLOAD_RING", option, sizeof(option)) == 1 && option[0] == '0')
    status = 1u;
  else if (!owner->Runtime.HeapStaging || owner->Runtime.DirectCpuPool || owner->Runtime.NativeStagingDisabled)
    status = 2u;
  struct pipe_resource *resource = NULL;
  void *cpu = NULL;
  if (!status) {
    struct pipe_resource templ = {};
    templ.target = PIPE_BUFFER;
    templ.format = PIPE_FORMAT_R8_UNORM;
    templ.width0 = ADMISSION_UMD_UPLOAD_RING_BYTES;
    templ.height0 = 1;
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.usage = PIPE_USAGE_STAGING;
    /* the template of a CPU-visible heap (AgxD3d12OwnerCreateBuffer) */
    templ.bind = PIPE_BIND_VERTEX_BUFFER | PIPE_BIND_INDEX_BUFFER | PIPE_BIND_CONSTANT_BUFFER |
                 PIPE_BIND_SHADER_BUFFER | PIPE_BIND_SAMPLER_VIEW;
    resource = owner->Screen->resource_create(owner->Screen, &templ);
    if (!resource) status = 3u;
  }
  if (!status && !(cpu = AgxWin32AsahiBufferWriteMap(owner->Context, resource))) status = 4u;
  if (!status) {
    AGX_WIN32_RELOC_ALLOCATION identity = {};
    if (AgxWin32AsahiResourceIdentity(resource, &identity)) token = identity.Token;
    if (!token || !AdmissionUmdGpuvaNativeStagingSlot(&owner->Runtime, token, cpu) ||
        !AdmissionUmdRingInit(&owner->UploadRing.Ring, ADMISSION_UMD_UPLOAD_RING_BYTES))
      status = 5u;
  }
  if (status && resource) AgxWin32AsahiResourceRelease(&resource);
  if (!status) {
    AgxWin32AsahiResourceLabel(resource, AGX_WIN32_LABEL_UPLOAD_RING);
    owner->UploadRingResource = resource;
    owner->UploadRing.Cpu = static_cast<unsigned char *>(cpu);
    owner->UploadRing.Disabled = 0u;
  }
  const UINT values[] = {status, ADMISSION_UMD_UPLOAD_RING_BYTES, static_cast<UINT>(token)};
  AdmissionUmdDiagnostic("measure-d3d12-upload-ring-init", status ? S_FALSE : S_OK, values, 3u);
}

/* RC65: every persistent CPU-visible owner buffer is a candidate; the UMD
 * decides per Execute (native, GPU-written or clean ones are skipped). A
 * buffer that cannot be registered keeps the escape path. */
static void add_upload_target(AGX_D3D12_OWNER *owner, struct pipe_resource *resource) {
  if (owner->UploadRing.Disabled) return;
  AGX_WIN32_RELOC_ALLOCATION identity = {};
  if (!AgxWin32AsahiResourceIdentity(resource, &identity) || !identity.Token) return;
  if (owner->UploadTargetCount == owner->UploadTargetCapacity) {
    const UINT capacity = owner->UploadTargetCapacity ? owner->UploadTargetCapacity * 2u : 64u;
    if (capacity <= owner->UploadTargetCapacity) return;
    const SIZE_T bytes = static_cast<SIZE_T>(capacity) * sizeof(*owner->UploadTargets);
    void *grown = owner->UploadTargets ? HeapReAlloc(GetProcessHeap(), 0, owner->UploadTargets, bytes)
                                       : HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!grown) return;
    owner->UploadTargets = static_cast<AGX_D3D12_OWNER::AGX_D3D12_UPLOAD_TARGET *>(grown);
    owner->UploadTargetCapacity = capacity;
  }
  owner->UploadTargets[owner->UploadTargetCount].Resource = resource;
  owner->UploadTargets[owner->UploadTargetCount].Token = identity.Token;
  ++owner->UploadTargetCount;
}

static void remove_upload_target(AGX_D3D12_OWNER *owner, const struct pipe_resource *resource) {
  for (UINT i = 0; i < owner->UploadTargetCount; ++i)
    if (owner->UploadTargets[i].Resource == resource) {
      owner->UploadTargets[i] = owner->UploadTargets[--owner->UploadTargetCount];
      return;
    }
}
#endif

extern "C" HRESULT AgxD3d12OwnerCreate(const AGX_D3D12_OWNER_ARGS *args, AGX_D3D12_OWNER **out) {
  if (!args || !out || !args->AdapterCallbacks || !args->KernelCallbacks || !args->RuntimeDevice ||
      !args->Generation)
    return E_INVALIDARG;
  *out = NULL;
  AgxWin32BoIdentityHook = owner_bo_identity;
  /* before the screen: its device BOs are census births too */
  AgxWin32BoCensusHook =
      AdmissionUmdMeasureEnabled() && t5b_switch("APPLE_AGX_D3D12_BO_CENSUS") ? owner_bo_census : NULL;
  auto *owner = static_cast<AGX_D3D12_OWNER *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AGX_D3D12_OWNER)));
  if (!owner) return E_OUTOFMEMORY;
  InitializeCriticalSection(&owner->Lock);
  owner->Kernel = static_cast<const D3DDDI_DEVICECALLBACKS *>(args->KernelCallbacks);
  owner->RuntimeDevice = args->RuntimeDevice;
  owner->Error = args->Error;
  owner->ErrorContext = args->ErrorContext;
  HRESULT hr;
  {
    D3D10DDIARG_OPENADAPTER open = {};
    open.hRTAdapter.handle = args->RuntimeAdapter;
    open.pAdapterCallbacks = static_cast<const D3DDDI_ADAPTERCALLBACKS *>(args->AdapterCallbacks);
    hr = AdmissionUmdRuntimeAdapterInitialize(&owner->Adapter, &open);
  }
  if (SUCCEEDED(hr) && !owner->Kernel->pfnCreateContextVirtualCb) hr = E_INVALIDARG;
  if (SUCCEEDED(hr)) {
    ADMISSION_WIN32_CONTEXT_CREATE contract = {};
    contract.Magic = ADMISSION_WIN32_CONTEXT_MAGIC;
    contract.Version = ADMISSION_WIN32_CONTEXT_VERSION;
    contract.Bytes = sizeof(contract);
    contract.Generation = args->Generation;
    D3DDDICB_CREATECONTEXTVIRTUAL context = {};
    context.NodeOrdinal = 0;
    context.EngineAffinity = 1;
    context.pPrivateDriverData = &contract;
    context.PrivateDriverDataSize = sizeof(contract);
    hr = owner->Kernel->pfnCreateContextVirtualCb(owner->RuntimeDevice, &context);
    owner->KernelContext = SUCCEEDED(hr) ? context.hContext : NULL;
    if (SUCCEEDED(hr) && !owner->KernelContext) hr = E_FAIL;
  }
  if (SUCCEEDED(hr)) {
    D3D10DDI_HRTCORELAYER error = {};
    error.handle = owner;
    hr = AdmissionUmdRuntimeDeviceInitializeForQueue(&owner->Runtime, &owner->Adapter, owner->Kernel,
                                                    owner->RuntimeDevice, error, owner_error,
                                                    owner->KernelContext, args->Generation);
  }
  if (SUCCEEDED(hr)) {
#ifdef APPLE_AGX_GPUVA_WINSYS
    char completed_wait[2] = {};
    owner->QueueWaitCompleted =
        GetEnvironmentVariableA("APPLE_AGX_D3D12_QUEUE_WAIT_COMPLETED", completed_wait,
                                sizeof(completed_wait)) == 1 && completed_wait[0] == '1';
    char heap_staging[2] = {};
    owner->Runtime.HeapStaging =
        !(GetEnvironmentVariableA("APPLE_AGX_D3D12_HEAP_STAGING", heap_staging, sizeof(heap_staging)) == 1 &&
          heap_staging[0] == '0');
    char cpu_pool_map[2] = {};
    /* Canonical CPU maps avoid per-range staging escapes. MapBuffer still
     * restores residency, locks and proves the full pool placement before
     * publishing a pointer; its lock stays pinned until the native BO unmaps.
     * Exact 0 restores private staging for comparison or memory pressure. */
    owner->Runtime.DirectCpuPool =
        !(GetEnvironmentVariableA("APPLE_AGX_D3D12_CPU_POOL_MAP", cpu_pool_map,
                                 sizeof(cpu_pool_map)) == 1 && cpu_pool_map[0] == '0');
    char native_staging[2] = {};
    owner->Runtime.NativeStagingDisabled =
        GetEnvironmentVariableA("APPLE_AGX_D3D12_NATIVE_STAGING", native_staging,
                                sizeof(native_staging)) == 1 && native_staging[0] == '0';
    /* rc99: READBACK heaps keep a native reserve (umd_native_arena.h);
     * exact 0 restores the RC64 first-come placement for comparison. */
    char readback_reserve[2] = {};
    owner->Runtime.NativeReadbackReserve =
        GetEnvironmentVariableA("APPLE_AGX_D3D12_READBACK_RESERVE", readback_reserve,
                                sizeof(readback_reserve)) == 1 && readback_reserve[0] == '0'
            ? 0u : ADMISSION_UMD_NATIVE_READBACK_RESERVE;
#endif
    owner->Runtime.CreateOutside = owner_create_outside;
    owner->Runtime.WaitOutside = owner_wait_outside;
    owner->Runtime.OwnerLock = &owner->Lock;
#ifdef APPLE_AGX_GPUVA_WINSYS
    char lock2[2] = {};
    owner->Runtime.Lock2Mode = AdmissionUmdLock2Mode(
        GetEnvironmentVariableA("APPLE_AGX_D3D12_LOCK2", lock2, sizeof(lock2)) == 1 ? lock2[0] : '\0');
#endif
    owner->Runtime.NativeBoLabel = AgxWin32AsahiBoLabel;
    owner->Owner.Device = &owner->Runtime;
    owner->Owner.Backend = &owner->Backend;
    AdmissionUmdAsahiOwnerOperations(&owner->OwnerOperations);
    owner->Backend.ZlsAttachments = 1;
    owner->Backend.D3dRobustness = 1;
    /* C32 (EXP1830): without this the winsys sets AGX_DBG_NOMSAA, the screen
     * refuses multisampled formats and u_blitter's resolve hits
     * UNREACHABLE("Unsupported blit") in agx_blit */
    owner->Backend.Multisample = 1;
    owner->Backend.ShaderPackSerial = 1; /* OwnerLock (agx_win32_shader_code.h) */
    /* T5b step A: exactly "1" (read once per process) */
    owner->Backend.D3dCrawlBindful = t5b_crawl_bindful() ? 1 : 0;
    owner->Screen = AgxWin32AsahiScreenCreateForWindows(&owner->Backend, &owner->Runtime.Screen,
                                                       &owner->OwnerOperations, &owner->Owner,
                                                       AdmissionUmdAsahiBatchOperations());
    if (!owner->Screen) hr = FAILED(owner->Runtime.LastScreenError) ? owner->Runtime.LastScreenError : E_OUTOFMEMORY;
    if (owner_ov2_cross_off()) AgxWin32Ov2CrossFeature = 0u; /* before any batch of this owner */
  }
  if (SUCCEEDED(hr)) {
    owner->Context = AgxWin32AsahiContextCreate(owner->Screen, &owner->Owner);
    if (!owner->Context) hr = E_OUTOFMEMORY;
    install_shader_stats(owner->Context);
#ifdef APPLE_AGX_GPUVA_WINSYS
    configure_submission_window(owner);
    configure_batch_reclaim(owner);
    char validate[2]={},refuse[2]={};
    owner->Backend.ValidateRefs=GetEnvironmentVariableA("APPLE_AGX_UMD_VALIDATE_REFS",validate,2)==1 && validate[0]=='1';
    owner->Backend.Gpuva.RefRefuse=GetEnvironmentVariableA("APPLE_AGX_UMD_VALIDATE_REFS_REFUSE",refuse,2)==1 && refuse[0]=='1';
    owner->Backend.Gpuva.RefReport=owner_ref_violation;
    owner->Backend.Gpuva.RefResident=AdmissionUmdGpuvaValidateRefResident;
#endif
    AgxWin32BatchRefusalHook = owner_batch_refusal;
    AgxWin32BackendFailHook = owner_backend_fail;
    AgxWin32SceneUseHook = AdmissionUmdMeasureEnabled() ? owner_scene_use : NULL;
    AgxWin32FirstFaultHook = owner_first_fault;
    AgxWin32PerfHook = AdmissionUmdMeasureEnabled() ? owner_perf_note : NULL;
    AgxWin32VariantCacheHook = AdmissionUmdMeasureEnabled() ? owner_variant_cache : NULL;
    AgxWin32PassStoreHook = AdmissionUmdMeasureEnabled() ? AdmissionUmdPassStoreReceipt : NULL;
    AgxWin32VariantCacheShaderHook = AdmissionUmdMeasureEnabled() ? owner_variant_shader : NULL;
    AgxWin32VariantCacheHitHook = AdmissionUmdMeasureEnabled() ? owner_variant_hit : NULL;
#ifdef APPLE_AGX_GPUVA_WINSYS
    AgxWin32TriMergeHook = AdmissionUmdMeasureEnabled() ? owner_tri_merge : NULL;
#endif
    (void)InitOnceExecuteOnce(&owner_wait_once, owner_wait_init, NULL, NULL);
    AgxWin32BoTimeHook = owner_bo_time;
    AgxWin32BoPressureHook = owner_bo_pressure;
    AgxWin32BoKindsHook = owner_bo_kinds;
    AgxWin32GpuOnlyMapHook = owner_gpu_only_map;
    AgxWin32TileLayoutHook = owner_tile_layout;
    AgxWin32BatchDepsHook = owner_batch_deps;
    AgxWin32PassEndHook = owner_job_receipt_enabled() ? owner_pass_end : NULL;
    AgxWin32BatchDepsExactHook = owner_batch_deps_exact; /* N4c-v4 */
    AgxWin32BatchKindHook = owner_batch_kind; /* OV1/OV2 */
    AgxWin32RenderTaHook = owner_render_ta;   /* OV5 */
  }
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (SUCCEEDED(hr)) create_upload_ring(owner);
  if (SUCCEEDED(hr)) owner_spares_start(owner);
#endif
  receipt("measure-d3d12-owner", hr, owner->KernelContext != NULL ? 1u : 0u, owner->Screen != NULL ? 1u : 0u,
          owner->Context != NULL ? 1u : 0u);
  if (FAILED(hr)) {
    (void)AgxD3d12OwnerDestroy(owner);
    return hr;
  }
  *out = owner;
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerCreateBuffer(AGX_D3D12_OWNER *owner, unsigned long long bytes, BOOL cpu_visible,
                                             AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  if (!owner || !owner->Screen || !owner->Context || !buffer || !bytes || bytes > 0xffffffffull)
    return E_INVALIDARG;
  memset(buffer, 0, sizeof(*buffer));
  struct pipe_resource templ = {};
  templ.target = PIPE_BUFFER;
  templ.format = PIPE_FORMAT_R8_UNORM;
  templ.width0 = static_cast<unsigned>(bytes);
  templ.height0 = 1;
  templ.depth0 = 1;
  templ.array_size = 1;
  templ.usage = PIPE_USAGE_STAGING;
  if (!cpu_visible) templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
  templ.bind = PIPE_BIND_VERTEX_BUFFER | PIPE_BIND_INDEX_BUFFER | PIPE_BIND_CONSTANT_BUFFER |
               PIPE_BIND_SHADER_BUFFER | PIPE_BIND_SAMPLER_VIEW;
  /* EXP1373: an explicit PIPE_BIND_SHADER_IMAGE made resource_create fail
   * for every heap; Asahi infers the image bind for linear single-layer
   * resources (agx_resource_create), which typed buffer UAVs use. */
  struct pipe_resource *resource = owner_resource_create(owner, &templ);
  if (!resource) return E_OUTOFMEMORY;
  /* EXP1847 ModelViewer: a mapped buffer counts as CPU-visible, so the UMD
   * downloaded every GPU write of it after each submission (its 64 MB light
   * grid: ~163 ms a frame). A heap the CPU cannot map stays unmapped; a later
   * Mesa map (ExecuteIndirect arguments) copies through CPU-visible staging. */
  void *cpu = cpu_visible ? AgxWin32AsahiBufferWriteMap(owner->Context, resource) : NULL;
  unsigned long long va = AgxWin32AsahiBufferGpuAddress(resource);
  if ((cpu_visible ? !cpu : !AgxWin32AsahiBufferMarkValid(owner->Context, resource)) || !va) {
    AgxWin32AsahiResourceRelease(&resource);
    return E_OUTOFMEMORY;
  }
  owner_watch_resource(owner,resource,1u);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (cpu) add_upload_target(owner, resource);
#endif
  buffer->Resource = resource;
  buffer->GpuVa = va;
  buffer->Cpu = cpu;
  buffer->Bytes = bytes;
  owner_cpu_pointer(owner, buffer, AdmissionCpuOwnerPointer);
  return S_OK;
}

/* for the refusal receipt measure-bo-kinds */
extern "C" void AgxD3d12OwnerLabelDescriptorHeap(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  AgxWin32AsahiResourceLabel(static_cast<struct pipe_resource *>(buffer->Resource), AGX_WIN32_LABEL_DESCRIPTOR_HEAP);
}

/* rc99: the BOs created while the intent is set are READBACK-heap storage
 * (GPU-written, CPU-read), which may take the native readback reserve. The
 * caller holds the owner lock from setting to clearing it, so no other
 * thread's BO creation sees it. */
extern "C" void AgxD3d12OwnerSetReadbackIntent(AGX_D3D12_OWNER *owner, BOOL readback) {
  OwnerLock lock(owner);
#if defined(APPLE_AGX_GPUVA_WINSYS) && defined(APPLE_AGX_NATIVE_STAGING)
  if (owner) owner->Runtime.NativeReadbackIntent = readback ? TRUE : FALSE;
#else
  (void)readback;
#endif
}

extern "C" HRESULT AgxD3d12OwnerCreateReservedBuffer(AGX_D3D12_OWNER *owner, unsigned long long bytes,
                                                     AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  if (!owner || !owner->Screen || !owner->Context || !buffer || !bytes || bytes > 0xffffffffull ||
      (bytes & 0xffffull))
    return E_INVALIDARG;
  memset(buffer, 0, sizeof(*buffer));
  struct pipe_resource *resource = AgxWin32AsahiCreateReservedBuffer(owner->Screen, bytes);
  if (!resource) return E_OUTOFMEMORY;
  /* GPU-only content: never downloaded, the tiles' heaps own the data */
  unsigned long long va = AgxWin32AsahiBufferGpuAddress(resource);
  if (!va || !AgxWin32AsahiBufferMarkValid(owner->Context, resource)) {
    AgxWin32AsahiResourceRelease(&resource);
    return E_OUTOFMEMORY;
  }
  owner_watch_resource(owner,resource,1u);
  buffer->Resource = resource;
  buffer->GpuVa = va;
  buffer->Bytes = bytes;
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerMapReservedTiles(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *reserved,
                                                 unsigned first_tile, unsigned tiles,
                                                 const AGX_D3D12_BUFFER *backing, unsigned backing_tile) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !reserved || !reserved->Resource || !tiles ||
      (backing && !backing->Resource))
    return E_INVALIDARG;
  /* recorded, unsubmitted work names the old tiles: submit it first */
  if (owner->PendingDraws || owner->PendingCopies || owner->PendingDispatches) {
    const HRESULT flushed = AgxD3d12OwnerSubmitAndWait(owner);
    if (FAILED(flushed)) return flushed;
  }
  const int mapped = AgxWin32AsahiMapReservedTiles(static_cast<struct pipe_resource *>(reserved->Resource), first_tile,
                                                   tiles, backing ? static_cast<struct pipe_resource *>(backing->Resource)
                                                                  : NULL, backing_tile);
  return mapped ? S_OK : E_FAIL;
}

/* C53 HW2 (D3D12-C53-tiled-textures.md; run by the HW1 self-test): a
 * reserved 256x256 RGBA8 texture with 3 mips -- mip 0 is 2x2 standard tiles,
 * mip 1 one, mip 2 packed -- over a 6-tile heap:
 *   mip 0 (0,0) -> heap 0, (1,0) -> heap 1, (0,1) -> heap 2, (1,1) -> heap 0
 *   (an alias of (0,0)), mip 1 -> heap 3, the packed tile -> heap 4.
 * Known texels go in through CopyTexture (GPU writes through the 16 KiB page
 * maps) except into (1,1); a read back must return them, (1,1) must read
 * (0,0)'s texels, heap tiles 0-4 must hold data and heap tile 5 none. Then
 * (1,1) is remapped onto heap 5 and must read zero. Receipt
 * measure-d3d12-reserved-texture-selftest {stage, bad, first bad texel}. */
static uint32_t selftest_texel(unsigned x, unsigned y, unsigned level) {
  return 0xff000000u | (level << 16) | ((y & 0xffu) << 8) | (x & 0xffu);
}
static HRESULT owner_copy_buffer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst, unsigned long long dst_offset,
                                 const AGX_D3D12_BUFFER *src, unsigned long long src_offset, unsigned long long bytes,
                                 int named);
static HRESULT ReservedTextureSelfTest(AGX_D3D12_OWNER *owner) {
  const unsigned long long tile = 0x10000ull;
  const unsigned size = 256, pitch = size * 4;
  AGX_D3D12_BUFFER heap = {}, texture = {}, staging = {};
  AGX_D3D12_RESERVED_TILING tiling = {};
  UINT stage = 0, bad = 0, first_bad = ~0u;
  HRESULT hr = AgxD3d12OwnerCreateBuffer(owner, 6 * tile, TRUE, &heap);
  if (SUCCEEDED(hr)) {
    stage = 1;
    memset(heap.Cpu, 0, static_cast<size_t>(6 * tile));
    hr = AgxD3d12OwnerCreateReservedTexture2D(owner, DXGI_FORMAT_R8G8B8A8_UNORM, size, size, 1, 3,
                                              AGX_D3D12_BIND_SAMPLER | AGX_D3D12_BIND_RENDER_TARGET, &texture, &tiling);
  }
  if (SUCCEEDED(hr) && (tiling.StandardMips != 2 || tiling.TilesX[0] != 2 || tiling.TilesY[0] != 2 ||
                        tiling.TilesX[1] != 1 || tiling.PackedTiles != 1)) hr = E_UNEXPECTED;
  if (SUCCEEDED(hr)) { stage = 2; hr = AgxD3d12OwnerCreateBuffer(owner, static_cast<unsigned long long>(pitch) * size, TRUE, &staging); }
  if (SUCCEEDED(hr)) {
    stage = 3;
    const struct { unsigned mip, x, y, heap; BOOL packed; } map[] = {
        {0, 0, 0, 0, FALSE}, {0, 1, 0, 1, FALSE}, {0, 0, 1, 2, FALSE}, {0, 1, 1, 0, FALSE},
        {1, 0, 0, 3, FALSE}, {2, 0, 0, 4, TRUE}};
    for (unsigned i = 0; SUCCEEDED(hr) && i < sizeof(map) / sizeof(map[0]); ++i)
      hr = AgxD3d12OwnerMapReservedTextureTile(owner, &texture, 0, map[i].packed, map[i].mip, map[i].x, map[i].y,
                                               &heap, map[i].heap);
  }
  /* uploads: mip 0 without its (1,1) tile, mips 1 and 2 whole */
  const struct { unsigned level, x, y, w, h; } up[] = {
      {0, 0, 0, 256, 128}, {0, 0, 128, 128, 128}, {1, 0, 0, 128, 128}, {2, 0, 0, 64, 64}};
  for (unsigned i = 0; SUCCEEDED(hr) && i < sizeof(up) / sizeof(up[0]); ++i) {
    stage = 4;
    uint32_t *words = static_cast<uint32_t *>(staging.Cpu);
    for (unsigned y = 0; y < up[i].h; ++y)
      for (unsigned x = 0; x < up[i].w; ++x) words[y * size + x] = selftest_texel(up[i].x + x, up[i].y + y, up[i].level);
    AGX_D3D12_TEXTURE_COPY copy = {&texture, up[i].level, 0, up[i].x, up[i].y, up[i].w, up[i].h, 1, &staging, 0, pitch, 0, 0};
    hr = AgxD3d12OwnerCopyTexture(owner, &copy);
  }
  for (unsigned pass = 0; SUCCEEDED(hr) && pass < 2; ++pass) {
    stage = 5 + pass;
    if (pass) hr = AgxD3d12OwnerMapReservedTextureTile(owner, &texture, 0, FALSE, 0, 1, 1, &heap, 5);
    for (unsigned level = 0; SUCCEEDED(hr) && level < 3; ++level) {
      const unsigned extent = size >> level;
      AGX_D3D12_TEXTURE_COPY copy = {&texture, level, 0, 0, 0, extent, extent, 1, &staging, 0, pitch, 0, 1};
      memset(staging.Cpu, 0xee, static_cast<size_t>(pitch) * size);
      hr = AgxD3d12OwnerCopyTexture(owner, &copy);
      const uint32_t *words = static_cast<const uint32_t *>(staging.Cpu);
      for (unsigned y = 0; SUCCEEDED(hr) && y < extent; y += 3)
        for (unsigned x = 0; x < extent; x += 5) {
          /* (1,1) of mip 0 reads (0,0) through the alias, then zero (heap 5) */
          const bool alias = level == 0 && x >= 128 && y >= 128;
          const uint32_t expect = !alias ? selftest_texel(x, y, level) : pass ? 0u : selftest_texel(x - 128, y - 128, 0);
          if (words[y * size + x] != expect) {
            if (!bad) first_bad = (level << 24) | (y << 12) | x;
            ++bad;
          }
        }
    }
    if (SUCCEEDED(hr) && bad) hr = E_FAIL;
  }
  if (SUCCEEDED(hr)) {
    /* the texels live in the heap: tiles 0-4 written, tile 5 untouched */
    stage = 7;
    const uint32_t *words = static_cast<const uint32_t *>(heap.Cpu);
    for (unsigned t = 0; t < 6; ++t) {
      unsigned nonzero = 0;
      for (unsigned i = 0; i < tile / 4; i += 61) nonzero += words[t * (tile / 4) + i] != 0;
      if ((t < 5) != (nonzero != 0)) { ++bad; if (first_bad == ~0u) first_bad = 0x80000000u | t; }
    }
    if (bad) hr = E_FAIL;
  }
  receipt("measure-d3d12-reserved-texture-selftest", hr, stage, bad, first_bad);
  /* C53 HW3 (Tier 2, measurement only): (1,1) unmapped, texels written to
   * it land in the tile scratch; a read through the sparse descriptor
   * (153fd2ab) returns 0, a read through the image VA returns the scratch.
   * Receipt measure-d3d12-reserved-tier2-selftest {zero texels, nonzero
   * texels, heap tiles changed}. */
  if (SUCCEEDED(hr)) {
    UINT zero = 0, nonzero = 0, heap_changed = 0;
    uint32_t before[6] = {};
    const uint32_t *heap_words = static_cast<const uint32_t *>(heap.Cpu);
    for (unsigned t = 0; t < 6; ++t) before[t] = heap_words[t * (tile / 4) + 4097];
    HRESULT probe = AgxD3d12OwnerMapReservedTextureTile(owner, &texture, 0, FALSE, 0, 1, 1, nullptr, 0);
    uint32_t *words = static_cast<uint32_t *>(staging.Cpu);
    for (unsigned y = 0; SUCCEEDED(probe) && y < 128; ++y)
      for (unsigned x = 0; x < 128; ++x) words[y * size + x] = 0xdeadbeefu;
    AGX_D3D12_TEXTURE_COPY in = {&texture, 0, 0, 128, 128, 128, 128, 1, &staging, 0, pitch, 0, 0};
    if (SUCCEEDED(probe)) probe = AgxD3d12OwnerCopyTexture(owner, &in);
    AGX_D3D12_TEXTURE_COPY out = {&texture, 0, 0, 128, 128, 128, 128, 1, &staging, 0, pitch, 0, 1};
    if (SUCCEEDED(probe)) {
      memset(staging.Cpu, 0xee, static_cast<size_t>(pitch) * size);
      probe = AgxD3d12OwnerCopyTexture(owner, &out);
    }
    for (unsigned y = 0; SUCCEEDED(probe) && y < 128; y += 3)
      for (unsigned x = 0; x < 128; x += 5) (words[y * size + x] ? nonzero : zero) += 1;
    for (unsigned t = 0; SUCCEEDED(probe) && t < 6; ++t) heap_changed += heap_words[t * (tile / 4) + 4097] != before[t];
    receipt("measure-d3d12-reserved-tier2-selftest", probe, zero, nonzero, heap_changed);
  }
  if (texture.Resource) AgxD3d12OwnerDestroyBuffer(owner, &texture);
  if (heap.Resource) AgxD3d12OwnerDestroyBuffer(owner, &heap);
  if (staging.Resource) AgxD3d12OwnerDestroyBuffer(owner, &staging);
  return hr;
}

extern "C" HRESULT AgxD3d12OwnerReservedSelfTest(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  const unsigned long long tile = 0x10000ull;
  AGX_D3D12_BUFFER heap = {}, reserved = {}, readback = {};
  UINT stage = 0, bad = 0;
  HRESULT hr = AgxD3d12OwnerCreateBuffer(owner, 4 * tile, TRUE, &heap);
  if (SUCCEEDED(hr)) { stage = 1; hr = AgxD3d12OwnerCreateReservedBuffer(owner, 4 * tile, &reserved); }
  if (SUCCEEDED(hr)) { stage = 2; hr = AgxD3d12OwnerCreateBuffer(owner, 4 * tile, TRUE, &readback); }
  if (SUCCEEDED(hr)) {
    /* heap tile k holds the 32-bit words 0xA0000000 | k << 16 | index */
    stage = 3;
    uint32_t *words = static_cast<uint32_t *>(heap.Cpu);
    for (unsigned k = 0; k < 4; ++k)
      for (unsigned i = 0; i < tile / 4; ++i) words[k * (tile / 4) + i] = 0xa0000000u | (k << 16) | (i & 0xffffu);
    /* reserved tile 0 -> heap tile 2, tile 1 unmapped, tile 2 -> heap tile 0 */
    hr = AgxD3d12OwnerMapReservedTiles(owner, &reserved, 0, 1, &heap, 2);
    if (SUCCEEDED(hr)) hr = AgxD3d12OwnerMapReservedTiles(owner, &reserved, 2, 1, &heap, 0);
  }
  for (unsigned pass = 0; SUCCEEDED(hr) && pass < 2; ++pass) {
    stage = 4 + pass;
    if (pass) hr = AgxD3d12OwnerMapReservedTiles(owner, &reserved, 1, 1, &heap, 1); /* remap tile 1 */
    if (SUCCEEDED(hr)) hr = owner_copy_buffer(owner, &readback, 0, &reserved, 0, 3 * tile, 0);
    if (SUCCEEDED(hr)) hr = AgxD3d12OwnerSubmitAndWait(owner);
    if (SUCCEEDED(hr)) {
      const uint32_t *out = static_cast<const uint32_t *>(readback.Cpu);
      const unsigned expect[3] = {2u, pass ? 1u : 0xffffu, 0u};
      for (unsigned t = 0; t < 3; ++t) {
        if (expect[t] == 0xffffu) continue; /* the scratch page: undefined contents */
        for (unsigned i = 0; i < tile / 4; i += 257)
          bad += out[t * (tile / 4) + i] != (0xa0000000u | (expect[t] << 16) | (i & 0xffffu));
      }
      if (bad) hr = E_FAIL;
    }
  }
  if (reserved.Resource) AgxD3d12OwnerDestroyBuffer(owner, &reserved);
  if (heap.Resource) AgxD3d12OwnerDestroyBuffer(owner, &heap);
  if (readback.Resource) AgxD3d12OwnerDestroyBuffer(owner, &readback);
  receipt("measure-d3d12-reserved-selftest", hr, stage, bad, 0u);
  (void)ReservedTextureSelfTest(owner);
  return hr;
}

extern "C" void AgxD3d12OwnerDestroyBuffer(AGX_D3D12_OWNER *owner, AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  if (!owner || !buffer || !buffer->Resource) return;
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(buffer->Resource);
#if defined(AGX_D3D12_OWNER_OV3)
  owner_occlusion_order(owner, resource, 0, ~0ull, kResolveDrainDestroy);
#endif
#ifdef APPLE_AGX_GPUVA_WINSYS
  remove_upload_target(owner, resource);
#endif
  AgxWin32AsahiResourceRelease(&resource);
  memset(buffer, 0, sizeof(*buffer));
}

extern "C" UINT AgxD3d12OwnerBufferAllocation(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  if (!owner || !buffer || !buffer->Resource) return 0;
  AGX_WIN32_RELOC_ALLOCATION identity = {};
  if (!AgxWin32AsahiResourceIdentity(static_cast<struct pipe_resource *>(buffer->Resource), &identity)) return 0;
  return AdmissionUmdScreenKernelAllocation(&owner->Runtime, identity.Token);
}

extern "C" HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer,
                                           unsigned long long offset, unsigned bytes, void *data) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !buffer || !buffer->Resource || !data || !bytes || offset > buffer->Bytes ||
      bytes > buffer->Bytes - offset || buffer->Bytes > 0xffffffffull)
    return E_INVALIDARG;
#if defined(AGX_D3D12_OWNER_OV3)
  owner_occlusion_order(owner, buffer->Resource, offset, offset + bytes, kResolveDrainUse);
#endif
  struct pipe_context *pipe = owner->Context;
  struct pipe_transfer *transfer = NULL;
  struct pipe_box box = {};
  box.x = static_cast<int>(offset);
  box.width = static_cast<int>(bytes);
  box.height = 1;
  box.depth = 1;
  void *map = pipe->buffer_map(pipe, static_cast<struct pipe_resource *>(buffer->Resource), 0, PIPE_MAP_READ, &box,
                               &transfer);
  if (!map || !transfer) {
    if (transfer) pipe->buffer_unmap(pipe, transfer);
    AgxD3d12OwnerRecordError(owner, DXGI_ERROR_DEVICE_HUNG);
    return DXGI_ERROR_DEVICE_HUNG;
  }
  memcpy(data, map, bytes);
  pipe->buffer_unmap(pipe, transfer);
  return S_OK;
}

/* named: the replay fed the copy's ranges to the tracker (AgxD3d12OwnerJobCopyRange), which compares them or refuses
 * the batch as other owner work; a copy of the driver's own stays an unnamed launch (agx_win32_cdm_unnamed) */
static HRESULT owner_copy_buffer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst, unsigned long long dst_offset,
                                 const AGX_D3D12_BUFFER *src, unsigned long long src_offset, unsigned long long bytes,
                                 int named) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !dst || !src || !dst->Resource || !src->Resource || !bytes ||
      dst_offset > dst->Bytes || bytes > dst->Bytes - dst_offset || src_offset > src->Bytes ||
      bytes > src->Bytes - src_offset || dst->Bytes > 0x7fffffffull || src->Bytes > 0x7fffffffull)
    return E_INVALIDARG;
#if defined(AGX_D3D12_OWNER_OV3)
  owner_occlusion_order(owner, dst->Resource, dst_offset, dst_offset + bytes, kResolveDrainUse);
  owner_occlusion_order(owner, src->Resource, src_offset, src_offset + bytes, kResolveDrainUse);
#endif
  struct pipe_box box = {}; /* u_box_1d: the UMD Mesa tree has no util/u_box.h */
  box.x = static_cast<int>(src_offset);
  box.width = static_cast<int>(bytes);
  box.height = 1;
  box.depth = 1;
  AgxWin32AsahiContextNamed(owner->Context, named);
  owner->Context->resource_copy_region(owner->Context, static_cast<struct pipe_resource *>(dst->Resource), 0,
                                       static_cast<unsigned>(dst_offset), 0, 0,
                                       static_cast<struct pipe_resource *>(src->Resource), 0, &box);
  AgxWin32AsahiContextNamed(owner->Context, 0);
  ++owner->PendingCopies;
  return S_OK;
}
extern "C" HRESULT AgxD3d12OwnerCopy(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst,
                                     unsigned long long dst_offset, const AGX_D3D12_BUFFER *src,
                                     unsigned long long src_offset, unsigned long long bytes) {
  return owner_copy_buffer(owner, dst, dst_offset, src, src_offset, bytes, 1);
}

/* K48G: the slot buffers, created on first use. READBACK intent (rc99) so
 * they take native staging like a D3D12 READBACK heap; a CPU pointer that is
 * private staging (GPU writes would need a download) or none fails the ring
 * for good. Not RC65 upload targets: the CPU never writes them. */
static bool diag_args_ring(AGX_D3D12_OWNER *owner) {
  if (owner->DiagArgsState) return owner->DiagArgsState == 1u;
  owner->DiagArgsState = 2u;
  for (UINT i = 0; i < AGX_D3D12_DIAG_ARGS_SLOTS; ++i) {
    AgxD3d12OwnerSetReadbackIntent(owner, TRUE);
    const HRESULT hr = AgxD3d12OwnerCreateBuffer(owner, 16u, TRUE, &owner->DiagArgs[i]);
    AgxD3d12OwnerSetReadbackIntent(owner, FALSE);
    if (FAILED(hr) || !owner->DiagArgs[i].Cpu || AgxD3d12OwnerCpuMapIsPrivate(owner, owner->DiagArgs[i].Cpu)) {
      for (UINT j = 0; j <= i; ++j)
        if (owner->DiagArgs[j].Resource) AgxD3d12OwnerDestroyBuffer(owner, &owner->DiagArgs[j]);
      return false;
    }
#ifdef APPLE_AGX_GPUVA_WINSYS
    remove_upload_target(owner, static_cast<struct pipe_resource *>(owner->DiagArgs[i].Resource));
#endif
  }
  memset(owner->DiagArgsWritten, 0, sizeof(owner->DiagArgsWritten));
  owner->DiagArgsNext = 0ull;
  owner->DiagArgsState = 1u;
  return true;
}

extern "C" unsigned AgxD3d12OwnerDiagIndirectArgs(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *args,
                                                  unsigned long long offset, unsigned values[4]) {
  OwnerLock lock(owner);
  values[0] = values[1] = values[2] = 0xffffffffu;
  values[3] = AGX_D3D12_DIAG_ARGS_UNAVAILABLE;
  if (!owner || !owner->Context || !args || !args->Resource || offset > args->Bytes || args->Bytes - offset < 12u ||
      !diag_args_ring(owner))
    return 0u;
  const unsigned long long k = owner->DiagArgsNext++;
  const unsigned long long lag = AGX_D3D12_DIAG_ARGS_SLOTS - 1u;
  unsigned source = 0u;
  /* read the slot written lag calls ago, only when no batch of the context
   * still holds it (non-waiting poll, never a flush) */
  values[3] = AGX_D3D12_DIAG_ARGS_WARMUP;
  if (k >= lag) {
    const UINT r = static_cast<UINT>((k - lag) % AGX_D3D12_DIAG_ARGS_SLOTS);
    const AGX_D3D12_BUFFER &slot = owner->DiagArgs[r];
    if (owner->DiagArgsWritten[r] != k - lag + 1u) {
      values[3] = AGX_D3D12_DIAG_ARGS_WARMUP;
    } else if (AgxWin32AsahiResourceBusy(owner->Context, static_cast<struct pipe_resource *>(slot.Resource))) {
      values[3] = AGX_D3D12_DIAG_ARGS_BUSY;
    } else {
      memcpy(values, slot.Cpu, 12u);
      values[3] = static_cast<unsigned>(lag);
      source = 4u;
    }
  }
  /* then copy this call's record into slot k mod SLOTS: after the dispatch,
   * in the open compute batch; a slot a batch still holds is skipped */
  const UINT w = static_cast<UINT>(k % AGX_D3D12_DIAG_ARGS_SLOTS);
  owner->DiagArgsWritten[w] = 0ull;
  if (!AgxWin32AsahiResourceBusy(owner->Context, static_cast<struct pipe_resource *>(owner->DiagArgs[w].Resource)) &&
      SUCCEEDED(owner_copy_buffer(owner, &owner->DiagArgs[w], 0u, args, offset, 12u, 0)))
    owner->DiagArgsWritten[w] = k + 1u;
  return source;
}

/* C5: the D3D11 frontend's compute path (agx_d3d11_ddi.cpp
 * CreateComputeShader11/Dispatch11) on this owner's context. */
/* C17: independent per-kind capacities; sampler views are not sampler states. */
/* C47: SRV ranges beyond the slots (or unbounded) read the descriptor heap */
static const uint32_t owner_binding_limits[DXBC_BINDING_KIND_COUNT] = {
  AGX_D3D12_CBV_SLOTS, AGX_D3D12_SRV_SLOTS | DXBC_BINDING_HEAP_RANGES, AGX_D3D12_UAV_SLOTS | DXBC_BINDING_HEAP_RANGES,
  AGX_D3D12_SAMPLER_SLOTS | DXBC_BINDING_HEAP_RANGES
};
/* C65: min/max reduction emulation for heap samplers (DXBC_BINDING_MINMAX)
 * costs every heap sample its code and registers, so only a PSO's min/max
 * variant (C65V, AGX_D3D12_SHADER_MINMAX) has it: the creating call sets
 * the flag for its own translations (the owner lock serializes an owner,
 * the thread keeps owners apart) */
static thread_local bool t_shader_minmax;
/* C65S: and the slot samplers' bits: [AGX_D3D12_HEAP_VS..DS] for graphics,
 * or one row for compute */
static thread_local const unsigned char (*t_slot_minmax)[AGX_D3D12_SAMPLER_SLOTS];
static thread_local bool t_slot_minmax_compute;
struct ShaderMinmaxScope {
  bool saved;
  const unsigned char (*saved_slots)[AGX_D3D12_SAMPLER_SLOTS];
  bool saved_compute;
  ShaderMinmaxScope(unsigned flags, const unsigned char (*slots)[AGX_D3D12_SAMPLER_SLOTS], bool compute)
      : saved(t_shader_minmax), saved_slots(t_slot_minmax), saved_compute(t_slot_minmax_compute) {
    t_shader_minmax = (flags & AGX_D3D12_SHADER_MINMAX) != 0;
    t_slot_minmax = slots;
    t_slot_minmax_compute = compute;
  }
  ~ShaderMinmaxScope() {
    t_shader_minmax = saved;
    t_slot_minmax = saved_slots;
    t_slot_minmax_compute = saved_compute;
  }
  ShaderMinmaxScope(const ShaderMinmaxScope &) = delete;
  ShaderMinmaxScope &operator=(const ShaderMinmaxScope &) = delete;
};
static const uint32_t *shader_binding_limits() {
  static const uint32_t minmax_limits[DXBC_BINDING_KIND_COUNT] = {
    AGX_D3D12_CBV_SLOTS, AGX_D3D12_SRV_SLOTS | DXBC_BINDING_HEAP_RANGES, AGX_D3D12_UAV_SLOTS | DXBC_BINDING_HEAP_RANGES,
    AGX_D3D12_SAMPLER_SLOTS | DXBC_BINDING_HEAP_RANGES | DXBC_BINDING_MINMAX
  };
  return t_shader_minmax ? minmax_limits : owner_binding_limits;
}
/* Binding tier 3 (AgxD3d12OwnerDirectHeaps): CBV ranges read the heap too */
static bool g_direct_heaps;
/* SRV-1: the DXBC frontend's limits; APPLE_AGX_D3D12_SRV_SSBO reaches it as
 * the SRV limit flag DXBC_BINDING_SRV_SSBO */
static const uint32_t *dxbc_binding_limits() {
  const uint32_t *limits = shader_binding_limits();
  if (!srv1_ssbo() && !g_direct_heaps) return limits;
  static thread_local uint32_t flagged[DXBC_BINDING_KIND_COUNT];
  memcpy(flagged, limits, sizeof(flagged));
  if (srv1_ssbo()) flagged[DXBC_BINDING_SRV] |= DXBC_BINDING_SRV_SSBO;
  if (g_direct_heaps) flagged[DXBC_BINDING_CBV] |= DXBC_BINDING_HEAP_RANGES;
  return flagged;
}
#ifdef APPLE_AGX_D3D12_DXIL
/* T5b step B2: the DXIL frontend's limits; APPLE_AGX_D3D12_SRV_STATIC_FIRST
 * reaches it as the SRV limit flag DXBC_BINDING_SRV_STATIC_FIRST (the DXBC
 * frontend keeps shader_binding_limits()) */
static const uint32_t *dxil_binding_limits() {
  const uint32_t *limits = shader_binding_limits();
  if (!t5b_srv_static_first() && !srv1_ssbo() && !g_direct_heaps) return limits;
  static thread_local uint32_t flagged[DXBC_BINDING_KIND_COUNT];
  memcpy(flagged, limits, sizeof(flagged));
  if (t5b_srv_static_first()) flagged[DXBC_BINDING_SRV] |= DXBC_BINDING_SRV_STATIC_FIRST;
  /* SRV-1: the DXIL frontend reads the same flag */
  if (srv1_ssbo()) flagged[DXBC_BINDING_SRV] |= DXBC_BINDING_SRV_SSBO;
  if (g_direct_heaps) flagged[DXBC_BINDING_CBV] |= DXBC_BINDING_HEAP_RANGES;
  return flagged;
}
#endif
extern "C" void AgxD3d12OwnerDirectHeaps(BOOL on) { g_direct_heaps = on != FALSE; }
/* C65S: the variant's slot-sampler min/max wrap of a translated stage */
static void wrap_slot_minmax(struct nir_shader *nir, mesa_shader_stage stage) {
  if (!nir || !t_slot_minmax) return;
  int row = -1;
  switch (stage) {
  case MESA_SHADER_COMPUTE: row = t_slot_minmax_compute ? 0 : -1; break;
  case MESA_SHADER_VERTEX: row = t_slot_minmax_compute ? -1 : 0; break;
  case MESA_SHADER_FRAGMENT: row = t_slot_minmax_compute ? -1 : 1; break;
  case MESA_SHADER_GEOMETRY: row = t_slot_minmax_compute ? -1 : 2; break;
  case MESA_SHADER_TESS_CTRL: row = t_slot_minmax_compute ? -1 : 3; break;
  case MESA_SHADER_TESS_EVAL: row = t_slot_minmax_compute ? -1 : 4; break;
  default: break;
  }
  if (row >= 0) (void)dxbc_minmax_wrap_slots(nir, t_slot_minmax[row]);
}
/* RC75: the root descriptors of the pipeline being compiled
 * (AgxD3d12OwnerCreateComputeRoot, AGX_D3D12_GRAPHICS_DESC::Root) */
static thread_local const AGX_D3D12_ROOT_VIEWS *t_root_views;
static thread_local bool t_root_views_set;
struct RootViewsScope {
  const AGX_D3D12_ROOT_VIEWS *saved;
  bool saved_set;
  explicit RootViewsScope(const AGX_D3D12_ROOT_VIEWS *root) : saved(t_root_views), saved_set(t_root_views_set) {
    t_root_views = root;
    t_root_views_set = root != NULL;
  }
  ~RootViewsScope() {
    t_root_views = saved;
    t_root_views_set = saved_set;
  }
  RootViewsScope(const RootViewsScope &) = delete;
  RootViewsScope &operator=(const RootViewsScope &) = delete;
};
static int root_view_stage(mesa_shader_stage stage) {
  switch (stage) {
  case MESA_SHADER_VERTEX: return AGX_D3D12_HEAP_VS;
  case MESA_SHADER_FRAGMENT: return AGX_D3D12_HEAP_PS;
  case MESA_SHADER_GEOMETRY: return AGX_D3D12_HEAP_GS;
  case MESA_SHADER_TESS_CTRL: return AGX_D3D12_HEAP_HS;
  case MESA_SHADER_TESS_EVAL: return AGX_D3D12_HEAP_DS;
  case MESA_SHADER_COMPUTE: return AGX_D3D12_HEAP_CS;
  default: return -1;
  }
}
static bool root_view_of(const AGX_D3D12_ROOT_VIEWS *root, unsigned stage_bit, unsigned kind, unsigned space,
                         unsigned reg) {
  for (unsigned i = 0; root && i < root->Count && i < AGX_D3D12_ROOT_VIEWS_MAX; ++i)
    if (root->View[i].Kind == kind && root->View[i].Space == space && root->View[i].Register == reg &&
        (root->View[i].Stages & stage_bit))
      return true;
  return false;
}
/* RC75: a translated stage's CBV and UAV slots bound from root descriptors
 * read and write without D3D bounds checks (dxbc_nir_mark_root_views).
 * A slot comes from the stage's binding map (SM5.1/DXIL; heap ranges are
 * descriptor tables), or for an identity map (SM5.0) is the register of
 * space 0, as ResolveRoot binds them. The root signature must match the
 * pipeline's (D3D12), so every dispatch or draw of it binds those slots
 * from the same root descriptors. *unchecked receives the slots whose
 * accesses now have no check. */
static void mark_root_views(struct nir_shader *nir, mesa_shader_stage stage, const struct dxbc_binding_map *bindings,
                            const UINT *tokens, AGX_D3D12_UNCHECKED *unchecked) {
  *unchecked = {};
  const int heap_stage = root_view_stage(stage);
  if (!nir || !t_root_views_set || heap_stage < 0) return;
  const unsigned bit = 1u << heap_stage;
  uint32_t root_cbv = 0, root_uav = 0, cbv = 0, uav = 0, root_srv = 0;
  if (bindings && bindings->active) {
    for (uint32_t i = 0; i < bindings->count; ++i) {
      const struct dxbc_binding &b = *dxbc_binding_at(bindings, i);
      if ((b.flags & DXBC_BINDING_HEAP) || b.slot >= 32u) continue;
      /* SRV-1: a root SRV read as a shader buffer is unchecked like a root UAV */
      if (b.kind == DXBC_BINDING_SRV) {
        if (root_view_of(t_root_views, bit, b.kind, b.space, b.reg)) root_srv |= 1u << b.slot;
        continue;
      }
      if (b.kind != DXBC_BINDING_CBV && b.kind != DXBC_BINDING_UAV) continue;
      const bool cb = b.kind == DXBC_BINDING_CBV;
      (cb ? cbv : uav) |= 1u << b.slot;
      if (root_view_of(t_root_views, bit, b.kind, b.space, b.reg)) (cb ? root_cbv : root_uav) |= 1u << b.slot;
    }
  } else {
    for (unsigned i = 0; t_root_views && i < t_root_views->Count && i < AGX_D3D12_ROOT_VIEWS_MAX; ++i) {
      const auto &v = t_root_views->View[i];
      if (v.Space || v.Register >= 32u || !(v.Stages & bit)) continue;
      if (v.Kind == DXBC_BINDING_CBV) root_cbv |= 1u << v.Register;
      if (v.Kind == DXBC_BINDING_UAV) root_uav |= 1u << v.Register;
      if (v.Kind == DXBC_BINDING_SRV) root_srv |= 1u << v.Register;
    }
  }
  root_srv = srv1_ssbo() ? root_srv & ((1u << DXBC_NIR_MAX_SRV_SSBOS) - 1u) : 0u;
  root_cbv &= (1u << AGX_D3D12_CBV_SLOTS) - 1u;
  root_uav &= (1u << AGX_D3D12_UAV_SLOTS) - 1u;
  char keep[2] = {};
  const bool checked = GetEnvironmentVariableA("APPLE_AGX_D3D12_ROOT_BOUNDS", keep, sizeof(keep)) == 1 && keep[0] == '1';
  uint32_t used[2] = {};
  const bool applied = !checked && (root_cbv || root_uav || root_srv) &&
                       dxbc_nir_mark_root_views(nir, root_cbv, root_uav | (root_srv << DXBC_NIR_SRV_SSBO_SLOT), used);
  *unchecked = {used[0], used[1]};
  const ShaderStatsTag tag = shader_stats_tag(tokens);
  const UINT values[] = {static_cast<UINT>(stage), static_cast<UINT>(tag.Hash), root_cbv, root_uav, cbv, uav,
                         applied ? 1u : checked ? 2u : 0u, root_srv};
  AdmissionUmdDiagnostic("measure-d3d12-root-views", S_OK, values, ARRAYSIZE(values));
}
/* APPLE_AGX_D3D12_SHADER_DUMP_DIR retains failure captures (reason 1..4).
 * RC39: also set APPLE_AGX_D3D12_SHADER_DUMP_ALL=1 to capture every translation
 * input (reason 0), including accepted VS/PS/CS programs for wrong-image
 * diagnosis. These are DXBC token streams or DXIL program parts, NOT DXBC
 * containers. CREATE_NEW deduplicates <fnv64>-s<stage>-r<reason>.bin files;
 * use a fresh existing directory per run. No shader or rendering state changes. */
static void dump_shader_input(const UINT *tokens, mesa_shader_stage stage, UINT reason) {
  char dir[MAX_PATH];
  const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_SHADER_DUMP_DIR", dir, sizeof(dir));
  if (!tokens || length == 0 || length >= sizeof(dir) - 48 || tokens[1] < 2 || tokens[1] >= 0x4000000u) return;
  if (!reason) {
    char all[2] = {};
    if (GetEnvironmentVariableA("APPLE_AGX_D3D12_SHADER_DUMP_ALL", all, sizeof(all)) != 1 || all[0] != '1') return;
  }
  const size_t bytes = static_cast<size_t>(tokens[1]) * 4u;
  unsigned long long hash = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < bytes; ++i) hash = (hash ^ reinterpret_cast<const unsigned char *>(tokens)[i]) * 0x100000001b3ull;
  char path[MAX_PATH];
  wsprintfA(path, "%s\\%08x%08x-s%u-r%u.bin", dir, static_cast<UINT>(hash >> 32), static_cast<UINT>(hash),
            static_cast<UINT>(stage), reason);
  HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  const bool complete = WriteFile(file, tokens, static_cast<DWORD>(bytes), &written, NULL) && written == bytes;
  CloseHandle(file);
  if (!complete) {
    /* A short file must not block a subsequent CREATE_NEW retry. */
    (void)DeleteFileA(path);
    return;
  }
  receipt("measure-d3d12-shader-input", S_OK, static_cast<UINT>(stage), reason,
          static_cast<UINT>(hash >> 32), static_cast<UINT>(hash), static_cast<UINT>(bytes));
}
/* RC74: with APPLE_AGX_D3D12_SHADER_DUMP_DIR and APPLE_AGX_D3D12_SHADER_DUMP_NIR=1,
 * also the translated (frontend) NIR of every accepted shader as text,
 * <fnv64>-s<stage>.nir beside its token capture (CREATE_NEW deduplicates).
 * No shader or rendering state changes. */
static void dump_shader_nir(const UINT *tokens, mesa_shader_stage stage, struct nir_shader *nir) {
  char dir[MAX_PATH], flag[2] = {};
  const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_SHADER_DUMP_DIR", dir, sizeof(dir));
  if (!tokens || !nir || length == 0 || length >= sizeof(dir) - 48 || tokens[1] < 2 || tokens[1] >= 0x4000000u) return;
  if (GetEnvironmentVariableA("APPLE_AGX_D3D12_SHADER_DUMP_NIR", flag, sizeof(flag)) != 1 || flag[0] != '1') return;
  const unsigned long long hash = agx_win32_shader_hash(tokens, static_cast<size_t>(tokens[1]) * 4u);
  char path[MAX_PATH];
  wsprintfA(path, "%s\\%08x%08x-s%u.nir", dir, static_cast<UINT>(hash >> 32), static_cast<UINT>(hash),
            static_cast<UINT>(stage));
  HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return;
#ifdef APPLE_AGX_D3D12_NIR_TEXT_DUMP
  char *text = nir_shader_as_str(nir, NULL);
#else
  /* The UMD builds do not carry nir_print (EXP1997 x86, EXP1999 ARM64);
   * a diagnostic build defines APPLE_AGX_D3D12_NIR_TEXT_DUMP. */
  char *text = NULL;
#endif
  const DWORD bytes = text ? static_cast<DWORD>(strlen(text)) : 0u;
  DWORD written = 0;
  const bool complete = text && WriteFile(file, text, bytes, &written, NULL) && written == bytes;
  CloseHandle(file);
  ralloc_free(text);
  if (!complete) (void)DeleteFileA(path);
}
/* C44: a stored shader is DXBC tokens or (SM 6) a DXIL program part with
 * the same version/size header; both translate to the same NIR conventions
 * and binding map. DXIL stream output is built on the translated NIR
 * (agx_dxil_nir_xfb, the R1 runtime converts every DXBC shader); a DXIL hull shader
 * always has its control point function, so the pass-through registers
 * (a DXBC hull shader without a control point phase) do not apply. */
static struct nir_shader *translate_shader_now(const UINT *tokens, mesa_shader_stage stage,
                                               const nir_shader_compiler_options *options,
                                               struct dxbc_binding_map *bindings, uint32_t passthrough_registers,
                                               uint32_t passthrough_positions, const struct dxbc_nir_xfb *xfb,
                                               struct dxbc_nir_error *error) {
#ifdef APPLE_AGX_D3D12_DXIL
  if (tokens && tokens[1] >= 6 && tokens[1] < 0x4000000u &&
      agx_dxil_is_program(tokens, static_cast<size_t>(tokens[1]) * 4u)) {
    struct agx_dxil_nir_result dxil = {};
    enum agx_dxil_nir_status status =
        agx_dxil_to_nir(tokens, static_cast<size_t>(tokens[1]) * 4u, dxil_binding_limits(), options, &dxil);
    if (status == AGX_DXIL_NIR_OK && xfb && !agx_dxil_nir_xfb(dxil.nir, xfb)) {
      ralloc_free(dxil.nir);
      dxil.nir = NULL;
      status = AGX_DXIL_NIR_UNSUPPORTED;
    }
    if (status == AGX_DXIL_NIR_OK && dxil.stage != stage) {
      ralloc_free(dxil.nir);
      dxil.nir = NULL;
    }
    /* receipt-only: the DXIL status (opcode slot) and stage (offset slot) */
    error->opcode = 0x10000u | static_cast<uint32_t>(status);
    error->offset = static_cast<uint32_t>(dxil.stage);
    if (status != AGX_DXIL_NIR_OK || !dxil.nir) {
      memset(bindings, 0, sizeof(*bindings));
      return NULL;
    }
    *bindings = dxil.bindings;
    return dxil.nir;
  }
#endif
  (void)stage;
  return dxbc_translate_tokens_bindings_xfb(tokens, options, dxbc_binding_limits(), bindings, passthrough_registers,
                                            passthrough_positions, xfb, error);
}
/* EXP3286: a program this process already translated with the same inputs comes
 * from the store (dxbc_translation_cache.h). APPLE_AGX_D3D12_TRANSLATION_CACHE=0
 * translates every time. Receipt: {stage, hash lo, from the store, us, entries,
 * bytes, evictions}. */
static struct nir_shader *translate_shader(const UINT *tokens, mesa_shader_stage stage,
                                           const nir_shader_compiler_options *options, struct dxbc_binding_map *bindings,
                                           uint32_t passthrough_registers, uint32_t passthrough_positions,
                                           const struct dxbc_nir_xfb *xfb, struct dxbc_nir_error *error) {
  dump_shader_input(tokens, stage, 0u);
  char off[2] = {};
  const bool cached = tokens && tokens[1] >= 2 && tokens[1] < 0x4000000u &&
                      !(GetEnvironmentVariableA("APPLE_AGX_D3D12_TRANSLATION_CACHE", off, sizeof(off)) == 1 && off[0] == '0');
  struct dxbc_translation_input input = {};
  LARGE_INTEGER from, to, frequency;
  QueryPerformanceCounter(&from);
  struct nir_shader *nir = NULL;
  bool dxil = false;
  if (cached) {
    input.tokens = tokens;
    input.bytes = static_cast<size_t>(tokens[1]) * 4u;
    input.stage = static_cast<uint32_t>(stage);
    input.limits = dxbc_binding_limits();
#ifdef APPLE_AGX_D3D12_DXIL
    dxil = tokens[1] >= 6 && agx_dxil_is_program(tokens, input.bytes);
    if (dxil) input.limits = dxil_binding_limits();
#endif
    input.passthrough_registers = passthrough_registers;
    input.passthrough_positions = passthrough_positions;
    input.xfb = xfb;
    input.options = options;
    nir = dxbc_translation_cache_get(&input, bindings);
  }
  const bool hit = nir != NULL;
  if (hit && dxil) { /* the receipt words of an accepted DXIL program */
    error->opcode = 0x10000u;
    error->offset = static_cast<uint32_t>(stage);
  }
  if (!hit) {
    nir = translate_shader_now(tokens, stage, options, bindings, passthrough_registers, passthrough_positions, xfb, error);
    if (nir && cached) dxbc_translation_cache_put(&input, nir, bindings);
  }
  if (nir && cached && AdmissionUmdMeasureEnabled()) {
    QueryPerformanceCounter(&to);
    QueryPerformanceFrequency(&frequency);
    struct dxbc_translation_stats stats = {};
    dxbc_translation_cache_stats(&stats);
    const UINT values[] = {static_cast<UINT>(stage), static_cast<UINT>(agx_win32_shader_hash(tokens, input.bytes)),
                           hit ? 1u : 0u,
                           static_cast<UINT>((to.QuadPart - from.QuadPart) * 1000000 / frequency.QuadPart),
                           stats.entries, stats.bytes, stats.evictions};
    AdmissionUmdDiagnostic("measure-d3d12-translation", S_OK, values, ARRAYSIZE(values));
  }
  return nir;
}
/* APPLE_AGX_D3D12_DISK_CACHE: what an entry of the runtime's cache depends on
 * besides its own key (agx_win32_disk_cache.h): this DLL's build (its PDB
 * identity, time stamp and size), the GPU, and every switch of the environment
 * that is not a trace. A shader dump wants the compiles: no identity, no
 * cache. FALSE: off for the process. */
static BOOL disk_build_identity(struct blob *out) {
  HMODULE module = NULL;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&disk_build_identity), &module)) return FALSE;
  const auto *base = reinterpret_cast<const unsigned char *>(module);
  const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return FALSE;
  const IMAGE_DATA_DIRECTORY &debug = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
  const auto *entry = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY *>(base + debug.VirtualAddress);
  for (DWORD i = 0; debug.VirtualAddress && i < debug.Size / sizeof(*entry); ++i) {
    /* "RSDS", GUID, age, path */
    if (entry[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry[i].SizeOfData < 24u || !entry[i].AddressOfRawData ||
        memcmp(base + entry[i].AddressOfRawData, "RSDS", 4)) continue;
    blob_write_bytes(out, base + entry[i].AddressOfRawData, 24u);
    blob_write_uint32(out, nt->FileHeader.TimeDateStamp);
    blob_write_uint32(out, nt->FileHeader.Machine);
    blob_write_uint32(out, nt->OptionalHeader.SizeOfImage);
    return TRUE;
  }
  return FALSE;
}
static BOOL disk_switches(struct blob *out) {
  static const wchar_t *const prefixes[] = {L"APPLE_AGX_", L"AGX_", L"ASAHI_", L"DXIL_", L"MESA_", L"NIR_", L"GALLIUM_"};
  static const wchar_t *const traces[] = {
      L"APPLE_AGX_UMD_TRACE_FILE=",     L"APPLE_AGX_UMD_TRACE_SYNC=",        L"APPLE_AGX_UMD_REFUSALS_ONLY=",
      L"APPLE_AGX_D3D12_DRAW_TRACE_TAG=", /* tag_receipt */
      L"APPLE_AGX_UMD_DDI_TRACE=",      L"APPLE_AGX_D3D12_DISK_CACHE=",      L"APPLE_AGX_D3D12_PASS_CACHE=",
      L"APPLE_AGX_D3D12_DISK_CACHE_KINDS=", /* which entries, not what is in one */
      L"APPLE_AGX_D3D12_ASYNC_PSO=",    L"APPLE_AGX_D3D12_TRANSLATION_CACHE=",
      L"APPLE_AGX_D3D12_PASS_CACHE_CHECK="}; /* it checks what the other runs stored */
  uint8_t all[BLAKE3_KEY_LEN] = {}; /* the order of the block does not matter */
  LPWCH block = GetEnvironmentStringsW();
  BOOL usable = block != NULL;
  for (const wchar_t *line = block; line && *line; line += wcslen(line) + 1u) {
    bool ours = false, trace = false;
    for (const wchar_t *prefix : prefixes) ours |= !_wcsnicmp(line, prefix, wcslen(prefix));
    for (const wchar_t *name : traces) trace |= !_wcsnicmp(line, name, wcslen(name));
    if (!ours || trace) continue;
    if (!_wcsnicmp(line, L"APPLE_AGX_D3D12_SHADER_DUMP_", 28)) usable = FALSE;
    uint8_t one[BLAKE3_KEY_LEN];
    _mesa_blake3_compute(line, wcslen(line) * sizeof(*line), one);
    for (UINT i = 0; i < BLAKE3_KEY_LEN; ++i) all[i] ^= one[i];
  }
  if (block) FreeEnvironmentStringsW(block);
  blob_write_bytes(out, all, sizeof(all));
  return usable;
}
extern "C" BOOL AgxD3d12OwnerDiskIdentity(AGX_D3D12_OWNER *owner) {
  static SRWLOCK lock = SRWLOCK_INIT;
  static volatile LONG state; /* 0 unread, 1 usable, 2 not */
  LONG value = InterlockedCompareExchange(&state, 0, 0);
  if (value || !owner) return value == 1;
  AcquireSRWLockExclusive(&lock);
  value = InterlockedCompareExchange(&state, 0, 0);
  if (!value) {
    struct blob identity;
    blob_init(&identity);
    const AGX_WIN32_DEVICE_INFO &gpu = owner->Runtime.Screen.Info;
    BOOL usable = disk_build_identity(&identity);
    usable = disk_switches(&identity) && usable;
    blob_write_uint32(&identity, gpu.GpuGeneration);
    blob_write_uint32(&identity, gpu.GpuVariant);
    blob_write_uint32(&identity, gpu.PageBytes);
    blob_write_uint32(&identity, gpu.Features);
    usable = usable && !identity.out_of_memory;
    if (usable) agx_win32_disk_identity(identity.data, identity.size);
    const UINT values[] = {usable ? 1u : 0u, static_cast<UINT>(identity.size)};
    AdmissionUmdDiagnostic("measure-d3d12-disk-identity", S_OK, values, ARRAYSIZE(values));
    blob_finish(&identity);
    value = usable ? 1 : 2;
    InterlockedExchange(&state, value);
  }
  ReleaseSRWLockExclusive(&lock);
  return value == 1;
}
extern "C" HRESULT AgxD3d12OwnerCreateCompute(AGX_D3D12_OWNER *owner, const UINT *tokens,
                                              AGX_D3D12_COMPUTE *compute) {
  OwnerLock lock(owner);
  return AgxD3d12OwnerCreateComputeFlags(owner, tokens, 0u, NULL, compute);
}
extern "C" HRESULT AgxD3d12OwnerCreateComputeRoot(AGX_D3D12_OWNER *owner, const UINT *tokens, unsigned flags,
                                                  const unsigned char *slot_minmax, const AGX_D3D12_ROOT_VIEWS *root,
                                                  AGX_D3D12_COMPUTE *compute) {
  OwnerLock lock(owner);
  RootViewsScope roots(root);
  return AgxD3d12OwnerCreateComputeFlags(owner, tokens, flags, slot_minmax, compute);
}
/* A compute program as NIR and the slots of its resources (*compute). */
static struct nir_shader *translate_compute(struct pipe_context *pipe, const UINT *tokens, AGX_D3D12_COMPUTE *compute) {
  struct dxbc_nir_error error = {};
  struct nir_shader *nir = translate_shader(tokens, MESA_SHADER_COMPUTE, pipe->screen->nir_options[MESA_SHADER_COMPUTE],
                                            &compute->Bindings, 0u, 0u, NULL, &error);
  wrap_slot_minmax(nir, MESA_SHADER_COMPUTE);
  mark_root_views(nir, MESA_SHADER_COMPUTE, &compute->Bindings, tokens, &compute->Unchecked);
  dump_shader_nir(tokens, MESA_SHADER_COMPUTE, nir);
  if (!nir) {
    receipt("measure-d3d12-compute", E_NOTIMPL, 0u, error.opcode, error.offset);
    return NULL;
  }
  if (!dxbc_nir_srv_dimensions(nir, compute->SrvDimensions) ||
      !dxbc_nir_uav_dimensions(nir, compute->UavDimensions)) {
    ralloc_free(nir);
    memset(compute, 0, sizeof(*compute));
    return NULL;
  }
  return nir;
}
extern "C" HRESULT AgxD3d12OwnerMapCompute(AGX_D3D12_OWNER *owner, const UINT *tokens, const AGX_D3D12_ROOT_VIEWS *root,
                                           AGX_D3D12_COMPUTE *compute) {
  if (!owner || !owner->Context || !tokens || !compute) return E_INVALIDARG;
  RootViewsScope roots(root);
  struct nir_shader *nir = translate_compute(owner->Context, tokens, compute);
  if (!nir) return E_NOTIMPL;
  ralloc_free(nir);
  return S_OK;
}
extern "C" HRESULT AgxD3d12OwnerCreateComputeFlags(AGX_D3D12_OWNER *owner, const UINT *tokens, unsigned flags,
                                                   const unsigned char *slot_minmax, AGX_D3D12_COMPUTE *compute) {
  OwnerLock lock(owner);
  ShaderMinmaxScope minmax(flags, reinterpret_cast<const unsigned char (*)[AGX_D3D12_SAMPLER_SLOTS]>(slot_minmax), true);
  if (!owner || !owner->Context || !tokens || !compute) return E_INVALIDARG;
  memset(compute, 0, sizeof(*compute));
  struct pipe_context *pipe = owner->Context;
  struct nir_shader *nir = translate_compute(pipe, tokens, compute);
  if (!nir) return E_NOTIMPL;
  unsigned block[3] = {}, shared = 0;
  dxbc_nir_compute_info(nir, block, &shared);
#ifndef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD /* a replaced binary may store anywhere */
  compute->UavNoStore = dxbc_nir_uav_no_store(nir);
#endif
  struct pipe_compute_state state = {};
  state.ir_type = PIPE_SHADER_IR_NIR;
  state.prog = nir;
  state.static_shared_mem = shared;
  {
    ShaderStatsTag tag = shader_stats_tag(tokens);
    tag.Block = (block[0] & 0x7ffu) | (block[1] & 0x7ffu) << 11 | (block[2] & 0x3ffu) << 22;
    tag.Shared = shared;
    const ShaderStatsTag *tags[MESA_SHADER_COMPUTE + 1] = {};
    tags[MESA_SHADER_COMPUTE] = &tag;
    ShaderStatsScope stats(tags);
    /* N6 (class D diagnostic): APPLE_AGX_DIAG_CUT names a kernel by the low
     * half of this hash; the compiler reports where it cut it. Without the
     * variable nothing is compiled differently and no line is written. */
    agx_win32_diag_cut_begin(static_cast<uint32_t>(tag.Hash));
    agx_win32_l1_begin(static_cast<uint32_t>(tag.Hash));
    compute->State = pipe->create_compute_state(pipe, &state);
    t5b_receipt(tokens, MESA_SHADER_COMPUTE, &compute->Bindings);
    uint32_t cut[4] = {};
    if (agx_win32_diag_cut_end(cut)) {
      const UINT v[6] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), cut[0], cut[1], cut[2], cut[3]};
      AdmissionUmdDiagnostic("measure-d3d12-diag-cut", S_OK, v, 6);
    }
    /* L1 r2: {hash hi, hash lo, level, replaced, kept, threads off, threads L1, raw waits off, raw waits L1, nest}
     * (nest 1 = L1 outer of SPEC1); written only for a kernel L1 was considered for */
    uint32_t l1[9] = {};
    if (agx_win32_l1_end(l1)) {
      const UINT v[10] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), l1[1], l1[2], l1[3],
                          l1[4], l1[5], l1[6], l1[7], l1[8]};
      AdmissionUmdDiagnostic("measure-d3d12-l1-keep", S_OK, v, 10);
    }
    /* C-ORDER: {hash hi, hash lo, kept, raw waits off, raw waits C-ORDER, threads off, threads C-ORDER, instrs off,
     * instrs C-ORDER}; written only for a kernel C-ORDER was considered for */
    uint32_t order[8] = {};
    if (agx_win32_order_end(order)) {
      const UINT v[9] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), order[1], order[2], order[3],
                         order[4], order[5], order[6], order[7]};
      AdmissionUmdDiagnostic("measure-d3d12-order-keep", S_OK, v, 9);
    }
    /* {hash hi, hash lo, narrowed accesses, FNV-1a of the code}; written only for a kernel SHARED-NARROW changed */
    uint32_t code = 0;
    const uint32_t narrowed = agx_win32_narrow_end(&code);
    if (narrowed) {
      const UINT v[4] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), narrowed, code};
      AdmissionUmdDiagnostic("measure-d3d12-narrow", S_OK, v, 4);
    }
    /* {hash hi, hash lo, accesses with an index}; written only for a kernel SHARED-INDEX changed */
    const uint32_t indexed = agx_win32_index_end();
    if (indexed) {
      const UINT v[3] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), indexed};
      AdmissionUmdDiagnostic("measure-d3d12-shared-index", S_OK, v, 3);
    }
    /* {hash hi, hash lo, ifs moved}; written only for a kernel NEST-IF changed */
    const uint32_t nested = agx_win32_nest_end();
    if (nested) {
      const UINT v[3] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), nested};
      AdmissionUmdDiagnostic("measure-d3d12-nest-if", S_OK, v, 3);
    }
    /* {hash hi, hash lo, moves removed}; written only for a kernel STORE-DIRECT changed */
    const uint32_t direct = agx_win32_store_direct_end();
    if (direct) {
      const UINT v[3] = {static_cast<UINT>(tag.Hash >> 32), static_cast<UINT>(tag.Hash), direct};
      AdmissionUmdDiagnostic("measure-d3d12-store-direct", S_OK, v, 3);
    }
  }
  const HRESULT hr = compute->State && block[0] && block[1] && block[2] ? S_OK : E_OUTOFMEMORY;
  receipt("measure-d3d12-compute", hr, block[0], block[1], block[2]);
  if (FAILED(hr)) {
    if (compute->State) pipe->delete_compute_state(pipe, compute->State);
    memset(compute, 0, sizeof(*compute));
    return hr;
  }
  for (unsigned i = 0; i < 3; ++i) compute->Block[i] = block[i];
  return S_OK;
}

#if defined(APPLE_AGX_D3D12_PREPARED_NIR_OWNER) && APPLE_AGX_D3D12_PREPARED_NIR_OWNER
static bool compute_prepared_empty(const AGX_D3D12_COMPUTE *v) {
 if(v->State||v->Bindings.active||v->Bindings.count||v->Bindings.more||v->UavNoStore||v->Unchecked.Cbvs||v->Unchecked.Buffers)return false;
 for(unsigned i=0;i<3;i++)if(v->Block[i])return false;
 for(unsigned i=0;i<DXBC_BINDING_MAP_MAX;i++){
  const auto &b=v->Bindings.bindings[i];
  if(b.kind||b.id||b.space||b.reg||b.slot)return false;
 }
 for(unsigned i=0;i<DXBC_RESOURCE_SLOTS;i++)if(v->SrvDimensions[i])return false;
 for(unsigned i=0;i<DXBC_UAV_DIMENSION_SLOTS;i++)if(v->UavDimensions[i])return false;
 return true;
}
extern "C" HRESULT AgxD3d12OwnerCreateComputePrepared(AGX_D3D12_OWNER *owner,
 const AgxOwnedNir *prepared,AGX_D3D12_COMPUTE *compute) {
  OwnerLock lock(owner);
 if(!compute||!compute_prepared_empty(compute))return E_INVALIDARG;
 if(!owner||!owner->Screen||!owner->Context||!prepared)return E_INVALIDARG;
 if(AgxOwnedNirStage(prepared)!=AGX_OWNED_NIR_STAGE_COMPUTE)return E_NOTIMPL;
 struct agx_owned_nir_pipe_state state={};
 switch(AgxOwnedNirCreatePipeState(prepared,owner->Context,&state)){
 case AGX_OWNED_NIR_PIPE_INVALID:return E_INVALIDARG;
 case AGX_OWNED_NIR_PIPE_UNSUPPORTED:return E_NOTIMPL;
 case AGX_OWNED_NIR_PIPE_CLONE_FAILED:return E_OUTOFMEMORY;
 case AGX_OWNED_NIR_PIPE_CREATE_FAILED:return E_FAIL;
 case AGX_OWNED_NIR_PIPE_OK:break;
 default:return E_FAIL;
 }
 const uint32_t *block=AgxOwnedNirWorkgroup(prepared);
 if(!state.state||state.token_stage!=5||!block||!state.block[0]||!state.block[1]||!state.block[2]||
    state.block[0]!=block[0]||state.block[1]!=block[1]||state.block[2]!=block[2]){
  agx_owned_nir_delete_pipe_state(owner->Context,&state);return E_FAIL;
 }
 AGX_D3D12_COMPUTE local={};local.State=state.state;local.Bindings=state.bindings;
 for(unsigned i=0;i<3;i++)local.Block[i]=state.block[i];
 memcpy(local.SrvDimensions,state.srv_dimensions,sizeof(local.SrvDimensions));
 memcpy(local.UavDimensions,state.uav_dimensions,sizeof(local.UavDimensions));
#ifndef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD
 local.UavNoStore=state.uav_no_store;
#endif
 *compute=local;return S_OK;
}

#endif /* APPLE_AGX_D3D12_PREPARED_NIR_OWNER */

extern "C" void AgxD3d12OwnerDestroyCompute(AGX_D3D12_OWNER *owner, AGX_D3D12_COMPUTE *compute) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !compute || !compute->State) return;
  owner->Context->delete_compute_state(owner->Context, compute->State);
  memset(compute, 0, sizeof(*compute));
}

static unsigned level_extent(unsigned extent,unsigned level);
static unsigned texture_layer_extent(const struct pipe_resource *resource,unsigned level);

/* C6a: textures, render-target clears and footprint copies (the D3D10
 * frontend's RTV/clear path, OutputMerger.cpp, on this owner's context). */
/* Bytes of a 1x1 texel block, 0 for other block shapes; read from the
 * format table directly -- u_format.h's inline helpers carry CRT asserts,
 * which the package's assertion gate (check_no_crt_asserts.py) refuses. */
static unsigned block_bytes(enum pipe_format format) {
  const struct util_format_description *desc = format != PIPE_FORMAT_NONE ? util_format_description(format) : NULL;
  if (!desc || desc->block.width != 1 || desc->block.height != 1 || desc->block.bits % 8) return 0;
  return desc->block.bits / 8;
}

extern "C" unsigned AgxD3d12FormatBlockBytes(DXGI_FORMAT format) {
  return block_bytes(FormatTranslate(format, FALSE));
}

/* C29: a texture's element: a 1x1 texel or a BC1-BC7 4x4 block (S3TC,
 * RGTC and BPTC, which ail lays out twiddled and the AGX samples natively;
 * the texture map detiles whole blocks, agx_pipe.c/ail tiling.cc). */
static unsigned texture_block(enum pipe_format format, unsigned *bw, unsigned *bh) {
  const struct util_format_description *desc = format != PIPE_FORMAT_NONE ? util_format_description(format) : NULL;
  if (!desc || desc->block.bits % 8 || desc->block.depth != 1) return 0;
  if (desc->block.width == 1 && desc->block.height == 1) {
    *bw = *bh = 1;
    return desc->block.bits / 8;
  }
  if ((desc->layout != UTIL_FORMAT_LAYOUT_S3TC && desc->layout != UTIL_FORMAT_LAYOUT_RGTC &&
       desc->layout != UTIL_FORMAT_LAYOUT_BPTC) || desc->block.width != 4 || desc->block.height != 4)
    return 0;
  *bw = *bh = 4;
  return desc->block.bits / 8;
}

extern "C" unsigned AgxD3d12FormatBlock(DXGI_FORMAT format, unsigned *width, unsigned *height) {
  unsigned bw = 0, bh = 0;
  const unsigned bytes = texture_block(FormatTranslate(format, FALSE), &bw, &bh);
  if (width) *width = bw;
  if (height) *height = bh;
  return bytes;
}

extern "C" int AgxD3d12FormatMultisample(DXGI_FORMAT format, unsigned samples) {
  if (samples != 2 && samples != 4) return samples == 1;
  enum pipe_format physical = FormatTranslate(format, FALSE);
  if (physical == PIPE_FORMAT_NONE) physical = FormatTranslate(format, TRUE);
  return block_bytes(physical) != 0;
}

/* One uncompressed UINT texel carries one BC block. */
static enum pipe_format bc_staging_format(enum pipe_format format) {
  unsigned bw = 0, bh = 0;
  unsigned bytes = texture_block(format, &bw, &bh);
  if (bw != 4 || bh != 4) return PIPE_FORMAT_NONE;
  return bytes == 8 ? PIPE_FORMAT_R32G32_UINT :
         bytes == 16 ? PIPE_FORMAT_R32G32B32A32_UINT : PIPE_FORMAT_NONE;
}

extern "C" HRESULT AgxD3d12OwnerCreateTexture2D(AGX_D3D12_OWNER *owner, DXGI_FORMAT format, unsigned width,
                                                unsigned height, unsigned layers, unsigned levels, unsigned bind,
                                                unsigned long long bytes, AGX_D3D12_BUFFER *texture, unsigned samples) {
  OwnerLock lock(owner);
  unsigned bw = 0, bh = 0;
  if (!owner || !owner->Screen || !texture || !width || !height || !layers || !levels || levels > 16 ||
      !AgxD3d12FormatBlock(format, &bw, &bh) ||
      (bw > 1 && (bind & (AGX_D3D12_BIND_RENDER_TARGET | AGX_D3D12_BIND_DEPTH_STENCIL))) ||
      (samples > 1 && (levels != 1 || bw > 1 || !AgxD3d12FormatMultisample(format, samples))))
    return E_INVALIDARG;
  memset(texture, 0, sizeof(*texture));
  struct pipe_resource templ = {};
  templ.target = layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
  templ.format = FormatTranslate(format, (bind & AGX_D3D12_BIND_DEPTH_STENCIL) ? TRUE : FALSE);
  templ.width0 = width;
  templ.height0 = static_cast<uint16_t>(height);
  templ.depth0 = 1;
  templ.array_size = static_cast<uint16_t>(layers);
  templ.last_level = static_cast<uint8_t>(levels - 1);
  if (samples > 1) templ.nr_samples = templ.nr_storage_samples = static_cast<uint8_t>(samples); /* C32 */
  templ.usage = PIPE_USAGE_DEFAULT;
  /* Only opt in when ordinary staging blits can round-trip the format.
   * Asahi stages single-plane depth through its color interchange format,
   * including uncompressed mip tails (UNMAPPABLE forces staging). Combined
   * depth/stencil, non-renderable formats and MSAA keep existing paths.
   * BC uses raw UINT block views through the same staging blitter. */
  if ((bind & AGX_D3D12_BIND_GPU_ONLY) && samples <= 1 &&
      owner->Screen->is_format_supported) {
    enum pipe_format staging_format = bw > 1 ? bc_staging_format(templ.format) : templ.format;
    if (bind & AGX_D3D12_BIND_DEPTH_STENCIL) {
      switch (templ.format) {
      case PIPE_FORMAT_Z16_UNORM: staging_format = PIPE_FORMAT_R16_UNORM; break;
      case PIPE_FORMAT_Z32_FLOAT: staging_format = PIPE_FORMAT_R32_FLOAT; break;
      default: staging_format = PIPE_FORMAT_NONE; break;
      }
    }
    if (staging_format != PIPE_FORMAT_NONE &&
        owner->Screen->is_format_supported(owner->Screen, staging_format, PIPE_TEXTURE_2D,
          1, 1, PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW))
      templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
  }
  templ.bind = ((bind & AGX_D3D12_BIND_RENDER_TARGET) ? PIPE_BIND_RENDER_TARGET : 0) |
               ((bind & AGX_D3D12_BIND_SAMPLER) ? PIPE_BIND_SAMPLER_VIEW : 0) |
               ((bind & AGX_D3D12_BIND_DEPTH_STENCIL) ? PIPE_BIND_DEPTH_STENCIL : 0);
  /* no explicit PIPE_BIND_SHADER_IMAGE (EXP1373, see the buffer path):
   * set_shader_images decompresses a written image itself */
  if (height > 0xffffu || layers > 0xffffu) return E_INVALIDARG;
  struct pipe_resource *resource = owner_resource_create(owner, &templ);
  /* rc110: value 4 = AgxWin32AsahiResourceLayoutFacts (tiling, compressed,
   * layout KiB): whether the texture took Asahi's lossless compression;
   * value 5 = the pipe binds it was created with. */
  receipt("measure-d3d12-texture", resource ? S_OK : E_OUTOFMEMORY, static_cast<UINT>(templ.format), width | (height << 16),
          layers | (levels << 16), resource ? AgxWin32AsahiResourceLayoutFacts(resource) : 0u,
          static_cast<UINT>(templ.bind) | (templ.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE ? 0x80000000u : 0u));
  if (!resource) return E_OUTOFMEMORY;
  owner_watch_resource(owner,resource,1u);
  texture->Resource = resource;
  texture->GpuVa = AgxWin32AsahiBufferGpuAddress(resource);
  texture->Bytes = bytes;
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerCreateReservedTexture2D(AGX_D3D12_OWNER *owner, DXGI_FORMAT format, unsigned width,
                                                        unsigned height, unsigned layers, unsigned levels,
                                                        unsigned bind, AGX_D3D12_BUFFER *texture,
                                                        AGX_D3D12_RESERVED_TILING *tiling) {
  OwnerLock lock(owner);
  unsigned bw = 0, bh = 0;
  if (!owner || !owner->Screen || !texture || !tiling || !width || !height || !layers || !levels || levels > 16 ||
      height > 0xffffu || layers > 0xffffu || !AgxD3d12FormatBlock(format, &bw, &bh) ||
      (bind & AGX_D3D12_BIND_DEPTH_STENCIL) || (bw > 1 && (bind & AGX_D3D12_BIND_RENDER_TARGET)))
    return E_INVALIDARG;
  memset(texture, 0, sizeof(*texture));
  memset(tiling, 0, sizeof(*tiling));
  struct pipe_resource templ = {};
  templ.target = layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
  templ.format = FormatTranslate(format, FALSE);
  templ.width0 = width;
  templ.height0 = static_cast<uint16_t>(height);
  templ.depth0 = 1;
  templ.array_size = static_cast<uint16_t>(layers);
  templ.last_level = static_cast<uint8_t>(levels - 1);
  templ.usage = PIPE_USAGE_DEFAULT;
  templ.bind = ((bind & AGX_D3D12_BIND_RENDER_TARGET) ? PIPE_BIND_RENDER_TARGET : 0) |
               ((bind & AGX_D3D12_BIND_SAMPLER) ? PIPE_BIND_SAMPLER_VIEW : 0);
  struct pipe_resource *resource = templ.format != PIPE_FORMAT_NONE ?
      AgxWin32AsahiCreateReservedTexture(owner->Screen, &templ) : NULL;
  if (resource && !AgxWin32AsahiReservedTextureTiling(resource, &tiling->StandardMips, tiling->TilesX,
                                                      tiling->TilesY, &tiling->PackedTiles))
    AgxWin32AsahiResourceRelease(&resource);
  receipt("measure-d3d12-reserved-texture", resource ? S_OK : E_NOTIMPL, static_cast<UINT>(templ.format),
          width | (height << 16), layers | (levels << 16));
  if (!resource) return E_NOTIMPL;
  owner_watch_resource(owner,resource,1u);
  texture->Resource = resource;
  texture->GpuVa = AgxWin32AsahiBufferGpuAddress(resource);
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerMapReservedTextureTile(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *reserved,
                                                       unsigned layer, BOOL packed, unsigned mip, unsigned x,
                                                       unsigned y, const AGX_D3D12_BUFFER *backing,
                                                       unsigned backing_tile) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !reserved || !reserved->Resource || (backing && !backing->Resource))
    return E_INVALIDARG;
  /* recorded, unsubmitted work names the old tiles: submit it first */
  if (owner->PendingDraws || owner->PendingCopies || owner->PendingDispatches) {
    const HRESULT flushed = AgxD3d12OwnerSubmitAndWait(owner);
    if (FAILED(flushed)) return flushed;
  }
  const int mapped = AgxWin32AsahiMapReservedTextureTile(
      static_cast<struct pipe_resource *>(reserved->Resource), layer, packed ? 1 : 0, mip, x, y,
      backing ? static_cast<struct pipe_resource *>(backing->Resource) : NULL, backing_tile);
  return mapped ? S_OK : E_FAIL;
}

/* C21 LIMITED volume contract. Same pure template/query for allocation-info
 * and actual creation; never construct a screen/context just to obtain size. */
/* C21G: every uncompressed non-depth format of 1 to 16 bytes the native query
 * accepts, D3D12's Texture3D extent (2048) and up to the full mip chain; the
 * DDI's registry decides which layouts it can describe */
static bool texture3d_template(DXGI_FORMAT format, unsigned width, unsigned height,
    unsigned depth, unsigned levels, unsigned bind, struct pipe_resource *templ) {
  if (!templ || !width || width>2048 || !height || height>2048 || !depth || depth>2048 ||
      !levels || levels>12 || (bind & ~(AGX_D3D12_BIND_RENDER_TARGET | AGX_D3D12_BIND_SAMPLER))) return false;
  unsigned extent=width>height ? width:height;
  if(depth>extent) extent=depth;
  unsigned max_levels=1;
  while(extent>1) {extent>>=1;++max_levels;}
  if(levels>max_levels) return false;
  const enum pipe_format physical=FormatTranslate(format,FALSE);
  const struct util_format_description *desc=physical!=PIPE_FORMAT_NONE ? util_format_description(physical):NULL;
  /* C21H: a 1x1 texel or a BC1-BC7 4x4 block (texture_block) */
  unsigned bw=0,bh=0;
  const unsigned element=desc ? texture_block(physical,&bw,&bh) : 0u;
  if(!desc || !element || element>16 || (element&(element-1)) || desc->colorspace==UTIL_FORMAT_COLORSPACE_ZS) return false;
  // Native screen-free query owns backend target/format/usage validation.
  memset(templ,0,sizeof(*templ));
  templ->target=PIPE_TEXTURE_3D;templ->format=physical;
  templ->width0=width;templ->height0=static_cast<uint16_t>(height);templ->depth0=static_cast<uint16_t>(depth);
  templ->array_size=1;templ->last_level=static_cast<uint8_t>(levels-1);
  templ->nr_samples=templ->nr_storage_samples=1;templ->usage=PIPE_USAGE_DEFAULT;
  templ->bind=((bind&AGX_D3D12_BIND_RENDER_TARGET)?PIPE_BIND_RENDER_TARGET:0) |
              ((bind&AGX_D3D12_BIND_SAMPLER)?PIPE_BIND_SAMPLER_VIEW:0);
  return true;
}

static bool texture3d_layout(DXGI_FORMAT format,unsigned width,unsigned height,unsigned depth,
    unsigned levels,unsigned bind,struct pipe_resource *templ,
    AGX_WIN32_ASAHI_RESOURCE_LAYOUT *layout,unsigned long long *bytes) {
  *bytes=0;
  if(!texture3d_template(format,width,height,depth,levels,bind,templ) ||
      !AgxWin32AsahiQueryUncompressedResourceLayout(templ,layout) || !layout->SizeBytes ||
      layout->SizeBytes>0xffff0000ULL || (layout->Flags&AGX_WIN32_ASAHI_LAYOUT_COMPRESSED) ||
      layout->MetadataOffsetBytes || layout->CompressionLayerStrideBytes)
    return false;
  *bytes=(layout->SizeBytes+0xffffULL)&~0xffffULL;
  return true;
}

extern "C" HRESULT AgxD3d12QueryTexture3DLayout(DXGI_FORMAT format,unsigned width,unsigned height,
    unsigned depth,unsigned levels,unsigned bind,AGX_D3D12_VOLUME_LAYOUT *result) {
  if(!result) return E_INVALIDARG;
  memset(result,0,sizeof(*result));
  struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  unsigned long long bytes=0;
  if(!texture3d_layout(format,width,height,depth,levels,bind,&templ,&layout,&bytes) ||
      !layout.LayerStrideBytes || layout.RequestedLevels!=levels || layout.AllocatedLevels<levels ||
      layout.AllocatedLevels>16 || layout.SizeBytes!=layout.LayerStrideBytes*depth ||
      layout.Tiling!=1u /* AIL_TILING_GPU */) return E_NOTIMPL;
  unsigned bw=0,bh=0;
  const unsigned element=texture_block(templ.format,&bw,&bh);
  for(unsigned m=0;m<levels;++m) {
    /* every level lies inside its layer: the registry's addresses (proved
     * against ail by test_d3d12_volume_registry) stay within the layer */
    if(layout.LevelOffsets[m]>=layout.LayerStrideBytes || !layout.TileWidthEl[m] || !layout.TileHeightEl[m] ||
       (m+1<=layout.AllocatedLevels && layout.LevelOffsets[m+1]>layout.LayerStrideBytes)) return E_NOTIMPL;
  }
  result->Bytes=bytes;result->NativeBytes=layout.SizeBytes;result->DepthStride=layout.LayerStrideBytes;
  while((1u<<result->ElementLog2)<element) ++result->ElementLog2;
  for(unsigned m=0;m<levels;++m) {
    result->MipOffsets[m]=layout.LevelOffsets[m];
    result->TileWidth[m]=layout.TileWidthEl[m];result->TileHeight[m]=layout.TileHeightEl[m];
    result->StrideEl[m]=layout.StrideEl[m];result->HeightEl[m]=(((height>>m)?height>>m:1u)+bh-1)/bh; /* block rows */
  }
  return S_OK;
}

extern "C" HRESULT AgxD3d12QueryTexture3D(DXGI_FORMAT format,unsigned width,unsigned height,
    unsigned depth,unsigned levels,unsigned bind,unsigned long long *bytes,unsigned long long *mipOffsets) {
  if(!bytes) return E_INVALIDARG;
  if(mipOffsets) memset(mipOffsets,0,16*sizeof(*mipOffsets));
  struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  if(!texture3d_layout(format,width,height,depth,levels,bind,&templ,&layout,bytes)) return E_NOTIMPL;
  if(mipOffsets) for(unsigned i=0;i<levels;++i) mipOffsets[i]=layout.LevelOffsets[i];
  return S_OK;
}

/* C23 ordinary nonarray1D: same complete native query for sizing and creation. */
static bool texture1d_template(DXGI_FORMAT format,unsigned width,unsigned levels,unsigned bind,struct pipe_resource *templ) {
  if(!templ || !width || width>16384 || !levels || levels>15 ||
     (format!=DXGI_FORMAT_R32_UINT && format!=DXGI_FORMAT_R8G8B8A8_UNORM) ||
     (bind&~AGX_D3D12_BIND_SAMPLER)) return false;
  unsigned legal=1;for(unsigned n=width;n>1;n>>=1)++legal;if(levels>legal)return false;
  const enum pipe_format physical=FormatTranslate(format,FALSE);
  if(physical==PIPE_FORMAT_NONE || block_bytes(physical)!=4)return false;
  memset(templ,0,sizeof(*templ));templ->target=PIPE_TEXTURE_1D_ARRAY;templ->format=physical;
  templ->width0=width;templ->height0=templ->depth0=templ->array_size=1;
  templ->last_level=static_cast<uint8_t>(levels-1);templ->nr_samples=templ->nr_storage_samples=1;
  templ->usage=PIPE_USAGE_DEFAULT;templ->bind=(bind&AGX_D3D12_BIND_SAMPLER)?PIPE_BIND_SAMPLER_VIEW:0;
  return true;
}
extern "C" HRESULT AgxD3d12QueryTexture1DLayout(DXGI_FORMAT format,unsigned width,unsigned levels,unsigned bind,
    AGX_D3D12_VOLUME_LAYOUT *result) {
  if(!result)return E_INVALIDARG;memset(result,0,sizeof(*result));
  struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  if(!texture1d_template(format,width,levels,bind,&templ) ||
     !AgxWin32AsahiQueryUncompressedResourceLayout(&templ,&layout) || !layout.SizeBytes ||
     layout.SizeBytes>0xffff0000ULL || layout.SizeBytes!=layout.LayerStrideBytes ||
     layout.MetadataOffsetBytes || layout.CompressionLayerStrideBytes ||
     (layout.Flags&AGX_WIN32_ASAHI_LAYOUT_COMPRESSED) || layout.RequestedLevels!=levels ||
     layout.AllocatedLevels<levels || layout.AllocatedLevels>16)return E_NOTIMPL;
  for(unsigned m=0;m<levels;m++) {
    const unsigned w=width>>m ? width>>m:1u;
    const unsigned long long off=layout.LevelOffsets[m],span=4ull*w;
    if(off%4 || off>layout.SizeBytes || span>layout.SizeBytes-off ||
       (m+1<layout.AllocatedLevels && (layout.LevelOffsets[m+1]<off || span>layout.LevelOffsets[m+1]-off)))return E_NOTIMPL;
  }
  result->Bytes=(layout.SizeBytes+0xffffULL)&~0xffffULL;result->NativeBytes=layout.SizeBytes;
  result->DepthStride=layout.LayerStrideBytes;
  memcpy(result->MipOffsets,layout.LevelOffsets,levels*sizeof(result->MipOffsets[0]));return S_OK;
}
/* C24 bounds are pinned FL11_0 D3D12_REQ_TEXTURE1D_* / SUBRESOURCES. */
static bool texture1d_array_template(DXGI_FORMAT format,unsigned width,unsigned layers,unsigned levels,
    unsigned bind,struct pipe_resource *templ) {
  if(!layers || layers>2048 || !levels || levels>30720u/layers ||
     !texture1d_template(format,width,levels,bind,templ)) return false;
  templ->array_size=static_cast<uint16_t>(layers);return true;
}
extern "C" HRESULT AgxD3d12QueryTexture1DArrayLayout(DXGI_FORMAT format,unsigned width,unsigned layers,
    unsigned levels,unsigned bind,AGX_D3D12_VOLUME_LAYOUT *result) {
  if(!result)return E_INVALIDARG;memset(result,0,sizeof(*result));
  struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  if(!texture1d_array_template(format,width,layers,levels,bind,&templ) ||
     !AgxWin32AsahiQueryUncompressedResourceLayout(&templ,&layout) || !layout.SizeBytes ||
     layout.SizeBytes>0xffff0000ULL || !layout.LayerStrideBytes ||
     layout.LayerStrideBytes>layout.SizeBytes/layers || layout.SizeBytes!=layout.LayerStrideBytes*layers ||
     layout.MetadataOffsetBytes || layout.CompressionLayerStrideBytes ||
     (layout.Flags&AGX_WIN32_ASAHI_LAYOUT_COMPRESSED) ||
     !(layout.Flags&AGX_WIN32_ASAHI_LAYOUT_WRITEABLE_IMAGE) ||
     !(layout.Flags&AGX_WIN32_ASAHI_LAYOUT_PAGE_ALIGNED_LAYERS) ||
     layout.RequestedLevels!=levels || layout.AllocatedLevels<levels || layout.AllocatedLevels>16)return E_NOTIMPL;
  for(unsigned m=0;m<levels;++m) {
    const unsigned w=width>>m?width>>m:1u;
    const unsigned long long off=layout.LevelOffsets[m],span=4ull*w;
    if(off%4 || off>layout.LayerStrideBytes || span>layout.LayerStrideBytes-off ||
       (m+1<layout.AllocatedLevels && (layout.LevelOffsets[m+1]<off || span>layout.LevelOffsets[m+1]-off)))return E_NOTIMPL;
  }
  result->Bytes=(layout.SizeBytes+0xffffULL)&~0xffffULL;result->NativeBytes=layout.SizeBytes;
  result->DepthStride=layout.LayerStrideBytes;
  memcpy(result->MipOffsets,layout.LevelOffsets,levels*sizeof(result->MipOffsets[0]));return S_OK;
}
extern "C" HRESULT AgxD3d12OwnerCreateTexture1DArray(AGX_D3D12_OWNER *owner,DXGI_FORMAT format,
    unsigned width,unsigned layers,unsigned levels,unsigned bind,unsigned long long bytes,AGX_D3D12_BUFFER *texture) {
  OwnerLock lock(owner);
  if(!texture)return E_INVALIDARG;memset(texture,0,sizeof(*texture));
  AGX_D3D12_VOLUME_LAYOUT checked={};struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  if(!owner || !owner->Screen || FAILED(AgxD3d12QueryTexture1DArrayLayout(format,width,layers,levels,bind,&checked)) ||
     bytes!=checked.Bytes || !texture1d_array_template(format,width,layers,levels,bind,&templ) ||
     !AgxWin32AsahiQueryUncompressedResourceLayout(&templ,&layout))return E_NOTIMPL;
  if(!owner->Screen->is_format_supported || !owner->Screen->resource_create_with_modifiers ||
     !owner->Screen->is_format_supported(owner->Screen,templ.format,templ.target,1,1,templ.bind))return E_NOTIMPL;
  templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
  struct pipe_resource *resource=owner_resource_create(owner,&templ,layout.Modifier);
  if(!resource)return E_OUTOFMEMORY;
  owner_watch_resource(owner,resource,1u);
  texture->Resource=resource;texture->GpuVa=AgxWin32AsahiBufferGpuAddress(resource);texture->Bytes=bytes;return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerCreateTexture1D(AGX_D3D12_OWNER *owner,DXGI_FORMAT format,unsigned width,
    unsigned levels,unsigned bind,unsigned long long bytes,AGX_D3D12_BUFFER *texture) {
  OwnerLock lock(owner);
  if(!texture)return E_INVALIDARG;memset(texture,0,sizeof(*texture));
  AGX_D3D12_VOLUME_LAYOUT checked={};struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  if(!owner || !owner->Screen || FAILED(AgxD3d12QueryTexture1DLayout(format,width,levels,bind,&checked)) ||
     bytes!=checked.Bytes || !texture1d_template(format,width,levels,bind,&templ) ||
     !AgxWin32AsahiQueryUncompressedResourceLayout(&templ,&layout))return E_NOTIMPL;
  if(!owner->Screen->is_format_supported || !owner->Screen->resource_create_with_modifiers ||
     !owner->Screen->is_format_supported(owner->Screen,templ.format,templ.target,1,1,templ.bind))return E_NOTIMPL;
  templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
  struct pipe_resource *resource=owner_resource_create(owner,&templ,layout.Modifier);
  if(!resource)return E_OUTOFMEMORY;
  const unsigned long long va=AgxWin32AsahiBufferGpuAddress(resource);
  owner_watch_resource(owner,resource,1u);
  texture->Resource=resource;texture->GpuVa=va;texture->Bytes=bytes;return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerCreateTexture3D(AGX_D3D12_OWNER *owner,DXGI_FORMAT format,
    unsigned width,unsigned height,unsigned depth,unsigned levels,unsigned bind,
    unsigned long long bytes,AGX_D3D12_BUFFER *texture) {
  OwnerLock lock(owner);
  if(!owner || !owner->Screen || !texture) return E_INVALIDARG;
  memset(texture,0,sizeof(*texture));
  struct pipe_resource templ={};AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout={};
  unsigned long long actual=0;
  if(!texture3d_layout(format,width,height,depth,levels,bind,&templ,&layout,&actual) || actual!=bytes ||
      !owner->Screen->is_format_supported || !owner->Screen->resource_create_with_modifiers ||
      !owner->Screen->is_format_supported(owner->Screen,templ.format,templ.target,1,1,templ.bind)) return E_NOTIMPL;
  unsigned bw = 0, bh = 0;
  if (AgxD3d12FormatBlock(format, &bw, &bh) && bw == 1 && bh == 1 &&
      owner->Screen->is_format_supported(owner->Screen, templ.format, PIPE_TEXTURE_2D,
          1, 1, PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW))
    templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
  struct pipe_resource *resource=owner_resource_create(owner,&templ,layout.Modifier);
  if(!resource) return E_OUTOFMEMORY;
  owner_watch_resource(owner,resource,1u);
  texture->Resource=resource;texture->GpuVa=AgxWin32AsahiBufferGpuAddress(resource);texture->Bytes=actual;
  return S_OK;
}

static unsigned level_extent(unsigned extent, unsigned level) {
  extent >>= level;
  return extent ? extent : 1u;
}

static unsigned texture_layer_extent(const struct pipe_resource *resource,unsigned level) {
  return resource->target==PIPE_TEXTURE_3D ? (level>resource->last_level ? 0u:level_extent(resource->depth0,level)):resource->array_size;
}

/* Asahi has no clear_render_target/clear_depth_stencil (EXP1368: the
 * C6a clear called a NULL entry); like the D3D10 frontend overlay
 * (build-native-asahi-state.py ClearRenderTargetView, D3D-G10a) the view is
 * bound as a one-layer framebuffer per layer and cleared with pipe->clear.
 * EXP1882: the Windows agx_clear refuses a scissor (upstream asserts
 * clear_scissored is unsupported), so only a whole level goes there. Part of
 * a level (EXP3286: one 128x128 tile of a 1024x1024 target) is drawn with
 * the driver's blitter, whose render pass loads the level first: what the
 * rects leave out, and the plane the flags leave out, keep their content.
 * Rects are clipped to the level; empty ones clear nothing. */
static bool clear_view_layers(AGX_D3D12_OWNER *owner, const struct pipe_surface &surface, bool depth, unsigned buffers,
                              const union pipe_color_union *color, double z, unsigned stencil, const RECT *rects,
                              unsigned rect_count) {
  struct pipe_context *pipe = owner->Context;
  struct pipe_resource *resource = surface.texture;
  const LONG width = static_cast<LONG>(level_extent(resource->width0, surface.level));
  const LONG height = static_cast<LONG>(level_extent(resource->height0, surface.level));
  bool whole = !rect_count, part = false;
  for (unsigned i = 0; i < rect_count; ++i) {
    const RECT &r = rects[i];
    if (r.left <= 0 && r.top <= 0 && r.right >= width && r.bottom >= height)
      whole = true;
    else if (r.right > r.left && r.bottom > r.top && r.left < width && r.top < height && r.right > 0 && r.bottom > 0)
      part = true;
  }
  if (!whole && !part) return true; /* every rect empty or outside: nothing to clear */
  for (unsigned layer = surface.first_layer; layer <= surface.last_layer; ++layer) {
    struct pipe_surface slice = surface;
    slice.first_layer = slice.last_layer = static_cast<uint16_t>(layer);
    if (!whole) {
      /* u_blitter binds the slice itself and restores the draw's framebuffer */
      for (unsigned i = 0; i < rect_count; ++i) {
        const RECT &r = rects[i];
        const LONG left = r.left > 0 ? r.left : 0, top = r.top > 0 ? r.top : 0;
        const LONG right = r.right < width ? r.right : width, bottom = r.bottom < height ? r.bottom : height;
        if (right <= left || bottom <= top) continue;
        const unsigned x = static_cast<unsigned>(left), y = static_cast<unsigned>(top);
        const unsigned w = static_cast<unsigned>(right - left), h = static_cast<unsigned>(bottom - top);
        const int cleared = depth ? AgxWin32AsahiClearDepthStencilRect(pipe, &slice, buffers, z, stencil, x, y, w, h)
                                  : AgxWin32AsahiClearRenderTargetRect(pipe, &slice, color, x, y, w, h);
        static volatile LONG reported;
        if (!cleared || !InterlockedExchange(&reported, 1)) { /* the first one, and every failure */
          const UINT receipt[] = {i, rect_count, static_cast<UINT>(r.left), static_cast<UINT>(r.top),
                                  static_cast<UINT>(r.right), static_cast<UINT>(r.bottom), static_cast<UINT>(width),
                                  static_cast<UINT>(height), depth ? buffers : 0u, static_cast<UINT>(surface.format)};
          AdmissionUmdDiagnostic("measure-d3d12-clear-rect", cleared ? S_OK : E_FAIL, receipt, 10u);
        }
        if (!cleared) return false;
      }
      continue;
    }
    struct pipe_framebuffer_state fb = {};
    fb.width = static_cast<uint16_t>(width);
    fb.height = static_cast<uint16_t>(height);
    fb.layers = 1;
    if (depth) {
      fb.zsbuf = slice;
    } else {
      fb.nr_cbufs = 1;
      fb.cbufs[0] = slice;
    }
    pipe->set_framebuffer_state(pipe, &fb);
    owner->DrawFramebufferValid = false;
    pipe->clear(pipe, buffers, 0xf, 0xff, NULL, color, z, stencil);
  }
  ++owner->PendingDraws; /* the submit unbinds the framebuffer */
  return true;
}

/* 1 = unsigned, -1 = signed integer color formats, 0 = float/normalized */
static int clear_integer_kind(DXGI_FORMAT format) {
  switch (format) {
  case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R16G16B16A16_UINT:
  case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R10G10B10A2_UINT: case DXGI_FORMAT_R8G8B8A8_UINT:
  case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R16_UINT:
  case DXGI_FORMAT_R8_UINT:
    return 1;
  case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R16G16B16A16_SINT:
  case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_SINT:
  case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8_SINT:
    return -1;
  default:
    return 0;
  }
}

extern "C" HRESULT AgxD3d12OwnerClearRenderTarget(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *texture,
                                                  DXGI_FORMAT view_format, unsigned level, unsigned first_layer,
                                                  unsigned layers, const float color[4], const RECT *rects,
                                                  unsigned rect_count) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !texture || !texture->Resource || !color || !layers) return E_INVALIDARG;
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(texture->Resource);
  const enum pipe_format format = FormatTranslate(view_format, FALSE);
  if (format == PIPE_FORMAT_NONE || level > resource->last_level) return E_INVALIDARG;
  if(resource->target==PIPE_TEXTURE_3D) {
    if(layers!=1 || first_layer>=texture_layer_extent(resource,level)) return E_INVALIDARG;
  } else if(first_layer >= resource->array_size || layers > resource->array_size - first_layer)
    return E_INVALIDARG;
  struct pipe_surface surface = {};
  surface.format = format;
  surface.level = level;
  surface.first_layer = static_cast<uint16_t>(first_layer);
  surface.last_layer = static_cast<uint16_t>(first_layer + layers - 1);
  surface.texture = resource;
  /* C57 (EXP1882): Asahi clears integer targets from pipe_color_union.ui/.i;
   * D3D converts the FLOAT[4] clear color to the integer type (truncation,
   * NaN to 0, saturation to the type's range; the format width clamps next). */
  const int integer = clear_integer_kind(view_format);
  union pipe_color_union value = {};
  for (unsigned i = 0; i < 4; ++i) {
    const float f = color[i];
    if (integer > 0)
      value.ui[i] = !(f > 0.0f) ? 0u : f >= 4294967295.0f ? 0xffffffffu : static_cast<uint32_t>(f);
    else if (integer < 0)
      value.i[i] = !(f == f) ? 0 : f <= -2147483648.0f ? INT32_MIN : f >= 2147483647.0f ? INT32_MAX : static_cast<int32_t>(f);
    else
      value.f[i] = f;
  }
  return clear_view_layers(owner, surface, false, PIPE_CLEAR_COLOR0, &value, 0.0, 0, rects, rect_count) ? S_OK : E_FAIL;
}

/* C7b: the D3D10 frontend's presentation resources for D3D12 swapchain
 * buffers (AgxD3d10WindowsPresentationCreate + attach_presentation_render_resource) */
static_assert(AGX_D3D12_PRESENTATION_MAX_EXTENT == ADMISSION_PRESENTATION_MAX_EXTENT, "one presentation contract");
extern "C" HRESULT AgxD3d12OwnerCreatePresentationTexture(AGX_D3D12_OWNER *owner, DXGI_FORMAT format, unsigned width,
                                                          unsigned height, int shader_resource, unsigned samples,
                                                          unsigned long long bytes, HANDLE runtime_resource,
                                                          int runtime_primary, AGX_D3D12_BUFFER *texture,
                                                          void **presentation, UINT *allocation) {
  OwnerLock lock(owner);
  if (!owner || !owner->Screen || !owner->Context || !runtime_resource || !texture || !presentation || !allocation ||
      (samples != 1u && samples != 2u && samples != 4u))
    return E_INVALIDARG;
  memset(texture, 0, sizeof(*texture));
  *presentation = NULL;
  *allocation = 0;
  /* C40 (D3D12-C40-10bit-swapchains.md): the admission UMD, KMD and DWM
   * presentation contracts store BGRA8/RGBA8 only. A 10-bit swapchain
   * buffer keeps an RGBA8 presentation allocation and renders into its own
   * R10G10B10A2 texture, converted into it at each present. */
  /* C66 (D3D12-C66-msaa-blt-present.md): likewise a multisampled render
   * target keeps a single-sampled presentation allocation and renders into
   * its own multisampled texture, resolved into it at each present. */
  /* C66b (EXP1901): D3D9On12 presents an X8R8G8B8 back buffer as
   * B8G8R8X8, which the presentation contract does not store; it renders
   * into its own B8G8R8X8 texture, blitted into BGRA8 storage (alpha 1). */
  /* A half-float swapchain buffer (the caller passes only primaries) is the
   * same as a 10-bit one, but its linear values are sRGB-encoded. */
  const bool wide = format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const bool bgrx = format == DXGI_FORMAT_B8G8R8X8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
  /* EXP3292: D3D9On12 presents its 16-bit back buffers the same way
   * (B5G5R5A1 is X1R5G5B5 and A1R5G5B5). */
  const bool packed = format == DXGI_FORMAT_B5G6R5_UNORM || format == DXGI_FORMAT_B5G5R5A1_UNORM;
  AGX_D3D12_BUFFER converted = {};
  if (wide || bgrx || packed || samples > 1u) {
    const HRESULT made = AgxD3d12OwnerCreateTexture2D(owner, format, width, height, 1u, 1u,
                                                      AGX_D3D12_BIND_RENDER_TARGET | (shader_resource ? AGX_D3D12_BIND_SAMPLER : 0u),
                                                      bytes, &converted, samples);
    if (FAILED(made)) return made;
    if (wide) format = DXGI_FORMAT_R8G8B8A8_UNORM;
    else if (packed) format = DXGI_FORMAT_B8G8R8A8_UNORM;
    else if (format == DXGI_FORMAT_B8G8R8X8_UNORM) format = DXGI_FORMAT_B8G8R8A8_UNORM;
    else if (format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
  }
  (void)collect_presentations(owner);
  auto *record = static_cast<struct AGX_D3D12_PRESENTATION *>(
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct AGX_D3D12_PRESENTATION)));
  if (!record) {
    if (converted.Resource) {
      struct pipe_resource *resource = static_cast<struct pipe_resource *>(converted.Resource);
      AgxWin32AsahiResourceRelease(&resource);
    }
    return E_OUTOFMEMORY;
  }
  record->Converted = static_cast<struct pipe_resource *>(converted.Resource);
  D3D10DDI_MIPINFO mip = {width, height, 1u, width, height, 1u};
  D3D11DDIARG_CREATERESOURCE create = {};
  create.pMipInfoList = &mip;
  create.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
  create.Usage = D3D10_DDI_USAGE_DEFAULT;
  create.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT |
                     (shader_resource ? D3D10_DDI_BIND_SHADER_RESOURCE : 0u);
  create.Format = format;
  create.SampleDesc.Count = 1;
  create.MipLevels = 1;
  create.ArraySize = 1;
  D3D10DDI_HDEVICE device = {};
  D3D10DDI_HRESOURCE resource = {};
  D3D10DDI_HRTRESOURCE runtime = {};
  device.pDrvPrivate = &owner->Runtime;
  resource.pDrvPrivate = &record->Resource;
  runtime.handle = runtime_resource;
  /* BP-1: the runtime's HEAP_FLAG_PRIMARY reaches the allocation as a kernel
   * primary; nothing changes for other heaps (CreateFlags 0 is exactly
   * AdmissionUmdCreateResource). */
  /* D1: only the runtime's mark makes a back buffer. Any other render target
   * of a shareable shape (D3D9On12 and D3D11On12 application targets) keeps
   * its linear kernel allocation, since the DDI does not say which one is
   * shared or blt-presented later, but leaves the scan-out reserve. */
  AdmissionUmdCreateResourceWithMetadata(device, &create, resource, runtime,
                                         (record->Converted ? ADMISSION_PRESENT_RESOURCE_CONVERTED : 0u) |
                                             (record->Converted && record->Converted->format == PIPE_FORMAT_R16G16B16A16_FLOAT
                                                  ? ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED : 0u) |
                                             (runtime_primary ? 0u : ADMISSION_PRESENT_RESOURCE_POOL),
                                         runtime_primary ? ADMISSION_UMD_CREATE_RUNTIME_PRIMARY : 0u);
  HRESULT hr = record->Resource.Magic == ADMISSION_UMD_RESOURCE_MAGIC && record->Resource.Retirement
                   ? S_OK : (FAILED(owner->Runtime.LastScreenError) ? owner->Runtime.LastScreenError : E_INVALIDARG);
  if (SUCCEEDED(hr)) {
    const ADMISSION_ALLOCATION_DESCRIPTION *desc = &record->Resource.DirectFlip.Allocation;
    const AGX_WIN32_ASAHI_LINEAR_FORMAT linear = desc->Format == (UINT)D3DDDIFMT_A8R8G8B8 ? AgxWin32AsahiLinearFormatBgra8Unorm
                                                                                          : AgxWin32AsahiLinearFormatRgba8Unorm;
    const APPLE_AGX_U32 access = AppleAgxWin32BufferCpuRead | AppleAgxWin32BufferCpuWrite | AppleAgxWin32BufferGpuRead |
                                 AppleAgxWin32BufferGpuWrite;
    /* The DDI does not say which target is shared: another device may write any
     * but a back buffer first. Converted storage is only written whole, at a
     * present. */
    const int contents = !runtime_primary && !record->Converted;
    if (desc->Format != (UINT)D3DDDIFMT_A8R8G8B8 && desc->Format != (UINT)D3DDDIFMT_A8B8G8R8) hr = E_INVALIDARG;
    if (SUCCEEDED(hr))
      hr = AdmissionUmdScreenAdoptAllocation(&owner->Runtime, record->Resource.KernelAllocation, desc->Size, 0x10000ULL,
                                             AgxWin32BufferClassGeneral, access, record->Resource.WrittenPrimary,
                                             desc->CpuVisible == 0u, &record->RenderBuffer);
    if (SUCCEEDED(hr)) {
      record->RenderResource = AgxWin32AsahiImportLinearColor32(owner->Screen, &record->RenderBuffer, desc->Width,
                                                                desc->Height, desc->Pitch, desc->Size, linear, contents);
      if (!record->RenderResource) {
        (void)AgxWin32ScreenDestroyBuffer(&owner->Runtime.Screen, &record->RenderBuffer);
        memset(&record->RenderBuffer, 0, sizeof(record->RenderBuffer));
        hr = FAILED(owner->Runtime.LastScreenError) ? owner->Runtime.LastScreenError : E_FAIL;
      }
    }
    if (FAILED(hr)) AdmissionUmdDestroyResource(device, resource);
  }
  receipt("measure-d3d12-presentation", hr, static_cast<UINT>(format), width | (height << 16),
          record->Resource.KernelAllocation);
  if (FAILED(hr)) {
    if (record->Converted) AgxWin32AsahiResourceRelease(&record->Converted);
    HeapFree(GetProcessHeap(), 0, record);
    return hr;
  }
  struct pipe_resource *rendered = record->Converted ? record->Converted : record->RenderResource;
  owner_watch_resource(owner,rendered,1u);
  texture->Resource = rendered;
  texture->GpuVa = AgxWin32AsahiBufferGpuAddress(rendered);
  texture->Bytes = record->Resource.DirectFlip.Allocation.Size;
  if (rendered->format == PIPE_FORMAT_R16G16B16A16_FLOAT)
    receipt("measure-d3d12-float-presentation", S_OK, width, height, runtime_primary ? 1u : 0u);
  *presentation = record;
  *allocation = record->Resource.KernelAllocation;
  return S_OK;
}

/* C76: import the runtime-opened allocation, never allocate substitute storage.
 * AdmissionUmdScreenAdoptAllocation establishes this device's GPUVA mapping. */
extern "C" HRESULT AgxD3d12OwnerOpenSharedTexture(AGX_D3D12_OWNER *owner, UINT kernel_resource, UINT allocation,
                                                 const void *allocation_data, UINT allocation_bytes,
                                                 const void *resource_data, UINT resource_bytes, HANDLE runtime_resource,
                                                 AGX_D3D12_BUFFER *texture, void **presentation) {
  OwnerLock lock(owner);
  AgxD3d12SharedDescription decoded = {};
  if (!owner || !owner->Screen || !texture || !presentation || !runtime_resource || !allocation ||
      !kernel_resource || !AgxD3d12DecodeShared(resource_data, resource_bytes, allocation_data, allocation_bytes, &decoded))
    return E_INVALIDARG;
  memset(texture, 0, sizeof(*texture));
  *presentation = NULL;
  (void)collect_presentations(owner);
  auto *record = static_cast<AGX_D3D12_PRESENTATION *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AGX_D3D12_PRESENTATION)));
  if (!record) return E_OUTOFMEMORY;
  /* Aligned copies also protect the legacy D3D10 decoder's typed accesses. */
  ADMISSION_ALLOCATION_DESCRIPTION allocation_copy;
  ADMISSION_PRESENT_RESOURCE_DATA resource_copy;
  memcpy(&allocation_copy, allocation_data, sizeof(allocation_copy));
  memcpy(&resource_copy, resource_data, sizeof(resource_copy));
  D3DDDI_OPENALLOCATIONINFO info = {};
  info.hAllocation = allocation;
  info.pPrivateDriverData = &allocation_copy;
  info.PrivateDriverDataSize = sizeof(allocation_copy);
  D3D10DDIARG_OPENRESOURCE open = {};
  open.NumAllocations = 1;
  open.pOpenAllocationInfo = &info;
  open.hKMResource.handle = kernel_resource;
  open.pPrivateDriverData = &resource_copy;
  open.PrivateDriverDataSize = sizeof(resource_copy);
  D3D10DDI_HDEVICE device = {};
  D3D10DDI_HRESOURCE resource = {};
  D3D10DDI_HRTRESOURCE runtime = {};
  device.pDrvPrivate = &owner->Runtime;
  resource.pDrvPrivate = &record->Resource;
  runtime.handle = runtime_resource;
  AdmissionUmdOpenResource(device, &open, resource, runtime);
  HRESULT hr = record->Resource.Magic == ADMISSION_UMD_RESOURCE_MAGIC && record->Resource.Retirement
                   ? S_OK : E_INVALIDARG;
  if (SUCCEEDED(hr)) {
    const UINT access = AppleAgxWin32BufferCpuRead | AppleAgxWin32BufferCpuWrite |
                        AppleAgxWin32BufferGpuRead | AppleAgxWin32BufferGpuWrite;
    hr = AdmissionUmdScreenAdoptAllocation(&owner->Runtime, allocation, decoded.Bytes, 0x10000ull,
                                            AgxWin32BufferClassGeneral, access, record->Resource.WrittenPrimary,
                                            allocation_copy.CpuVisible == 0u, &record->RenderBuffer);
    if (SUCCEEDED(hr)) {
      const auto linear = decoded.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                              ? AgxWin32AsahiLinearFormatRgba8Unorm : AgxWin32AsahiLinearFormatBgra8Unorm;
      record->RenderResource = AgxWin32AsahiImportLinearColor32(owner->Screen, &record->RenderBuffer,
          decoded.Width, decoded.Height, decoded.Pitch, decoded.Bytes, linear, 1);
      if (!record->RenderResource) {
        (void)AgxWin32ScreenDestroyBuffer(&owner->Runtime.Screen, &record->RenderBuffer);
        memset(&record->RenderBuffer, 0, sizeof(record->RenderBuffer));
        hr = E_FAIL;
      }
    }
    if (FAILED(hr)) AdmissionUmdDestroyResource(device, resource);
  }
  receipt("measure-d3d12-shared-import", hr, allocation, decoded.Width, decoded.Height);
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, record);
    return hr;
  }
  owner_watch_resource(owner,record->RenderResource,1u);
  texture->Resource = record->RenderResource;
  texture->GpuVa = AgxWin32AsahiBufferGpuAddress(record->RenderResource);
  texture->Bytes = decoded.Bytes;
  *presentation = record;
  return S_OK;
}

/* The runtime frees its resource when DestroyHeapAndResource returns, so
 * the runtime-owned kernel resource goes now and the record waits until
 * the screen stops tracking the allocation (agx_d3d10_windows.cpp
 * AgxD3d10WindowsPresentationDestroy). */
extern "C" void AgxD3d12OwnerDestroyPresentationTexture(AGX_D3D12_OWNER *owner, void *presentation) {
  OwnerLock lock(owner);
  auto *record = static_cast<struct AGX_D3D12_PRESENTATION *>(presentation);
  if (!owner || !record) return;
  if (record->RenderResource) AgxWin32AsahiResourceRelease(&record->RenderResource);
  if (record->Converted) AgxWin32AsahiResourceRelease(&record->Converted);
  if (owner->Context) owner->Context->flush(owner->Context, NULL, 0);
  D3D10DDI_HDEVICE device = {};
  D3D10DDI_HRESOURCE resource = {};
  device.pDrvPrivate = &owner->Runtime;
  resource.pDrvPrivate = &record->Resource;
  HRESULT released = AdmissionUmdReleaseRuntimeResource(device, resource);
  if (FAILED(released)) AdmissionUmdSetError(&owner->Runtime, released);
  record->Next = owner->PendingPresentations;
  owner->PendingPresentations = record;
  (void)collect_presentations(owner);
}

/* C10: one pixel of a typed UAV's format (agx_d3d11_ddi.cpp pack_uint_bits
 * for Uint; the format's float packer for Float, pure-integer formats
 * taking the values converted to integers) */
static bool clear_pixel(enum pipe_format format, const void *values, int is_float, uint8_t out[16]) {
  const struct util_format_description *desc = util_format_description(format);
  memset(out, 0, 16);
  if (!desc || desc->block.width != 1 || desc->block.height != 1 || desc->block.bits > 128) return false;
  UINT bits32[4] = {};
  const bool integer = util_format_is_pure_uint(format) || util_format_is_pure_sint(format);
  if (is_float && !integer) {
    const struct util_format_pack_description *pack = util_format_pack_description(format);
    if (!pack || !pack->pack_rgba_float) return false;
    pack->pack_rgba_float(out, 0, static_cast<const float *>(values), 0, 1, 1);
    return true;
  }
  for (unsigned c = 0; c < 4; ++c)
    bits32[c] = is_float ? static_cast<UINT>(static_cast<int>(static_cast<const float *>(values)[c]))
                         : static_cast<const UINT *>(values)[c];
  for (unsigned c = 0; c < desc->nr_channels && c < 4; ++c) {
    const unsigned size = desc->channel[c].size, shift = desc->channel[c].shift;
    const uint64_t v = size >= 32 ? bits32[c] : (bits32[c] & ((1u << size) - 1u));
    for (unsigned b = 0; b < size && shift + b < 128; ++b)
      if (v & (1ull << b)) out[(shift + b) / 8] |= static_cast<uint8_t>(1u << ((shift + b) % 8));
  }
  return true;
}

extern "C" HRESULT AgxD3d12OwnerClearUav(AGX_D3D12_OWNER *owner, const AGX_D3D12_UAV *uav, const void *values,
                                         int is_float, const RECT *rects, unsigned rect_count) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !uav || !uav->Buffer || !uav->Buffer->Resource || !values || (rect_count && !rects))
    return E_INVALIDARG;
  struct pipe_context *pipe = owner->Context;
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(uav->Buffer->Resource);
  const unsigned long long room = uav->Offset < uav->Buffer->Bytes ? uav->Buffer->Bytes - uav->Offset : 0;
  const unsigned long long bytes = uav->Bytes && uav->Bytes < room ? uav->Bytes : room;
#if defined(AGX_D3D12_OWNER_OV3)
  owner_occlusion_order(owner, resource, uav->Offset, uav->Offset + bytes, kResolveDrainUse);
#endif
  if (!uav->Format) {
    /* raw/structured: Values[0] in every word; a float clear has no
     * defined meaning for untyped views */
    if (is_float || resource->target != PIPE_BUFFER || !bytes || uav->Buffer->Bytes > 0xffffffffull ||
        (uav->Offset & 3u) || (bytes & 3u))
      return E_INVALIDARG;
    for (unsigned r = 0; r < (rect_count ? rect_count : 1u); ++r) {
      unsigned long long first = 0, last = bytes / 4;
      if (rect_count) {
        first = rects[r].left < 0 ? 0 : static_cast<unsigned long long>(rects[r].left);
        last = static_cast<unsigned long long>(rects[r].right) < last ? static_cast<unsigned long long>(rects[r].right) : last;
        if (rects[r].right <= rects[r].left || first >= last) continue;
      }
      pipe->clear_buffer(pipe, resource, static_cast<unsigned>(uav->Offset + first * 4),
                         static_cast<unsigned>((last - first) * 4), values, 4);
    }
    ++owner->PendingDispatches;
    return S_OK;
  }
  const enum pipe_format format = FormatTranslate(uav->Format, FALSE);
  uint8_t pixel[16];
  if (format == PIPE_FORMAT_NONE || !clear_pixel(format, values, is_float, pixel)) return E_INVALIDARG;
  const unsigned block = util_format_description(format)->block.bits / 8;
  if (!uav->Texture) {
    if (resource->target != PIPE_BUFFER || !bytes || !block || uav->Buffer->Bytes > 0xffffffffull) return E_INVALIDARG;
    for (unsigned r = 0; r < (rect_count ? rect_count : 1u); ++r) {
      unsigned long long first = 0, last = bytes / block;
      if (rect_count) {
        first = rects[r].left < 0 ? 0 : static_cast<unsigned long long>(rects[r].left);
        last = static_cast<unsigned long long>(rects[r].right) < last ? static_cast<unsigned long long>(rects[r].right) : last;
        if (rects[r].right <= rects[r].left || first >= last) continue;
      }
      pipe->clear_buffer(pipe, resource, static_cast<unsigned>(uav->Offset + first * block),
                         static_cast<unsigned>((last - first) * block), pixel, static_cast<int>(block));
    }
    ++owner->PendingDispatches;
    return S_OK;
  }
  const unsigned layers=texture_layer_extent(resource,uav->Level);
  if (resource->target == PIPE_BUFFER || uav->Level > resource->last_level || !uav->Layers ||
      uav->FirstLayer >= layers || uav->Layers > layers-uav->FirstLayer ||
      (resource->target==PIPE_TEXTURE_3D && (uav->FirstLayer || uav->Layers!=layers))) return E_INVALIDARG;
  const unsigned width = resource->width0 >> uav->Level ? resource->width0 >> uav->Level : 1u;
  const unsigned height = resource->height0 >> uav->Level ? resource->height0 >> uav->Level : 1u;
  for (unsigned r = 0; r < (rect_count ? rect_count : 1u); ++r) {
    struct pipe_box box = {};
    box.width = static_cast<int>(width);
    box.height = static_cast<int>(height);
    if (rect_count) {
      const LONG l = rects[r].left < 0 ? 0 : rects[r].left, t = rects[r].top < 0 ? 0 : rects[r].top;
      const LONG rr = rects[r].right > static_cast<LONG>(width) ? static_cast<LONG>(width) : rects[r].right;
      const LONG b = rects[r].bottom > static_cast<LONG>(height) ? static_cast<LONG>(height) : rects[r].bottom;
      if (rr <= l || b <= t) continue;
      box.x = static_cast<int>(l);
      box.y = static_cast<int>(t);
      box.width = static_cast<int>(rr - l);
      box.height = static_cast<int>(b - t);
    }
    box.z = static_cast<int16_t>(uav->FirstLayer);
    box.depth = static_cast<int16_t>(uav->Layers);
    /* Asahi implements no clear_texture (EXP1330): Gallium's default
     * clears through a render target or on the CPU */
    if (pipe->clear_texture)
      pipe->clear_texture(pipe, resource, uav->Level, &box, pixel);
    else
      u_default_clear_texture(pipe, resource, uav->Level, &box, pixel);
  }
  ++owner->PendingDispatches;
  return S_OK;
}

/* STATS-NOPS (class D diagnostic, APPLE_AGX_D3D12_STATS_NO_PS, exactly "1",
 * read once per process, default off): the PS_INVOCATIONS statistic (slot 7,
 * D3D12_QUERY_DATA_PIPELINE_STATISTICS::PSInvocations) is never active while
 * a draw is recorded, so Asahi never gives a fragment shader its statistics
 * prolog (agx_state.c ctx->pipeline_statistics[PIPE_STAT_QUERY_PS_INVOCATIONS]).
 * Asahi zeroes a statistic only in agx_begin_query and a resolve copies the
 * storage as is, so a never-begun slot would resolve stale BO contents: Begin
 * begins and at once ends slot 7 (no draw in between, result 0 through the
 * unchanged resolve paths) and End skips it. Receipt measure-d3d12-stats-no-ps
 * {1, query index}, once per process, at the first such Begin. */
static bool owner_stats_no_ps() {
  static const bool on = t5b_switch("APPLE_AGX_D3D12_STATS_NO_PS");
  return on;
}
static volatile LONG owner_stats_no_ps_reported;
static void owner_stats_no_ps_receipt(unsigned index) {
  if (InterlockedCompareExchange(&owner_stats_no_ps_reported, 1, 0) != 0) return;
  const UINT values[] = {1u, index};
  AdmissionUmdDiagnostic("measure-d3d12-stats-no-ps", S_OK, values, 2u);
}

/* C11: query heaps. Resolve emits GPU work; the native query implementation
 * retains each result generation until its producers and readers retire. */
struct AGX_D3D12_QUERY_HEAP {
  unsigned Type, Count, Slots;
  struct pipe_query *Query[1]; /* Count * Slots */
};
static const unsigned kQueryStatistics = 11; /* D3D12_QUERY_DATA_PIPELINE_STATISTICS */
static const unsigned kQueryStatisticPsInvocations = 7; /* PSInvocations, PIPE_STAT_QUERY_PS_INVOCATIONS */

extern "C" HRESULT AgxD3d12OwnerCreateQueryHeap(AGX_D3D12_OWNER *owner, unsigned type, unsigned count,
                                                AGX_D3D12_QUERY_HEAP **heap) {
  OwnerLock lock(owner);
  if (heap) *heap = NULL;
  if (!owner || !owner->Context || !heap || !count || type > 2u || count > (1u << 20)) return E_INVALIDARG;
  const unsigned slots = type == 0 ? 2u : type == 1 ? 1u : kQueryStatistics;
  const SIZE_T bytes = sizeof(AGX_D3D12_QUERY_HEAP) + (static_cast<SIZE_T>(count) * slots - 1) * sizeof(struct pipe_query *);
  auto *h = static_cast<AGX_D3D12_QUERY_HEAP *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes));
  if (!h) return E_OUTOFMEMORY;
  h->Type = type;
  h->Count = count;
  h->Slots = slots;
  *heap = h;
  return S_OK;
}

extern "C" void AgxD3d12OwnerDestroyQueryHeap(AGX_D3D12_OWNER *owner, AGX_D3D12_QUERY_HEAP *heap) {
  OwnerLock lock(owner);
  if (!heap) return;
#if defined(AGX_D3D12_OWNER_OV3)
  for (UINT e = 0; owner && e < owner->OcclusionResolves; ++e)
    for (unsigned i = 0; owner->Occlusion[e].Query && i < heap->Count * heap->Slots; ++i)
      if (heap->Query[i] == owner->Occlusion[e].Query) {
        owner_occlusion_drain(owner, kResolveDrainDestroy);
        break;
      }
#endif
  for (unsigned i = 0; owner && owner->Context && i < heap->Count * heap->Slots; ++i)
    if (heap->Query[i]) owner->Context->destroy_query(owner->Context, heap->Query[i]);
  HeapFree(GetProcessHeap(), 0, heap);
}

/* the Gallium query of slot s of query index under a D3D12 query type */
static struct pipe_query *heap_query(struct pipe_context *pipe, AGX_D3D12_QUERY_HEAP *heap, unsigned index, unsigned s,
                                     unsigned pipe_type, unsigned pipe_index) {
  struct pipe_query **slot = &heap->Query[index * heap->Slots + s];
  if (!*slot) {
    AgxUmdWaitScope timing(AgxWaitQueryCreate);
    *slot = pipe->create_query(pipe, pipe_type, pipe_index);
  }
  return *slot;
}

extern "C" HRESULT AgxD3d12OwnerQuery(AGX_D3D12_OWNER *owner, AGX_D3D12_QUERY_HEAP *heap, unsigned type, unsigned index,
                                      int begin) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !heap || index >= heap->Count) return E_INVALIDARG;
  struct pipe_context *pipe = owner->Context;
  /* D3D12_QUERY_TYPE: 0 occlusion, 1 binary occlusion, 2 timestamp (end
   * only), 3 pipeline statistics */
  if ((heap->Type == 0 && type > 1u) || (heap->Type == 1 && (type != 2u || begin)) || (heap->Type == 2 && type != 3u))
    return E_INVALIDARG;
  if (heap->Type == 2) {
#if defined(AGX_D3D12_OWNER_OV3)
    /* OV3: a deferred copy must read this index's statistics before they
     * are reset or accumulate again */
    for (UINT i = 0; i < owner->DeferredResolves; ++i)
      for (unsigned s = 0; s < heap->Slots; ++s)
        if (owner->DeferredResolve[i].Query && owner->DeferredResolve[i].Query == heap->Query[index * heap->Slots + s]) {
          owner_resolve_drain(owner, kResolveDrainQuery);
          break;
        }
#endif
#ifdef APPLE_AGX_GPUVA_WINSYS
    /* RC67 (EXP1988: 64 KiB QUERY escapes are the main copy cost): the 11
     * statistics of one index share one BO, reset as a unit before Begin.
     * On failure heap_query/begin_query below keep one BO per statistic. */
    if (begin) {
      AgxUmdWaitScope timing(AgxWaitQueryCreate);
      (void)AgxWin32AsahiQueryGroupBegin(pipe, PIPE_QUERY_PIPELINE_STATISTICS_SINGLE,
                                         &heap->Query[index * heap->Slots], kQueryStatistics);
    }
#endif
    for (unsigned s = 0; s < kQueryStatistics; ++s) {
      struct pipe_query *q = heap_query(pipe, heap, index, s, PIPE_QUERY_PIPELINE_STATISTICS_SINGLE, s);
      if (q && s == kQueryStatisticPsInvocations && owner_stats_no_ps()) {
        /* STATS-NOPS: zeroed and inactive before any draw; End skips it */
        if (begin) {
          if (!pipe->begin_query(pipe, q) || !pipe->end_query(pipe, q)) return E_FAIL;
          owner_stats_no_ps_receipt(index);
        }
        continue;
      }
      if (!q || !(begin ? pipe->begin_query(pipe, q) : pipe->end_query(pipe, q))) return E_FAIL;
    }
    return S_OK;
  }
  const unsigned s = type == 1u ? 1u : 0u;
  const unsigned pipe_type = heap->Type == 1 ? PIPE_QUERY_TIMESTAMP
                           : type == 1u     ? PIPE_QUERY_OCCLUSION_PREDICATE : PIPE_QUERY_OCCLUSION_COUNTER;
#if defined(AGX_D3D12_OWNER_OV3)
  /* OCCLUSION-DEFER: a waiting copy must read this query before it counts again */
  for (UINT i = 0; i < owner->OcclusionResolves; ++i)
    if (owner->Occlusion[i].Query && owner->Occlusion[i].Query == heap->Query[index * heap->Slots + s])
      owner_occlusion_drain(owner, kResolveDrainQuery);
#endif
  struct pipe_query *q = heap_query(pipe, heap, index, s, pipe_type, 0);
  if (!q || !(begin ? pipe->begin_query(pipe, q) : pipe->end_query(pipe, q))) return E_FAIL;
  return S_OK;
}

#if defined(AGX_D3D12_OWNER_OV3)
/* OV3: the deferred copies the native way (the current compute batch, which
 * therefore depends on the renders before it -- foreign to OV2) */
static void owner_resolve_drain(AGX_D3D12_OWNER *owner, unsigned reason) {
  if (!owner || !owner->DeferredResolves) return;
  struct pipe_context *pipe = owner->Context;
  owner->ResolveDrainReasons |= 1u << reason;
  ++owner->ResolveDrained;
  owner_job_foreign();
  for (UINT i = 0; i < owner->DeferredResolves; ++i) {
    if (pipe && !AgxWin32AsahiContextFaulted(pipe))
      pipe->get_query_result_resource(pipe, owner->DeferredResolve[i].Query, PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0,
                                      owner->DeferredResolve[i].Resource, owner->DeferredResolve[i].Offset);
    owner->DeferredResolve[i] = {};
  }
  owner->DeferredResolves = 0;
  ++owner->PendingDispatches;
}

/* OCCLUSION-DEFER (agx_d3d12_windows.h). APPLE_AGX_D3D12_OCCLUSION_DEFER exactly "0", read once per process, brings the
 * native resolve back. */
static bool owner_occlusion_defer_on() {
  static const bool on = [] {
    char value[2] = {};
    return !(GetEnvironmentVariableA("APPLE_AGX_D3D12_OCCLUSION_DEFER", value, sizeof(value)) == 1 && value[0] == '0');
  }();
  return on;
}
/* The waiting copies, in their order, into the current compute batch. The first copy of a query submits the render that
 * counts it; the tracker hears of foreign work after each one, for the batch that holds it. */
static void owner_occlusion_drain(AGX_D3D12_OWNER *owner, unsigned reason) {
  if (!owner || !owner->OcclusionResolves) return;
  static const UINT64 zero = 0;
  struct pipe_context *pipe = owner->Context;
  const UINT count = owner->OcclusionResolves;
  owner->OcclusionDrainReasons |= 1u << reason;
  ++owner->OcclusionDrained;
  owner->OcclusionResolves = owner->OcclusionTargets = 0;
  owner->OcclusionHeapSerial[0] = owner->OcclusionHeapSerial[1] = 0;
  owner_job_foreign();
  for (UINT i = 0; i < count; ++i) {
    const auto copy = owner->Occlusion[i];
    owner->Occlusion[i] = {};
    if (!pipe || AgxWin32AsahiContextFaulted(pipe)) continue;
    if (copy.Query)
      pipe->get_query_result_resource(pipe, copy.Query, PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0, copy.Resource,
                                      copy.Offset);
    else
      pipe->clear_buffer(pipe, copy.Resource, copy.Offset, 8u, &zero, 8);
    owner_job_foreign();
  }
  ++owner->PendingDispatches;
}
/* Work that uses [lo, hi) of resource is about to be recorded (resource NULL: of anything) */
static void owner_occlusion_order(AGX_D3D12_OWNER *owner, const void *resource, unsigned long long lo,
                                  unsigned long long hi, unsigned reason) {
  if (!owner || !owner->OcclusionResolves) return;
  bool hit = !resource;
  for (UINT t = 0; !hit && t < owner->OcclusionTargets; ++t) hit = owner->OcclusionTarget[t] == resource;
  if (!hit) return;
  hit = !resource;
  for (UINT i = 0; !hit && i < owner->OcclusionResolves; ++i)
    hit = owner->Occlusion[i].Resource == resource && owner->Occlusion[i].Offset < hi &&
          lo < owner->Occlusion[i].Offset + 8ull;
  if (hit) owner_occlusion_drain(owner, reason);
}
/* one result waits; false: no room */
static bool owner_occlusion_add(AGX_D3D12_OWNER *owner, struct pipe_query *query, struct pipe_resource *resource,
                                unsigned offset) {
  UINT t = 0;
  while (t < owner->OcclusionTargets && owner->OcclusionTarget[t] != resource) ++t;
  if (owner->OcclusionResolves == AGX_D3D12_OCCLUSION_RESOLVES || t == AGX_D3D12_OCCLUSION_TARGET_SLOTS) return false;
  if (t == owner->OcclusionTargets) {
    owner->OcclusionTarget[owner->OcclusionTargets++] = resource;
    owner->OcclusionHeapSerial[0] = owner->OcclusionHeapSerial[1] = 0;
  }
  auto &entry = owner->Occlusion[owner->OcclusionResolves++];
  entry.Query = query;
  entry.Resource = resource;
  entry.Offset = offset;
  if (owner->OcclusionResolves > owner->OcclusionMost) owner->OcclusionMost = owner->OcclusionResolves;
  return true;
}
extern "C" void AgxD3d12OwnerOcclusionDefer(AGX_D3D12_OWNER *owner, unsigned allowed) {
  OwnerLock lock(owner);
  if (owner) owner->OcclusionAllowed = allowed && owner_occlusion_defer_on();
}
extern "C" unsigned AgxD3d12OwnerOcclusionTargets(AGX_D3D12_OWNER *owner,
                                                  const void *resources[AGX_D3D12_OCCLUSION_TARGET_SLOTS]) {
  OwnerLock lock(owner);
  for (UINT t = 0; owner && t < owner->OcclusionTargets; ++t) resources[t] = owner->OcclusionTarget[t];
  return owner ? owner->OcclusionTargets : 0u;
}
extern "C" void AgxD3d12OwnerOcclusionOrder(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer, unsigned long long lo,
                                            unsigned long long hi, int barrier) {
  OwnerLock lock(owner);
  owner_occlusion_order(owner, buffer ? buffer->Resource : NULL, lo, hi, barrier ? kResolveDrainBarrier : kResolveDrainUse);
}

/* OV3b is the only placement (C-b): the copies wait for a render batch that
 * already has a compute prelude and never create one. A prelude added to a
 * prelude-free render puts it behind the overlapping compute (EXP2197,
 * EXP2198, EXP2317); copies that meet no such batch drain the native way. */
/* OV3 (agx_d3d12_windows.h) */
extern "C" void AgxD3d12OwnerResolveExecution(AGX_D3D12_OWNER *owner, int begin, unsigned known) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context) return;
  owner_resolve_drain(owner, kResolveDrainEnd);
  owner_occlusion_drain(owner, kResolveDrainEnd);
#ifdef APPLE_AGX_GPUVA_WINSYS
  owner->ResolveDefer = begin && known && AgxWin32Ov2Feature && AgxD3d12OwnerJobBarriersEnabled();
#else
  owner->ResolveDefer = false;
#endif
  if (!begin && (owner->ResolveDeferred || owner->ResolveDrained) && AdmissionUmdMeasureEnabled())
    receipt("measure-d3d12-resolve-defer", S_OK, owner->ResolveDeferred, owner->ResolveIntoRender,
            owner->ResolveDrained, owner->ResolveDrainReasons, 1u /* existing prelude only */);
  /* {results deferred, drains, reasons as bits, most waiting at once} */
  if (!begin && owner->OcclusionDeferred && AdmissionUmdMeasureEnabled()) {
    const UINT values[] = {owner->OcclusionDeferred, owner->OcclusionDrained, owner->OcclusionDrainReasons,
                           owner->OcclusionMost};
    AdmissionUmdDiagnostic("measure-d3d12-occlusion-defer", S_OK, values, 4u);
  }
  if (!begin)
    owner->OcclusionDeferred = owner->OcclusionDrained = owner->OcclusionDrainReasons = owner->OcclusionMost = 0;
  if (!begin) owner->ResolveDeferred = owner->ResolveIntoRender = owner->ResolveDrained = owner->ResolveDrainReasons = 0;
}

extern "C" void AgxD3d12OwnerResolveBarrier(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *heap) {
  OwnerLock lock(owner);
  if (!owner || !owner->DeferredResolves) return;
  bool hit = !heap || !heap->Resource;
  for (UINT i = 0; !hit && i < owner->DeferredResolves; ++i)
    hit = owner->DeferredResolve[i].Resource == heap->Resource;
  if (hit) owner_resolve_drain(owner, kResolveDrainBarrier);
}

extern "C" void AgxD3d12OwnerResolveAfterDraw(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !owner->DeferredResolves) return;
  struct pipe_context *pipe = owner->Context;
  UINT done = 0;
  int status = 0;
#ifdef APPLE_AGX_GPUVA_WINSYS
  while (done < owner->DeferredResolves &&
         (status = AgxWin32AsahiQueryResolveIntoRender(pipe, owner->DeferredResolve[done].Query,
                                                       owner->DeferredResolve[done].Resource,
                                                       owner->DeferredResolve[done].Offset)) == 1)
    ++done;
#else
  (void)pipe;
#endif
  owner->ResolveIntoRender += done;
  for (UINT i = done; i < owner->DeferredResolves; ++i) owner->DeferredResolve[i - done] = owner->DeferredResolve[i];
  owner->DeferredResolves -= done;
  /* status 0: no render batch with a draw now (a dispatch-only
   * ExecuteIndirect) or none with a prelude: the rest waits. -1: this batch cannot take one (a
   * user of that query): keep the order, copy the rest the native way. */
  if (status < 0) owner_resolve_drain(owner, kResolveDrainRefused);
}

#endif

/* GPU-COLD-3 §9 (T), promoted after EXP2878 (IMPROVES, RRQ identity on hardware): a timestamp or pipeline-
 * statistics heap's range is resolved with one launch per run of present query slots (<= 64) and one clear per run of
 * missing ones (agx_win32_resolve_range.h). DEFAULT ON. Exactly APPLE_AGX_D3D12_RESOLVE_RANGE=0 restores the per-query
 * path (one launch per query slot; statistics: 11 per query) for bisecting; any other value or none keeps the range
 * resolve. Read once per process. */
#ifdef APPLE_AGX_GPUVA_WINSYS
/* ranges above this keep the per-query path (bounded stack: 128 x 28 bytes) */
static constexpr unsigned kResolveRangeQueries = 128u;
static bool owner_resolve_range_enabled(void) {
  static const bool enabled = [] {
    char value[3] = {};
    return !(GetEnvironmentVariableA("APPLE_AGX_D3D12_RESOLVE_RANGE", value, sizeof(value)) == 1 && value[0] == '0');
  }();
  return enabled;
}
#endif

extern "C" HRESULT AgxD3d12OwnerResolveQueries(AGX_D3D12_OWNER *owner, AGX_D3D12_QUERY_HEAP *heap, unsigned type,
                                               unsigned start, unsigned count, const AGX_D3D12_BUFFER *dst,
                                               unsigned long long offset) {
  OwnerLock lock(owner);
#if defined(AGX_D3D12_OWNER_OV3)
  const void *job_heap = owner_job_resolve_take(); /* N4c-v3: staged by the replay */
  const bool occlusion_allowed = owner && owner->OcclusionAllowed;
  if (owner) owner->OcclusionAllowed = false;
#endif
  if (!owner || !owner->Context || !heap || !dst || !dst->Resource || start > heap->Count ||
      count > heap->Count - start)
    return E_INVALIDARG;
  if ((heap->Type == 0 && type > 1u) || (heap->Type == 1 && type != 2u) ||
      (heap->Type == 2 && type != 3u))
    return E_INVALIDARG;
  const unsigned values = heap->Type == 2 ? kQueryStatistics : 1u;
  const unsigned long long bytes = static_cast<unsigned long long>(count) * values * 8u;
  if (offset > dst->Bytes || bytes > dst->Bytes - offset || dst->Bytes > 0xffffffffull || (offset & 7u))
    return E_INVALIDARG;
  struct pipe_context *pipe = owner->Context;
  if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(dst->Resource);
#if defined(AGX_D3D12_OWNER_OV3)
  /* OCCLUSION-DEFER: the results wait, and with them the end of the render that counts the queries */
  if (heap->Type == 0 && occlusion_allowed) {
    /* a statistics copy still waiting for the same buffer comes first */
    for (UINT i = 0; i < owner->DeferredResolves; ++i)
      if (owner->DeferredResolve[i].Resource == resource) owner_resolve_drain(owner, kResolveDrainUse);
    owner_job_local();
    for (unsigned i = 0; i < count; ++i) {
      struct pipe_query *q = heap->Query[(start + i) * heap->Slots + type];
      const unsigned at = static_cast<unsigned>(offset + i * 8ull);
      if (!owner_occlusion_add(owner, q, resource, at)) {
        owner_occlusion_drain(owner, kResolveDrainFull);
        (void)owner_occlusion_add(owner, q, resource, at); /* an empty queue has room */
      }
    }
    owner->OcclusionDeferred += count;
    return AgxWin32AsahiContextFaulted(pipe) ? owner_failure(owner, DXGI_ERROR_DEVICE_HUNG) : S_OK;
  }
  const UINT occlusion_drained = owner->OcclusionDrained;
  owner_occlusion_order(owner, resource, offset, offset + bytes, kResolveDrainUse);
  if (owner->OcclusionDrained != occlusion_drained) job_heap = NULL; /* foreign work: nothing to place below */
  /* OV3: every statistic of every query waits for the next draw's render
   * batch; the query writers are submitted now, as the native resolve does */
  const UINT capacity = static_cast<UINT>(sizeof(owner->DeferredResolve) / sizeof(owner->DeferredResolve[0]));
  bool defer = heap->Type == 2 && heap->Slots == values && owner->ResolveDefer && count &&
               static_cast<unsigned long long>(count) * values <= capacity - owner->DeferredResolves;
  for (unsigned i = 0; defer && i < count * values; ++i) defer = heap->Query[start * heap->Slots + i] != NULL;
  if (defer) {
    owner_job_local();
    for (unsigned i = 0; i < count; ++i) {
      for (unsigned v = 0; v < values; ++v) {
        struct pipe_query *q = heap->Query[(start + i) * heap->Slots + v];
        const unsigned at = static_cast<unsigned>(offset + (static_cast<unsigned long long>(i) * values + v) * 8u);
#ifdef APPLE_AGX_GPUVA_WINSYS
        const int flushed = AgxWin32AsahiQueryResolveFlushWriters(pipe, q);
#else
        const int flushed = 0;
#endif
        if (!flushed) {
          /* not a GPU-resolved statistic after all: native, and foreign */
          owner_job_foreign();
          pipe->get_query_result_resource(pipe, q, PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0, resource, at);
          ++owner->PendingDispatches;
        } else {
          owner->DeferredResolve[owner->DeferredResolves].Query = q;
          owner->DeferredResolve[owner->DeferredResolves].Resource = resource;
          owner->DeferredResolve[owner->DeferredResolves].Offset = at;
          ++owner->DeferredResolves;
        }
        if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
      }
    }
    ++owner->ResolveDeferred;
    return S_OK;
  }
  const UINT drained = owner->ResolveDrained;
  owner_resolve_drain(owner, kResolveDrainNative);
  /* N4c-v3: nothing drained (a drain is foreign driver work, ComputeForeign):
   * this resolve's only work is the native copy below, which Asahi puts into
   * the compute batch or writes on the CPU -- placed before its writer flush */
  if (job_heap && owner->ResolveDrained == drained) owner_job_place(job_heap, offset, offset + bytes);
#endif
  static const UINT64 zero = 0;
  /* R5 overlap: the launches from here on write only [offset, offset + bytes) of dst (AgxD3d12OwnerJobResolveWrite) */
  struct Resolving {
    struct pipe_context *Pipe;
    explicit Resolving(struct pipe_context *p) : Pipe(p) { AgxWin32AsahiContextResolving(p, 1); }
    ~Resolving() { AgxWin32AsahiContextResolving(Pipe, 0); }
  } resolving(pipe);
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* GPU-COLD-3 §9 (T): a timestamp heap (one value per query) or a pipeline-statistics heap (11 single-value
   * queries per D3D12 query, result slot j = query i x 11 + value v at offset + 8 j) resolved by runs of slots */
  const bool range_timestamps = heap->Type == 1 && values == 1u;
  const bool range_statistics = heap->Type == 2 && heap->Slots == values;
  const unsigned slots = count * values;
  if (owner_resolve_range_enabled() && (range_timestamps || range_statistics) && slots >= 2u &&
      slots <= kResolveRangeQueries) {
    const void *present[kResolveRangeQueries];
    struct pipe_query *queries[kResolveRangeQueries];
    AGX_WIN32_RESOLVE_RUN runs[kResolveRangeQueries];
    for (unsigned j = 0; j < slots; ++j) {
      queries[j] = range_timestamps ? heap->Query[(start + j) * heap->Slots]
                                    : heap->Query[start * heap->Slots + j];
      present[j] = queries[j];
    }
    const unsigned planned = AgxWin32ResolvePlan(present, slots, AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX, runs,
                                                 kResolveRangeQueries);
    for (unsigned r = 0; r < planned; ++r) {
      const AGX_WIN32_RESOLVE_RUN &run = runs[r];
      const unsigned at = static_cast<unsigned>(offset + static_cast<unsigned long long>(run.First) * 8u);
      if (run.Kind == AGX_WIN32_RESOLVE_ZERO) {
        pipe->clear_buffer(pipe, resource, at, 8u * run.Count, &zero, 8);
      } else if (run.Kind != AGX_WIN32_RESOLVE_RANGE ||
                 !(range_timestamps
                       ? AgxWin32AsahiQueryResolveTimestampRange(pipe, &queries[run.First], run.Count, resource, at)
                       : AgxWin32AsahiQueryResolveCopyRange(pipe, &queries[run.First], run.Count, resource, at))) {
        for (unsigned i = 0; i < run.Count; ++i)
          pipe->get_query_result_resource(pipe, queries[run.First + i], PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0,
                                          resource, at + 8u * i);
      }
      if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    }
    if (planned) {
      ++owner->PendingDispatches;
      return S_OK;
    }
  }
#endif
  for (unsigned i = 0; i < count; ++i) {
    for (unsigned v = 0; v < values; ++v) {
      const unsigned s = heap->Type == 2 ? v : (type == 1u ? 1u : 0u);
      struct pipe_query *q = heap->Query[(start + i) * heap->Slots + s];
      const unsigned at = static_cast<unsigned>(offset + (static_cast<unsigned long long>(i) * values + v) * 8u);
      if (q)
        pipe->get_query_result_resource(pipe, q, PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0, resource, at);
      else
        pipe->clear_buffer(pipe, resource, at, 8u, &zero, 8);
      if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    }
  }
  ++owner->PendingDispatches;
  return S_OK;
}

/* C7c: the D3D12 present hands the runtime the allocation; rendering on
 * the owner context must be flushed and the direct map published first
 * (AgxD3d10WindowsPresentationSubmitSurfaces before AdmissionUmdSubmitPresent) */
/* PF1 (fold on, the default; APPLE_AGX_D3D12_EXPAND_FOLD=0 disables): one
 * measure-d3d12-counted-fold line per present, the counters since the previous one {presents, seals,
 * folded kernels, deferred hazard flushes, refusals 1..9 (QUERY,
 * NO_COMPUTE, NOT_WRITER, PRELUDE, CAPACITY, OTHER_RENDER, ORDER, LOST,
 * DRAW), flushes of a sealed batch by cause 0..7 (OTHER, RENDER = the
 * expected end, DISPATCH, EVICT, FLUSH_ALL, RESOURCE, HAZARD, RESET), OV5
 * renders and OV2 computes the fold mark refused}; slot numbers as
 * agx_win32_expand_ahead.h AGX_WIN32_FOLD_*. */
static void owner_fold_receipt(AGX_D3D12_OWNER *owner) {
  UINT values[24] = {};
  unsigned counts[AGX_WIN32_FOLD_COUNTERS] = {};
  if (!AgxWin32AsahiFoldCounters(owner->Context, counts)) return;
  values[0] = static_cast<UINT>(owner_presents);
  for (unsigned i = 0; i < AGX_WIN32_FOLD_COUNTERS; ++i) values[1 + i] = counts[i];
  AcquireSRWLockExclusive(&owner_job_barriers_lock);
  values[1 + AGX_WIN32_FOLD_COUNTERS] = owner_fold_refused[0];
  values[2 + AGX_WIN32_FOLD_COUNTERS] = owner_fold_refused[1];
  owner_fold_refused[0] = owner_fold_refused[1] = 0;
  ReleaseSRWLockExclusive(&owner_job_barriers_lock);
  AdmissionUmdDiagnostic("measure-d3d12-counted-fold", S_OK, values, 3u + AGX_WIN32_FOLD_COUNTERS);
}
/* WriteBufferImmediate MARKER_OUT (agx_d3d12_windows.h). A compute batch is
 * ordered against a render batch only through the resources they share, and a
 * marker shares none with the draws: submit them. Its own batch is marked as
 * foreign, so that OV2 does not run it beside the renders before it. */
extern "C" void AgxD3d12OwnerAfterEarlierWork(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context) return;
#if defined(AGX_D3D12_OWNER_OV3)
  owner_resolve_drain(owner, kResolveDrainNative);
  owner_occlusion_drain(owner, kResolveDrainNative);
#endif
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (AgxWin32AsahiContextOpenRenders(owner->Context))
#endif
    owner->Context->flush(owner->Context, NULL, 0);
  owner_job_foreign(); /* after the flush, which starts a new compute batch */
}
/* ONE-LAUNCH (default on, APPLE_AGX_D3D12_STREAM_ONE_LAUNCH=0 off): one measure-d3d12-stream-one-launch line per
 * present, the counters since the previous one {tables opened, draws appended to an open table, counted draws
 * on the GPU stream path, switch state}. Printed with the switch off as well (0, 0, draws, 0). At owner destroy
 * the tail since the last present is printed as measure-d3d12-stream-one-launch-end, same words, only when a
 * counter is nonzero: a run that never presents (the probe suite's fresh devices) still reports its own counts. */
static void owner_one_launch_receipt(AGX_D3D12_OWNER *owner, bool at_end) {
  unsigned counts[AGX_WIN32_ONE_LAUNCH_WORDS] = {};
  if (!AgxWin32AsahiOneLaunchCounters(owner->Context, counts)) return;
  if (at_end && !counts[0] && !counts[1] && !counts[2]) return;
  UINT values[AGX_WIN32_ONE_LAUNCH_WORDS] = {};
  for (unsigned i = 0; i < AGX_WIN32_ONE_LAUNCH_WORDS; ++i) values[i] = counts[i];
  AdmissionUmdDiagnostic(at_end ? "measure-d3d12-stream-one-launch-end" : "measure-d3d12-stream-one-launch", S_OK, values,
                         AGX_WIN32_ONE_LAUNCH_WORDS);
}
#ifdef APPLE_AGX_GPUVA_WINSYS
/* P1 lease reclaim: one measure-d3d12-lease-reclaim line per present when a word
 * changed: {older leases retired before an ACQUIRE, ACQUIRE refusals, waits for
 * the oldest, retries, switch state}; the words reset when read. */
/* agx_win32_gpuva_batch.c (Mesa side): reads and resets the words; returns the switch
 * state. Declared here, not via agx_win32_lease_reclaim.h: that header reads the switch
 * with getenv, which this /sdl /WX translation unit rejects (C4996). */
extern "C" int AgxWin32AsahiLeaseReclaimWords(const unsigned add[4], unsigned out[4]);
static void owner_lease_reclaim_receipt() {
  unsigned w[4] = {};
  const int enabled = AgxWin32AsahiLeaseReclaimWords(nullptr, w);
  if (!w[0] && !w[1] && !w[2] && !w[3]) return;
  const UINT values[5] = {w[0], w[1], w[2], w[3], enabled ? 1u : 0u};
  AdmissionUmdDiagnostic("measure-d3d12-lease-reclaim", S_OK, values, 5u);
}
#endif
/* LVL-GPU (shader-ab-LVL-GPU-wiring-design.md, architect approval 2026-12-07): APPLE_AGX_D3D12_LEVEL_GPU exactly "1" lets a
 * whole level that level_upload admits be tiled by one generated compute dispatch (agx_win32_level_tile.cl) straight from the
 * application's UPLOAD-heap buffer, when that buffer is the RC25 canonical CPU map (AdmissionUmdGpuvaCanonicalMapped); any
 * refusal falls through to the rc103 / rc113 CPU path unchanged. Read once. 3084 (architect 2026-12-17, 3072 warm series
 * STALL2P KEEP): default ON; exactly "0" is the kill switch (rc103 / rc113 CPU path byte for byte). */
static bool level_gpu_enabled() {
  static volatile LONG state; /* 0 unread, 1 on, 2 off */
  LONG value = state;
  if (!value) {
    char flag[2] = {};
    const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_LEVEL_GPU", flag, sizeof(flag));
    value = length == 1 && flag[0] == '0' ? 2 : 1;
    InterlockedExchange(&state, value);
  }
  return value == 1;
}
#define AGX_D3D12_LEVEL_PATH_GPU 0u     /* levels tiled by the GPU dispatch */
#define AGX_D3D12_LEVEL_PATH_GPU_KIB 1u /* their level KiB */
#define AGX_D3D12_LEVEL_PATH_REFUSED 2u /* switch on, GPU path refused (CPU path followed) */
/* LVL-GPU: one measure-d3d12-level-path line per present when a level was uploaded since the previous one: {gpu levels,
 * cpu-ring levels (new LevelUploads - gpu levels), gpu KiB, gpu refusals, switch state}; counters reset after the line.
 * With the switch off: gpu 0, refusals 0, state 0, so off-runs prove the old path from the same receipt. Staging blits keep
 * their own measure-d3d12-staged-upload receipt (staged_upload is unchanged). */
static void owner_level_path_receipt(AGX_D3D12_OWNER *owner) {
  const UINT uploads = owner->LevelUploads - owner->LevelUploadsSeen;
  const UINT *p = owner->LevelPath;
  if (!uploads && !p[AGX_D3D12_LEVEL_PATH_REFUSED]) return;
  const UINT gpu = p[AGX_D3D12_LEVEL_PATH_GPU];
  const UINT values[5] = {gpu, uploads >= gpu ? uploads - gpu : 0u, p[AGX_D3D12_LEVEL_PATH_GPU_KIB],
                          p[AGX_D3D12_LEVEL_PATH_REFUSED], level_gpu_enabled() ? 1u : 0u};
  AdmissionUmdDiagnostic("measure-d3d12-level-path", S_OK, values, 5u);
  owner->LevelUploadsSeen = owner->LevelUploads;
  memset(owner->LevelPath, 0, sizeof(owner->LevelPath));
}
/* APPLE_AGX_D3D12_TILE_CACHED=1 (agx_win32_tile_cached.h), no line when it is
 * off: "measure-d3d12-tile-cached" {level, texture levels stored by one
 * memcpy, their KiB, CPU-tiled the old way, scratch failures}, process
 * totals, at the first present and at each present after new ones.
 * "reject-d3d12-tile-cached", same fields: a scratch allocation failed and
 * the level took the old way. */
static void tile_cached_receipt(AGX_D3D12_OWNER *owner) {
  unsigned v[4] = {};
  if (!AgxWin32TileCachedCounters(v)) return;
  if (v[AGX_WIN32_TILE_CACHED_FAILED] != owner->TileCachedFailed) {
    owner->TileCachedFailed = v[AGX_WIN32_TILE_CACHED_FAILED];
    receipt("reject-d3d12-tile-cached", E_OUTOFMEMORY, 1u, v[0], v[1], v[2], v[3]);
  }
  if (owner->TileCachedSeen && v[AGX_WIN32_TILE_CACHED_LEVELS] == owner->TileCachedLevels) return;
  owner->TileCachedSeen = 1u;
  owner->TileCachedLevels = v[AGX_WIN32_TILE_CACHED_LEVELS];
  receipt("measure-d3d12-tile-cached", S_OK, 1u, v[0], v[1], v[2], v[3]);
}
extern "C" HRESULT AgxD3d12OwnerPreparePresent(AGX_D3D12_OWNER *owner, void *presentation, UINT *allocation) {
  OwnerLock lock(owner);
  auto *record = static_cast<struct AGX_D3D12_PRESENTATION *>(presentation);
  if (allocation) *allocation = 0;
  if (!owner || !owner->Context || !record || !allocation || !record->Resource.KernelAllocation) return E_INVALIDARG;
  owner->StripReceipts = 0;
  owner->TagReceipts = 0;
  if (record->Converted && record->RenderResource) {
    /* C40: the rendered 10-bit texture into the RGBA8 presentation storage;
     * C66: the multisampled one resolved into it; C66b: BGRX into BGRA;
     * half-float is linear (DXGI, "Converting data for the color space") and
     * the RGBA8 storage encoded */
    struct pipe_blit_info blit = {};
    blit.src.resource = record->Converted;
    /* Direct3D 9 leaves the fourth byte or bit of an X format undefined and
     * the window stays opaque. The DDI has one format for X1R5G5B5 and
     * A1R5G5B5, so its bit is never shown as transparency. */
    blit.src.format = record->Converted->format == PIPE_FORMAT_B5G5R5A1_UNORM ? PIPE_FORMAT_B5G5R5X1_UNORM
                                                                              : record->Converted->format;
    blit.dst.resource = record->RenderResource;
    blit.dst.format = record->Converted->format == PIPE_FORMAT_R16G16B16A16_FLOAT ? PIPE_FORMAT_R8G8B8A8_SRGB
                                                                                 : record->RenderResource->format;
    blit.src.box.width = blit.dst.box.width = static_cast<int>(record->Converted->width0);
    blit.src.box.height = blit.dst.box.height = static_cast<int>(record->Converted->height0);
    blit.src.box.depth = blit.dst.box.depth = 1;
    blit.mask = PIPE_MASK_RGBA;
    blit.filter = PIPE_TEX_FILTER_NEAREST;
    owner->Context->blit(owner->Context, &blit);
  }
#if defined(AGX_D3D12_OWNER_OV3)
  owner_resolve_drain(owner, kResolveDrainPresent); /* OV3 */
  owner_occlusion_drain(owner, kResolveDrainPresent);
#endif
  InterlockedIncrement(&owner_presents);
  owner_fold_receipt(owner);
  owner_one_launch_receipt(owner, false);
#ifdef APPLE_AGX_GPUVA_WINSYS
  owner_lease_reclaim_receipt();
#endif
  owner_level_path_receipt(owner);
  tile_cached_receipt(owner);
  HRESULT hr = AgxWin32AsahiContextFlushForPresent(owner->Context) ? S_OK : owner_failure(owner, E_FAIL);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (SUCCEEDED(hr) && record->RenderBuffer.Transport.Token &&
      !AdmissionUmdGpuvaPublishDirectMap(&owner->Runtime, record->RenderBuffer.Transport.Token))
    hr = E_FAIL;
#endif
  receipt("measure-d3d12-prepare-present", hr, record->Resource.KernelAllocation,
          static_cast<UINT>(record->RenderBuffer.Transport.Token), 0u);
  if (SUCCEEDED(hr)) *allocation = record->Resource.KernelAllocation;
  return hr;
}

static bool blt_note(AGX_D3D12_OWNER *owner, const void *presentation, HANDLE context) {
  for (const struct AGX_D3D12_BLT *b = owner->Blts; b; b = b->Next)
    if (b->Presentation == presentation && b->Context == context) return true;
  auto *b = static_cast<struct AGX_D3D12_BLT *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct AGX_D3D12_BLT)));
  if (!b) return false;
  *b = {owner->Blts, presentation, context};
  owner->Blts = b;
  return true;
}
/* One context to wait for, its note removed; without a presentation all notes of the context. NULL: none is left. */
static HANDLE blt_take(AGX_D3D12_OWNER *owner, const void *presentation, HANDLE context) {
  OwnerLock lock(owner);
  HANDLE found = NULL;
  for (struct AGX_D3D12_BLT **link = &owner->Blts; *link;) {
    struct AGX_D3D12_BLT *b = *link;
    if (presentation ? b->Presentation != presentation : b->Context != context) {
      link = &b->Next;
      continue;
    }
    found = b->Context;
    *link = b->Next;
    HeapFree(GetProcessHeap(), 0, b);
    if (presentation) break;
  }
  return found;
}
extern "C" void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER *owner, void *presentation, HANDLE context) {
  if (!AgxD3d12OwnerGdiAccel(owner)) return;
#ifdef APPLE_AGX_GPUVA_WINSYS
  while (HANDLE on = blt_take(owner, presentation, context)) (void)AdmissionUmdPresentsEnd(&owner->Runtime, on);
#else
  (void)presentation; (void)context;
#endif
}
extern "C" HRESULT AgxD3d12OwnerPresentDestination(AGX_D3D12_OWNER *owner, void *source, void *presentation, HANDLE context,
                                                   UINT *allocation) {
  OwnerLock lock(owner);
  auto *record = static_cast<struct AGX_D3D12_PRESENTATION *>(presentation);
  if (allocation) *allocation = 0;
  if (!owner || !source || !record || !context || !allocation || !record->Resource.KernelAllocation) return E_INVALIDARG;
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!AdmissionUmdGpuvaPresentDestination(&owner->Runtime, record->RenderBuffer.Transport.Token)) return E_FAIL;
#endif
  if (!blt_note(owner, source, context) || !blt_note(owner, record, context)) return E_OUTOFMEMORY;
  *allocation = record->Resource.KernelAllocation;
  return S_OK;
}
/* no lock: nothing changes the device info after the owner's creation */
extern "C" BOOL AgxD3d12OwnerGdiAccel(AGX_D3D12_OWNER *owner) {
  return owner && (owner->Runtime.Screen.Info.Features & AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL) != 0u;
}

/* C8b: texture-to-texture copies on the GPU */
/* texture-to-texture region copies (D3D12 CopyTextureRegion between
 * subresources): whole elements -- texels, or the BC1-BC7 4x4 blocks C29
 * copies to and from buffers (EXP1838 MiniEngine: BC3 mip copies were
 * refused, block_bytes knows texels only) -- of formats with the same
 * element size and shape, inside both levels and layer ranges; origins on
 * block boundaries, a partial block only at the source level's edge */
static bool texture_region_copy_valid(const struct pipe_resource *d, unsigned dst_level, unsigned dst_layer, unsigned dst_x,
                                      unsigned dst_y, const struct pipe_resource *s, unsigned src_level, unsigned src_layer,
                                      unsigned src_x, unsigned src_y, unsigned width, unsigned height, unsigned layers) {
  unsigned dbw = 0, dbh = 0, sbw = 0, sbh = 0;
  if (d->target == PIPE_BUFFER || s->target == PIPE_BUFFER || dst_level > d->last_level || src_level > s->last_level)
    return false;
  /* a copy moves samples one to one (0 means one, as in Gallium) */
  if ((d->nr_samples > 1 ? d->nr_samples : 1) != (s->nr_samples > 1 ? s->nr_samples : 1)) return false;
  const unsigned dbytes = texture_block(d->format, &dbw, &dbh), sbytes = texture_block(s->format, &sbw, &sbh);
  if (!dbytes || dbytes != sbytes || dbw != sbw || dbh != sbh) return false;
  const unsigned sw = level_extent(s->width0, src_level), sh = level_extent(s->height0, src_level);
  /* D3D validates a BC copy box against the block-aligned level size (a 2x2
   * level copies with a 4x4 box; C72, C21H): bounds count whole blocks */
  auto blocks = [](unsigned v, unsigned b) { return (v + b - 1) / b * b; };
  if (dst_x + width > blocks(level_extent(d->width0, dst_level), dbw) ||
      dst_y + height > blocks(level_extent(d->height0, dst_level), dbh) ||
      src_x + width > blocks(sw, sbw) || src_y + height > blocks(sh, sbh) ||
      dst_layer + layers > texture_layer_extent(d, dst_level) || src_layer + layers > texture_layer_extent(s, src_level))
    return false;
  if (dst_x % dbw || dst_y % dbh || src_x % sbw || src_y % sbh) return false;
  return (width % sbw == 0 || src_x + width == sw) && (height % sbh == 0 || src_y + height == sh);
}
/* the copy box clamped to both levels' texel extents (a block-aligned box of
 * a sub-block level covers only the level's texels) */
static unsigned region_copy_extent(unsigned extent, const struct pipe_resource *d, unsigned dst_level, unsigned dst_xy,
                                   const struct pipe_resource *s, unsigned src_level, unsigned src_xy, int vertical) {
  const unsigned de = level_extent(vertical ? d->height0 : d->width0, dst_level);
  const unsigned se = level_extent(vertical ? s->height0 : s->width0, src_level);
  if (dst_xy < de && extent > de - dst_xy) extent = de - dst_xy;
  if (src_xy < se && extent > se - src_xy) extent = se - src_xy;
  return extent;
}

/* C83 (EXP1913 GravityMark D3D12: its GPU BC6H encoder copies an
 * R32G32B32A32_UINT texture into a BC6H one, refused above and the device
 * removed): CopyTextureRegion between a BC format and an uncompressed format
 * of its block size (8 or 16 bytes) reinterprets one texel as one 4x4 block;
 * the runtime has validated the pair. The source box is in source texels,
 * the destination offset in destination texels. Each axis is validated in
 * blocks as the D3D11 path does (build-native-asahi-state.py
 * AgxD3d10CopyBlockAxis) and each mapped box is clipped to its own level, so
 * the 1x1/2x2 tails of a BC chain keep whole blocks. */
static bool reinterpret_copy_axis(unsigned src_size, unsigned dst_size, unsigned src_block, unsigned dst_block,
                                  unsigned first, unsigned extent, unsigned dst_offset, unsigned *src_extent,
                                  unsigned *dst_extent, unsigned *blocks) {
  const unsigned long long last = static_cast<unsigned long long>(first) + extent;
  if (!extent || first >= src_size || dst_offset >= dst_size || first % src_block || dst_offset % dst_block) return false;
  const unsigned long long src_aligned = (src_size + src_block - 1ull) / src_block * src_block;
  const unsigned long long dst_blocks = (dst_size + dst_block - 1ull) / dst_block;
  if (last > src_aligned || (last % src_block && last != src_size)) return false;
  const unsigned long long n = (extent + src_block - 1ull) / src_block;
  if (n > dst_blocks - dst_offset / dst_block) return false;
  *src_extent = static_cast<unsigned>((last < src_size ? last : src_size) - first);
  const unsigned long long texels = n * dst_block;
  *dst_extent = texels < dst_size - dst_offset ? static_cast<unsigned>(texels) : dst_size - dst_offset;
  *blocks = static_cast<unsigned>(n);
  return true;
}
static bool reinterpret_copy_boxes(const struct pipe_resource *d, unsigned dst_level, unsigned dst_layer, unsigned dst_x,
                                   unsigned dst_y, const struct pipe_resource *s, unsigned src_level, unsigned src_layer,
                                   unsigned src_x, unsigned src_y, unsigned width, unsigned height, unsigned layers,
                                   struct pipe_box *dbox, struct pipe_box *sbox, unsigned *rows, unsigned long long *row) {
  unsigned dbw = 0, dbh = 0, sbw = 0, sbh = 0;
  if (d->target == PIPE_BUFFER || s->target == PIPE_BUFFER || d->target == PIPE_TEXTURE_3D || s->target == PIPE_TEXTURE_3D ||
      d->nr_samples > 1 || s->nr_samples > 1 || dst_level > d->last_level || src_level > s->last_level || !layers)
    return false;
  const unsigned dbytes = texture_block(d->format, &dbw, &dbh), sbytes = texture_block(s->format, &sbw, &sbh);
  /* exactly one side a 4x4 block, the other a texel of the block's size */
  if (!dbytes || dbytes != sbytes || (dbytes != 8u && dbytes != 16u) || (dbw == 1u) == (sbw == 1u)) return false;
  const unsigned dlayers = texture_layer_extent(d, dst_level), slayers = texture_layer_extent(s, src_level);
  if (dst_layer > dlayers || layers > dlayers - dst_layer || src_layer > slayers || layers > slayers - src_layer)
    return false;
  unsigned sw = 0, dw = 0, nx = 0, sh = 0, dh = 0, ny = 0;
  if (!reinterpret_copy_axis(level_extent(s->width0, src_level), level_extent(d->width0, dst_level), sbw, dbw, src_x, width,
                             dst_x, &sw, &dw, &nx) ||
      !reinterpret_copy_axis(level_extent(s->height0, src_level), level_extent(d->height0, dst_level), sbh, dbh, src_y,
                             height, dst_y, &sh, &dh, &ny))
    return false;
  *sbox = {};
  sbox->x = static_cast<int>(src_x);
  sbox->y = static_cast<int>(src_y);
  sbox->z = static_cast<int16_t>(src_layer);
  sbox->width = static_cast<int>(sw);
  sbox->height = static_cast<int>(sh);
  sbox->depth = static_cast<int16_t>(layers);
  *dbox = *sbox;
  dbox->x = static_cast<int>(dst_x);
  dbox->y = static_cast<int>(dst_y);
  dbox->z = static_cast<int16_t>(dst_layer);
  dbox->width = static_cast<int>(dw);
  dbox->height = static_cast<int>(dh);
  *rows = ny;
  *row = static_cast<unsigned long long>(nx) * dbytes;
  return true;
}
/* C84 block coordinates, reused by C70/C80 staging. The native blitter
 * splits raw BC views by mip/layer and retains the normal resource hazards. */
static void gpu_copy_blocks(struct pipe_context *pipe, struct pipe_resource *d, unsigned dl,
                             struct pipe_box db, struct pipe_resource *s, unsigned sl, struct pipe_box sb) {
  unsigned dw = 1, dh = 1, sw = 1, sh = 1;
  const unsigned bytes = texture_block(d->format, &dw, &dh);
  texture_block(s->format, &sw, &sh);
  db.x /= dw; db.y /= dh; db.width = (db.width + dw - 1) / dw; db.height = (db.height + dh - 1) / dh;
  sb.x /= sw; sb.y /= sh; sb.width = (sb.width + sw - 1) / sw; sb.height = (sb.height + sh - 1) / sh;
  struct pipe_blit_info blit = {};
  blit.src.resource = s; blit.src.level = sl; blit.src.box = sb;
  blit.dst.resource = d; blit.dst.level = dl; blit.dst.box = db;
  blit.src.format = blit.dst.format = bytes == 8 ? PIPE_FORMAT_R32G32_UINT : PIPE_FORMAT_R32G32B32A32_UINT;
  blit.mask = PIPE_MASK_RGBA;
  blit.filter = PIPE_TEX_FILTER_NEAREST;
  pipe->blit(pipe, &blit);
}

/* Asahi resource_copy_region takes its CPU fallback for differing formats,
 * whose utility truncates the tails; copy the block rows through both maps
 * (Asahi texture_map owns synchronization and tiling), as the D3D11 path does. */
static HRESULT copy_reinterpret_blocks(struct pipe_context *pipe, struct pipe_resource *d, unsigned dst_level,
                                       const struct pipe_box &dbox, struct pipe_resource *s, unsigned src_level,
                                       const struct pipe_box &sbox, unsigned rows, unsigned long long row) {
  if (((d->flags | s->flags) & PIPE_RESOURCE_FLAG_UNMAPPABLE) &&
      (bc_staging_format(d->format) != PIPE_FORMAT_NONE || bc_staging_format(s->format) != PIPE_FORMAT_NONE)) {
    gpu_copy_blocks(pipe, d, dst_level, dbox, s, src_level, sbox);
    return S_OK;
  }
  struct pipe_transfer *read = NULL, *write = NULL;
  void *from = pipe->texture_map(pipe, s, src_level, PIPE_MAP_READ, &sbox, &read);
  void *to = from ? pipe->texture_map(pipe, d, dst_level, PIPE_MAP_WRITE, &dbox, &write) : NULL;
  HRESULT hr = from && read && to && write ? S_OK : E_OUTOFMEMORY;
  for (int z = 0; SUCCEEDED(hr) && z < sbox.depth; ++z)
    for (unsigned y = 0; y < rows; ++y)
      memcpy(static_cast<unsigned char *>(to) + static_cast<size_t>(z) * write->layer_stride + static_cast<size_t>(y) * write->stride,
             static_cast<const unsigned char *>(from) + static_cast<size_t>(z) * read->layer_stride +
                 static_cast<size_t>(y) * read->stride,
             static_cast<size_t>(row));
  if (write) pipe->texture_unmap(pipe, write);
  if (read) pipe->texture_unmap(pipe, read);
  return hr;
}

extern "C" HRESULT AgxD3d12OwnerCopyTextureRegion(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst, unsigned dst_level,
                                                  unsigned dst_layer, unsigned dst_x, unsigned dst_y,
                                                  const AGX_D3D12_BUFFER *src, unsigned src_level, unsigned src_layer,
                                                  unsigned src_x, unsigned src_y, unsigned width, unsigned height,
                                                  unsigned layers) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !dst || !dst->Resource || !src || !src->Resource || !width || !height || !layers)
    return E_INVALIDARG;
  struct pipe_resource *d = static_cast<struct pipe_resource *>(dst->Resource);
  struct pipe_resource *s = static_cast<struct pipe_resource *>(src->Resource);
  if(d->target==PIPE_TEXTURE_3D || s->target==PIPE_TEXTURE_3D) {
    /* C21H: the volume bounds count whole blocks, as texture_region_copy_valid does */
    unsigned vbw=1,vbh=1;
    if(!texture_block(d->format,&vbw,&vbh) || !vbw || !vbh) vbw=vbh=1;
    auto blocks=[](unsigned v,unsigned b){return (v+b-1)/b*b;};
    const unsigned dw=blocks(level_extent(d->width0,dst_level),vbw),dh=blocks(level_extent(d->height0,dst_level),vbh);
    const unsigned sw=blocks(level_extent(s->width0,src_level),vbw),sh=blocks(level_extent(s->height0,src_level),vbh);
    if(d->target!=PIPE_TEXTURE_3D || s->target!=PIPE_TEXTURE_3D || dst_level>d->last_level || src_level>s->last_level ||
        dst_x>dw || width>dw-dst_x || dst_y>dh || height>dh-dst_y ||
        src_x>sw || width>sw-src_x || src_y>sh || height>sh-src_y ||
        dst_layer>texture_layer_extent(d,dst_level) || layers>texture_layer_extent(d,dst_level)-dst_layer ||
        src_layer>texture_layer_extent(s,src_level) || layers>texture_layer_extent(s,src_level)-src_layer) return E_INVALIDARG;
  }
  struct pipe_box reinterpret_dst = {}, reinterpret_src = {};
  unsigned reinterpret_rows = 0;
  unsigned long long reinterpret_row = 0;
  if (reinterpret_copy_boxes(d, dst_level, dst_layer, dst_x, dst_y, s, src_level, src_layer, src_x, src_y, width, height,
                             layers, &reinterpret_dst, &reinterpret_src, &reinterpret_rows, &reinterpret_row)) {
    const HRESULT hr = copy_reinterpret_blocks(owner->Context, d, dst_level, reinterpret_dst, s, src_level, reinterpret_src,
                                               reinterpret_rows, reinterpret_row);
    if (SUCCEEDED(hr)) ++owner->PendingCopies;
    receipt("measure-d3d12-reinterpret-copy", hr, static_cast<UINT>(d->format) | (static_cast<UINT>(s->format) << 16),
            dst_level | (src_level << 8), width | (height << 16));
    return hr;
  }
  if (!texture_region_copy_valid(d, dst_level, dst_layer, dst_x, dst_y, s, src_level, src_layer, src_x, src_y, width,
                                 height, layers)) {
    receipt("measure-d3d12-texture-region-copy", E_INVALIDARG, static_cast<UINT>(d->format) | (static_cast<UINT>(s->format) << 16),
            dst_level | (src_level << 8) | (static_cast<UINT>(d->last_level) << 16) | (static_cast<UINT>(s->last_level) << 24),
            width | (height << 16));
    return E_INVALIDARG;
  }
  struct pipe_box box = {};
  box.x = static_cast<int>(src_x);
  box.y = static_cast<int>(src_y);
  box.z = static_cast<int16_t>(src_layer);
  box.width = static_cast<int>(region_copy_extent(width, d, dst_level, dst_x, s, src_level, src_x, 0));
  box.height = static_cast<int>(region_copy_extent(height, d, dst_level, dst_y, s, src_level, src_y, 1));
  box.depth = static_cast<int16_t>(layers);
  owner->Context->resource_copy_region(owner->Context, d, dst_level, dst_x, dst_y, dst_layer, s, src_level, &box);
  ++owner->PendingCopies;
  return S_OK;
}

/* D3D12 addresses depth and stencil as planes 0 and 1. Asahi keeps them as
 * two resources: Z32_FLOAT (D24 too) and S8_UINT. A copy takes one of them
 * through its colour interchange format, as Asahi's own staging blits do
 * (agx_staging_format). */
static bool combined_depth_stencil(enum pipe_format format) {
  return format == PIPE_FORMAT_Z24_UNORM_S8_UINT || format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT;
}
/* every depth format goes through a colour staging texture: a copy into one
 * with a depth format is a depth pass, stored tiled (EXP3297) */
static bool depth_texture(enum pipe_format format) {
  return combined_depth_stencil(format) || format == PIPE_FORMAT_Z32_FLOAT || format == PIPE_FORMAT_Z16_UNORM;
}
struct COPY_PLANE {
  struct pipe_resource *Resource;
  enum pipe_format Format;
  bool Unorm24; /* D24: 24 bits in a buffer, a float in the texture */
};
static bool copy_plane(struct pipe_resource *resource, unsigned plane, COPY_PLANE *out) {
  *out = {resource, PIPE_FORMAT_NONE, false};
  if (combined_depth_stencil(resource->format)) {
    if (plane > 1u) return false;
    out->Resource = plane ? AgxWin32AsahiStencilPlane(resource) : resource;
    out->Format = plane ? PIPE_FORMAT_R8_UINT : PIPE_FORMAT_R32_FLOAT;
    out->Unorm24 = !plane && resource->format == PIPE_FORMAT_Z24_UNORM_S8_UINT;
    return out->Resource != NULL;
  }
  const unsigned bytes = resource->target == PIPE_BUFFER ? 0u : block_bytes(resource->format);
  out->Format = bytes == 4u                                ? PIPE_FORMAT_R32_FLOAT
              : bytes == 1u                                ? PIPE_FORMAT_R8_UINT
              : resource->format == PIPE_FORMAT_Z16_UNORM ? PIPE_FORMAT_R16_UNORM
                                                           : PIPE_FORMAT_NONE;
  return !plane && out->Format != PIPE_FORMAT_NONE;
}
static void gpu_copy_plane(struct pipe_context *pipe, struct pipe_resource *d, unsigned dl, const struct pipe_box &db,
                           struct pipe_resource *s, unsigned sl, const struct pipe_box &sb, enum pipe_format format,
                           unsigned mask) {
  struct pipe_blit_info blit = {};
  blit.dst.resource = d; blit.dst.level = dl; blit.dst.box = db;
  blit.src.resource = s; blit.src.level = sl; blit.src.box = sb;
  blit.dst.format = blit.src.format = format;
  blit.mask = mask;
  blit.filter = PIPE_TEX_FILTER_NEAREST;
  pipe->blit(pipe, &blit);
}
/* The depth plane of D24 in a buffer: the value in bits 0..23, zeros above
 * (DirectX-Specs, PlanarDepthStencilDDISpec). */
static void depth24_to_buffer(void *to, const void *from, unsigned count) {
  for (unsigned i = 0; i < count; ++i) {
    const float f = static_cast<const float *>(from)[i];
    static_cast<uint32_t *>(to)[i] = !(f > 0.0f) ? 0u : f >= 1.0f ? 0xffffffu
                                                      : static_cast<uint32_t>(static_cast<double>(f) * 16777215.0 + 0.5);
  }
}
static void depth24_from_buffer(void *to, const void *from, unsigned count) {
  for (unsigned i = 0; i < count; ++i)
    static_cast<float *>(to)[i] = static_cast<float>((static_cast<const uint32_t *>(from)[i] & 0xffffffu) / 16777215.0);
}
extern "C" HRESULT AgxD3d12OwnerCopyPlane(AGX_D3D12_OWNER *owner, const AGX_D3D12_PLANE_POINT *dst,
                                          const AGX_D3D12_PLANE_POINT *src, unsigned width, unsigned height) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !dst || !dst->Texture || !dst->Texture->Resource || !src || !src->Texture ||
      !src->Texture->Resource || !width || !height)
    return E_INVALIDARG;
  struct pipe_resource *d = static_cast<struct pipe_resource *>(dst->Texture->Resource);
  struct pipe_resource *s = static_cast<struct pipe_resource *>(src->Texture->Resource);
  COPY_PLANE to = {}, from = {};
  const unsigned samples = d->nr_samples > 1 ? d->nr_samples : 1u;
  /* D24 values are floats in the texture: only another D24 plane takes them
   * as they are. Samples are copied by drawing: equal textures only. */
  bool valid = copy_plane(d, dst->Plane, &to) && copy_plane(s, src->Plane, &from) && to.Format == from.Format &&
               to.Unorm24 == from.Unorm24 && samples == (s->nr_samples > 1 ? s->nr_samples : 1u) &&
               (samples == 1u || (combined_depth_stencil(d->format) && d->format == s->format)) &&
               d->target != PIPE_TEXTURE_3D && s->target != PIPE_TEXTURE_3D && dst->Level <= d->last_level &&
               src->Level <= s->last_level && dst->Layer < d->array_size && src->Layer < s->array_size;
  if (valid) {
    const unsigned dw = level_extent(d->width0, dst->Level), dh = level_extent(d->height0, dst->Level);
    const unsigned sw = level_extent(s->width0, src->Level), sh = level_extent(s->height0, src->Level);
    valid = dst->X <= dw && width <= dw - dst->X && dst->Y <= dh && height <= dh - dst->Y && src->X <= sw &&
            width <= sw - src->X && src->Y <= sh && height <= sh - src->Y;
  }
  if (valid) {
    struct pipe_box db = {}, sb = {};
    db.x = static_cast<int>(dst->X); db.y = static_cast<int>(dst->Y); db.z = static_cast<int16_t>(dst->Layer);
    sb.x = static_cast<int>(src->X); sb.y = static_cast<int>(src->Y); sb.z = static_cast<int16_t>(src->Layer);
    db.width = sb.width = static_cast<int>(width);
    db.height = sb.height = static_cast<int>(height);
    db.depth = sb.depth = 1;
    if (samples > 1u)
      gpu_copy_plane(owner->Context, d, dst->Level, db, s, src->Level, sb, d->format, dst->Plane ? PIPE_MASK_S : PIPE_MASK_Z);
    else
      gpu_copy_plane(owner->Context, to.Resource, dst->Level, db, from.Resource, src->Level, sb, to.Format, PIPE_MASK_RGBA);
    ++owner->PendingCopies;
  }
  receipt("measure-d3d12-plane-copy", valid ? S_OK : E_INVALIDARG,
          static_cast<UINT>(d->format) | (static_cast<UINT>(s->format) << 16),
          dst->Plane | (src->Plane << 4) | (dst->Level << 8) | (src->Level << 16), width | (height << 16));
  return valid ? S_OK : E_INVALIDARG;
}

/* C32: the region of a resolve: a whole level needs equal extents, a
 * rectangle must lie inside both levels */
static bool resolve_region_valid(unsigned dst_width, unsigned dst_height, unsigned src_width, unsigned src_height,
                                 const AGX_D3D12_RESOLVE_REGION *region) {
  if (!region) return dst_width == src_width && dst_height == src_height;
  return region->Width && region->Height && region->SrcX <= src_width && region->Width <= src_width - region->SrcX &&
         region->SrcY <= src_height && region->Height <= src_height - region->SrcY && region->DstX <= dst_width &&
         region->Width <= dst_width - region->DstX && region->DstY <= dst_height &&
         region->Height <= dst_height - region->DstY;
}
/* C32: a resolve blit; Gallium averages colour samples */
/* the kept shader that gives the smallest or largest sample, made on first use */
static void *resolve_shader(AGX_D3D12_OWNER *owner, enum pipe_format format, const struct pipe_resource *source, bool max) {
  if (source->nr_samples != 2 && source->nr_samples != 4) return NULL;
  const bool array = source->target == PIPE_TEXTURE_2D_ARRAY;
  void **fs = &owner->ResolveFs[max][util_format_is_pure_uint(format) ? 1 : util_format_is_pure_sint(format) ? 2 : 0]
                               [source->nr_samples == 4][array];
  if (!*fs) *fs = AgxWin32AsahiMinmaxResolveShader(owner->Context, format, source->nr_samples, array, max);
  return *fs;
}
extern "C" HRESULT AgxD3d12OwnerResolve(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst, unsigned dst_level,
                                        unsigned dst_layer, unsigned dst_plane, const AGX_D3D12_BUFFER *src,
                                        unsigned src_layer, unsigned src_plane, DXGI_FORMAT format,
                                        const AGX_D3D12_RESOLVE_REGION *region, AGX_D3D12_RESOLVE_KIND kind) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !dst || !dst->Resource || !src || !src->Resource) return E_INVALIDARG;
  struct pipe_resource *d = static_cast<struct pipe_resource *>(dst->Resource);
  struct pipe_resource *s = static_cast<struct pipe_resource *>(src->Resource);
  if (dst_level > d->last_level) return E_INVALIDARG;
  enum pipe_format view = FormatTranslate(format, FALSE);
  /* A depth pass takes one sample. The planes of a depth texture resolve as
   * colours instead: the depth is averaged, and the blitter takes sample 0
   * of a stencil, which has no average. */
  if (depth_texture(s->format) || depth_texture(d->format)) {
    COPY_PLANE to = {}, from = {};
    if (!copy_plane(d, dst_plane, &to) || !copy_plane(s, src_plane, &from) || to.Format != from.Format ||
        to.Unorm24 != from.Unorm24)
      return E_INVALIDARG;
    d = to.Resource;
    s = from.Resource;
    view = from.Format;
  } else if (dst_plane || src_plane) {
    return E_INVALIDARG;
  }
  const struct util_format_description *desc = view != PIPE_FORMAT_NONE ? util_format_description(view) : NULL;
  if (!desc || desc->colorspace == UTIL_FORMAT_COLORSPACE_ZS || s->nr_samples <= 1 || d->nr_samples > 1 ||
      d->target == PIPE_BUFFER || dst_layer >= d->array_size || src_layer >= s->array_size ||
      !resolve_region_valid(level_extent(d->width0, dst_level), level_extent(d->height0, dst_level), s->width0,
                            s->height0, region))
    return E_INVALIDARG;
  /* the formats u_blitter needs (is_blit_generic_supported): agx_blit
   * traps on an unsupported blit instead of failing */
  struct pipe_screen *screen = owner->Context->screen;
  if (!screen->is_format_supported(screen, view, d->target, d->nr_samples, d->nr_storage_samples, PIPE_BIND_RENDER_TARGET) ||
      !screen->is_format_supported(screen, view, s->target, s->nr_samples, s->nr_storage_samples, PIPE_BIND_SAMPLER_VIEW)) {
    receipt("measure-d3d12-resolve", E_NOTIMPL, s->nr_samples, s->width0 | (s->height0 << 16), static_cast<UINT>(view));
    return E_NOTIMPL;
  }
  struct pipe_blit_info blit = {};
  blit.dst.resource = d;
  blit.dst.level = dst_level;
  blit.dst.format = view;
  blit.dst.box.x = blit.dst.box.y = 0;
  blit.dst.box.z = static_cast<int16_t>(dst_layer);
  blit.dst.box.width = static_cast<int>(s->width0);
  blit.dst.box.height = static_cast<int>(s->height0);
  blit.dst.box.depth = 1;
  blit.src.resource = s;
  blit.src.level = 0;
  blit.src.format = view;
  blit.src.box = blit.dst.box;
  blit.src.box.z = static_cast<int16_t>(src_layer);
  if (region) {
    blit.dst.box.x = static_cast<int>(region->DstX);
    blit.dst.box.y = static_cast<int>(region->DstY);
    blit.src.box.x = static_cast<int>(region->SrcX);
    blit.src.box.y = static_cast<int>(region->SrcY);
    blit.src.box.width = blit.dst.box.width = static_cast<int>(region->Width);
    blit.src.box.height = blit.dst.box.height = static_cast<int>(region->Height);
  }
  blit.mask = PIPE_MASK_RGBA;
  blit.filter = PIPE_TEX_FILTER_NEAREST;
  if (kind == AgxD3d12ResolveAverage) {
    owner->Context->blit(owner->Context, &blit);
  } else {
    void *fs = resolve_shader(owner, view, s, kind == AgxD3d12ResolveMax);
    if (!fs) return E_OUTOFMEMORY;
    if (!AgxWin32AsahiBlitWithShader(owner->Context, &blit, fs))
      return AgxWin32AsahiContextFaulted(owner->Context) ? owner_failure(owner, DXGI_ERROR_DEVICE_HUNG) : E_NOTIMPL;
  }
  ++owner->PendingCopies;
  receipt("measure-d3d12-resolve", S_OK, s->nr_samples, s->width0 | (s->height0 << 16), static_cast<UINT>(view));
  return S_OK;
}

/* C6f: the D3D10 frontend's ClearDepthStencilView (OutputMerger.cpp) */
extern "C" HRESULT AgxD3d12OwnerClearDepthStencil(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *texture,
                                                  DXGI_FORMAT view_format, unsigned level, unsigned first_layer,
                                                  unsigned layers, unsigned flags, float depth, unsigned stencil,
                                                  const RECT *rects, unsigned rect_count) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !texture || !texture->Resource || !layers || !(flags & 3u)) return E_INVALIDARG;
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(texture->Resource);
  const enum pipe_format format = FormatTranslate(view_format, TRUE);
  const struct util_format_description *desc = format != PIPE_FORMAT_NONE ? util_format_description(format) : NULL;
  if (!desc || desc->colorspace != UTIL_FORMAT_COLORSPACE_ZS || level > resource->last_level ||
      first_layer >= resource->array_size || layers > resource->array_size - first_layer)
    return E_INVALIDARG;
  /* stencil only where the format has it; D3D clamps depth to [0, 1] */
  const bool has_stencil = desc->swizzle[1] != PIPE_SWIZZLE_NONE;
  const unsigned buffers = ((flags & 1u) ? PIPE_CLEAR_DEPTH : 0u) | ((flags & 2u) && has_stencil ? PIPE_CLEAR_STENCIL : 0u);
  if (!buffers) return S_OK;
  const double z = !(depth >= 0.0f) ? 0.0 : depth > 1.0f ? 1.0 : depth;
  struct pipe_surface surface = {};
  surface.format = format;
  surface.level = level;
  surface.first_layer = static_cast<uint16_t>(first_layer);
  surface.last_layer = static_cast<uint16_t>(first_layer + layers - 1);
  surface.texture = resource;
  union pipe_color_union none = {};
  return clear_view_layers(owner, surface, true, buffers, &none, z, stencil, rects, rect_count) ? S_OK : E_FAIL;
}

/* rc76: the colour clear_view_layers clears a view of Format with: the
 * FLOAT[4] converted as AgxD3d12OwnerClearRenderTarget converts it (C57). */
static union pipe_color_union clear_color_value(DXGI_FORMAT format, const float color[4]) {
  const int integer = clear_integer_kind(format);
  union pipe_color_union value = {};
  for (unsigned i = 0; i < 4; ++i) {
    const float f = color[i];
    if (integer > 0)
      value.ui[i] = !(f > 0.0f) ? 0u : f >= 4294967295.0f ? 0xffffffffu : static_cast<uint32_t>(f);
    else if (integer < 0)
      value.i[i] = !(f == f) ? 0 : f <= -2147483648.0f ? INT32_MIN : f >= 2147483647.0f ? INT32_MAX : static_cast<int32_t>(f);
    else
      value.f[i] = f;
  }
  return value;
}

/* rc76: whether Clears[0, Count), run one by one on one-layer framebuffers
 * (clear_view_layers) just before Draw, equal one pipe->clear of *Buffers
 * (*Color, *Z, *Stencil) on Draw's framebuffer Fb (built by
 * AgxD3d12OwnerDraw). Gallium's pipe->clear clears the selected buffers over
 * the whole framebuffer area, so each clear must
 * - cover its whole level (no rect, or a rect covering it, as
 *   clear_view_layers decides; a partial rect is drawn there),
 * - pass the checks of its one-layer path (else that path reports the error),
 * - be one layer of a resource that is exactly one attachment of Fb, in the
 *   draw view's format, level and layer (a second binding of the resource
 *   would store its unclear tiles over the cleared ones),
 * - have Fb's size as its level size.
 * Later clears of an attachment override earlier ones, as in order;
 * Color[n] is colour buffer n's final value (rc76b: each attachment keeps
 * its own, AgxWin32AsahiSetFastClearColor). Stencil without depth is
 * AGX_D3D12_ABSORB_STENCIL with *Buffers and *Stencil valid: the caller
 * decides (STENCIL-CLEAR-JOIN, agx_win32_pass_join.h). Returns AGX_D3D12_ABSORB_OK or the first reason
 * against. */
static unsigned clear_absorb_plan(const AGX_D3D12_DRAW *draw, const struct pipe_framebuffer_state *fb,
                                  const AGX_D3D12_DRAW_CLEAR *clears, unsigned count, unsigned *buffers,
                                  union pipe_color_union color[PIPE_MAX_COLOR_BUFS], double *z, unsigned *stencil) {
  union pipe_color_union *value = color;
  unsigned colors = 0, zs = 0;
  *buffers = 0;
  *z = 0.0;
  *stencil = 0;
  memset(color, 0, PIPE_MAX_COLOR_BUFS * sizeof(*color));
  for (unsigned k = 0; k < count; ++k) {
    const AGX_D3D12_DRAW_CLEAR &c = clears[k];
    const struct pipe_resource *resource =
        c.Texture ? static_cast<const struct pipe_resource *>(c.Texture->Resource) : NULL;
    if (!resource || c.Layers != 1 || c.Level > resource->last_level ||
        c.FirstLayer >= texture_layer_extent(resource, c.Level))
      return AGX_D3D12_ABSORB_ATTACHMENT;
    const unsigned width = level_extent(resource->width0, c.Level), height = level_extent(resource->height0, c.Level);
    bool whole = !c.RectCount;
    for (unsigned r = 0; r < c.RectCount && !whole; ++r)
      whole = c.Rects && c.Rects[r].left <= 0 && c.Rects[r].top <= 0 &&
              c.Rects[r].right >= static_cast<LONG>(width) && c.Rects[r].bottom >= static_cast<LONG>(height);
    if (!whole) return AGX_D3D12_ABSORB_RECT;
    if (fb->width != width || fb->height != height) return AGX_D3D12_ABSORB_EXTENT;
    unsigned uses = fb->zsbuf.texture == resource ? 1u : 0u, slot = PIPE_MAX_COLOR_BUFS;
    for (unsigned i = 0; i < fb->nr_cbufs && i < PIPE_MAX_COLOR_BUFS; ++i)
      if (fb->cbufs[i].texture == resource) {
        ++uses;
        slot = i;
      }
    if (uses != 1) return AGX_D3D12_ABSORB_ATTACHMENT;
    if (!c.Depth) {
      if (slot >= draw->NumRtvs || !draw->Rtv[slot].Texture || draw->Rtv[slot].Format != c.Format ||
          draw->Rtv[slot].Level != c.Level || draw->Rtv[slot].FirstLayer != c.FirstLayer || draw->Rtv[slot].Layers != 1 ||
          FormatTranslate(c.Format, FALSE) == PIPE_FORMAT_NONE)
        return AGX_D3D12_ABSORB_ATTACHMENT;
      value[slot] = clear_color_value(c.Format, c.Color);
      colors |= PIPE_CLEAR_COLOR0 << slot;
      continue;
    }
    const enum pipe_format format = FormatTranslate(c.Format, TRUE);
    const struct util_format_description *desc = format != PIPE_FORMAT_NONE ? util_format_description(format) : NULL;
    if (fb->zsbuf.texture != resource || !draw->Dsv.Texture || draw->Dsv.Format != c.Format ||
        draw->Dsv.Level != c.Level || draw->Dsv.FirstLayer != c.FirstLayer || draw->Dsv.Layers != 1 ||
        c.FirstLayer >= resource->array_size || !(c.Flags & 3u) || !desc ||
        desc->colorspace != UTIL_FORMAT_COLORSPACE_ZS)
      return AGX_D3D12_ABSORB_ATTACHMENT;
    if (c.Flags & 1u) {
      zs |= PIPE_CLEAR_DEPTH;
      *z = !(c.DepthValue >= 0.0f) ? 0.0 : c.DepthValue > 1.0f ? 1.0 : c.DepthValue;
    }
    if ((c.Flags & 2u) && desc->swizzle[1] != PIPE_SWIZZLE_NONE) {
      zs |= PIPE_CLEAR_STENCIL;
      *stencil = c.Stencil;
    }
  }
  *buffers = colors | zs;
  if ((zs & PIPE_CLEAR_STENCIL) && !(zs & PIPE_CLEAR_DEPTH)) return AGX_D3D12_ABSORB_STENCIL;
  return AGX_D3D12_ABSORB_OK;
}

/* rc76: the clears on their own one-layer framebuffers, in order; the first
 * failure ends them as it ends a replay */
static HRESULT run_draw_clears(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW_CLEAR *clears, unsigned count) {
  for (unsigned k = 0; k < count; ++k) {
    const AGX_D3D12_DRAW_CLEAR &c = clears[k];
    const HRESULT hr = c.Depth ? AgxD3d12OwnerClearDepthStencil(owner, c.Texture, c.Format, c.Level, c.FirstLayer,
                                                                c.Layers, c.Flags, c.DepthValue, c.Stencil, c.Rects,
                                                                c.RectCount)
                               : AgxD3d12OwnerClearRenderTarget(owner, c.Texture, c.Format, c.Level, c.FirstLayer,
                                                                c.Layers, c.Color, c.Rects, c.RectCount);
    if (FAILED(hr)) return hr;
  }
  return S_OK;
}

/* rc76: called by AgxD3d12OwnerDraw once Fb is bound; consumes the pending
 * clears. A fast clear only: agx_clear draws a u_blitter quad for buffers
 * its batch already drew or loaded, which the one-layer path never needs.
 * rc76b (EXP2006: GravityMark's four G-buffer clears differ in colour, so
 * they and the depth clear fell back): one pipe->clear takes one colour, so
 * every colour buffer whose own value differs gets it in its batch slot
 * before anything draws (the colour agx_clear uploads, read only when the
 * batch is flushed). */
static HRESULT draw_absorb_clears(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw,
                                  const struct pipe_framebuffer_state *fb) {
  const AGX_D3D12_DRAW_CLEAR *clears = owner->DrawClears;
  const unsigned count = owner->DrawClearCount;
  struct pipe_context *pipe = owner->Context;
  owner->DrawClears = NULL;
  unsigned buffers = 0, stencil = 0;
  double z = 0.0;
  union pipe_color_union color[PIPE_MAX_COLOR_BUFS] = {};
  unsigned reason = clear_absorb_plan(draw, fb, clears, count, &buffers, color, &z, &stencil);
  const bool stencil_only = reason == AGX_D3D12_ABSORB_STENCIL;
  if (reason == AGX_D3D12_ABSORB_STENCIL && AgxWin32AsahiStencilClearJoins()) reason = AGX_D3D12_ABSORB_OK;
  if (reason == AGX_D3D12_ABSORB_OK && buffers && !AgxWin32AsahiClearIsFast(pipe, buffers))
    reason = AGX_D3D12_ABSORB_BUSY;
  owner->DrawClearReason = reason;
  if (reason == AGX_D3D12_ABSORB_OK) {
    unsigned first = 0;
    while (first < PIPE_MAX_COLOR_BUFS && !(buffers & (PIPE_CLEAR_COLOR0 << first))) ++first;
    const union pipe_color_union *shared = first < PIPE_MAX_COLOR_BUFS ? &color[first] : &color[0];
    if (buffers) pipe->clear(pipe, buffers, 0xffffffffu, 0xff, NULL, shared, z, stencil);
    if (stencil_only) AgxWin32AsahiStencilClearNote(pipe);
    for (unsigned rt = first + 1; rt < PIPE_MAX_COLOR_BUFS; ++rt)
      if ((buffers & (PIPE_CLEAR_COLOR0 << rt)) && memcmp(&color[rt], shared, sizeof(*shared)) &&
          !AgxWin32AsahiSetFastClearColor(pipe, rt, &color[rt]))
        return E_FAIL;
    owner->DrawClearsAbsorbed = count;
    return S_OK;
  }
  /* the one-layer framebuffers replace the draw's (DrawFramebufferValid
   * false): AgxD3d12OwnerDraw binds it again */
  return run_draw_clears(owner, clears, count);
}

/* Maps the texture box and the buffer range; the maps synchronise with work
 * already recorded on the context, so the copy keeps replay order. */
static bool reserved_texture(struct pipe_resource *texture) {
  AGX_D3D12_RESERVED_TILING tiling = {};
  return texture->target != PIPE_BUFFER &&
         AgxWin32AsahiReservedTextureTiling(texture, &tiling.StandardMips, tiling.TilesX, tiling.TilesY,
                                            &tiling.PackedTiles);
}

/* C53 T2D: a reserved texture has no CPU mapping. Its region goes through a
 * committed texture of the region's size: GPU copy out, CPU copy, or CPU
 * copy, GPU copy in; each submitted and waited for before the staging
 * texture is released. */
static HRESULT copy_reserved_texture(AGX_D3D12_OWNER *owner, const AGX_D3D12_TEXTURE_COPY *copy) {
  struct pipe_context *pipe = owner->Context;
  struct pipe_resource *texture = static_cast<struct pipe_resource *>(copy->Texture->Resource);
  if (copy->Level > texture->last_level || copy->Layer >= texture->array_size ||
      copy->Depth > texture->array_size - copy->Layer)
    return E_INVALIDARG;
  const unsigned level_w = level_extent(texture->width0, copy->Level), level_h = level_extent(texture->height0, copy->Level);
  if (copy->X >= level_w || copy->Y >= level_h) return E_INVALIDARG;
  struct pipe_resource templ = {};
  templ.target = copy->Depth > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
  templ.format = texture->format;
  templ.width0 = copy->Width < level_w - copy->X ? copy->Width : level_w - copy->X;
  templ.height0 = static_cast<uint16_t>(copy->Height < level_h - copy->Y ? copy->Height : level_h - copy->Y);
  templ.depth0 = 1;
  templ.array_size = static_cast<uint16_t>(copy->Depth);
  templ.usage = PIPE_USAGE_DEFAULT;
  templ.bind = PIPE_BIND_SAMPLER_VIEW;
  struct pipe_resource *staging = owner->Screen->resource_create(owner->Screen, &templ);
  owner_watch_resource(owner,staging,2u);
  if (!staging) return E_OUTOFMEMORY;
  AGX_D3D12_BUFFER staged = {};
  staged.Resource = staging;
  AGX_D3D12_TEXTURE_COPY cpu = *copy;
  cpu.Texture = &staged;
  cpu.Level = cpu.Layer = cpu.X = cpu.Y = 0;
  struct pipe_box box = {};
  box.width = static_cast<int>(templ.width0);
  box.height = static_cast<int>(templ.height0);
  box.depth = static_cast<int16_t>(copy->Depth);
  HRESULT hr = S_OK;
  if (copy->ToBuffer) {
    box.x = static_cast<int>(copy->X);
    box.y = static_cast<int>(copy->Y);
    box.z = static_cast<int16_t>(copy->Layer);
    pipe->resource_copy_region(pipe, staging, 0, 0, 0, 0, texture, copy->Level, &box);
    ++owner->PendingCopies;
    hr = AgxD3d12OwnerSubmitAndWait(owner);
    if (SUCCEEDED(hr)) hr = AgxD3d12OwnerCopyTexture(owner, &cpu);
  } else {
    hr = AgxD3d12OwnerCopyTexture(owner, &cpu);
    if (SUCCEEDED(hr)) {
      pipe->resource_copy_region(pipe, texture, copy->Level, copy->X, copy->Y, copy->Layer, staging, 0, &box);
      ++owner->PendingCopies;
      hr = AgxD3d12OwnerSubmitAndWait(owner);
    }
  }
  AgxWin32AsahiResourceRelease(&staging);
  return hr;
}

/* C70: whether Asahi keeps this texture losslessly compressed -- a CPU map
 * of it allocates a staging texture (agx_transfer_map staging_blit) */
static bool compressed_texture(AGX_D3D12_OWNER *owner, struct pipe_resource *texture) {
  AGX_WIN32_ASAHI_RESOURCE_LAYOUT layout = {};
  return texture->target != PIPE_BUFFER && texture->nr_samples <= 1 &&
         AgxWin32AsahiQueryResourceLayout(owner->Screen, texture, NULL, 0, &layout) &&
         (layout.Flags & AGX_WIN32_ASAHI_LAYOUT_COMPRESSED) != 0u;
}

/* RC85 (EXP2014/EXP2015 GravityMark FHD first frame: 1301-1543 staged
 * uploads, 1.5-3.9 s of TransferMap waits): the staging map of the next
 * upload finds the previous upload's GPU copy still reading the staging, so
 * Asahi agx_prepare_for_map shadows it with a copy (agx_shadow needs_copy:
 * a new BO plus a CPU copy of the whole staging, perf "Shadowing N bytes on
 * the CPU", up to MAX_SHADOW_BYTES = 6 MiB each), and the copy dirties the
 * whole new BO for the copy escape. An upload reads back only the box it has
 * just written, so the old contents are dead: map with
 * PIPE_MAP_DISCARD_WHOLE_RESOURCE (agx_shadow without a copy). Above Asahi's
 * copy bound keep the plain map (a busy map then waits instead of creating
 * a staging-sized BO per upload). APPLE_AGX_D3D12_STAGED_DISCARD=0 restores
 * the plain map for A/B; measure-d3d12-staged-upload values 4 and 5 carry
 * the discard flag and the staging KiB. */
static bool staged_upload_discard(unsigned long long staging_bytes) {
  const unsigned long long copy_shadow_limit = 6ull * 1024u * 1024u; /* agx_pipe.c MAX_SHADOW_BYTES */
  static volatile LONG state; /* 0 unread, 1 on, 2 off */
  LONG value = state;
  if (!value) {
    char flag[2] = {};
    value = GetEnvironmentVariableA("APPLE_AGX_D3D12_STAGED_DISCARD", flag, sizeof(flag)) == 1 && flag[0] == '0' ? 2 : 1;
    InterlockedExchange(&state, value);
  }
  return value == 1 && staging_bytes && staging_bytes <= copy_shadow_limit;
}
/* rc103 (EXP2037a GravityMark FHD 100k, frame 2->3: 1194 staged uploads,
 * 1262 submissions, 1.9 s): a CopyTextureRegion that fills a whole level of
 * a GPU-only (UNMAPPABLE) texture skips the staging blit, whose render pass
 * flushed the previous level's batch ("Flush writer due to: Blit"). The level
 * is tiled on the CPU with Asahi's ail_tile into the cached scratch, copied
 * to a span of the level ring (a persistent CPU-visible buffer, see
 * agx_d3d12_level_ring.h) and copied into the level by one compute copy on
 * the context's compute batch, which then stays the texture's only writer.
 * S_FALSE: not taken, nothing recorded, the caller blits. Lossless-compressed,
 * shared, linear, depth/stencil, multisampled and partial-level uploads keep
 * the blit (AgxWin32AsahiLevelUploadBytes). Receipt measure-d3d12-level-upload
 * {width | height << 16, level | layer << 16, level KiB, ring offset KiB,
 * ring drains}. */
static bool level_upload_enabled() {
  static volatile LONG state; /* 0 unread, 1 on, 2 off */
  LONG value = state;
  if (!value) {
    char flag[2] = {};
    const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_LEVEL_UPLOAD", flag, sizeof(flag));
    value = AgxD3d12LevelUploadEnabled(flag, length) ? 1 : 2;
    InterlockedExchange(&state, value);
  }
  return value == 1;
}

/* rc113 (EXP2058a: the scored stall's 306 whole-level uploads, 208 MiB,
 * took 3.4 s of CPU, about 60 MB/s): the source is the app's UPLOAD heap,
 * mapped write-combined, and ail_tile reads it in small scattered accesses,
 * each an uncached load. One sequential memcpy of the mapped span into a
 * cached heap buffer first, then ail_tile from there.
 * APPLE_AGX_D3D12_LEVEL_STAGE_READ=0 tiles from the mapping as before. */
static bool level_stage_read_enabled() {
  static volatile LONG state; /* 0 unread, 1 on, 2 off */
  LONG value = state;
  if (!value) {
    char flag[2] = {};
    const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_LEVEL_STAGE_READ", flag, sizeof(flag));
    value = length == 1 && flag[0] == '0' ? 2 : 1;
    InterlockedExchange(&state, value);
  }
  return value == 1;
}

/* staging blits (level_upload declined) keep their own measure-d3d12-staged-upload receipt */

static HRESULT level_upload(AGX_D3D12_OWNER *owner, const AGX_D3D12_TEXTURE_COPY *copy, struct pipe_resource *texture,
                            struct pipe_resource *buffer, const struct pipe_box &tbox, const struct pipe_box &bbox) {
  struct pipe_context *pipe = owner->Context;
  if (owner->LevelRingFailed || copy->ToBuffer || copy->Depth != 1 || tbox.x || tbox.y || tbox.depth != 1 ||
      tbox.width <= 0 || tbox.height <= 0 || !(texture->flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) ||
      (texture->bind & PIPE_BIND_SHARED) || !level_upload_enabled())
    return S_FALSE;
  const unsigned long long bytes = AgxWin32AsahiLevelUploadBytes(texture, copy->Level, copy->Layer,
                                                                 static_cast<unsigned>(tbox.width),
                                                                 static_cast<unsigned>(tbox.height));
  /* LVL-GPU begin: the GPU tiling dispatch from the canonical-mapped upload buffer, before any ring / scratch / map work */
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (bytes && level_gpu_enabled()) {
    AGX_WIN32_RELOC_ALLOCATION identity = {};
    if (AgxWin32AsahiResourceIdentity(buffer, &identity) && identity.Token &&
        AdmissionUmdGpuvaCanonicalMapped(&owner->Runtime, identity.Token) &&
        AgxWin32AsahiTileToLevel(pipe, texture, copy->Level, copy->Layer, buffer,
                                 static_cast<unsigned long long>(bbox.x), copy->Pitch)) {
      ++owner->PendingCopies;
      ++owner->LevelUploads;
      ++owner->LevelPath[AGX_D3D12_LEVEL_PATH_GPU];
      owner->LevelPath[AGX_D3D12_LEVEL_PATH_GPU_KIB] += static_cast<UINT>(bytes >> 10);
      /* the rc103 receipt; ring offset ~0u marks the GPU path */
      receipt("measure-d3d12-level-upload", S_OK, static_cast<UINT>(tbox.width) | (static_cast<UINT>(tbox.height) << 16),
              copy->Level | (copy->Layer << 16), static_cast<UINT>(bytes >> 10), ~0u, owner->LevelRingDrains);
      return S_OK;
    }
    ++owner->LevelPath[AGX_D3D12_LEVEL_PATH_REFUSED];
  }
#endif
  /* LVL-GPU end */
  unsigned long long offset = 0ull;
  const int place = bytes ? AgxD3d12LevelRingPlace(AGX_D3D12_LEVEL_RING_BYTES, owner->LevelRingUsed, bytes, &offset) : -1;
  if (place < 0) return S_FALSE;
  if (!owner->LevelRing.Resource) {
    if (FAILED(AgxD3d12OwnerCreateBuffer(owner, AGX_D3D12_LEVEL_RING_BYTES, TRUE, &owner->LevelRing)) ||
        !owner->LevelRing.Cpu) {
      if (owner->LevelRing.Resource) AgxD3d12OwnerDestroyBuffer(owner, &owner->LevelRing);
      memset(&owner->LevelRing, 0, sizeof(owner->LevelRing));
      owner->LevelRingFailed = true;
      receipt("measure-d3d12-level-upload", E_OUTOFMEMORY, 0u, 0u, 0u, 0u, 0u);
      return S_FALSE;
    }
#ifdef APPLE_AGX_GPUVA_WINSYS
    /* Not an RC65 upload target: a snapshot of its dirty pages at an Execute
     * start would defer later stores to the span a copy of the same
     * submission reads (transfer_held skips UploadRingPending slots). Its
     * stores reach canonical storage by the submission that reads them. */
    remove_upload_target(owner, static_cast<struct pipe_resource *>(owner->LevelRing.Resource));
#endif
    owner->LevelRingUsed = 0ull;
    offset = 0ull;
  }
  if (owner->LevelScratchBytes < bytes) {
    void *scratch = HeapAlloc(GetProcessHeap(), 0, static_cast<SIZE_T>(bytes));
    if (!scratch) return S_FALSE;
    if (owner->LevelScratch) HeapFree(GetProcessHeap(), 0, owner->LevelScratch);
    owner->LevelScratch = scratch;
    owner->LevelScratchBytes = bytes;
  }
  struct pipe_transfer *btransfer = NULL;
  void *bmap = pipe->buffer_map(pipe, buffer, 0, PIPE_MAP_READ, &bbox, &btransfer);
  if (!bmap || !btransfer) {
    if (btransfer) pipe->buffer_unmap(pipe, btransfer);
    AgxD3d12OwnerRecordError(owner, DXGI_ERROR_DEVICE_HUNG);
    return DXGI_ERROR_DEVICE_HUNG;
  }
  const void *linear = bmap;
  const unsigned long long span = bbox.width > 0 ? static_cast<unsigned long long>(bbox.width) : 0ull;
  if (span && level_stage_read_enabled()) {
    if (owner->LevelLinearBytes < span) {
      void *staged = HeapAlloc(GetProcessHeap(), 0, static_cast<SIZE_T>(span));
      if (staged) {
        if (owner->LevelLinear) HeapFree(GetProcessHeap(), 0, owner->LevelLinear);
        owner->LevelLinear = staged;
        owner->LevelLinearBytes = span;
      }
    }
    if (owner->LevelLinearBytes >= span) {
      memcpy(owner->LevelLinear, bmap, static_cast<size_t>(span));
      linear = owner->LevelLinear;
    }
  }
  const int tiled = AgxWin32AsahiTileLevel(texture, copy->Level, owner->LevelScratch, bytes, linear, copy->Pitch);
  pipe->buffer_unmap(pipe, btransfer);
  if (!tiled) return S_FALSE;
  if (place == 1) {
    /* Every span may still be read: drain all of this owner's work, then
     * reuse the ring from its start. */
    ++owner->LevelRingDrains;
    const HRESULT hr = AgxD3d12OwnerSubmitAndWait(owner);
    if (FAILED(hr)) return hr;
    owner->LevelRingUsed = 0ull;
    offset = 0ull;
  }
  memcpy(static_cast<unsigned char *>(owner->LevelRing.Cpu) + static_cast<size_t>(offset), owner->LevelScratch,
         static_cast<size_t>(bytes));
  MemoryBarrier();
  if (!AgxWin32AsahiCopyToLevel(pipe, texture, copy->Level, copy->Layer,
                                static_cast<struct pipe_resource *>(owner->LevelRing.Resource), offset, bytes))
    return S_FALSE; /* nothing reads the span: it is reused as free */
  owner->LevelRingUsed = AgxD3d12LevelRingAdvance(offset, bytes);
  ++owner->PendingCopies;
  ++owner->LevelUploads;
  receipt("measure-d3d12-level-upload", S_OK, static_cast<UINT>(tbox.width) | (static_cast<UINT>(tbox.height) << 16),
          copy->Level | (copy->Layer << 16), static_cast<UINT>(bytes >> 10), static_cast<UINT>(offset >> 10),
          owner->LevelRingDrains);
  return S_OK;
}

/* C70/C77: buffer -> compressed or shared texture through the owner's cached linear
 * staging texture: CPU copy into the staging map (linear: no allocation),
 * then a GPU copy into the level. The staging map waits for the previous
 * upload's GPU read (RC85: or discards the staging, see above); the region
 * copy is recorded in replay order. */
static HRESULT staged_upload(AGX_D3D12_OWNER *owner, const AGX_D3D12_TEXTURE_COPY *copy, struct pipe_resource *texture,
                             struct pipe_resource *buffer, const struct pipe_box &tbox, const struct pipe_box &bbox,
                             unsigned rows, unsigned long long row, const COPY_PLANE *plane = NULL) {
  /* rc103: a whole GPU-only level takes one compute copy instead */
  const HRESULT level = plane ? S_FALSE : level_upload(owner, copy, texture, buffer, tbox, bbox);
  if (level != S_FALSE) return level;
  struct pipe_context *pipe = owner->Context;
  const enum pipe_format raw = plane ? PIPE_FORMAT_NONE : bc_staging_format(texture->format);
  const enum pipe_format stage_format = plane ? plane->Format : raw == PIPE_FORMAT_NONE ? texture->format : raw;
  struct pipe_box sbox = tbox;
  sbox.x = sbox.y = sbox.z = 0;
  if (raw != PIPE_FORMAT_NONE) {
    sbox.width = (tbox.width + 3) / 4;
    sbox.height = (tbox.height + 3) / 4;
  }
  struct pipe_resource *staging = owner->UploadStaging;
  if (staging && (staging->format != stage_format || staging->width0 < static_cast<unsigned>(sbox.width) ||
                  staging->height0 < static_cast<unsigned>(sbox.height)))
    AgxWin32AsahiResourceRelease(&owner->UploadStaging);
  if (!owner->UploadStaging) {
    struct pipe_resource templ = {};
    templ.target = PIPE_TEXTURE_2D;
    templ.format = stage_format;
    templ.width0 = static_cast<unsigned>(sbox.width) > 256u ? static_cast<unsigned>(sbox.width) : 256u;
    templ.height0 = static_cast<uint16_t>(sbox.height > 256 ? sbox.height : 256);
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.usage = PIPE_USAGE_STAGING; /* linear: mapped without a staging blit of its own */
    templ.bind = PIPE_BIND_SAMPLER_VIEW;
    owner->UploadStaging = owner->Screen->resource_create(owner->Screen, &templ);
    owner_watch_resource(owner,owner->UploadStaging,3u);
    if (!owner->UploadStaging) return E_OUTOFMEMORY;
  }
  staging = owner->UploadStaging;
  owner_watch_resource(owner,texture,5u);
  owner_watch_resource(owner,staging,6u);
  owner_watch_resource(owner,buffer,7u);

  struct pipe_transfer *stransfer = NULL, *btransfer = NULL;
  unsigned staging_bw = 0, staging_bh = 0; /* uncompressed: 1 x 1 blocks */
  const unsigned long long staging_bytes = static_cast<unsigned long long>(staging->width0) * staging->height0 *
                                           texture_block(staging->format, &staging_bw, &staging_bh);
  const bool discard = staged_upload_discard(staging_bytes);
  void *smap = pipe->texture_map(pipe, staging, 0, PIPE_MAP_WRITE | (discard ? PIPE_MAP_DISCARD_WHOLE_RESOURCE : 0u),
                                 &sbox, &stransfer);
  void *bmap = smap ? pipe->buffer_map(pipe, buffer, 0, PIPE_MAP_READ, &bbox, &btransfer) : NULL;
  HRESULT hr = smap && stransfer && bmap && btransfer ? S_OK : DXGI_ERROR_DEVICE_HUNG;
  for (unsigned y = 0; SUCCEEDED(hr) && y < rows; ++y) {
    unsigned char *to = static_cast<unsigned char *>(smap) + static_cast<size_t>(y) * stransfer->stride;
    const unsigned char *from = static_cast<unsigned char *>(bmap) + static_cast<size_t>(y) * copy->Pitch;
    if (plane && plane->Unorm24) depth24_from_buffer(to, from, static_cast<unsigned>(row / 4u));
    else memcpy(to, from, static_cast<size_t>(row));
  }
  if (btransfer) pipe->buffer_unmap(pipe, btransfer);
  if (stransfer) pipe->texture_unmap(pipe, stransfer);
  if (SUCCEEDED(hr)) {
    if (plane) gpu_copy_plane(pipe, texture, copy->Level, tbox, staging, 0, sbox, stage_format, PIPE_MASK_RGBA);
    else if (raw != PIPE_FORMAT_NONE) gpu_copy_blocks(pipe, texture, copy->Level, tbox, staging, 0, sbox);
    else pipe->resource_copy_region(pipe, texture, copy->Level, tbox.x, tbox.y, tbox.z, staging, 0, &sbox);
    ++owner->PendingCopies;
  }
  AgxD3d12OwnerRecordError(owner, hr);
  receipt("measure-d3d12-staged-upload", hr, copy->Width | (copy->Height << 16), copy->Level,
          staging->width0 | (staging->height0 << 16), discard ? 1u : 0u, static_cast<UINT>(staging_bytes >> 10));
  return hr;
}

/* C80 (EXP1899N): an imported presentation surface (PIPE_BIND_SHARED,
 * AgxWin32AsahiImportLinearColor32) is GPU-local with no CPU-visible
 * allocation, so a CPU map of it is served by the UMD's Direct shadow:
 * the whole surface downloaded through the copy escape and, at the next
 * submission, hashed for the upload. A window readback each frame (a
 * 511x399 surface: 13 escapes) paid that per frame. Read it instead by a GPU
 * copy into the owner's linear staging texture (a CPU-visible allocation
 * the GPU writes directly); its map waits for that copy. */
static HRESULT staged_download(AGX_D3D12_OWNER *owner, const AGX_D3D12_TEXTURE_COPY *copy, struct pipe_resource *texture,
                               struct pipe_resource *buffer, const struct pipe_box &tbox, const struct pipe_box &bbox,
                               unsigned rows, unsigned long long row, const COPY_PLANE *plane = NULL) {
  struct pipe_context *pipe = owner->Context;
  const enum pipe_format raw = plane ? PIPE_FORMAT_NONE : bc_staging_format(texture->format);
  const enum pipe_format stage_format = plane ? plane->Format : raw == PIPE_FORMAT_NONE ? texture->format : raw;
  struct pipe_box sbox = tbox;
  sbox.x = sbox.y = sbox.z = 0;
  if (raw != PIPE_FORMAT_NONE) {
    sbox.width = (tbox.width + 3) / 4;
    sbox.height = (tbox.height + 3) / 4;
  }
  struct pipe_resource *staging = owner->DownloadStaging;
  if (staging && (staging->format != stage_format || staging->width0 < static_cast<unsigned>(sbox.width) ||
                  staging->height0 < static_cast<unsigned>(sbox.height)))
    AgxWin32AsahiResourceRelease(&owner->DownloadStaging);
  if (!owner->DownloadStaging) {
    struct pipe_resource templ = {};
    templ.target = PIPE_TEXTURE_2D;
    templ.format = stage_format;
    templ.width0 = static_cast<unsigned>(sbox.width) > 256u ? static_cast<unsigned>(sbox.width) : 256u;
    templ.height0 = static_cast<uint16_t>(sbox.height > 256 ? sbox.height : 256);
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.usage = PIPE_USAGE_STAGING; /* linear: mapped without a staging blit of its own */
    templ.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW; /* the copy is a blit into it */
    owner->DownloadStaging = owner->Screen->resource_create(owner->Screen, &templ);
    owner_watch_resource(owner,owner->DownloadStaging,4u);
    if (!owner->DownloadStaging) return E_OUTOFMEMORY;
  }
  staging = owner->DownloadStaging;
  if (plane) gpu_copy_plane(pipe, staging, 0, sbox, texture, copy->Level, tbox, stage_format, PIPE_MASK_RGBA);
  else if (raw != PIPE_FORMAT_NONE) gpu_copy_blocks(pipe, staging, 0, sbox, texture, copy->Level, tbox);
  else pipe->resource_copy_region(pipe, staging, 0, 0, 0, 0, texture, copy->Level, &tbox);

  struct pipe_transfer *stransfer = NULL, *btransfer = NULL;
  void *smap = pipe->texture_map(pipe, staging, 0, PIPE_MAP_READ, &sbox, &stransfer);
  void *bmap = smap ? pipe->buffer_map(pipe, buffer, 0, PIPE_MAP_WRITE, &bbox, &btransfer) : NULL;
  HRESULT hr = smap && stransfer && bmap && btransfer ? S_OK : DXGI_ERROR_DEVICE_HUNG;
  for (unsigned y = 0; SUCCEEDED(hr) && y < rows; ++y) {
    unsigned char *to = static_cast<unsigned char *>(bmap) + static_cast<size_t>(y) * copy->Pitch;
    const unsigned char *from = static_cast<unsigned char *>(smap) + static_cast<size_t>(y) * stransfer->stride;
    if (plane && plane->Unorm24) depth24_to_buffer(to, from, static_cast<unsigned>(row / 4u));
    else memcpy(to, from, static_cast<size_t>(row));
  }
  if (btransfer) pipe->buffer_unmap(pipe, btransfer);
  if (stransfer) pipe->texture_unmap(pipe, stransfer);
  AgxD3d12OwnerRecordError(owner, hr);
  receipt("measure-d3d12-staged-download", hr, copy->Width | (copy->Height << 16), copy->Level,
          staging->width0 | (staging->height0 << 16));
  return hr;
}

/* no byte of the copy's buffer side lies at or after this: Height rows (a block row is at most one per texel row) of
 * every slice, one pitch each */
static unsigned long long texture_copy_end(const AGX_D3D12_TEXTURE_COPY *copy) {
  const unsigned long long slice = static_cast<unsigned long long>(copy->Pitch) * copy->Height;
  return copy->Offset + (copy->Depth > 1 ? (copy->Depth - 1ull) * copy->SlicePitch : 0ull) + slice;
}
extern "C" HRESULT AgxD3d12OwnerCopyTexture(AGX_D3D12_OWNER *owner, const AGX_D3D12_TEXTURE_COPY *copy) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !copy || !copy->Texture || !copy->Texture->Resource || !copy->Buffer ||
      !copy->Buffer->Resource || !copy->Width || !copy->Height || !copy->Depth)
    return E_INVALIDARG;
  struct pipe_context *pipe = owner->Context;
  struct pipe_resource *texture = static_cast<struct pipe_resource *>(copy->Texture->Resource);
#if defined(AGX_D3D12_OWNER_OV3)
  /* before every path below; the rows are not checked yet, so to the last byte they may reach */
  owner_occlusion_order(owner, copy->Buffer->Resource, copy->Offset, texture_copy_end(copy), kResolveDrainUse);
#endif
  if (reserved_texture(texture)) return copy_reserved_texture(owner, copy);
  struct pipe_resource *buffer = static_cast<struct pipe_resource *>(copy->Buffer->Resource);
  /* a depth/stencil texture is copied plane by plane: mapped whole, the
   * texels of a combined one hold both */
  const bool planar = depth_texture(texture->format);
  COPY_PLANE plane = {};
  if (planar ? !copy_plane(texture, copy->Plane, &plane) || copy->Depth != 1 : copy->Plane != 0u) return E_INVALIDARG;
  if (planar) texture = plane.Resource;
  unsigned bw = 0, bh = 0;
  const unsigned block = texture_block(planar ? plane.Format : texture->format, &bw, &bh);
  if (!block || texture->nr_samples > 1) return E_INVALIDARG; /* C32: samples are not CPU-addressable */
  /* buffer rows are block rows; a box may cover a level's partial edge
   * block (block-aligned footprints of small mips) */
  const unsigned rows = (copy->Height + bh - 1) / bh;
  const unsigned long long row = static_cast<unsigned long long>((copy->Width + bw - 1) / bw) * block;
  const unsigned level_w = level_extent(texture->width0, copy->Level), level_h = level_extent(texture->height0, copy->Level);
  const unsigned span_w = (level_w + bw - 1) / bw * bw, span_h = (level_h + bh - 1) / bh * bh;
  /* C21H (EXP1907): a BC volume's small mip copies through a block-aligned
   * footprint, so the volume bounds count whole blocks (span_w/span_h) */
  if(texture->target==PIPE_TEXTURE_3D && (copy->Level>texture->last_level ||
      copy->X>span_w || copy->Width>span_w-copy->X || copy->Y>span_h || copy->Height>span_h-copy->Y)) return E_INVALIDARG;
  const unsigned layers=texture_layer_extent(texture,copy->Level);
  if (copy->Level > texture->last_level || copy->X % bw || copy->Y % bh ||
      copy->X > span_w || copy->Width > span_w - copy->X || copy->Y > span_h || copy->Height > span_h - copy->Y ||
      copy->X >= level_w || copy->Y >= level_h || copy->Layer >= layers ||
      copy->Depth > layers - copy->Layer || copy->Pitch < row ||
      (copy->Depth > 1 && copy->SlicePitch < static_cast<unsigned long long>(copy->Pitch) * rows))
    return E_INVALIDARG;
  const unsigned long long span = static_cast<unsigned long long>(copy->Depth - 1) * copy->SlicePitch +
                                  static_cast<unsigned long long>(rows - 1) * copy->Pitch + row;
  if (copy->Offset > copy->Buffer->Bytes || span > copy->Buffer->Bytes - copy->Offset || copy->Buffer->Bytes > 0xffffffffull)
    return E_INVALIDARG;
  struct pipe_box tbox = {};
  tbox.x = static_cast<int>(copy->X);
  tbox.y = static_cast<int>(copy->Y);
  tbox.z = static_cast<int16_t>(copy->Layer);
  tbox.width = static_cast<int>(copy->Width < level_w - copy->X ? copy->Width : level_w - copy->X);
  tbox.height = static_cast<int>(copy->Height < level_h - copy->Y ? copy->Height : level_h - copy->Y);
  tbox.depth = static_cast<int16_t>(copy->Depth);
  struct pipe_box bbox = {};
  bbox.x = static_cast<int>(copy->Offset);
  bbox.width = static_cast<int>(span);
  bbox.height = 1;
  bbox.depth = 1;
  if (planar)
    return copy->ToBuffer ? staged_download(owner, copy, texture, buffer, tbox, bbox, rows, row, &plane)
                          : staged_upload(owner, copy, texture, buffer, tbox, bbox, rows, row, &plane);
  /* C77: a linear shared allocation's native BO map is a cached Direct
   * shadow. Gallium texture_unmap does not release that BO map, so an
   * otherwise CPU-only Execute can signal completion before publishing it.
   * Record a GPU copy into the shared allocation, covered by the normal
   * owner flush and queue fence (also preserves partial-copy neighbours). */
  /* C86 (EXP1919, T7h GPU-only placement): an UNMAPPABLE texture maps only
   * through an Asahi staging resource created per map, a new BO per
   * CopyTextureRegion (the C70 class); 2D ones take the owner's cached
   * stagings like shared allocations do */
  const bool staged_2d = (texture->target == PIPE_TEXTURE_2D ||
                          (texture->target == PIPE_TEXTURE_2D_ARRAY && bc_staging_format(texture->format) != PIPE_FORMAT_NONE)) &&
                         ((texture->bind & PIPE_BIND_SHARED) || (texture->flags & PIPE_RESOURCE_FLAG_UNMAPPABLE));
  if (!copy->ToBuffer && copy->Depth == 1 && (compressed_texture(owner, texture) || staged_2d))
    return staged_upload(owner, copy, texture, buffer, tbox, bbox, rows, row);
  if (copy->ToBuffer && copy->Depth == 1 && staged_2d)
    return staged_download(owner, copy, texture, buffer, tbox, bbox, rows, row);
  struct pipe_transfer *ttransfer = NULL, *btransfer = NULL;
  void *tmap = pipe->texture_map(pipe, texture, copy->Level, copy->ToBuffer ? PIPE_MAP_READ : PIPE_MAP_WRITE, &tbox,
                                 &ttransfer);
  void *bmap = tmap ? pipe->buffer_map(pipe, buffer, 0, copy->ToBuffer ? PIPE_MAP_WRITE : PIPE_MAP_READ, &bbox,
                                       &btransfer)
                    : NULL;
  HRESULT hr = tmap && ttransfer && bmap && btransfer ? S_OK : DXGI_ERROR_DEVICE_HUNG;
  /* TILE-CACHED: rows without gaps on both sides are one sequential read of
   * the write-combined upload heap. */
  const bool whole = SUCCEEDED(hr) && !copy->ToBuffer && copy->Depth == 1 && copy->Pitch == row &&
                     ttransfer->stride == row && AgxWin32TileCachedEnabled();
  if (whole) memcpy(tmap, bmap, static_cast<size_t>(row) * rows);
  for (unsigned z = 0; SUCCEEDED(hr) && !whole && z < copy->Depth; ++z)
    for (unsigned y = 0; y < rows; ++y) {
      unsigned char *t = static_cast<unsigned char *>(tmap) + z * ttransfer->layer_stride + y * ttransfer->stride;
      unsigned char *b = static_cast<unsigned char *>(bmap) + static_cast<size_t>(z) * copy->SlicePitch +
                         static_cast<size_t>(y) * copy->Pitch;
      if (copy->ToBuffer) memcpy(b, t, static_cast<size_t>(row));
      else memcpy(t, b, static_cast<size_t>(row));
    }
  if (btransfer) pipe->buffer_unmap(pipe, btransfer);
  if (ttransfer) pipe->texture_unmap(pipe, ttransfer);
  AgxD3d12OwnerRecordError(owner, hr);
  receipt("measure-d3d12-texture-copy", hr, copy->ToBuffer ? 1u : 0u, copy->Width | (copy->Height << 16),
          copy->Pitch);
  return hr;
}

/* C6b: graphics pipelines and draws, translated as the D3D10 frontend does
 * (OutputMerger.cpp blend/depth-stencil, Rasterizer.cpp rasterizer and
 * viewports, InputAssembly.cpp elements by input register, Draw.cpp
 * per-draw element strides). */
static unsigned blend_factor(unsigned blend) {
  switch (blend) {
  case D3D10_DDI_BLEND_ZERO: return PIPE_BLENDFACTOR_ZERO;
  case D3D10_DDI_BLEND_ONE: return PIPE_BLENDFACTOR_ONE;
  case D3D10_DDI_BLEND_SRC_COLOR: return PIPE_BLENDFACTOR_SRC_COLOR;
  case D3D10_DDI_BLEND_INV_SRC_COLOR: return PIPE_BLENDFACTOR_INV_SRC_COLOR;
  case D3D10_DDI_BLEND_SRC_ALPHA: return PIPE_BLENDFACTOR_SRC_ALPHA;
  case D3D10_DDI_BLEND_INV_SRC_ALPHA: return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
  case D3D10_DDI_BLEND_DEST_ALPHA: return PIPE_BLENDFACTOR_DST_ALPHA;
  case D3D10_DDI_BLEND_INV_DEST_ALPHA: return PIPE_BLENDFACTOR_INV_DST_ALPHA;
  case D3D10_DDI_BLEND_DEST_COLOR: return PIPE_BLENDFACTOR_DST_COLOR;
  case D3D10_DDI_BLEND_INV_DEST_COLOR: return PIPE_BLENDFACTOR_INV_DST_COLOR;
  case D3D10_DDI_BLEND_SRC_ALPHASAT: return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
  case D3D10_DDI_BLEND_BLEND_FACTOR: return PIPE_BLENDFACTOR_CONST_COLOR;
  case D3D10_DDI_BLEND_INVBLEND_FACTOR: return PIPE_BLENDFACTOR_INV_CONST_COLOR;
  case D3D10_DDI_BLEND_SRC1_COLOR: return PIPE_BLENDFACTOR_SRC1_COLOR;
  case D3D10_DDI_BLEND_INV_SRC1_COLOR: return PIPE_BLENDFACTOR_INV_SRC1_COLOR;
  case D3D10_DDI_BLEND_SRC1_ALPHA: return PIPE_BLENDFACTOR_SRC1_ALPHA;
  case D3D10_DDI_BLEND_INV_SRC1_ALPHA: return PIPE_BLENDFACTOR_INV_SRC1_ALPHA;
  default: return PIPE_BLENDFACTOR_ONE;
  }
}
static unsigned blend_op(unsigned op) {
  switch (op) {
  case D3D10_DDI_BLEND_OP_SUBTRACT: return PIPE_BLEND_SUBTRACT;
  case D3D10_DDI_BLEND_OP_REV_SUBTRACT: return PIPE_BLEND_REVERSE_SUBTRACT;
  case D3D10_DDI_BLEND_OP_MIN: return PIPE_BLEND_MIN;
  case D3D10_DDI_BLEND_OP_MAX: return PIPE_BLEND_MAX;
  default: return PIPE_BLEND_ADD;
  }
}
static unsigned comparison(unsigned func) {
  switch (func) {
  case D3D10_DDI_COMPARISON_NEVER: return PIPE_FUNC_NEVER;
  case D3D10_DDI_COMPARISON_LESS: return PIPE_FUNC_LESS;
  case D3D10_DDI_COMPARISON_EQUAL: return PIPE_FUNC_EQUAL;
  case D3D10_DDI_COMPARISON_LESS_EQUAL: return PIPE_FUNC_LEQUAL;
  case D3D10_DDI_COMPARISON_GREATER: return PIPE_FUNC_GREATER;
  case D3D10_DDI_COMPARISON_NOT_EQUAL: return PIPE_FUNC_NOTEQUAL;
  case D3D10_DDI_COMPARISON_GREATER_EQUAL: return PIPE_FUNC_GEQUAL;
  default: return PIPE_FUNC_ALWAYS;
  }
}
static unsigned stencil_op(unsigned op) {
  switch (op) {
  case D3D10_DDI_STENCIL_OP_ZERO: return PIPE_STENCIL_OP_ZERO;
  case D3D10_DDI_STENCIL_OP_REPLACE: return PIPE_STENCIL_OP_REPLACE;
  case D3D10_DDI_STENCIL_OP_INCR_SAT: return PIPE_STENCIL_OP_INCR;
  case D3D10_DDI_STENCIL_OP_DECR_SAT: return PIPE_STENCIL_OP_DECR;
  case D3D10_DDI_STENCIL_OP_INVERT: return PIPE_STENCIL_OP_INVERT;
  case D3D10_DDI_STENCIL_OP_INCR: return PIPE_STENCIL_OP_INCR_WRAP;
  case D3D10_DDI_STENCIL_OP_DECR: return PIPE_STENCIL_OP_DECR_WRAP;
  default: return PIPE_STENCIL_OP_KEEP;
  }
}
/* A graphics stage as NIR and the slots of its resources; NULL after a receipt. */
static struct nir_shader *translate_stage(struct pipe_context *pipe, const UINT *tokens, mesa_shader_stage stage,
                                          struct dxbc_binding_map *bindings, uint8_t dimensions[DXBC_RESOURCE_SLOTS],
                                          uint8_t uav_dimensions[DXBC_UAV_DIMENSION_SLOTS], AGX_D3D12_UNCHECKED *unchecked,
                                          uint32_t passthrough_registers, uint32_t passthrough_positions,
                                          const struct dxbc_nir_xfb *xfb, unsigned *memory_access) {
  struct dxbc_nir_error error = {};
  /* C37: a hull shader also takes its output signature's pass-through
   * registers (the D3D11 frontend's create_tessellation_shader); C39: the
   * last vertex stage of a stream-output pipeline captures its outputs */
  struct nir_shader *nir = translate_shader(tokens, stage, pipe->screen->nir_options[stage], bindings, passthrough_registers,
                                            passthrough_positions, xfb, &error);
  wrap_slot_minmax(nir, stage);
  mark_root_views(nir, stage, bindings, tokens, unchecked);
  dump_shader_nir(tokens, stage, nir);
  receipt("measure-d3d12-graphics-shader", nir ? S_OK : E_NOTIMPL, static_cast<UINT>(stage), error.opcode, error.offset);
  if (!nir) {
    dump_shader_input(tokens, stage, 1u);
    return NULL;
  }
  /* OV6c (job-tracker ranges only): none / read / write of UAV-class memory */
  if (memory_access) *memory_access = dxbc_nir_memory_access(nir);
  /* EXP1878G: name the slot-gathering refusal (2 SRV, 3 UAV dimensions) */
  const bool srv_ok = dxbc_nir_srv_dimensions(nir, dimensions);
  const bool uav_ok = srv_ok && dxbc_nir_uav_dimensions(nir, uav_dimensions);
  if (!srv_ok || !uav_ok) {
    const UINT reason = srv_ok ? 3u : 2u;
    receipt("measure-d3d12-graphics-shader-slots", E_NOTIMPL, static_cast<UINT>(stage), reason, 0u);
    dump_shader_input(tokens, stage, reason);
    ralloc_free(nir);
    memset(bindings, 0, sizeof(*bindings));
    return NULL;
  }
  return nir;
}
static void *create_shader(struct pipe_context *pipe, const UINT *tokens, mesa_shader_stage stage,
                           struct dxbc_binding_map *bindings, uint8_t dimensions[DXBC_RESOURCE_SLOTS],
                           uint8_t uav_dimensions[DXBC_UAV_DIMENSION_SLOTS], AGX_D3D12_UNCHECKED *unchecked,
                           uint32_t passthrough_registers = 0,
                           uint32_t passthrough_positions = 0, const struct dxbc_nir_xfb *xfb = NULL,
                           unsigned tir_samples = 0, struct nir_shader **tir_clone = NULL,
                           const struct nir_shader *tir_wrap_ps = NULL, unsigned *memory_access = NULL) {
  struct nir_shader *nir = translate_stage(pipe, tokens, stage, bindings, dimensions, uav_dimensions, unchecked,
                                           passthrough_registers, passthrough_positions, xfb, memory_access);
  if (!nir) return NULL;
  /* FL 11_1: the forced-sample-count variant (dxbc_tir_lower_fs); 1 is
   * conservative rasterization (dxbc_cr_lower_fs) */
  if (stage == MESA_SHADER_FRAGMENT && tir_samples &&
      !(tir_samples == 1u ? dxbc_cr_lower_fs(nir) : dxbc_tir_lower_fs(nir, tir_samples))) {
    receipt("measure-d3d12-graphics-shader-slots", E_NOTIMPL, static_cast<UINT>(stage), 5u, tir_samples);
    ralloc_free(nir);
    memset(bindings, 0, sizeof(*bindings));
    return NULL;
  }
  /* Asahi consumes integer pixel_coord. This fresh D3D fragment NIR must
   * acquire the half-pixel center exactly once before native preprocessing. */
  if (stage == MESA_SHADER_FRAGMENT)
    dxbc_nir_lower_fragment_position(nir);
  /* FL 11_1: the TIR expansion GS keys on the vertex and pixel shaders' I/O */
  if (tir_clone)
    *tir_clone = dxbc_tir_clone(nir);
  /* C61C: an application GS before a forced-sample-count or conservative
   * pixel shader variant emits the expanded triangles itself; one that
   * reads descriptor heap ranges takes the viewport from its heap table
   * (constant buffer 15 is then its heap mirror; bind_heaps appends it) */
  if (stage == MESA_SHADER_GEOMETRY && tir_wrap_ps) {
    bool heap = false;
    for (uint32_t i = 0; i < bindings->count; ++i)
      heap = heap || (dxbc_binding_at(bindings, i)->flags & DXBC_BINDING_HEAP) != 0;
    struct dxbc_tir_gs_key key;
    const bool keyed = dxbc_tir_gs_key_from(nir, tir_wrap_ps, &key);
    key.full_pixel = tir_samples == 1u; /* conservative rasterization */
    if (!keyed || !dxbc_tir_wrap_gs(nir, &key, heap)) {
      receipt("reject-d3d12-tir", E_NOTIMPL, 0u, heap ? 48u : 32u, 0u);
      ralloc_free(nir);
      memset(bindings, 0, sizeof(*bindings));
      return NULL;
    }
  }
  /* receipt-only (EXP1858 C37D/C37E: tessellated winding inverted against
   * D3D for both output topologies): the tessellation info Asahi reads */
  if (stage == MESA_SHADER_TESS_CTRL || stage == MESA_SHADER_TESS_EVAL)
    receipt("measure-d3d12-tess-info", S_OK, static_cast<UINT>(stage), dxbc_nir_tess_info(nir), 0u);
  struct pipe_shader_state state = {};
  state.type = PIPE_SHADER_IR_NIR;
  state.ir.nir = nir;
  void *cso = stage == MESA_SHADER_GEOMETRY    ? pipe->create_gs_state(pipe, &state)  /* C27 */
              : stage == MESA_SHADER_TESS_CTRL ? pipe->create_tcs_state(pipe, &state) /* C37 */
              : stage == MESA_SHADER_TESS_EVAL ? pipe->create_tes_state(pipe, &state)
              : stage == MESA_SHADER_VERTEX    ? pipe->create_vs_state(pipe, &state)
                                               : pipe->create_fs_state(pipe, &state);
  t5b_receipt(tokens, stage, bindings);
  if (stage == MESA_SHADER_GEOMETRY || stage == MESA_SHADER_TESS_CTRL || stage == MESA_SHADER_TESS_EVAL) return cso;
  if (!cso) {
    receipt("measure-d3d12-graphics-shader-slots", E_NOTIMPL, static_cast<UINT>(stage), 4u, 0u);
    dump_shader_input(tokens, stage, 4u);
  }
  return cso;
}

/* C39: the D3D10 frontend's CreateGeometryShaderWithStreamOutput rules
 * (Mesa d3d10umd Shader.cpp): each entry's mask names a component run, a
 * hole (register 0xffffffff) only advances its slot, offsets accumulate
 * per slot; the DDI's byte strides win where given. Stream 0 only, and the
 * rasterized stream is 0 or none (the translator captures stream 0). */
static bool so_xfb(const AGX_D3D12_SO_DECL *decl, struct dxbc_nir_xfb *xfb) {
  memset(xfb, 0, sizeof(*xfb));
  xfb->position_registers = decl->PositionRegisters;
  unsigned total[4] = {};
  if (decl->Entries > AGX_D3D12_SO_ENTRIES || decl->Entries > DXBC_NIR_MAX_XFB_OUTPUTS || decl->NumStrides > 4 ||
      (decl->Rasterized != 0 && decl->Rasterized != 0xffffffffu))
    return false;
  for (unsigned i = 0; i < decl->Entries; ++i) {
    const auto &e = decl->Entry[i];
    const unsigned mask = e.Mask & 0xfu;
    unsigned start = 0, count = 0;
    while (mask && !(mask & (1u << start))) ++start;
    while (start + count < 4 && (mask & (1u << (start + count)))) ++count;
    if (e.Stream || e.Slot >= 4 || (mask && ((1u << count) - 1u) << start != mask)) return false;
    if (e.Register != 0xffffffffu) {
      if (!count) return false;
      struct dxbc_nir_xfb_output *o = &xfb->outputs[xfb->num_outputs++];
      o->reg = e.Register;
      o->start_component = static_cast<uint8_t>(start);
      o->num_components = static_cast<uint8_t>(count);
      o->buffer = static_cast<uint8_t>(e.Slot);
      o->dst_offset = total[e.Slot];
    }
    total[e.Slot] += count;
  }
  for (unsigned b = 0; b < 4; ++b) {
    if (b < decl->NumStrides && decl->Strides[b] % 4u) return false;
    xfb->stride[b] = b < decl->NumStrides && decl->Strides[b] ? decl->Strides[b] / 4u : total[b];
    if (xfb->stride[b] < total[b]) return false;
  }
  return xfb->num_outputs != 0;
}

extern "C" void AgxD3d12OwnerDestroyGraphics(AGX_D3D12_OWNER *owner, AGX_D3D12_GRAPHICS *graphics) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !graphics) return;
  struct pipe_context *pipe = owner->Context;
  if (graphics->Vs) pipe->delete_vs_state(pipe, graphics->Vs);
  if (graphics->Fs) pipe->delete_fs_state(pipe, graphics->Fs);
  if (graphics->Gs) pipe->delete_gs_state(pipe, graphics->Gs);
  if (graphics->Hs) pipe->delete_tcs_state(pipe, graphics->Hs);
  if (graphics->Ds) pipe->delete_tes_state(pipe, graphics->Ds);
  if (graphics->Blend) pipe->delete_blend_state(pipe, graphics->Blend);
  if (graphics->DepthStencil) pipe->delete_depth_stencil_alpha_state(pipe, graphics->DepthStencil);
  if (graphics->Rasterizer) pipe->delete_rasterizer_state(pipe, graphics->Rasterizer);
  if (graphics->Velems) pipe->delete_vertex_elements_state(pipe, graphics->Velems);
  memset(graphics, 0, sizeof(*graphics));
}

extern "C" HRESULT AgxD3d12OwnerCreateGraphics(AGX_D3D12_OWNER *owner, const AGX_D3D12_GRAPHICS_DESC *desc,
                                               AGX_D3D12_GRAPHICS *graphics) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !desc || !desc->Vs || !graphics || desc->NumElements > AGX_D3D12_MAX_ELEMENTS)
    return E_INVALIDARG;
  ShaderMinmaxScope minmax(desc->Flags, desc->SlotMinmax, false);
  RootViewsScope roots(desc->Root);
  memset(graphics, 0, sizeof(*graphics));
  {
    /* RC74 receipt-only: the stages' hashes for their statistics */
    const UINT *const stage_tokens[5] = {desc->Vs, desc->Hs, desc->Ds, desc->Gs, desc->Ps};
    for (unsigned i = 0; i < 5; ++i) {
      const ShaderStatsTag tag = shader_stats_tag(stage_tokens[i]);
      graphics->StatsHash[i] = tag.Hash;
      graphics->StatsBytes[i] = tag.Bytes;
    }
  }
  /* Asahi precompiles the VS (and the FS, TCS, GS) default variants inside
   * create_*_state (agx_create_shader_state), not at the first draw: tag them
   * with the pipeline's stage hashes too (EXP2140: every VS/FS row was
   * internal, stage | 0x100) */
  const ShaderStatsDraw stats_create(graphics);
  struct pipe_context *pipe = owner->Context;
  /* C39: stream output from the geometry shader, else the vertex shader
   * (a pipeline with a hull/domain shader refuses it at draw recording) */
  struct dxbc_nir_xfb xfb;
  const bool so = desc->So && so_xfb(desc->So, &xfb);
  if (desc->So && !so) return E_NOTIMPL;
  const struct dxbc_nir_xfb *vs_xfb = so && !desc->Gs ? &xfb : NULL, *gs_xfb = so && desc->Gs ? &xfb : NULL;
  graphics->Xfb = so;
  /* FL 11_1 forced sample count (D3D11-FL111-TIR.md): a pixel shader
   * variant behind the expansion GS, fed by the vertex shader or (C61B) the
   * domain shader, or (C61C) the application's GS wrapped to expand; not
   * with stream output (plain 1x rasterization with a receipt) */
  const bool expandable = desc->Ps && !desc->Hs == !desc->Ds && !so;
  const bool forced = desc->ForcedSampleCount >= 4u && expandable;
  /* 12_1 conservative rasterization Tier 1: the same GS, a touched-pixel
   * variant; not together with a forced sample count */
  const bool conservative = desc->ConservativeRaster && expandable && !forced;
  const bool tir = forced || conservative;
  if ((desc->ForcedSampleCount > 1u && !forced) || (desc->ConservativeRaster && !conservative))
    receipt("reject-d3d12-tir", E_NOTIMPL, desc->ForcedSampleCount,
            (desc->Gs ? 1u : 0u) | (desc->Hs ? 2u : 0u) | (so ? 4u : 0u) | (desc->ConservativeRaster ? 8u : 0u), 0u);
  struct nir_shader *vs_io = NULL, *ds_io = NULL, *fs_io = NULL;
  graphics->Vs = create_shader(pipe, desc->Vs, MESA_SHADER_VERTEX, &graphics->VsBindings, graphics->VsSrvDimensions,
                               graphics->VsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_VS], 0, 0, vs_xfb, 0, tir && !desc->Ds && !desc->Gs ? &vs_io : NULL,
                               NULL, &graphics->VsMemoryAccess);
  if (!graphics->Vs) graphics->VsMemoryAccess = DXBC_NIR_MEMORY_WRITE;
  graphics->Hs = desc->Hs ? create_shader(pipe, desc->Hs, MESA_SHADER_TESS_CTRL, &graphics->HsBindings, graphics->HsSrvDimensions,
                                          graphics->HsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_HS], desc->HsPassthroughRegisters, desc->HsPassthroughPositions) : NULL;
  graphics->Ds = desc->Ds ? create_shader(pipe, desc->Ds, MESA_SHADER_TESS_EVAL, &graphics->DsBindings, graphics->DsSrvDimensions,
                                          graphics->DsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_DS], 0, 0, NULL, 0, tir && !desc->Gs ? &ds_io : NULL) : NULL;
  graphics->Fs = desc->Ps ? create_shader(pipe, desc->Ps, MESA_SHADER_FRAGMENT, &graphics->PsBindings, graphics->PsSrvDimensions,
                                          graphics->PsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_PS], 0, 0, NULL,
                                          forced ? desc->ForcedSampleCount : conservative ? 1u : 0u,
                                          tir ? &fs_io : NULL) : NULL;
  if (tir) {
    struct dxbc_tir_gs_key key;
    /* C61B: a tessellated pipeline feeds the GS from the domain shader; its
     * domain must produce triangles (isolines and point mode do not) */
    struct nir_shader *last = desc->Ds ? ds_io : vs_io;
    const bool keyed = !desc->Gs && last && fs_io && dxbc_tir_gs_key_from(last, fs_io, &key);
    key.full_pixel = conservative;
    struct nir_shader *gs = keyed ? dxbc_tir_gs(pipe->screen->nir_options[MESA_SHADER_GEOMETRY], &key) : NULL;
    if (desc->Gs && fs_io)
      graphics->Gs = create_shader(pipe, desc->Gs, MESA_SHADER_GEOMETRY, &graphics->GsBindings, graphics->GsSrvDimensions,
                                   graphics->GsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_GS], 0, 0, NULL, conservative ? 1u : 0u, NULL, fs_io);
    ralloc_free(vs_io);
    ralloc_free(ds_io);
    ralloc_free(fs_io);
    if (gs) {
      dxbc_nir_finalize(gs);
      struct pipe_shader_state state = {};
      state.type = PIPE_SHADER_IR_NIR;
      state.ir.nir = gs;
      graphics->Gs = pipe->create_gs_state(pipe, &state);
    }
    graphics->TirSamples = graphics->Gs && forced ? desc->ForcedSampleCount : 0u;
    graphics->Conservative = graphics->Gs && conservative;
    receipt("measure-d3d12-tir", graphics->Gs ? S_OK : E_NOTIMPL, desc->ForcedSampleCount, graphics->Fs ? 1u : 0u,
            (graphics->Gs ? 1u : 0u) | (conservative ? 2u : 0u) | (desc->Ds ? 4u : 0u) | (desc->Gs ? 8u : 0u));
  }
  if (!tir)
    graphics->Gs = desc->Gs ? create_shader(pipe, desc->Gs, MESA_SHADER_GEOMETRY, &graphics->GsBindings, graphics->GsSrvDimensions,
                                            graphics->GsUavDimensions, &graphics->Unchecked[AGX_D3D12_HEAP_GS], 0, 0, gs_xfb) : NULL;

  struct pipe_blend_state blend = {};
  blend.independent_blend_enable = desc->IndependentBlend ? 1 : 0;
  blend.alpha_to_coverage = desc->AlphaToCoverage ? 1 : 0;
  for (unsigned i = 0; i < 8; ++i) {
    const unsigned s = desc->IndependentBlend ? i : 0;
    blend.rt[i].blend_enable = desc->Rt[s].BlendEnable ? 1 : 0;
    blend.rt[i].colormask = desc->Rt[s].WriteMask & 0xf;
    blend.rt[i].rgb_func = blend_op(desc->Rt[s].Op);
    const bool rgb_minmax = desc->Rt[s].Op == D3D10_DDI_BLEND_OP_MIN || desc->Rt[s].Op == D3D10_DDI_BLEND_OP_MAX;
    blend.rt[i].rgb_src_factor = rgb_minmax ? PIPE_BLENDFACTOR_ONE : blend_factor(desc->Rt[s].Src);
    blend.rt[i].rgb_dst_factor = rgb_minmax ? PIPE_BLENDFACTOR_ONE : blend_factor(desc->Rt[s].Dst);
    blend.rt[i].alpha_func = blend_op(desc->Rt[s].OpAlpha);
    const bool a_minmax = desc->Rt[s].OpAlpha == D3D10_DDI_BLEND_OP_MIN || desc->Rt[s].OpAlpha == D3D10_DDI_BLEND_OP_MAX;
    blend.rt[i].alpha_src_factor = a_minmax ? PIPE_BLENDFACTOR_ONE : blend_factor(desc->Rt[s].SrcAlpha);
    blend.rt[i].alpha_dst_factor = a_minmax ? PIPE_BLENDFACTOR_ONE : blend_factor(desc->Rt[s].DstAlpha);
  }
  /* C57: D3D12DDI_LOGIC_OP order -> PIPE_LOGICOP (same truth tables) */
  static const unsigned char logic_ops[16] = {
      PIPE_LOGICOP_CLEAR, PIPE_LOGICOP_SET, PIPE_LOGICOP_COPY, PIPE_LOGICOP_COPY_INVERTED,
      PIPE_LOGICOP_NOOP, PIPE_LOGICOP_INVERT, PIPE_LOGICOP_AND, PIPE_LOGICOP_NAND,
      PIPE_LOGICOP_OR, PIPE_LOGICOP_NOR, PIPE_LOGICOP_XOR, PIPE_LOGICOP_EQUIV,
      PIPE_LOGICOP_AND_REVERSE, PIPE_LOGICOP_AND_INVERTED, PIPE_LOGICOP_OR_REVERSE, PIPE_LOGICOP_OR_INVERTED};
  if (desc->LogicOpEnable && desc->LogicOp < 16) {
    blend.logicop_enable = 1;
    blend.logicop_func = logic_ops[desc->LogicOp];
  }
  graphics->Blend = pipe->create_blend_state(pipe, &blend);
  const auto &rt0 = desc->Rt[0];
  graphics->BlendReceipt = (rt0.BlendEnable ? 1u : 0u) | (rt0.Src & 31u) << 1 | (rt0.Dst & 31u) << 6 | (rt0.Op & 7u) << 11 |
                           (rt0.SrcAlpha & 31u) << 14 | (rt0.DstAlpha & 31u) << 19 | (rt0.OpAlpha & 7u) << 24 |
                           (rt0.WriteMask & 15u) << 27 | (desc->LogicOpEnable || desc->AlphaToCoverage ? 1u << 31 : 0u);
  struct pipe_depth_stencil_alpha_state dsa = {};
  dsa.depth_enabled = desc->DepthEnable ? 1 : 0;
  dsa.depth_writemask = desc->DepthEnable && desc->DepthWrite ? 1 : 0;
  dsa.depth_func = comparison(desc->DepthFunc);
  graphics->DepthReceipt = (desc->DepthEnable ? 1u : 0u) | (desc->DepthWrite ? 2u : 0u) | (desc->StencilEnable ? 4u : 0u) |
                           desc->DepthFunc << 4;
  if (desc->StencilEnable) {
    for (unsigned f = 0; f < 2; ++f) {
      const auto &face = f ? desc->Back : desc->Front;
      dsa.stencil[f].enabled = 1;
      dsa.stencil[f].func = comparison(face.Func);
      dsa.stencil[f].fail_op = stencil_op(face.Fail);
      dsa.stencil[f].zpass_op = stencil_op(face.Pass);
      dsa.stencil[f].zfail_op = stencil_op(face.DepthFail);
      dsa.stencil[f].valuemask = desc->StencilReadMask & 0xff;
      dsa.stencil[f].writemask = desc->StencilWriteMask & 0xff;
    }
  }
  graphics->DepthStencil = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
  struct pipe_rasterizer_state rast = {};
  rast.flatshade_first = 1;
  rast.front_ccw = desc->FrontCounterClockwise ? 1 : 0;
  rast.cull_face = desc->CullMode == D3D10_DDI_CULL_FRONT ? PIPE_FACE_FRONT
                 : desc->CullMode == D3D10_DDI_CULL_BACK ? PIPE_FACE_BACK : PIPE_FACE_NONE;
  rast.fill_front = rast.fill_back = desc->FillMode == D3D10_DDI_FILL_WIREFRAME ? PIPE_POLYGON_MODE_LINE : PIPE_POLYGON_MODE_FILL;
  rast.scissor = 1; /* D3D12 always scissors */
  rast.offset_units = static_cast<float>(desc->DepthBias);
  rast.offset_scale = desc->SlopeScaledDepthBias;
  rast.offset_clamp = desc->DepthBiasClamp;
  rast.offset_tri = desc->DepthBias || desc->SlopeScaledDepthBias ? 1 : 0;
  rast.half_pixel_center = 1;
  rast.clip_halfz = 1;
  rast.depth_clip_near = rast.depth_clip_far = desc->DepthClipEnable ? 1 : 0;
  rast.depth_clamp = 1;
  rast.point_quad_rasterization = 1;
  rast.point_size = 1.0f;
  rast.point_line_tri_clip = 1;
  rast.line_width = 1.0f;
  /* C32: multisampled rasterization follows the PSO sample count (D3D12
   * MultisampleEnable selects only the line algorithm) */
  rast.multisample = desc->SampleCount > 1 ? 1 : 0;
  rast.rasterizer_discard = so && desc->So->Rasterized == 0xffffffffu ? 1 : 0; /* C39: D3D12_SO_NO_RASTERIZED_STREAM */
  graphics->SampleMask = desc->SampleMask;
  graphics->Rasterizer = pipe->create_rasterizer_state(pipe, &rast);
  HRESULT hr = graphics->Vs && (graphics->Fs || !desc->Ps) && (graphics->Gs || !desc->Gs) && (graphics->Hs || !desc->Hs) &&
                       (!tir || graphics->TirSamples || graphics->Conservative) &&
                       (graphics->Ds || !desc->Ds) && !desc->Hs == !desc->Ds && graphics->Blend && graphics->DepthStencil &&
                       graphics->Rasterizer ? S_OK : E_NOTIMPL;
  graphics->NumElements = desc->NumElements;
  for (unsigned i = 0; SUCCEEDED(hr) && i < desc->NumElements; ++i) {
    const enum pipe_format format = FormatTranslate(desc->Element[i].Format, FALSE);
    if (format == PIPE_FORMAT_NONE || desc->Element[i].Slot >= AGX_D3D12_VB_SLOTS ||
        desc->Element[i].Register >= AGX_D3D12_MAX_ELEMENTS)
      hr = E_NOTIMPL;
    graphics->Element[i].Slot = desc->Element[i].Slot;
    graphics->Element[i].Offset = desc->Element[i].Offset;
    graphics->Element[i].Register = desc->Element[i].Register;
    graphics->Element[i].Divisor = desc->Element[i].PerInstance ? (desc->Element[i].StepRate ? desc->Element[i].StepRate : ~0u) : 0u;
    graphics->Element[i].Format = static_cast<unsigned>(format);
  }
  receipt("measure-d3d12-graphics", hr, graphics->Fs != NULL ? 1u : 0u, desc->NumElements,
          (graphics->Blend != NULL) | ((graphics->DepthStencil != NULL) << 1) | ((graphics->Rasterizer != NULL) << 2));
  if (FAILED(hr)) AgxD3d12OwnerDestroyGraphics(owner, graphics);
  return hr;
}

/* ASYNC_PSO: the slots AgxD3d12OwnerCreateGraphics gives the same description,
 * from the translation alone (the compile then finds it in the store). Reads
 * nothing of the owner that changes: no lock. */
extern "C" HRESULT AgxD3d12OwnerMapGraphics(AGX_D3D12_OWNER *owner, const AGX_D3D12_GRAPHICS_DESC *desc,
                                            AGX_D3D12_GRAPHICS *graphics) {
  if (!owner || !owner->Context || !desc || !desc->Vs || !graphics || desc->NumElements > AGX_D3D12_MAX_ELEMENTS)
    return E_INVALIDARG;
  struct pipe_context *pipe = owner->Context;
  RootViewsScope roots(desc->Root);
  struct dxbc_nir_xfb xfb;
  const bool so = desc->So && so_xfb(desc->So, &xfb);
  if (desc->So && !so) return E_NOTIMPL;
  const struct {
    const UINT *Tokens;
    mesa_shader_stage Stage;
    struct dxbc_binding_map *Bindings;
    uint8_t *Srv, *Uav;
    unsigned Unchecked;
  } stages[] = {
      {desc->Vs, MESA_SHADER_VERTEX, &graphics->VsBindings, graphics->VsSrvDimensions, graphics->VsUavDimensions, AGX_D3D12_HEAP_VS},
      {desc->Hs, MESA_SHADER_TESS_CTRL, &graphics->HsBindings, graphics->HsSrvDimensions, graphics->HsUavDimensions, AGX_D3D12_HEAP_HS},
      {desc->Ds, MESA_SHADER_TESS_EVAL, &graphics->DsBindings, graphics->DsSrvDimensions, graphics->DsUavDimensions, AGX_D3D12_HEAP_DS},
      {desc->Ps, MESA_SHADER_FRAGMENT, &graphics->PsBindings, graphics->PsSrvDimensions, graphics->PsUavDimensions, AGX_D3D12_HEAP_PS},
      {desc->Gs, MESA_SHADER_GEOMETRY, &graphics->GsBindings, graphics->GsSrvDimensions, graphics->GsUavDimensions, AGX_D3D12_HEAP_GS}};
  for (const auto &s : stages) {
    if (!s.Tokens) continue;
    const bool hull = s.Stage == MESA_SHADER_TESS_CTRL, last = desc->Gs ? s.Tokens == desc->Gs : s.Tokens == desc->Vs;
    struct nir_shader *nir = translate_stage(pipe, s.Tokens, s.Stage, s.Bindings, s.Srv, s.Uav, &graphics->Unchecked[s.Unchecked],
                                             hull ? desc->HsPassthroughRegisters : 0u, hull ? desc->HsPassthroughPositions : 0u,
                                             so && last ? &xfb : NULL,
                                             s.Stage == MESA_SHADER_VERTEX ? &graphics->VsMemoryAccess : NULL);
    if (!nir) return E_NOTIMPL;
    ralloc_free(nir);
  }
  return S_OK;
}

/* C6c: one graphics stage's constant buffers and buffer SRVs (the compute
 * path's conversions; views are released after the draw). */
/* C6e: D3D sampler state as the D3D10 frontend's CreateSamplerState
 * translates it (filter bits min [5:4], mag [3:2], mip [1:0], anisotropy
 * bit 6, comparison reduction bits [8:7]). */
static unsigned wrap_mode(unsigned address) {
  switch (address) {
  case 2: return PIPE_TEX_WRAP_MIRROR_REPEAT;
  case 3: return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
  case 4: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
  case 5: return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE;
  default: return PIPE_TEX_WRAP_REPEAT;
  }
}
/* RC109 diagnostic: APPLE_AGX_D3D12_MAX_ANISOTROPY=<1..16> caps every
 * anisotropic sampler's ratio (D3D12 allows 1..16; 16 is the cap D3D
 * imposes). GravityMark's main gbuffer pass costs ~38 core cycles per
 * pixel with a ~100-instruction PS and scales with pixels, not asteroids
 * (EXP2020b/2023a/2026b/2046b frame breakdowns): its three anisotropic
 * samples per pixel are the remaining per-pixel cost candidate. Read once;
 * unset, empty or out of range keeps the application's ratio. */
static unsigned sampler_max_anisotropy_cap(void) {
  static unsigned cap = 0;
  if (cap) return cap;
  char value[8] = {};
  const DWORD n = GetEnvironmentVariableA("APPLE_AGX_D3D12_MAX_ANISOTROPY", value, sizeof(value));
  unsigned parsed = 0;
  for (DWORD i = 0; i < n && i < sizeof(value) - 1; ++i) {
    if (value[i] < '0' || value[i] > '9') { parsed = 0; break; }
    parsed = parsed * 10u + static_cast<unsigned>(value[i] - '0');
  }
  cap = (n && parsed >= 1u && parsed <= 16u) ? parsed : 16u;
  return cap;
}
static void *create_sampler(struct pipe_context *pipe, const AGX_D3D12_SAMPLER *s) {
  struct pipe_sampler_state state = {};
  const unsigned filter = s->Filter;
  const bool aniso = (filter & 0x40u) != 0;
  const unsigned aniso_cap = sampler_max_anisotropy_cap();
  state.wrap_s = wrap_mode(s->AddressU);
  state.wrap_t = wrap_mode(s->AddressV);
  state.wrap_r = wrap_mode(s->AddressW);
  state.min_img_filter = aniso || ((filter >> 4) & 3u) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
  state.mag_img_filter = aniso || ((filter >> 2) & 3u) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
  state.min_mip_filter = aniso || (filter & 3u) ? PIPE_TEX_MIPFILTER_LINEAR : PIPE_TEX_MIPFILTER_NEAREST;
  state.max_anisotropy = aniso ? (s->MaxAnisotropy > aniso_cap ? aniso_cap : s->MaxAnisotropy) : 0;
  if (((filter >> 7) & 3u) == 1u) {
    state.compare_mode = PIPE_TEX_COMPARE_R_TO_TEXTURE;
    state.compare_func = comparison(s->ComparisonFunc);
  }
  state.lod_bias = s->MipLodBias;
  state.min_lod = s->MinLod;
  state.max_lod = s->MaxLod;
  for (unsigned i = 0; i < 4; ++i) state.border_color.f[i] = s->BorderColor[i];
  void *cso = pipe->create_sampler_state(pipe, &state);
  /* RC108: without border_color_format Asahi packs transparent black for
   * every BORDER sampler; the AGX sampler holds opaque black and white
   * itself (agx_win32_sampler_border.h). Other colours keep transparent
   * black: a custom border is packed per view format. */
  const unsigned border = AgxWin32SamplerBorderColour(s->AddressU, s->AddressV, s->AddressW, s->BorderColor);
  if (cso && border != AGX_WIN32_BORDER_TRANSPARENT_BLACK && border != AGX_WIN32_BORDER_OTHER)
    AgxWin32AsahiSamplerSetBorder(cso, border);
  return cso;
}

/* Asahi copies and packs this state at creation; it holds no resource or
 * batch references (agx_state.c agx_create_sampler_state). Each slot owns
 * one object, with transactional replacement on a key change. Equality is
 * bytewise so NaN payloads and signed zero cannot cause a false cache hit;
 * padding, if any, can only cause a harmless miss. */
static void *compute_sampler(AGX_D3D12_OWNER *owner, unsigned slot,
                             const AGX_D3D12_SAMPLER *sampler) {
  if (owner->ComputeSamplers[slot] &&
      !memcmp(&owner->ComputeSamplerDesc[slot], sampler, sizeof(*sampler)))
    return owner->ComputeSamplers[slot];
  void *state = create_sampler(owner->Context, sampler);
  if (!state) return NULL;
  if (owner->ComputeSamplers[slot])
    owner->Context->delete_sampler_state(owner->Context, owner->ComputeSamplers[slot]);
  memcpy(&owner->ComputeSamplerDesc[slot], sampler, sizeof(*sampler));
  owner->ComputeSamplers[slot] = state;
  return state;
}

/* C23 only tightens the newly admitted 1D boundary. Unused slots and all
 * pre-existing non-1D combinations retain their previous policy. */
static bool uav_dimension_matches(uint8_t dimension, const AGX_D3D12_UAV *uav) {
  if (dimension == DXBC_UAV_UNUSED) return true;
  const struct pipe_resource *resource = static_cast<const struct pipe_resource *>(uav->Buffer->Resource);
  const bool line = resource->target == PIPE_TEXTURE_1D || resource->target == PIPE_TEXTURE_1D_ARRAY;
  if (dimension == DXBC_UAV_1D) return line && uav->Texture && uav->Format && uav->Layers==1;
  if (dimension == DXBC_UAV_1D_ARRAY) return line && uav->Texture && uav->Format;
  return !line;
}

/* C9: a typed UAV as the D3D11 frontend's uav_image builds it (a buffer
 * range or a texture level and layer range of the view format) */
static bool uav_image(const AGX_D3D12_UAV *uav, struct pipe_image_view *image) {
  struct pipe_resource *resource = static_cast<struct pipe_resource *>(uav->Buffer->Resource);
  const enum pipe_format format = FormatTranslate(uav->Format, FALSE);
  memset(image, 0, sizeof(*image));
  if (!resource || format == PIPE_FORMAT_NONE) return false;
  image->resource = resource;
  image->format = format;
  image->access = image->shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;
  if (!uav->Texture) {
    const unsigned long long room = uav->Offset < uav->Buffer->Bytes ? uav->Buffer->Bytes - uav->Offset : 0;
    const unsigned long long bytes = uav->Bytes && uav->Bytes < room ? uav->Bytes : room;
    if (resource->target != PIPE_BUFFER || !bytes || uav->Buffer->Bytes > 0xffffffffull) return false;
    image->u.buf.offset = static_cast<unsigned>(uav->Offset);
    image->u.buf.size = static_cast<unsigned>(bytes);
    return true;
  }
  if(resource->target==PIPE_TEXTURE_3D) {
    if(resource->nr_samples>1 || uav->Level>resource->last_level || uav->FirstLayer ||
        uav->Layers!=texture_layer_extent(resource,uav->Level)) return false;
    image->u.tex.level=uav->Level;image->u.tex.first_layer=0;image->u.tex.last_layer=uav->Layers-1;
    return true;
  }
  if (resource->target == PIPE_BUFFER || resource->nr_samples > 1 || uav->Level > resource->last_level ||
      !uav->Layers || uav->FirstLayer >= resource->array_size || uav->Layers > resource->array_size - uav->FirstLayer)
    return false;
  image->u.tex.level = uav->Level;
  image->u.tex.first_layer = uav->FirstLayer;
  image->u.tex.last_layer = uav->FirstLayer + uav->Layers - 1;
  return true;
}

/* C47: the descriptor-heap form of a UAV: Asahi's texture and PBE
 * descriptors of its image (typed views by their format, raw/structured
 * buffers as R32_UINT buffer images) and the resource's layout key; an
 * unusable UAV gets null descriptors and E_INVALIDARG. */
extern "C" HRESULT AgxD3d12OwnerUavDescriptor(AGX_D3D12_OWNER *owner, const AGX_D3D12_UAV *uav, void *texture,
                                              void *pbe, void *counter_pbe, unsigned long long *key) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !texture || !pbe || !counter_pbe || !key ||
      AgxWin32AsahiTextureDescriptorBytes() != AGX_D3D12_HEAP_TEXTURE_BYTES ||
      AgxWin32AsahiPbeDescriptorBytes() != AGX_D3D12_HEAP_TEXTURE_BYTES)
    return E_INVALIDARG;
  *key = 0;
  AgxWin32AsahiNullTextureDescriptor(texture);
  AgxWin32AsahiNullPbeDescriptor(pbe);
  AgxWin32AsahiNullPbeDescriptor(counter_pbe);
  if (!uav || !uav->Buffer || !uav->Buffer->Resource) return S_OK;
  if (const AGX_D3D12_BUFFER *counter = uav->Counter) {
    /* the counter word as an R32_UINT buffer image (imm_atomic_alloc/consume) */
    AGX_D3D12_UAV word = {};
    word.Buffer = counter;
    word.Offset = uav->CounterOffset;
    word.Bytes = 4;
    word.Format = DXGI_FORMAT_R32_UINT;
    struct pipe_image_view image;
    unsigned char unused[AGX_D3D12_HEAP_TEXTURE_BYTES];
    APPLE_AGX_U64 counter_key = 0;
    if (!counter->Resource || !uav_image(&word, &image) ||
        !AgxWin32AsahiImageDescriptors(owner->Context, &image, unused, counter_pbe, &counter_key))
      return E_INVALIDARG;
  }
  AGX_D3D12_UAV view = *uav;
  if (!view.Format && !view.Texture) view.Format = DXGI_FORMAT_R32_UINT; /* raw/structured */
  struct pipe_image_view image;
  if (!uav_image(&view, &image)) return E_INVALIDARG;
  APPLE_AGX_U64 packed_key = 0;
  if (!AgxWin32AsahiImageDescriptors(owner->Context, &image, texture, pbe, &packed_key)) {
    AgxWin32AsahiNullTextureDescriptor(texture);
    AgxWin32AsahiNullPbeDescriptor(pbe);
    return E_OUTOFMEMORY;
  }
  *key = packed_key;
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerSamplerDescriptor(AGX_D3D12_OWNER *owner, const AGX_D3D12_SAMPLER *sampler,
                                                  AGX_D3D12_HEAP_SAMPLER *out) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !sampler || !out || AgxWin32AsahiSamplerDescriptorBytes() != sizeof(out->Packed))
    return E_INVALIDARG;
  memset(out, 0, sizeof(*out));
  void *state = sampler->Valid ? create_sampler(owner->Context, sampler) : NULL;
  if (!state) return E_INVALIDARG;
  APPLE_AGX_U16 bias = 0;
  int custom = 0;
  const int packed = AgxWin32AsahiSamplerDescriptor(state, out->Packed, &bias, &custom);
  owner->Context->delete_sampler_state(owner->Context, state);
  if (!packed) return E_FAIL;
  out->Bias = bias;
  /* C65: the min/max reduction and filter bits ride above the valid bit
   * into the heap sampler map word (dxbc_minmax_bits.h) */
  out->Valid = static_cast<uint16_t>(1u | (dxbc_minmax_bits(sampler->Filter) << 8));
  return custom ? S_FALSE : S_OK;
}

/* C18: Asahi composes this view swizzle with the format's own swizzle.
 * PIPE_SWIZZLE_1 retains the image format's integer/float ONE semantics. */
static bool srv_component_mapping(unsigned mapping, struct pipe_sampler_view *view) {
  if (!AgxD3d12ComponentMappingValid(mapping)) return false;
  static const unsigned swizzle[6] = {
    PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z,
    PIPE_SWIZZLE_W, PIPE_SWIZZLE_0, PIPE_SWIZZLE_1
  };
  view->swizzle_r = swizzle[mapping & 7u];
  view->swizzle_g = swizzle[(mapping >> 3) & 7u];
  view->swizzle_b = swizzle[(mapping >> 6) & 7u];
  view->swizzle_a = swizzle[(mapping >> 9) & 7u];
  return true;
}

/* The view format of a texture SRV. X24_TYPELESS_G8 and X32_TYPELESS_G8X24
 * name the stencil plane, which D3D reads in green; Asahi repeats a depth or
 * stencil value in every channel, so the constant ones are selected here. */
static enum pipe_format srv_plane_format(DXGI_FORMAT format, struct pipe_sampler_view *view) {
  unsigned channel = 0u;
  enum pipe_format out = FormatTranslate(format, FALSE);
  switch (format) {
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT: out = PIPE_FORMAT_X24S8_UINT; channel = 1u; break;
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT: out = PIPE_FORMAT_X32_S8X24_UINT; channel = 1u; break;
  case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: break;
  default: return out;
  }
  auto select = [channel](unsigned swizzle) -> unsigned {
    if (swizzle > PIPE_SWIZZLE_W) return swizzle; /* 0 or 1 of the component mapping */
    return swizzle == channel ? PIPE_SWIZZLE_X : swizzle == PIPE_SWIZZLE_W ? PIPE_SWIZZLE_1 : PIPE_SWIZZLE_0;
  };
  view->swizzle_r = select(view->swizzle_r);
  view->swizzle_g = select(view->swizzle_g);
  view->swizzle_b = select(view->swizzle_b);
  view->swizzle_a = select(view->swizzle_a);
  return out;
}

/* One stage's constant buffers, SRVs and (C13) UAVs: raw/structured UAVs
 * as shader buffers u#, typed UAVs as images u# (the dxbc_to_nir slots in
 * every stage); views are released and UAVs unbound by unbind_stage. */
/* C47: the sampler-view template of a texture SRV for a shader dimension
 * (the slot path takes the dimension from the compiled shader, a heap
 * descriptor from its D3D12 view): 1, 0 to leave the view unbound (a
 * 1D/3D/cube view no shader declaration reads), -1 when the view itself is
 * invalid, or -2 when it is valid but of another dimension than the shader
 * reads (undefined values in D3D12, never an error). A cube view read as
 * Texture2D/Texture2DArray is the array of its faces, first face first. The
 * component mapping is already in templ. */
static int srv_texture_template(const AGX_D3D12_SRV &srv, uint8_t dimension, struct pipe_resource **out,
                                    struct pipe_sampler_view *templ) {
  struct pipe_resource *texture = static_cast<struct pipe_resource *>(srv.Buffer->Resource);
  const enum pipe_format format = srv_plane_format(srv.Format, templ);
  if (!texture) return -2;
  if (format == PIPE_FORMAT_NONE || !srv.Levels || !srv.Layers ||
      srv.FirstLevel > texture->last_level || srv.Levels - 1u > texture->last_level - srv.FirstLevel ||
      srv.FirstLayer >= texture->array_size || srv.Layers > texture->array_size - srv.FirstLayer)
    return -1;
  templ->format = format;
  templ->target = texture->target;
  if(texture->target==PIPE_TEXTURE_1D || texture->target==PIPE_TEXTURE_1D_ARRAY) {
    if(dimension==DXBC_SRV_UNUSED) return 0;
    if(srv.Cube || (dimension!=DXBC_SRV_1D && dimension!=DXBC_SRV_1D_ARRAY) ||
       (dimension==DXBC_SRV_1D && srv.Layers!=1)) return -2;
    templ->target=dimension==DXBC_SRV_1D_ARRAY?PIPE_TEXTURE_1D_ARRAY:PIPE_TEXTURE_1D;
  } else if(dimension==DXBC_SRV_1D || dimension==DXBC_SRV_1D_ARRAY) return -2;
  if(texture->target==PIPE_TEXTURE_3D) {
    if(dimension==DXBC_SRV_UNUSED) return 0;
    if(srv.Cube || srv.FirstLayer || srv.Layers!=1) return -1;
    if(dimension!=DXBC_SRV_3D) return -2;
  } else if(dimension==DXBC_SRV_3D) return -2;
  if (srv.Cube) {
    if (dimension == DXBC_SRV_UNUSED) return 0;
    if ((texture->target != PIPE_TEXTURE_2D_ARRAY && texture->target != PIPE_TEXTURE_2D) ||
        texture->width0 != texture->height0 || texture->nr_samples > 1 || srv.Layers % 6u) return -1;
    if (dimension == DXBC_SRV_CUBE && srv.Layers != 6u) return -2;
    if (dimension != DXBC_SRV_OTHER)
      templ->target = dimension == DXBC_SRV_CUBE ? PIPE_TEXTURE_CUBE : PIPE_TEXTURE_CUBE_ARRAY;
  } else if (dimension == DXBC_SRV_CUBE || dimension == DXBC_SRV_CUBE_ARRAY) {
    return -2;
  }
  templ->u.tex.first_level = static_cast<uint8_t>(srv.FirstLevel);
  templ->u.tex.last_level = static_cast<uint8_t>(srv.FirstLevel + srv.Levels - 1);
  templ->u.tex.first_layer = static_cast<uint16_t>(srv.FirstLayer);
  templ->u.tex.last_layer = static_cast<uint16_t>(srv.FirstLayer + srv.Layers - 1);
  *out = texture;
  return 1;
}
/* C47: the descriptor-heap form of an SRV: Asahi's packed texture
 * descriptor of the view a texture SRV of this dimension binds, and the
 * texture's layout key. Other SRVs (and invalid ones, E_INVALIDARG) get
 * Asahi's null texture descriptor and key 0. */
extern "C" HRESULT AgxD3d12OwnerSrvDescriptor(AGX_D3D12_OWNER *owner, const AGX_D3D12_SRV *srv, uint8_t dimension,
                                              void *out, unsigned long long *key) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !out || !key || AgxWin32AsahiTextureDescriptorBytes() != AGX_D3D12_HEAP_TEXTURE_BYTES)
    return E_INVALIDARG;
  *key = 0;
  AgxWin32AsahiNullTextureDescriptor(out);
  if (!srv || !srv->Buffer || !srv->Buffer->Resource) return S_OK;
  struct pipe_sampler_view templ = {};
  struct pipe_resource *texture = NULL;
  if (!srv_component_mapping(srv->ComponentMapping, &templ)) return E_INVALIDARG;
  if (srv->Texture) {
    if (srv_texture_template(*srv, dimension, &texture, &templ) <= 0) return E_INVALIDARG;
  } else {
    /* a buffer SRV as bind_stage binds it: typed texels of its format, raw
     * and structured buffers as R32_UINT dwords */
    texture = static_cast<struct pipe_resource *>(srv->Buffer->Resource);
    if (srv->Offset >= srv->Buffer->Bytes || srv->Buffer->Bytes > 0xffffffffull) return E_INVALIDARG;
    const unsigned long long room = srv->Buffer->Bytes - srv->Offset;
    templ.format = srv->Format ? FormatTranslate(srv->Format, FALSE) : PIPE_FORMAT_R32_UINT;
    if (templ.format == PIPE_FORMAT_NONE) return E_INVALIDARG;
    templ.target = PIPE_BUFFER;
    templ.u.buf.offset = static_cast<unsigned>(srv->Offset);
    templ.u.buf.size = static_cast<unsigned>(srv->Bytes && srv->Bytes < room ? srv->Bytes : room);
    if (!srv->Format) templ.u.buf.size &= ~3u;
  }
  APPLE_AGX_U64 packed_key = 0;
  if (!AgxWin32AsahiTextureDescriptor(owner->Context, texture, &templ, out, &packed_key)) {
    AgxWin32AsahiNullTextureDescriptor(out);
    return E_OUTOFMEMORY;
  }
  *key = packed_key;
  return S_OK;
}
extern "C" void AgxD3d12NullTextureDescriptor(void *out) { AgxWin32AsahiNullTextureDescriptor(out); }
extern "C" void AgxD3d12NullPbeDescriptor(void *out) { AgxWin32AsahiNullPbeDescriptor(out); }
extern "C" unsigned long long AgxD3d12OwnerLayoutKey(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer) {
  OwnerLock lock(owner);
  return owner && buffer ? AgxWin32AsahiResourceLayoutKey(static_cast<struct pipe_resource *>(buffer->Resource)) : 0u;
}
extern "C" HRESULT AgxD3d12OwnerSetHeap(AGX_D3D12_OWNER *owner, unsigned stage, const AGX_D3D12_HEAP_BINDING *binding) {
  OwnerLock lock(owner);
  if (!owner || stage >= AGX_D3D12_HEAP_STAGES) return E_INVALIDARG;
  if (binding && ((binding->Heap && !binding->Heap->Resource) || binding->Ranges > DXBC_HEAP_RANGE_MAX ||
                  (binding->Ranges > AGX_D3D12_HEAP_RANGES && !binding->MoreFirst) ||
                  (binding->TextureCount && !binding->Textures) || (binding->WriteCount && !binding->Writes) ||
                  (binding->SamplerCount && !binding->Samplers) || binding->SamplerCount > DXBC_HEAP_SAMPLER_MAP_MAX))
    return E_INVALIDARG;
#if defined(AGX_D3D12_OWNER_OV3)
  /* OCCLUSION-DEFER: before the draw or dispatch, never inside it. What a table reaches is known by resource only. A
   * whole heap's serial names its lists: those that reach no target are looked through once. */
  if (binding && owner->OcclusionResolves) {
    const AGX_D3D12_BUFFER *const reached[2] = {binding->Textures, binding->Writes};
    const unsigned counts[2] = {binding->TextureCount, binding->WriteCount};
    for (unsigned l = 0; l < 2u; ++l) {
      if (!counts[l] || (binding->WholeSerial && binding->WholeSerial == owner->OcclusionHeapSerial[l])) continue;
      for (unsigned i = 0; owner->OcclusionResolves && i < counts[l]; ++i)
        owner_occlusion_order(owner, reached[l][i].Resource, 0, ~0ull, kResolveDrainUse);
      if (owner->OcclusionResolves) owner->OcclusionHeapSerial[l] = binding->WholeSerial;
    }
  }
#endif
  if (binding) owner->PendingHeaps[stage] = *binding;
  else memset(&owner->PendingHeaps[stage], 0, sizeof(owner->PendingHeaps[stage]));
  return S_OK;
}
static const mesa_shader_stage heap_stages[AGX_D3D12_HEAP_STAGES] = {
  MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT, MESA_SHADER_GEOMETRY, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
  MESA_SHADER_COMPUTE};
static_assert(DXBC_TIR_GS_HEAP_TABLE_CB == DXBC_HEAP_TABLE_CB &&
                  DXBC_TIR_GS_HEAP_VIEWPORT_BYTES == 4u * (4u * AGX_D3D12_HEAP_RANGES + DXBC_HEAP_SAMPLER_MAP_MAX),
              "the wrapped GS's heap-table viewport (dxbc_tir_gs.h)");
static_assert(AGX_D3D12_HEAP_RANGES == DXBC_HEAP_RANGE_NEAR &&
                  DXBC_HEAP_MORE_OFFSET == DXBC_TIR_GS_HEAP_VIEWPORT_BYTES + sizeof(AGX_D3D12_OWNER::TirViewport) && AGX_D3D12_CBV_SLOTS <= DXBC_HEAP_TABLE_CB &&
                  sizeof(AGX_D3D12_HEAP_BINDING::First) == DXBC_HEAP_SAMPLER_MAP_OFFSET &&
                  AGX_D3D12_SAMPLER_SLOTS <= DXBC_HEAP_SAMPLER_INDEX,
              "heap ranges and their constant buffers (dxbc_bindings.h)");
/* EXP1936: prepare one sampler union before publishing any stage's CB14 or
 * resource references. A per-stage call can flush the batch after an earlier
 * stage joined it, stranding both its residency set and its sampler handles.
 * Deduplicate packed hardware bytes; bias/reduction/valid remain per view. */
static HRESULT bind_heap_samplers(AGX_D3D12_OWNER *owner, bool compute) {
  const unsigned first = compute ? unsigned(AGX_D3D12_HEAP_CS) : 0u;
  const unsigned end = compute ? unsigned(AGX_D3D12_HEAP_STAGES) : unsigned(AGX_D3D12_HEAP_CS);
  unsigned total = 0;
  for (unsigned s = first; s < end; ++s) {
    const AGX_D3D12_HEAP_BINDING &h = owner->PendingHeaps[s];
    if (h.SamplerCount > DXBC_HEAP_SAMPLER_MAP_MAX || (h.SamplerCount && !h.Samplers))
      return E_INVALIDARG;
    total += h.SamplerCount;
  }
  if (!total) return S_OK;
  auto *samplers = static_cast<AGX_D3D12_HEAP_SAMPLER *>(
      HeapAlloc(GetProcessHeap(), 0, total * sizeof(AGX_D3D12_HEAP_SAMPLER)));
  auto *handles = static_cast<APPLE_AGX_U16 *>(
      HeapAlloc(GetProcessHeap(), 0, total * sizeof(APPLE_AGX_U16)));
  if (!samplers || !handles) {
    if (samplers) HeapFree(GetProcessHeap(), 0, samplers);
    if (handles) HeapFree(GetProcessHeap(), 0, handles);
    return E_OUTOFMEMORY;
  }
  unsigned count = 0;
  for (unsigned s = first; s < end; ++s) {
    const AGX_D3D12_HEAP_BINDING &h = owner->PendingHeaps[s];
    for (unsigned i = 0; i < h.SamplerCount; ++i) {
      unsigned index = 0;
      for (; index < count; ++index)
        if (!memcmp(samplers[index].Packed, h.Samplers[i].Packed, sizeof(samplers[index].Packed))) break;
      if (index == count) samplers[count++] = h.Samplers[i];
      owner->HeapTables[s][4 * AGX_D3D12_HEAP_RANGES + i] = index;
    }
  }
  HRESULT hr = S_OK;
  if (!AgxWin32AsahiBatchSamplerHandles(owner->Context, compute ? 1 : 0, samplers,
                                       sizeof(*samplers), count, handles)) {
    const UINT receipt[] = {first, count};
    AdmissionUmdDiagnostic("reject-d3d12-heap-samplers", E_OUTOFMEMORY, receipt, 2);
    hr = E_OUTOFMEMORY;
  }
  for (unsigned s = first; SUCCEEDED(hr) && s < end; ++s) {
    const AGX_D3D12_HEAP_BINDING &h = owner->PendingHeaps[s];
    for (unsigned i = 0; i < h.SamplerCount; ++i) {
      uint32_t &word = owner->HeapTables[s][4 * AGX_D3D12_HEAP_RANGES + i];
      const unsigned handle = handles[word];
      if (h.Samplers[i].Valid && handle > DXBC_SAMPLER_HANDLE_MASK) {
        const UINT receipt[] = {s, i, handle};
        AdmissionUmdDiagnostic("reject-d3d12-heap-sampler-handle", E_OUTOFMEMORY, receipt, 3);
        hr = E_OUTOFMEMORY;
        break;
      }
      word = h.Samplers[i].Valid ? (handle & DXBC_SAMPLER_HANDLE_MASK) |
             (uint32_t((h.Samplers[i].Valid >> 8) & 31u) << DXBC_SAMPLER_MINMAX_SHIFT) |
             (uint32_t(h.Samplers[i].Bias) << 16) : 0u;
    }
  }
  HeapFree(GetProcessHeap(), 0, handles);
  HeapFree(GetProcessHeap(), 0, samplers);
  return hr;
}
/* The table of a stage with more ranges than HeapTables holds: that table,
 * then the other ranges (dxbc_heap_range_offset). It stays until the next one
 * of the stage: the draw reads user constant buffers when it is encoded. */
static uint32_t *heap_table_more(AGX_D3D12_OWNER *owner, unsigned stage, const AGX_D3D12_HEAP_BINDING &h, unsigned *bytes) {
  const unsigned more = h.Ranges - AGX_D3D12_HEAP_RANGES;
  *bytes = DXBC_HEAP_MORE_OFFSET + more * 16u;
  if (*bytes > owner->HeapTableMoreBytes[stage]) {
    auto *grown = static_cast<uint32_t *>(HeapAlloc(GetProcessHeap(), 0, *bytes));
    if (!grown) return NULL;
    if (owner->HeapTableMore[stage]) HeapFree(GetProcessHeap(), 0, owner->HeapTableMore[stage]);
    owner->HeapTableMore[stage] = grown;
    owner->HeapTableMoreBytes[stage] = *bytes;
  }
  uint32_t *words = owner->HeapTableMore[stage];
  const unsigned used = DXBC_HEAP_SAMPLER_MAP_OFFSET + 4u * h.SamplerCount;
  memcpy(words, owner->HeapTables[stage], used);
  memset(words + used / 4u, 0, DXBC_HEAP_MORE_OFFSET - used);
  memcpy(words + DXBC_HEAP_MORE_OFFSET / 4u, h.MoreFirst, more * 16u);
  return words;
}
/* PASS-JOIN (agx_win32_pass_join.h): a draw whose descriptors reach a target of a pass with joined views starts a pass
 * of its own, as the change of the view did. A table's list is looked through per draw, a whole heap's once per batch. */
static void join_heaps(AGX_D3D12_OWNER *owner) {
  struct pipe_context *pipe = owner->Context;
  const unsigned long long batch = AgxWin32AsahiJoinedBatch(pipe);
  if (!batch) return;
  for (unsigned s = 0; s < unsigned(AGX_D3D12_HEAP_CS); ++s) {
    const AGX_D3D12_HEAP_BINDING &h = owner->PendingHeaps[s];
    auto &seen = owner->JoinHeap[s];
    if (h.WholeSerial && seen.Batch == batch && seen.Serial == h.WholeSerial && (seen.Writes || !h.WriteCount)) continue;
    const AGX_D3D12_BUFFER *const reached[2] = {h.Textures, h.Writes};
    const unsigned counts[2] = {h.TextureCount, h.WriteCount};
    for (unsigned l = 0; l < 2u; ++l)
      for (unsigned i = 0; i < counts[l]; ++i)
        if (AgxWin32AsahiJoinedTarget(pipe, static_cast<struct pipe_resource *>(reached[l][i].Resource))) {
          AgxWin32AsahiEndJoined(pipe);
          return;
        }
    if (h.WholeSerial) {
      seen.Batch = batch;
      seen.Serial = h.WholeSerial;
      seen.Writes = h.WriteCount != 0;
    }
  }
}
/* C47: the pending heaps of the graphics stages (or compute) become constant
 * buffers 14/15 and reads of the batch the draw (dispatch) uses: call after
 * the framebuffer and stage bindings, right before draw_vbo/launch_grid */
static HRESULT bind_heaps(AGX_D3D12_OWNER *owner, bool compute) {
  struct pipe_context *pipe = owner->Context;
  if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
  const unsigned first = compute ? unsigned(AGX_D3D12_HEAP_CS) : 0u;
  const unsigned end = compute ? unsigned(AGX_D3D12_HEAP_STAGES) : unsigned(AGX_D3D12_HEAP_CS);
  if (!compute) join_heaps(owner); /* before the samplers enter the batch */
  HRESULT hr = bind_heap_samplers(owner, compute);
  if (FAILED(hr)) return hr;
  for (unsigned s = first; s < end; ++s) {
    const AGX_D3D12_HEAP_BINDING &h = owner->PendingHeaps[s];
    if (!h.Heap && !h.SamplerCount) continue;
    uint32_t *words = owner->HeapTables[s];
    memcpy(words, h.First, sizeof(h.First));
    unsigned bytes = sizeof(h.First);
    bytes += 4u * h.SamplerCount;
    if (h.Ranges > AGX_D3D12_HEAP_RANGES && !(words = heap_table_more(owner, s, h, &bytes))) return E_OUTOFMEMORY;
    if (heap_stages[s] == MESA_SHADER_GEOMETRY && owner->TirViewportValid) {
      /* C61C: a wrapped GS reading heap ranges reads the viewport here */
      memcpy(words + DXBC_TIR_GS_HEAP_VIEWPORT_BYTES / 4u, owner->TirViewport, sizeof(owner->TirViewport));
      const unsigned with_viewport = DXBC_TIR_GS_HEAP_VIEWPORT_BYTES + sizeof(owner->TirViewport);
      if (bytes < with_viewport) bytes = with_viewport;
    }
    struct pipe_constant_buffer table = {};
    table.user_buffer = words;
    table.buffer_size = bytes;
    pipe->set_constant_buffer(pipe, heap_stages[s], DXBC_HEAP_TABLE_CB, &table);
    if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    if (h.Heap) {
      struct pipe_constant_buffer heap = {};
      heap.buffer = static_cast<struct pipe_resource *>(h.Heap->Resource);
      heap.buffer_size = static_cast<unsigned>(h.Heap->Bytes < 65536ull ? h.Heap->Bytes : 65536ull);
      pipe->set_constant_buffer(pipe, heap_stages[s], DXBC_HEAP_MIRROR_CB, &heap);
      if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    }
    auto &held = owner->HeldHeap[compute ? 1 : 0];
    unsigned long long batch = 0;
    if (h.WholeSerial) {
      batch = AgxWin32AsahiBatchIdentity(pipe, compute ? 1 : 0);
      if (batch && held.Batch == batch && held.Serial == h.WholeSerial && (held.Writes || !h.WriteCount)) continue;
      held.Batch = 0;
    }
    struct pipe_resource *resources[64];
    for (unsigned i = 0; i < h.TextureCount;) {
      unsigned n = 0;
      for (; n < 64u && i < h.TextureCount; ++i)
        resources[n++] = static_cast<struct pipe_resource *>(h.Textures[i].Resource);
      AgxWin32AsahiBatchReadResources(pipe, resources, n, compute ? 1 : 0);
      if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    }
    for (unsigned i = 0; i < h.WriteCount;) {
      unsigned n = 0;
      for (; n < 64u && i < h.WriteCount; ++i)
        resources[n++] = static_cast<struct pipe_resource *>(h.Writes[i].Resource);
      AgxWin32AsahiBatchWriteResources(pipe, resources, n, compute ? 1 : 0);
      if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
    }
    if (batch && batch == AgxWin32AsahiBatchIdentity(pipe, compute ? 1 : 0)) {
      held.Batch = batch;
      held.Serial = h.WholeSerial;
      held.Writes = h.WriteCount != 0;
    }
  }
  return S_OK;
}
static void validate_heap_refs(AGX_D3D12_OWNER *owner, bool compute) {
#ifdef APPLE_AGX_GPUVA_WINSYS
  if(!owner->Backend.ValidateRefs) return;
  unsigned first=compute ? AGX_D3D12_HEAP_CS : 0;
  unsigned end=compute ? AGX_D3D12_HEAP_STAGES : AGX_D3D12_HEAP_CS;
  for(unsigned s=first;s<end;++s) {
    const AGX_D3D12_HEAP_BINDING &h=owner->PendingHeaps[s];
    const uint64_t object=(uint64_t)(uintptr_t)(h.Heap ? h.Heap->Resource : NULL);
    if(h.Heap) AgxWin32AsahiExpectResource(owner->Context,compute,
        static_cast<struct pipe_resource *>(h.Heap->Resource),AgxRefHeap,s,0,object);
    for(unsigned i=0;i<h.TextureCount;++i) {
      unsigned slot=h.ReadSlots ? h.ReadSlots[i] : i;
      const void *packed=h.RefDescriptorData ? static_cast<const BYTE *>(h.RefDescriptorData)+
          (size_t)slot*DXBC_HEAP_DESCRIPTOR_STRIDE+DXBC_HEAP_DESCRIPTOR_AGX_OFFSET : NULL;
      AgxWin32AsahiExpectDescriptors(owner->Context,compute,packed,s,slot,object);
      AgxWin32AsahiExpectResource(owner->Context,compute,
          static_cast<struct pipe_resource *>(h.Textures[i].Resource),AgxRefDescriptor,s,
          slot,object);
    }
    for(unsigned i=0;i<h.WriteCount;++i) {
      unsigned slot=h.WriteSlots ? h.WriteSlots[i] : i;
      const void *packed=h.RefDescriptorData ? static_cast<const BYTE *>(h.RefDescriptorData)+
          (size_t)slot*DXBC_HEAP_DESCRIPTOR_STRIDE+DXBC_HEAP_DESCRIPTOR_AGX_OFFSET : NULL;
      AgxWin32AsahiExpectDescriptors(owner->Context,compute,packed,s,slot,object);
      AgxWin32AsahiExpectResource(owner->Context,compute,
          static_cast<struct pipe_resource *>(h.Writes[i].Resource),AgxRefDescriptor,s,slot,object);
    }
  }
#else
  (void)owner;(void)compute;
#endif
}
struct AgxD3d12DrawHeapBindings {
  AGX_D3D12_OWNER *Owner;
  HRESULT Result;
};
static int bind_draw_heaps(void *context) {
  auto *bindings = static_cast<AgxD3d12DrawHeapBindings *>(context);
  if (SUCCEEDED(bindings->Result)) bindings->Result = bind_heaps(bindings->Owner, false);
  if (SUCCEEDED(bindings->Result)) validate_heap_refs(bindings->Owner, false);
  return SUCCEEDED(bindings->Result);
}
static void unbind_heaps(AGX_D3D12_OWNER *owner, bool compute) {
  struct pipe_context *pipe = owner->Context;
  const unsigned first = compute ? unsigned(AGX_D3D12_HEAP_CS) : 0u;
  const unsigned end = compute ? unsigned(AGX_D3D12_HEAP_STAGES) : unsigned(AGX_D3D12_HEAP_CS);
  for (unsigned s = first; s < end; ++s) {
    if (owner->PendingHeaps[s].Heap || owner->PendingHeaps[s].SamplerCount) {
      pipe->set_constant_buffer(pipe, heap_stages[s], DXBC_HEAP_TABLE_CB, NULL);
      pipe->set_constant_buffer(pipe, heap_stages[s], DXBC_HEAP_MIRROR_CB, NULL);
    }
    memset(&owner->PendingHeaps[s], 0, sizeof(owner->PendingHeaps[s]));
  }
}
/* *slot: a buffer of at least bytes zeros that stays until the owner goes.
 * Batches keep their references to a smaller one it replaces. */
static struct pipe_resource *zero_buffer(AGX_D3D12_OWNER *owner, struct pipe_resource **slot, unsigned bytes,
                                         unsigned bind) {
  if (*slot && (*slot)->width0 >= bytes) return *slot;
  if (*slot) AgxWin32AsahiResourceRelease(slot);
  struct pipe_resource templ = {};
  templ.target = PIPE_BUFFER;
  templ.format = PIPE_FORMAT_R8_UNORM;
  templ.width0 = bytes;
  templ.height0 = 1;
  templ.depth0 = 1;
  templ.array_size = 1;
  templ.usage = PIPE_USAGE_DEFAULT;
  templ.bind = bind;
  *slot = owner->Screen->resource_create(owner->Screen, &templ);
  if (!*slot) return NULL;
  struct pipe_context *pipe = owner->Context;
  struct pipe_transfer *transfer = NULL;
  struct pipe_box box = {};
  box.width = static_cast<int>(bytes);
  box.height = 1;
  box.depth = 1;
  void *map = pipe->buffer_map(pipe, *slot, 0, PIPE_MAP_WRITE, &box, &transfer);
  if (map) memset(map, 0, bytes);
  if (transfer) pipe->buffer_unmap(pipe, transfer);
  if (!map) AgxWin32AsahiResourceRelease(slot); /* sets it NULL */
  return *slot;
}
/* At least count 16-bit zeros. AGX does not read 0 past the end of an index
 * buffer (Mesa libagx draws.cl, libagx_draw_robust_index), so every index of
 * the draw has its own. */
static struct pipe_resource *zero_indices(AGX_D3D12_OWNER *owner, unsigned count) {
  unsigned bytes = 65536u;
  while (bytes / 2u < count) bytes *= 2u;
  return zero_buffer(owner, &owner->ZeroIndices, bytes, PIPE_BIND_INDEX_BUFFER);
}
/* What a stage's unbound root constant buffers read. They have no size and no
 * bounds check, and a shader may index all 64 KiB; the device zero page of
 * other unbound slots is 16 KiB. A resource, so no draw uploads the zeros. */
static struct pipe_resource *zero_constants(AGX_D3D12_OWNER *owner, uint32_t unchecked_cbvs) {
  return unchecked_cbvs ? zero_buffer(owner, &owner->ZeroConstants, 65536u, PIPE_BIND_CONSTANT_BUFFER) : NULL;
}
/* A view that does not fit the shader's declaration stays unbound: Asahi's
 * null descriptor reads zero (a cube read as Texture2D is bound as an array).
 * The process's first one is named. */
static void view_mismatch(mesa_shader_stage stage, unsigned slot, unsigned dimension, unsigned cube, unsigned format,
                          unsigned layers, unsigned uav) {
  static volatile LONG named;
  if (InterlockedExchange(&named, 1)) return;
  const UINT values[] = {static_cast<UINT>(stage), slot, dimension, cube, format, layers, uav};
  AdmissionUmdDiagnostic("measure-d3d12-view-mismatch", S_OK, values, 7);
}
static HRESULT bind_stage(struct pipe_context *pipe, mesa_shader_stage stage, const AGX_D3D12_CBV *cbvs,
                          const AGX_D3D12_SRV *srvs, const AGX_D3D12_UAV *uavs, struct pipe_sampler_view **views,
                          unsigned *view_count, const uint8_t *dimensions, const uint8_t *uav_dimensions,
                          unsigned srv_count = AGX_D3D12_SRV_SLOTS, uint32_t unchecked_cbvs = 0u,
                          struct pipe_resource *zeros = NULL /* zero_constants */) {
  *view_count = 0;
  for (unsigned i = 0; i < AGX_D3D12_CBV_SLOTS; ++i) {
    struct pipe_constant_buffer cb = {};
    if (const AGX_D3D12_BUFFER *buffer = cbvs[i].Buffer) {
      if (!buffer->Resource || cbvs[i].Offset >= buffer->Bytes) return E_INVALIDARG;
      unsigned long long room = buffer->Bytes - cbvs[i].Offset;
      if (cbvs[i].Bytes && cbvs[i].Bytes < room) room = cbvs[i].Bytes;
      cb.buffer = static_cast<struct pipe_resource *>(buffer->Resource);
      cb.buffer_offset = static_cast<unsigned>(cbvs[i].Offset);
      cb.buffer_size = static_cast<unsigned>(room < 65536ull ? room : 65536ull);
    } else if (cbvs[i].Data) {
      if (!cbvs[i].Bytes || cbvs[i].Bytes > 65536u) return E_INVALIDARG;
      cb.user_buffer = cbvs[i].Data;
      cb.buffer_size = cbvs[i].Bytes;
    } else if (unchecked_cbvs & (1u << i)) {
      if (!zeros) return E_OUTOFMEMORY;
      cb.buffer = zeros;
      cb.buffer_size = zeros->width0;
    }
    pipe->set_constant_buffer(pipe, stage, i, cb.buffer || cb.user_buffer ? &cb : NULL);
  }
  for (unsigned i = 0; i < srv_count && i < AGX_D3D12_SRV_SLOTS; ++i) {
    const AGX_D3D12_BUFFER *buffer = srvs[i].Buffer;
    if (!buffer) continue;
    struct pipe_sampler_view templ = {};
    if (!srv_component_mapping(srvs[i].ComponentMapping, &templ)) return E_INVALIDARG;
    /* Raw/structured SRVs are reconstructed from scalar dword fetches,
     * so they cannot use a post-vector-fetch mapping in this owner yet. */
    if (!srvs[i].Texture && !srvs[i].Format &&
        srvs[i].ComponentMapping != AGX_D3D12_COMPONENT_MAPPING_IDENTITY) return E_INVALIDARG;
    if (srvs[i].Texture) {
      /* C6e: a texture view (gallium/frontends/d3d10umd CreateShaderResourceView) */
      struct pipe_resource *texture = NULL;
      const int shaped = srv_texture_template(srvs[i], dimensions ? dimensions[i] : DXBC_SRV_UNUSED, &texture, &templ);
      if (shaped == -2 || (shaped > 0 && srvs[i].Cube && templ.target != PIPE_TEXTURE_CUBE && templ.target != PIPE_TEXTURE_CUBE_ARRAY))
        view_mismatch(stage, i, dimensions ? dimensions[i] : DXBC_SRV_UNUSED, srvs[i].Cube, srvs[i].Format, srvs[i].Layers, 0u);
      if (shaped == -2) continue;
      if (shaped < 0) return E_INVALIDARG;
      if (!shaped) continue;
      views[i] = pipe->create_sampler_view(pipe, texture, &templ);
      if (!views[i]) return E_OUTOFMEMORY;
      *view_count = i + 1;
      continue;
    }
    if (!buffer->Resource || (dimensions && dimensions[i] != DXBC_SRV_UNUSED && dimensions[i] != DXBC_SRV_OTHER)) {
      view_mismatch(stage, i, dimensions ? dimensions[i] : DXBC_SRV_UNUSED, 0u, srvs[i].Format, 0u, 0u);
      continue;
    }
    if (srvs[i].Offset >= buffer->Bytes) return E_INVALIDARG;
    const unsigned long long room = buffer->Bytes - srvs[i].Offset;
    /* C9: a typed buffer SRV reads texels of its format */
    templ.format = srvs[i].Format ? FormatTranslate(srvs[i].Format, FALSE) : PIPE_FORMAT_R32_UINT;
    if (templ.format == PIPE_FORMAT_NONE) return E_INVALIDARG;
    templ.target = PIPE_BUFFER;
    templ.u.buf.offset = static_cast<unsigned>(srvs[i].Offset);
    templ.u.buf.size = static_cast<unsigned>(srvs[i].Bytes && srvs[i].Bytes < room ? srvs[i].Bytes : room);
    /* C20: typed elements may be1/2 bytes. Only raw/structured dword
     * fetches round their byte span; typed views retain every element. */
    if (!srvs[i].Format) templ.u.buf.size &= ~3u;
    views[i] = pipe->create_sampler_view(pipe, static_cast<struct pipe_resource *>(buffer->Resource), &templ);
    if (!views[i]) return E_OUTOFMEMORY;
    *view_count = i + 1;
  }
  if (*view_count) pipe->set_sampler_views(pipe, stage, 0, *view_count, 0, views);
  /* C33: UAV buffers at 0..7, their append/consume counters at 8..15;
   * SRV-1: raw/structured SRV slot t < 16 also read-only at 16 + t */
  static_assert(DXBC_NIR_UAV_COUNTER_SLOT == AGX_D3D12_UAV_SLOTS, "counter slots follow the UAV slots");
  static_assert(DXBC_NIR_SRV_SSBO_SLOT == 2 * AGX_D3D12_UAV_SLOTS, "SRV buffers follow the counters");
  static_assert(DXBC_NIR_SRV_SSBO_SLOT + DXBC_NIR_MAX_SRV_SSBOS <= PIPE_MAX_SHADER_BUFFERS, "Gallium shader buffers");
  struct pipe_shader_buffer buffers[DXBC_NIR_SRV_SSBO_SLOT + DXBC_NIR_MAX_SRV_SSBOS] = {};
  for (unsigned i = 0; i < DXBC_NIR_MAX_SRV_SSBOS && i < *view_count; ++i) {
    if (!views[i] || views[i]->target != PIPE_BUFFER || srvs[i].Format || srvs[i].Texture) continue;
    buffers[DXBC_NIR_SRV_SSBO_SLOT + i].buffer = views[i]->texture;
    buffers[DXBC_NIR_SRV_SSBO_SLOT + i].buffer_offset = views[i]->u.buf.offset;
    buffers[DXBC_NIR_SRV_SSBO_SLOT + i].buffer_size = views[i]->u.buf.size;
  }
  struct pipe_image_view images[AGX_D3D12_UAV_SLOTS] = {};
  for (unsigned i = 0; i < AGX_D3D12_UAV_SLOTS; ++i) {
    const AGX_D3D12_BUFFER *buffer = uavs[i].Buffer;
    if (!buffer) continue;
    if (!buffer->Resource) {
      view_mismatch(stage, i, uav_dimensions ? uav_dimensions[i] : DXBC_UAV_UNUSED, 0u, uavs[i].Format, uavs[i].Layers, 1u);
      continue;
    }
    if (const AGX_D3D12_BUFFER *counter = uavs[i].Counter) {
      if (!counter->Resource || counter->Bytes > 0xffffffffull || uavs[i].CounterOffset > counter->Bytes - 4u)
        return E_INVALIDARG;
      buffers[DXBC_NIR_UAV_COUNTER_SLOT + i].buffer = static_cast<struct pipe_resource *>(counter->Resource);
      buffers[DXBC_NIR_UAV_COUNTER_SLOT + i].buffer_offset = static_cast<unsigned>(uavs[i].CounterOffset);
      buffers[DXBC_NIR_UAV_COUNTER_SLOT + i].buffer_size = 4u;
    }
    if (uav_dimensions && uav_dimensions[i] == DXBC_UAV_UNUSED &&
        (static_cast<const struct pipe_resource *>(buffer->Resource)->target == PIPE_TEXTURE_1D ||
         static_cast<const struct pipe_resource *>(buffer->Resource)->target == PIPE_TEXTURE_1D_ARRAY)) continue;
    if (uav_dimensions && !uav_dimension_matches(uav_dimensions[i], &uavs[i])) {
      view_mismatch(stage, i, uav_dimensions[i], 0u, uavs[i].Format, uavs[i].Layers, 1u);
      continue;
    }
    if (uavs[i].Format) {
      if (!uav_image(&uavs[i], &images[i])) return E_INVALIDARG;
      const auto target=static_cast<const struct pipe_resource *>(buffer->Resource)->target;
      if(target==PIPE_TEXTURE_1D || target==PIPE_TEXTURE_1D_ARRAY)
        images[i].u.tex.single_layer_view=uav_dimensions && uav_dimensions[i]==DXBC_UAV_1D;
      continue;
    }
    if (uavs[i].Offset >= buffer->Bytes || buffer->Bytes > 0xffffffffull) return E_INVALIDARG;
    buffers[i].buffer = static_cast<struct pipe_resource *>(buffer->Resource);
    buffers[i].buffer_offset = static_cast<unsigned>(uavs[i].Offset);
    const unsigned long long room = buffer->Bytes - uavs[i].Offset;
    buffers[i].buffer_size = static_cast<unsigned>(uavs[i].Bytes && uavs[i].Bytes < room ? uavs[i].Bytes : room);
  }
  /* SRV-1: slots 16..31 are not writable */
  pipe->set_shader_buffers(pipe, stage, 0, DXBC_NIR_SRV_SSBO_SLOT + DXBC_NIR_MAX_SRV_SSBOS, buffers,
                           (1u << (2 * AGX_D3D12_UAV_SLOTS)) - 1u);
  pipe->set_shader_images(pipe, stage, 0, AGX_D3D12_UAV_SLOTS, 0, images);
  return S_OK;
}
static void unbind_stage(struct pipe_context *pipe, mesa_shader_stage stage, struct pipe_sampler_view **views,
                         unsigned view_count) {
  for (unsigned i = 0; i < AGX_D3D12_CBV_SLOTS; ++i) pipe->set_constant_buffer(pipe, stage, i, NULL);
  /* the batch holds its resources; UAV bindings must not outlive the heaps */
  pipe->set_shader_buffers(pipe, stage, 0, DXBC_NIR_SRV_SSBO_SLOT + DXBC_NIR_MAX_SRV_SSBOS, NULL, 0);
  pipe->set_shader_images(pipe, stage, 0, 0, AGX_D3D12_UAV_SLOTS, NULL);
  if (!view_count) return;
  pipe->set_sampler_views(pipe, stage, 0, 0, view_count, NULL);
  for (unsigned i = 0; i < view_count; ++i)
    if (views[i]) pipe->sampler_view_release(pipe, views[i]);
}

static void release_samplers(struct pipe_context *pipe, void **vs, unsigned vs_count, void **ps, unsigned ps_count) {
  void *none[AGX_D3D12_SAMPLER_SLOTS] = {};
  if (vs_count) pipe->bind_sampler_states(pipe, MESA_SHADER_VERTEX, 0, vs_count, none);
  if (ps_count) pipe->bind_sampler_states(pipe, MESA_SHADER_FRAGMENT, 0, ps_count, none);
  for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS; ++i) {
    if (vs[i]) pipe->delete_sampler_state(pipe, vs[i]);
    if (ps[i]) pipe->delete_sampler_state(pipe, ps[i]);
  }
}


/* C27/C37: an optional stage (GS, HS, DS) of one draw: its views and
 * samplers. The draw keeps them on the heap (three stages of views would
 * add ~3.5 KB to its frame). */
struct OptionalStage {
  mesa_shader_stage stage;
  bool bound;
  struct pipe_sampler_view *views[AGX_D3D12_SRV_SLOTS];
  void *samplers[AGX_D3D12_SAMPLER_SLOTS];
  unsigned view_count, sampler_count;
};
enum { kOptionalStages = 3 };
/* all_slots: a failed bind_stage may have bound views past view_count */
static void release_optional_stages(struct pipe_context *pipe, OptionalStage *stages, bool all_slots) {
  void *none[AGX_D3D12_SAMPLER_SLOTS] = {};
  for (unsigned s = 0; stages && s < kOptionalStages; ++s) {
    OptionalStage &o = stages[s];
    if (!o.bound) continue;
    unbind_stage(pipe, o.stage, o.views, all_slots ? AGX_D3D12_SRV_SLOTS : o.view_count);
    if (o.sampler_count) pipe->bind_sampler_states(pipe, o.stage, 0, o.sampler_count, none);
    for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS; ++i)
      if (o.samplers[i]) pipe->delete_sampler_state(pipe, o.samplers[i]);
  }
  if (stages) HeapFree(GetProcessHeap(), 0, stages);
}

static LONGLONG qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
static UINT qpc_us(LONGLONG ticks) {
  static LONGLONG frequency;
  if (!frequency) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    frequency = f.QuadPart ? f.QuadPart : 1;
  }
  return static_cast<UINT>(ticks * 1000000 / frequency);
}

#ifdef APPLE_AGX_GPUVA_WINSYS
static bool upload_deferred_written(const AGX_D3D12_OWNER *owner, const AGX_D3D12_UAV *uavs); /* rc94 */
#endif
struct DispatchTiming {
  enum Phase { Bind, Heap, Launch, Unbind };
  AGX_D3D12_OWNER *Owner;
  LONGLONG Last;
  bool Enabled;
  explicit DispatchTiming(AGX_D3D12_OWNER *owner) : Owner(owner), Last(0),
      Enabled(AdmissionUmdMeasureEnabled() != FALSE) {
    if (Enabled) { Last = qpc_now(); ++Owner->TimedDispatches; }
  }
  void Mark(Phase phase) {
    if (!Enabled) return;
    const LONGLONG now = qpc_now();
    Owner->DispatchTicks[phase] += now - Last;
    Last = now;
  }
  ~DispatchTiming() { Mark(Unbind); }
};

extern "C" void AgxD3d12OwnerSplitBatch(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  if (owner && owner->Context && !AgxWin32AsahiContextFaulted(owner->Context))
    owner->Context->flush(owner->Context, NULL, 0);
}

/* agx_d3d12_windows.h */
extern "C" int AgxD3d12OwnerCommandRefused(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context) return 0;
  unbind_heaps(owner, false);
  unbind_heaps(owner, true);
  owner->DrawClears = NULL;
  owner->DrawClearCount = 0;
  return !owner->Runtime.DrawTerminal && !AgxWin32AsahiContextFaulted(owner->Context);
}

extern "C" HRESULT AgxD3d12OwnerDispatch(AGX_D3D12_OWNER *owner, const AGX_D3D12_COMPUTE *compute,
                                         const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                                         const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS],
                                         const AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS],
                                         const AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS], unsigned x,
                                         unsigned y, unsigned z, const AGX_D3D12_INDIRECT *indirect) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context || !compute || !compute->State || !uavs || !cbvs || !srvs || !samplers ||
      (!indirect && (!x || !y || !z)))
    return E_INVALIDARG;
  /* C14: indirect grids (D3D12_DISPATCH_ARGUMENTS = Gallium's 3 x uint) */
  if (indirect && (!indirect->Buffer || !indirect->Buffer->Resource || !indirect->MaxCount || indirect->CountBuffer ||
                   indirect->Stride < 12u || indirect->Buffer->Bytes > 0xffffffffull ||
                   indirect->Offset + static_cast<unsigned long long>(indirect->Stride) * (indirect->MaxCount - 1u) + 12u >
                       indirect->Buffer->Bytes))
    return E_INVALIDARG;
  DispatchTiming timing(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* rc94: a plain dispatch joins the Execute's deferred upload copies unless
   * it may write one of their targets (AgxD3d12OwnerUploadBoundary) */
  if (owner->UploadDeferred) {
    if (upload_deferred_written(owner, uavs)) AgxD3d12OwnerUploadBoundary(owner, 2);
    else ++owner->UploadDeferredJoined;
  }
#endif
  struct pipe_context *pipe = owner->Context;
  /* Borrow immutable cached objects, but bind/unbind for every dispatch. */
  void *states[AGX_D3D12_SAMPLER_SLOTS] = {};
  unsigned state_count = 0;
  HRESULT hr = S_OK;
  for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS && SUCCEEDED(hr); ++i) {
    if (!samplers[i].Valid) continue;
    states[i] = compute_sampler(owner, i, &samplers[i]);
    if (!states[i]) hr = E_OUTOFMEMORY;
    else state_count = i + 1;
  }
  struct pipe_sampler_view *views[AGX_D3D12_SRV_SLOTS] = {};
  unsigned view_count = 0;
  /* C5-C5d via the draw stages' binding (C9: texture and typed SRVs, typed
   * UAVs as images);
   * Asahi uploads a user buffer when it is set, so root constants are
   * captured here */
  if (SUCCEEDED(hr)) hr = bind_stage(pipe, MESA_SHADER_COMPUTE, cbvs, srvs, uavs, views, &view_count, compute->SrvDimensions, compute->UavDimensions,
                                     AGX_D3D12_SRV_SLOTS, compute->Unchecked.Cbvs,
                                     zero_constants(owner, compute->Unchecked.Cbvs));
  void *none[AGX_D3D12_SAMPLER_SLOTS] = {};
  if (FAILED(hr)) {
    timing.Mark(DispatchTiming::Bind);
    unbind_stage(pipe, MESA_SHADER_COMPUTE, views, AGX_D3D12_SRV_SLOTS);
    return hr;
  }
  pipe->bind_compute_state(pipe, compute->State);
  if (state_count) pipe->bind_sampler_states(pipe, MESA_SHADER_COMPUTE, 0, state_count, states);
  struct pipe_grid_info info = {};
  info.work_dim = 3;
  for (unsigned i = 0; i < 3; ++i) info.block[i] = compute->Block[i];
  info.grid[0] = x;
  info.grid[1] = y;
  info.grid[2] = z;
  timing.Mark(DispatchTiming::Bind);
  if (indirect) {
    info.indirect = static_cast<struct pipe_resource *>(indirect->Buffer->Resource);
    for (unsigned i = 0; i < indirect->MaxCount && !AgxWin32AsahiContextFaulted(pipe); ++i) {
      /* agx_launch_internal may flush a full CDM encoder after any record.
       * Rebuild batch-relative heap handles/references for the next record. */
      hr = bind_heaps(owner, true);
      if (SUCCEEDED(hr)) validate_heap_refs(owner, true);
      timing.Mark(DispatchTiming::Heap);
      if (FAILED(hr)) break;
      info.indirect_offset = static_cast<unsigned>(indirect->Offset + static_cast<unsigned long long>(indirect->Stride) * i);
      pipe->launch_grid(pipe, &info);
      timing.Mark(DispatchTiming::Launch);
    }
  } else {
    hr = bind_heaps(owner, true);
    if (SUCCEEDED(hr)) validate_heap_refs(owner, true);
    timing.Mark(DispatchTiming::Heap);
    if (SUCCEEDED(hr)) {
      pipe->launch_grid(pipe, &info);
      timing.Mark(DispatchTiming::Launch);
    }
  }
  unbind_heaps(owner, true);
  /* EXP1850 ModelViewer: memory_barrier after every launch flushed each
   * UAV-writing dispatch into its own submission (~70 a frame, ~40 ms).
   * Asahi orders the launches of one compute batch by a CDM barrier that
   * flushes and invalidates the caches (agx_launch_internal), and flushes a
   * resource's writer batch before another batch or a CPU map uses it. */
  unbind_stage(pipe, MESA_SHADER_COMPUTE, views, view_count);
  if (state_count) {
    pipe->bind_sampler_states(pipe, MESA_SHADER_COMPUTE, 0, state_count, none);
  }
  if (FAILED(hr)) return hr;
  if (AgxWin32AsahiContextFaulted(pipe)) return owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
  ++owner->PendingDispatches;
  return S_OK;
}

static enum mesa_prim primitive(unsigned topology) {
  switch (topology) {
  case 1: return MESA_PRIM_POINTS;          /* D3D_PRIMITIVE_TOPOLOGY_POINTLIST */
  case 2: return MESA_PRIM_LINES;           /* LINELIST */
  case 3: return MESA_PRIM_LINE_STRIP;      /* LINESTRIP */
  case 4: return MESA_PRIM_TRIANGLES;       /* TRIANGLELIST */
  case 5: return MESA_PRIM_TRIANGLE_STRIP;  /* TRIANGLESTRIP */
  case 10: return MESA_PRIM_LINES_ADJACENCY;
  case 11: return MESA_PRIM_LINE_STRIP_ADJACENCY;
  case 12: return MESA_PRIM_TRIANGLES_ADJACENCY;
  case 13: return MESA_PRIM_TRIANGLE_STRIP_ADJACENCY;
  default: return topology >= 33 && topology <= 64 ? MESA_PRIM_PATCHES /* C37: 1..32 control points */ : MESA_PRIM_COUNT;
  }
}

/* UAV-only rendering (EXP1889 C60A): with neither an RTV nor a DSV the pass
 * rasterizes within the viewport; Gallium sizes such a framebuffer by
 * width/height (ARB_framebuffer_no_attachments, as the D3D10 frontend's
 * AgxD3d10NoAttachmentSize): the viewport's far edge rounded up, within the
 * D3D12 16384-pixel render window. */
static unsigned no_attachment_extent(float origin, float size) {
  const float edge = ceilf(origin + size);
  return edge >= 16384.0f ? 16384u : edge >= 1.0f ? static_cast<unsigned>(edge) : 1u;
}

static void owner_compute_first(AGX_D3D12_OWNER *owner) {
  if (!owner_compute_first_enabled() || !owner->PendingDispatches || owner->PendingDraws) return;
  owner->Context->flush(owner->Context, NULL, 0);
  ++owner_compute_first_flushes;
}
/* APPLE_AGX_D3D12_STREAM_KEEP=1 (agx_win32_stream_scratch.h), no line when it
 * is off: "measure-d3d12-stream-keep" {level, oversized GPU stream outputs
 * held, their MiB, released all the same, creations refused}, at the first
 * counted draw and when more are held or one was released.
 * "reject-d3d12-stream-keep", same fields: an output could not be created. */
static void stream_keep_receipt(AGX_D3D12_OWNER *owner, struct pipe_context *pipe) {
  unsigned v[4] = {};
  if (!AgxWin32AsahiStreamKeep(pipe, v)) return;
  if (v[3] != owner->StreamKeepFailed) {
    owner->StreamKeepFailed = v[3];
    receipt("reject-d3d12-stream-keep", E_OUTOFMEMORY, 1u, v[0], v[1], v[2], v[3]);
  }
  if (owner->StreamKeepSeen && v[0] <= owner->StreamKeepHeld && v[2] == owner->StreamKeepDropped) return;
  owner->StreamKeepSeen = 1u;
  if (v[0] > owner->StreamKeepHeld) owner->StreamKeepHeld = v[0];
  owner->StreamKeepDropped = v[2];
  receipt("measure-d3d12-stream-keep", S_OK, 1u, v[0], v[1], v[2], v[3]);
}
/* A D3D viewport (TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth) as
 * Gallium's transform: y flipped, half-z. */
static struct pipe_viewport_state d3d_viewport(const float v[6]) {
  struct pipe_viewport_state viewport = {};
  const float hw = v[2] / 2.0f, hh = v[3] / 2.0f;
  viewport.scale[0] = hw;
  viewport.scale[1] = -hh;
  viewport.scale[2] = v[5] - v[4];
  viewport.translate[0] = hw + v[0];
  viewport.translate[1] = hh + v[1];
  viewport.translate[2] = v[4];
  viewport.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
  viewport.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
  viewport.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
  viewport.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
  return viewport;
}
/* The scissor descriptor has 16 bits for each edge: 65536 must not become 0. */
static unsigned scissor_edge(LONG edge) { return edge < 0 ? 0u : edge > 65535 ? 65535u : static_cast<unsigned>(edge); }
static struct pipe_scissor_state d3d_scissor(const RECT *rect) {
  struct pipe_scissor_state scissor = {};
  scissor.minx = scissor_edge(rect->left);
  scissor.miny = scissor_edge(rect->top);
  scissor.maxx = scissor_edge(rect->right);
  scissor.maxy = scissor_edge(rect->bottom);
  return scissor;
}
/* Viewports 1..15 of a draw; those a previous draw left and this one does not
 * set become empty. */
static void set_more_viewports(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw) {
  struct pipe_viewport_state viewports[AGX_D3D12_VIEWPORTS - 1u];
  struct pipe_scissor_state scissors[AGX_D3D12_VIEWPORTS - 1u];
  static const float none[6] = {};
  static const RECT empty = {};
  const UINT set = draw->MoreViewportCount < AGX_D3D12_VIEWPORTS - 1u ? draw->MoreViewportCount : AGX_D3D12_VIEWPORTS - 1u;
  const UINT count = set > owner->MoreViewports ? set : owner->MoreViewports;
  for (UINT i = 0; i < count; ++i) {
    viewports[i] = d3d_viewport(i < set ? draw->MoreViewports[i] : none);
    scissors[i] = d3d_scissor(i < set ? &draw->MoreScissors[i] : &empty);
  }
  owner->Context->set_viewport_states(owner->Context, 1, count, viewports);
  owner->Context->set_scissor_states(owner->Context, 1, count, scissors);
  owner->MoreViewports = set;
}
/* The depth-stencil state of a draw. Output-Merger Stage (Microsoft): "If no
 * depth buffer is bound, the depth test always passes", the stencil test too.
 * Gallium leaves that to the frontend; the pipeline's own state would compare
 * with the tile's background depth 0.0 and LESS then rejects every fragment
 * (EXP994, D3D11On12 in EXP3292: the D3D11 default state enables the test). */
static void *draw_depth_stencil(AGX_D3D12_OWNER *owner, void *pipeline_state, bool depth_bound) {
  if (depth_bound) return pipeline_state;
  if (!owner->NoDepthDsa) {
    const struct pipe_depth_stencil_alpha_state disabled = {};
    owner->NoDepthDsa = owner->Context->create_depth_stencil_alpha_state(owner->Context, &disabled);
  }
  return owner->NoDepthDsa;
}
/* EXP3303: half of an overlay's message was missing in a windowed game, and
 * the trace could not say whether its draws were cut. Receipt
 * measure-d3d12-strip, only in a full trace, for the first 64 triangle strips
 * of four vertices after a present:
 * {number, width | height << 16, samples, viewport x, y, width, height (the
 * bits of the floats), scissor left, top, right, bottom, DepthReceipt with
 * bit 3 = a depth buffer is bound, first pixel shader hash word}. */
static void strip_receipt(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw, const struct pipe_framebuffer_state *fb) {
  if (draw->Topology != 5u || draw->VertexCount != 4u || draw->Indirect.Buffer || owner->StripReceipts >= 64u ||
      !AdmissionUmdDiagnosticEnabled())
    return;
  const struct pipe_resource *target = draw->NumRtvs && fb->cbufs[0].texture ? fb->cbufs[0].texture : fb->zsbuf.texture;
  UINT values[13] = {owner->StripReceipts++, fb->width | (static_cast<UINT>(fb->height) << 16), target ? target->nr_samples : 0u};
  memcpy(values + 3, draw->Viewport, 4 * sizeof(UINT));
  memcpy(values + 7, &draw->Scissor, 4 * sizeof(UINT));
  values[11] = draw->Pipeline->DepthReceipt | (fb->zsbuf.texture ? 8u : 0u);
  values[12] = static_cast<UINT>(draw->Pipeline->StatsHash[4]);
  AdmissionUmdDiagnostic("measure-d3d12-strip", S_OK, values, 13u);
}
/* EXP3361: a pixel shader that draws right in one frame and wrong in another
 * may be given another state. APPLE_AGX_D3D12_DRAW_TRACE_TAG=<hex>, read once,
 * names it by the word that ends its measure-d3d12-draw lines; unset, 0 or not
 * a number: no lines. */
static UINT draw_trace_tag(void) {
  static volatile LONG state; /* 0 unread, 1 read */
  static volatile UINT tag;
  if (!state) {
    char text[12] = {}, *end = text;
    const DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D12_DRAW_TRACE_TAG", text, sizeof(text));
    const unsigned long value = length && length < sizeof(text) ? strtoul(text, &end, 16) : 0ul;
    tag = end != text && !*end ? static_cast<UINT>(value) : 0u;
    InterlockedExchange(&state, 1);
  }
  return tag;
}
/* Receipt measure-d3d12-tag-draw for the first 16 draws of that shader after a
 * present, as the application bound them:
 * {number, pipeline (its address), vertex shader's first hash word,
 * BlendReceipt, targets | DXGI format of the first << 8,
 * first pixel shader texture: slot (~0: none in a slot), DXGI format of the
 * view, component mapping, width | height << 16, first level | levels << 16,
 * first sampler: slot (~0: none), D3D12 filter, address modes u | v << 4 | w << 8,
 * first constant buffer: slot (~0: none) | words read << 8 | 1 << 16 when the
 * CPU cannot read it, its first eight words (0 where not read)}. */
static void tag_receipt(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw, UINT tag) {
  const AGX_D3D12_GRAPHICS *pso = draw->Pipeline;
  if (static_cast<UINT>(pso->StatsHash[4]) != tag || owner->TagReceipts >= 16u) return;
  UINT values[22] = {owner->TagReceipts++, static_cast<UINT>(reinterpret_cast<uintptr_t>(pso)), static_cast<UINT>(pso->StatsHash[0]),
                     pso->BlendReceipt, draw->NumRtvs | (draw->NumRtvs ? static_cast<UINT>(draw->Rtv[0].Format) << 8 : 0u)};
  values[5] = values[10] = values[13] = ~0u;
  for (UINT i = 0; i < draw->Ps.SrvCount && i < AGX_D3D12_SRV_SLOTS; ++i) {
    const AGX_D3D12_SRV &srv = draw->Ps.Srvs[i];
    if (!srv.Buffer || !srv.Texture) continue;
    const auto *texture = static_cast<const struct pipe_resource *>(srv.Buffer->Resource);
    values[5] = i;
    values[6] = static_cast<UINT>(srv.Format);
    values[7] = srv.ComponentMapping;
    values[8] = texture ? texture->width0 | static_cast<UINT>(texture->height0) << 16 : 0u;
    values[9] = srv.FirstLevel | srv.Levels << 16;
    break;
  }
  for (UINT i = 0; i < AGX_D3D12_SAMPLER_SLOTS; ++i) {
    const AGX_D3D12_SAMPLER &sampler = draw->Ps.Samplers[i];
    if (!sampler.Valid) continue;
    values[10] = i;
    values[11] = sampler.Filter;
    values[12] = sampler.AddressU | sampler.AddressV << 4 | sampler.AddressW << 8;
    break;
  }
  for (UINT i = 0; i < AGX_D3D12_CBV_SLOTS; ++i) {
    const AGX_D3D12_CBV &cbv = draw->Ps.Cbvs[i];
    if (!cbv.Buffer && !cbv.Data) continue;
    const auto *bytes = static_cast<const unsigned char *>(cbv.Buffer ? cbv.Buffer->Cpu : cbv.Data);
    unsigned long long room = cbv.Bytes;
    if (cbv.Buffer) {
      const unsigned long long rest = cbv.Offset < cbv.Buffer->Bytes ? cbv.Buffer->Bytes - cbv.Offset : 0ull;
      if (!room || room > rest) room = rest;
      if (bytes) bytes += cbv.Offset;
    }
    const UINT words = !bytes ? 0u : room >= 32u ? 8u : static_cast<UINT>(room / 4u);
    if (words) memcpy(values + 14, bytes, words * sizeof(UINT));
    values[13] = i | words << 8 | (bytes ? 0u : 1u << 16);
    break;
  }
  AdmissionUmdDiagnostic("measure-d3d12-tag-draw", S_OK, values, 22u);
}

extern "C" HRESULT AgxD3d12OwnerDraw(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw) {
  OwnerLock lock(owner);
  const LONGLONG entered = qpc_now();
  if (!owner || !owner->Context || !draw || !draw->Pipeline || !draw->Pipeline->Vs || draw->NumRtvs > 8)
    return E_INVALIDARG;
  const enum mesa_prim mode = primitive(draw->Topology);
  if (mode == MESA_PRIM_COUNT) return E_NOTIMPL;
  /* C37: patch lists draw exactly with a hull+domain pipeline */
  if ((mode == MESA_PRIM_PATCHES) != (draw->Pipeline->Hs && draw->Pipeline->Ds)) return E_INVALIDARG;
  /* Indirect counts live in the argument buffer, not these direct fields. */
  if (!draw->Indirect.Buffer && (!draw->VertexCount || !draw->InstanceCount)) return S_OK;
  struct pipe_context *pipe = owner->Context;
  /* OV7; AgxD3d12OwnerDrawWithClears has already done this for its draw */
  if (!owner->DrawClears) owner_compute_first(owner);
  AGX_D3D12_GRAPHICS *graphics = draw->Pipeline;
  /* RC74: the variants Asahi compiles in draw_vbo report their statistics */
  const ShaderStatsDraw stats_draw(graphics);
  if (draw->SampleCount != owner->SampleCount || draw->SampleWord != owner->SampleWord) {
    AgxWin32AsahiSetSamplePositions(pipe, draw->SampleCount, draw->SampleWord);
    owner->SampleCount = draw->SampleCount;
    owner->SampleWord = draw->SampleWord;
  }
  /* framebuffer from the RTVs: the size is the smallest bound level */
  struct pipe_framebuffer_state fb = {};
  fb.nr_cbufs = static_cast<uint8_t>(draw->NumRtvs);
  unsigned width = 0, height = 0;
  for (unsigned i = 0; i < draw->NumRtvs; ++i) {
    if (!draw->Rtv[i].Texture || !draw->Rtv[i].Texture->Resource) continue;
    struct pipe_resource *texture = static_cast<struct pipe_resource *>(draw->Rtv[i].Texture->Resource);
    const enum pipe_format format = FormatTranslate(draw->Rtv[i].Format, FALSE);
    if (format == PIPE_FORMAT_NONE || draw->Rtv[i].Level > texture->last_level || !draw->Rtv[i].Layers) return E_INVALIDARG;
    if(texture->target==PIPE_TEXTURE_3D && (draw->Rtv[i].Layers!=1 ||
        draw->Rtv[i].FirstLayer>=texture_layer_extent(texture,draw->Rtv[i].Level))) return E_INVALIDARG;
    fb.cbufs[i].format = format;
    fb.cbufs[i].level = draw->Rtv[i].Level;
    fb.cbufs[i].first_layer = static_cast<uint16_t>(draw->Rtv[i].FirstLayer);
    fb.cbufs[i].last_layer = static_cast<uint16_t>(draw->Rtv[i].FirstLayer + draw->Rtv[i].Layers - 1);
    fb.cbufs[i].texture = texture;
    const unsigned w = level_extent(texture->width0, draw->Rtv[i].Level), h = level_extent(texture->height0, draw->Rtv[i].Level);
    width = width && width < w ? width : w;
    height = height && height < h ? height : h;
  }
  if (const AGX_D3D12_BUFFER *dsv = draw->Dsv.Texture) {
    /* C6f: the depth-stencil view joins the framebuffer and its size */
    struct pipe_resource *texture = static_cast<struct pipe_resource *>(dsv->Resource);
    const enum pipe_format format = FormatTranslate(draw->Dsv.Format, TRUE);
    if (!texture || format == PIPE_FORMAT_NONE || draw->Dsv.Level > texture->last_level || !draw->Dsv.Layers)
      return E_INVALIDARG;
    fb.zsbuf.format = format;
    fb.zsbuf.level = draw->Dsv.Level;
    fb.zsbuf.first_layer = static_cast<uint16_t>(draw->Dsv.FirstLayer);
    fb.zsbuf.last_layer = static_cast<uint16_t>(draw->Dsv.FirstLayer + draw->Dsv.Layers - 1);
    fb.zsbuf.texture = texture;
    const unsigned w = level_extent(texture->width0, draw->Dsv.Level), h = level_extent(texture->height0, draw->Dsv.Level);
    width = width && width < w ? width : w;
    height = height && height < h ? height : h;
  }
  if (!draw->NumRtvs && !draw->Dsv.Texture) {
    width = no_attachment_extent(draw->Viewport[0], draw->Viewport[2]);
    height = no_attachment_extent(draw->Viewport[1], draw->Viewport[3]);
    fb.samples = 1;
  }
  if (!width || !height) return E_INVALIDARG;
  fb.width = width;
  fb.height = height;
  fb.layers = 1;
  strip_receipt(owner, draw, &fb);
  if (const UINT tag = draw_trace_tag()) tag_receipt(owner, draw, tag);
  /* vertex elements with this draw's strides (cached per pipeline) */
  struct pipe_vertex_element elements[AGX_D3D12_MAX_ELEMENTS] = {};
  unsigned count = 0, vb_count = 0;
  bool strides_match = graphics->Velems != NULL;
  for (unsigned i = 0; i < graphics->NumElements; ++i) {
    const unsigned r = graphics->Element[i].Register, slot = graphics->Element[i].Slot;
    elements[r].src_offset = static_cast<uint16_t>(graphics->Element[i].Offset);
    elements[r].vertex_buffer_index = static_cast<uint8_t>(slot);
    elements[r].src_format = static_cast<uint8_t>(graphics->Element[i].Format);
    elements[r].src_stride = draw->Vb[slot].Stride;
    elements[r].instance_divisor = graphics->Element[i].Divisor;
    count = count > r + 1 ? count : r + 1;
    vb_count = vb_count > slot + 1 ? vb_count : slot + 1;
    strides_match = strides_match && graphics->VelemsStrides[slot] == draw->Vb[slot].Stride;
  }
  for (unsigned r = 0; r < count; ++r)
    if (!elements[r].src_format) elements[r].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT; /* a hole reads vertex 0 of slot 0 */
  if (count && !strides_match) {
    if (graphics->Velems) pipe->delete_vertex_elements_state(pipe, graphics->Velems);
    graphics->Velems = pipe->create_vertex_elements_state(pipe, count, elements);
    for (unsigned s = 0; s < AGX_D3D12_VB_SLOTS; ++s) graphics->VelemsStrides[s] = draw->Vb[s].Stride;
    if (!graphics->Velems) return E_OUTOFMEMORY;
  }
  struct pipe_vertex_buffer buffers[AGX_D3D12_VB_SLOTS] = {};
  for (unsigned s = 0; s < vb_count; ++s) {
    const AGX_D3D12_BUFFER *buffer = draw->Vb[s].Buffer;
    if (!buffer) continue;
    if (!buffer->Resource || draw->Vb[s].Offset >= buffer->Bytes) return E_INVALIDARG;
    buffers[s].buffer.resource = static_cast<struct pipe_resource *>(buffer->Resource);
    buffers[s].buffer_offset = static_cast<unsigned>(draw->Vb[s].Offset);
  }
  if (!owner->DrawFramebufferValid || memcmp(&owner->DrawFramebuffer, &fb, sizeof(fb))) {
    pipe->set_framebuffer_state(pipe, &fb);
    owner->DrawFramebuffer = fb;
    owner->DrawFramebufferValid = true;
  }
  if (owner->DrawClears) { /* rc76: AgxD3d12OwnerDrawWithClears */
    const HRESULT cleared = draw_absorb_clears(owner, draw, &fb);
    if (FAILED(cleared)) return cleared;
    if (!owner->DrawFramebufferValid) { /* they ran on their own framebuffers */
      pipe->set_framebuffer_state(pipe, &fb);
      owner->DrawFramebuffer = fb;
      owner->DrawFramebufferValid = true;
    }
  }
  pipe->bind_vs_state(pipe, graphics->Vs);
  if (!graphics->Fs && !owner->EmptyFs) owner->EmptyFs = util_make_empty_fragment_shader(pipe);
  if (!graphics->Fs && !owner->EmptyFs) return E_OUTOFMEMORY;
  pipe->bind_fs_state(pipe, graphics->Fs ? graphics->Fs : owner->EmptyFs);
  pipe->bind_gs_state(pipe, graphics->Gs); /* C27: NULL unbinds a previous draw's GS */
  pipe->bind_tcs_state(pipe, graphics->Hs); /* C37: likewise the tessellation stages */
  pipe->bind_tes_state(pipe, graphics->Ds);
  if (mode == MESA_PRIM_PATCHES) pipe->set_patch_vertices(pipe, static_cast<uint8_t>(draw->Topology - 32));
  pipe->bind_blend_state(pipe, graphics->Blend);
  void *const depth_stencil = draw_depth_stencil(owner, graphics->DepthStencil, fb.zsbuf.texture != NULL);
  if (!depth_stencil) return E_OUTOFMEMORY;
  pipe->bind_depth_stencil_alpha_state(pipe, depth_stencil);
  pipe->bind_rasterizer_state(pipe, graphics->Rasterizer);
  if (!count && !owner->EmptyVelems) owner->EmptyVelems = pipe->create_vertex_elements_state(pipe, 0, NULL);
  if (!count && !owner->EmptyVelems) return E_OUTOFMEMORY;
  pipe->bind_vertex_elements_state(pipe, count ? graphics->Velems : owner->EmptyVelems);
  pipe->set_vertex_buffers(pipe, vb_count, buffers);
  const float hw = draw->Viewport[2] / 2.0f, hh = draw->Viewport[3] / 2.0f;
  const struct pipe_viewport_state viewport = d3d_viewport(draw->Viewport);
  pipe->set_viewport_states(pipe, 0, 1, &viewport);
  const struct pipe_scissor_state scissor = d3d_scissor(&draw->Scissor);
  pipe->set_scissor_states(pipe, 0, 1, &scissor);
  if (draw->MoreViewportCount || owner->MoreViewports) set_more_viewports(owner, draw);
  struct pipe_blend_color blend_color = {};
  for (unsigned i = 0; i < 4; ++i) blend_color.color[i] = draw->BlendFactor[i];
  pipe->set_blend_color(pipe, &blend_color);
  struct pipe_stencil_ref ref = {};
  ref.ref_value[0] = ref.ref_value[1] = static_cast<uint8_t>(draw->StencilRef);
  pipe->set_stencil_ref(pipe, ref);
  pipe->set_sample_mask(pipe, graphics->SampleMask); /* C32 */
  /* C6e: sampler states of each stage for this draw */
  void *vs_samplers[AGX_D3D12_SAMPLER_SLOTS] = {}, *ps_samplers[AGX_D3D12_SAMPLER_SLOTS] = {};
  HRESULT hr = S_OK;
  unsigned vs_sampler_count = 0, ps_sampler_count = 0;
  for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS; ++i) {
    if (draw->Vs.Samplers[i].Valid && SUCCEEDED(hr)) {
      vs_samplers[i] = create_sampler(pipe, &draw->Vs.Samplers[i]);
      if (!vs_samplers[i]) hr = E_OUTOFMEMORY;
      else vs_sampler_count = i + 1;
    }
    if (draw->Ps.Samplers[i].Valid && SUCCEEDED(hr)) {
      ps_samplers[i] = create_sampler(pipe, &draw->Ps.Samplers[i]);
      if (!ps_samplers[i]) hr = E_OUTOFMEMORY;
      else ps_sampler_count = i + 1;
    }
  }
  if (vs_sampler_count) pipe->bind_sampler_states(pipe, MESA_SHADER_VERTEX, 0, vs_sampler_count, vs_samplers);
  if (ps_sampler_count) pipe->bind_sampler_states(pipe, MESA_SHADER_FRAGMENT, 0, ps_sampler_count, ps_samplers);
  struct pipe_sampler_view *vs_views[AGX_D3D12_SRV_SLOTS] = {}, *ps_views[AGX_D3D12_SRV_SLOTS] = {};
  unsigned vs_view_count = 0, ps_view_count = 0;
  if (SUCCEEDED(hr)) hr = bind_stage(pipe, MESA_SHADER_VERTEX, draw->Vs.Cbvs, draw->Vs.Srvs, draw->Vs.Uavs, vs_views, &vs_view_count, draw->Pipeline->VsSrvDimensions, draw->Pipeline->VsUavDimensions, draw->Vs.SrvCount,
                                     draw->Pipeline->Unchecked[AGX_D3D12_HEAP_VS].Cbvs,
                                     zero_constants(owner, draw->Pipeline->Unchecked[AGX_D3D12_HEAP_VS].Cbvs));
  if (SUCCEEDED(hr))
    hr = bind_stage(pipe, MESA_SHADER_FRAGMENT, draw->Ps.Cbvs, draw->Ps.Srvs, draw->Ps.Uavs, ps_views, &ps_view_count, draw->Pipeline->PsSrvDimensions, draw->Pipeline->PsUavDimensions, draw->Ps.SrvCount,
                    draw->Pipeline->Unchecked[AGX_D3D12_HEAP_PS].Cbvs,
                    zero_constants(owner, draw->Pipeline->Unchecked[AGX_D3D12_HEAP_PS].Cbvs));
  /* C27/C37: the optional stages' bindings and samplers */
  const struct {
    mesa_shader_stage stage;
    const void *shader;
    const decltype(draw->Gs) *bind;
    const uint8_t *srv_dimensions, *uav_dimensions;
  } optional[kOptionalStages] = {
      {MESA_SHADER_GEOMETRY, graphics->Gs, &draw->Gs, graphics->GsSrvDimensions, graphics->GsUavDimensions},
      {MESA_SHADER_TESS_CTRL, graphics->Hs, &draw->Hs, graphics->HsSrvDimensions, graphics->HsUavDimensions},
      {MESA_SHADER_TESS_EVAL, graphics->Ds, &draw->Ds, graphics->DsSrvDimensions, graphics->DsUavDimensions}};
  OptionalStage *stages = NULL;
  if (SUCCEEDED(hr) && (graphics->Gs || graphics->Hs || graphics->Ds)) {
    stages = static_cast<OptionalStage *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, kOptionalStages * sizeof(OptionalStage)));
    if (!stages && SUCCEEDED(hr)) hr = E_OUTOFMEMORY;
  }
  for (unsigned s = 0; stages && s < kOptionalStages && SUCCEEDED(hr); ++s) {
    OptionalStage &o = stages[s];
    o.stage = optional[s].stage;
    if (!optional[s].shader) continue;
    o.bound = true;
    for (unsigned i = 0; i < AGX_D3D12_SAMPLER_SLOTS && SUCCEEDED(hr); ++i) {
      if (!optional[s].bind->Samplers[i].Valid) continue;
      o.samplers[i] = create_sampler(pipe, &optional[s].bind->Samplers[i]);
      if (!o.samplers[i]) hr = E_OUTOFMEMORY;
      else o.sampler_count = i + 1;
    }
    if (o.sampler_count) pipe->bind_sampler_states(pipe, o.stage, 0, o.sampler_count, o.samplers);
    if (SUCCEEDED(hr))
      hr = bind_stage(pipe, o.stage, optional[s].bind->Cbvs, optional[s].bind->Srvs, optional[s].bind->Uavs, o.views,
                      &o.view_count, optional[s].srv_dimensions, optional[s].uav_dimensions,
                      optional[s].bind->SrvCount, graphics->Unchecked[root_view_stage(o.stage)].Cbvs,
                      zero_constants(owner, graphics->Unchecked[root_view_stage(o.stage)].Cbvs));
  }
  /* FL 11_1: viewport 0 for the TIR expansion GS (after the GS stage's
   * own constant buffers): viewport = ndc * scale + offset */
  owner->TirViewportValid = SUCCEEDED(hr) && (graphics->TirSamples || graphics->Conservative);
  if (owner->TirViewportValid) {
    const float vp[4] = {hw, -hh, hw + draw->Viewport[0], hh + draw->Viewport[1]};
    memcpy(owner->TirViewport, vp, sizeof(vp));
    struct pipe_constant_buffer cb = {};
    cb.buffer_size = sizeof(vp);
    cb.user_buffer = vp;
    pipe->set_constant_buffer(pipe, MESA_SHADER_GEOMETRY, DXBC_TIR_GS_CB, &cb);
  }
  if (FAILED(hr)) {
    unbind_stage(pipe, MESA_SHADER_VERTEX, vs_views, AGX_D3D12_SRV_SLOTS);
    unbind_stage(pipe, MESA_SHADER_FRAGMENT, ps_views, AGX_D3D12_SRV_SLOTS);
    release_samplers(pipe, vs_samplers, vs_sampler_count, ps_samplers, ps_sampler_count);
    release_optional_stages(pipe, stages, true);
    return hr;
  }
  struct pipe_draw_info info = {};
  info.mode = static_cast<uint8_t>(mode);
  info.start_instance = draw->StartInstance;
  info.instance_count = draw->InstanceCount;
  struct pipe_draw_start_count_bias range = {};
  range.start = draw->StartVertex;
  range.count = draw->VertexCount;
  if (draw->IndexSize) {
    /* Direct draws fold the view base into StartIndex. Indirect arguments
     * supply StartIndex on the GPU, so the native IB address carries it. */
    AGX_D3D12_BUFFER zeros = {};
    const bool no_indices = !draw->IndexBuffer && !draw->Indirect.Buffer && draw->IndexSize == 2 &&
                            draw->VertexCount <= AGX_D3D12_ZERO_INDICES_MAX;
    if (no_indices) {
      struct pipe_resource *resource = zero_indices(owner, draw->VertexCount);
      zeros.Resource = resource;
      zeros.Bytes = resource ? resource->width0 : 0u;
    }
    const AGX_D3D12_BUFFER *ib = draw->IndexBuffer ? draw->IndexBuffer : &zeros;
    if (!ib->Resource || (draw->IndexSize != 2 && draw->IndexSize != 4) || draw->IndexOffset % draw->IndexSize ||
        draw->IndexOffset >= ib->Bytes ||
        draw->IndexOffset >= static_cast<struct pipe_resource *>(ib->Resource)->width0) {
      unbind_stage(pipe, MESA_SHADER_VERTEX, vs_views, vs_view_count);
      unbind_stage(pipe, MESA_SHADER_FRAGMENT, ps_views, ps_view_count);
      release_samplers(pipe, vs_samplers, vs_sampler_count, ps_samplers, ps_sampler_count);
      release_optional_stages(pipe, stages, false);
      return no_indices && !ib->Resource ? E_OUTOFMEMORY : E_INVALIDARG;
    }
    info.index_size = static_cast<uint16_t>(draw->IndexSize);
    info.index.resource = static_cast<struct pipe_resource *>(ib->Resource);
    info.primitive_restart = draw->RestartIndex != 0;
    info.restart_index = draw->RestartIndex;
    if (!draw->Indirect.Buffer)
      range.start += static_cast<unsigned>(draw->IndexOffset / draw->IndexSize);
    range.index_bias = draw->BaseVertex;
  }
  /* C14: indirect draws read count/instances/start from the argument buffer */
  struct pipe_draw_indirect_info indirect = {};
  const AGX_D3D12_INDIRECT *in = &draw->Indirect;
  if (in->Buffer) {
    const unsigned args = draw->IndexSize ? 20u : 16u;
    const bool bad = !in->Buffer->Resource || !in->MaxCount || in->Stride < args || (in->Stride & 3u) ||
                     (in->Offset & 3u) || in->Buffer->Bytes > 0xffffffffull ||
                     in->Offset > in->Buffer->Bytes || args > in->Buffer->Bytes - in->Offset ||
                     in->MaxCount - 1u > (in->Buffer->Bytes - in->Offset - args) / in->Stride ||
                     (in->CountBuffer && (!in->CountBuffer->Resource || (in->CountOffset & 3u) ||
                      in->CountBuffer->Bytes > 0xffffffffull || in->CountOffset > in->CountBuffer->Bytes ||
                      4u > in->CountBuffer->Bytes - in->CountOffset));
    if (bad) {
      unbind_stage(pipe, MESA_SHADER_VERTEX, vs_views, vs_view_count);
      unbind_stage(pipe, MESA_SHADER_FRAGMENT, ps_views, ps_view_count);
      release_samplers(pipe, vs_samplers, vs_sampler_count, ps_samplers, ps_sampler_count);
      release_optional_stages(pipe, stages, false);
      return E_INVALIDARG;
    }
    indirect.buffer = static_cast<struct pipe_resource *>(in->Buffer->Resource);
    indirect.offset = static_cast<unsigned>(in->Offset);
    indirect.stride = in->Stride;
    indirect.draw_count = in->MaxCount;
    if (in->CountBuffer) {
      indirect.indirect_draw_count = static_cast<struct pipe_resource *>(in->CountBuffer->Resource);
      indirect.indirect_draw_count_offset = static_cast<unsigned>(in->CountOffset);
    }
  }
  /* C39: stream-output targets at the views' buffer ranges; the D3D12
   * filled size (bytes written from BufferLocation) is the target's append
   * offset: copied in before the draw and back out after it, on the GPU in
   * submission order */
  struct pipe_stream_output_target *so[4] = {};
  unsigned so_count = 0;
  for (unsigned t = 0; graphics->Xfb && t < 4; ++t) {
    const auto &v = draw->So[t];
    if (!v.Buffer || !v.Buffer->Resource || !v.Filled || !v.Filled->Resource || v.Offset > v.Buffer->Bytes ||
        v.Size > v.Buffer->Bytes - v.Offset || v.Buffer->Bytes > 0xffffffffull || v.FilledOffset > 0x7ffffffbull ||
        v.FilledOffset + 4u > v.Filled->Bytes)
      continue;
    so[t] = pipe->create_stream_output_target(pipe, static_cast<struct pipe_resource *>(v.Buffer->Resource),
                                              static_cast<unsigned>(v.Offset), static_cast<unsigned>(v.Size));
    struct pipe_resource *offset = so[t] ? AgxWin32AsahiStreamOutputOffset(so[t]) : NULL;
    so_count = t + 1; /* cleanup includes a target whose offset allocation failed */
    if (!offset) { hr = E_OUTOFMEMORY; break; }
    if (offset) {
      struct pipe_box box = {}; /* R8_UNORM buffers: bytes */
      box.x = static_cast<int>(v.FilledOffset);
      box.width = 4;
      box.height = box.depth = 1;
      pipe->resource_copy_region(pipe, offset, 0, 0, 0, 0, static_cast<struct pipe_resource *>(v.Filled->Resource), 0, &box);
    }
  }
  if (SUCCEEDED(hr) && so_count) {
    const unsigned append[4] = {~0u, ~0u, ~0u, ~0u};
    pipe->set_stream_output_targets(pipe, so_count, so, append, mode);
  }
  /* Native feedback/XFB legalization may flush the current batch. Bind heap
   * resources and batch-relative sampler handles only after that boundary,
   * including each recursive native draw which may select another batch. */
  AgxD3d12DrawHeapBindings heap_bindings = {owner, S_OK};
  const LONGLONG bound = qpc_now();
  /* The native wrapper generates eligible GPU streams before rendering.
   * Other counted draws read only the count before entering a render batch. */
  AgxWin32AsahiSetIndirectIndexBuffer(pipe, in->Buffer && draw->IndexSize ? info.index.resource : NULL,
                                     static_cast<unsigned>(draw->IndexOffset));
  /* B-E: the per-draw gate on the open compute batch's ranges, scoped to this draw_vbo */
  AgxWin32AsahiSetExpandBefore(pipe, in->Buffer ? owner_expand_before_verdict() : 0);
  AgxWin32AsahiSetDrawBindings(pipe, bind_draw_heaps, &heap_bindings);
  if (!in->Buffer || indirect.draw_count) {
    if (SUCCEEDED(hr)) pipe->draw_vbo(pipe, &info, 0, in->Buffer ? &indirect : NULL, &range, 1);
  }
  const LONGLONG drawn = qpc_now();
  AgxWin32AsahiSetExpandBefore(pipe, 0);
  AgxWin32AsahiSetIndirectIndexBuffer(pipe, NULL, 0);
  AgxWin32AsahiSetDrawBindings(pipe, NULL, NULL);
  if (SUCCEEDED(hr)) hr = heap_bindings.Result;
  if (SUCCEEDED(hr) && AgxWin32AsahiContextFaulted(pipe)) hr = owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
  unbind_heaps(owner, false);
  if (so_count) {
    pipe->set_stream_output_targets(pipe, 0, NULL, NULL, mode);
    for (unsigned t = 0; t < so_count; ++t) {
      if (!so[t]) continue;
      struct pipe_resource *offset = AgxWin32AsahiStreamOutputOffset(so[t]);
      if (SUCCEEDED(hr) && offset) {
        struct pipe_box box = {};
        box.width = 4;
        box.height = box.depth = 1;
        pipe->resource_copy_region(pipe, static_cast<struct pipe_resource *>(draw->So[t].Filled->Resource), 0,
                                   static_cast<unsigned>(draw->So[t].FilledOffset), 0, 0, offset, 0, &box);
      }
      pipe->stream_output_target_destroy(pipe, so[t]);
    }
  }
  /* the batch holds what the draw read; drop the stage bindings */
  unbind_stage(pipe, MESA_SHADER_VERTEX, vs_views, vs_view_count);
  unbind_stage(pipe, MESA_SHADER_FRAGMENT, ps_views, ps_view_count);
  release_samplers(pipe, vs_samplers, vs_sampler_count, ps_samplers, ps_sampler_count);
  release_optional_stages(pipe, stages, false);
  if (in->Buffer) stream_keep_receipt(owner, pipe);
  if (FAILED(hr)) return hr;
  if (in->Buffer && (in->CountBuffer || in->MaxCount > 1)) {
    /* Per successful call, independent of the capped perf-reason table:
     * path (2 CPU count fallback, 3 GPU stream; 1 retired), MaxCount,
     * total draw_vbo us, native state/stream encode us, fallback reason,
     * PF1 fold outcome (0 none or switch off, 1 the kernel joined the open
     * compute batch, 0x100 | refusal reason; appended, the first five keep
     * their places). Get the path actually emitted: topology alone cannot
     * identify queries, passthrough GS or other native lowering. Zero means
     * ordinary uncounted. */
    unsigned metrics[4] = {};
    AgxWin32AsahiIndirectMetrics(pipe, metrics);
    receipt("measure-d3d12-counted-path", S_OK, metrics[0], in->MaxCount,
            qpc_us(drawn - bound), metrics[1], metrics[2], metrics[3]);
  }
  ++owner->PendingDraws;
  owner->TimeBind += bound - entered;
  owner->TimeDrawVbo += drawn - bound;
  if (in->Buffer) owner->TimeDrawVboIndirect += drawn - bound;
  if (drawn - bound > owner->MaxDrawVbo) owner->MaxDrawVbo = drawn - bound;
  if (qpc_us(drawn - bound) >= 1000u) ++owner->SlowDraws;
  owner->TimeUnbind += qpc_now() - drawn;
  ++owner->TimedDraws;
  return S_OK;
}

extern "C" HRESULT AgxD3d12OwnerDrawWithClears(AGX_D3D12_OWNER *owner, const AGX_D3D12_DRAW *draw,
                                               const AGX_D3D12_DRAW_CLEAR *clears, unsigned count,
                                               unsigned *absorbed, unsigned *reason) {
  OwnerLock lock(owner);
  if (absorbed) *absorbed = 0;
  if (reason) *reason = AGX_D3D12_ABSORB_OK;
  if (!count) return AgxD3d12OwnerDraw(owner, draw);
  if (!owner || !clears) return E_INVALIDARG;
  if (owner->Context) owner_compute_first(owner); /* OV7: before the clears too */
  owner->DrawClears = clears;
  owner->DrawClearCount = count;
  owner->DrawClearsAbsorbed = 0;
  owner->DrawClearReason = AGX_D3D12_ABSORB_EARLY;
  HRESULT hr = draw ? AgxD3d12OwnerDraw(owner, draw) : S_OK; /* no draw: the clears alone */
  if (owner->DrawClears) {
    /* The draw returned before binding its framebuffer, so it changed no
     * GPU state: its clears run now as they would have run before it. */
    owner->DrawClears = NULL;
    const HRESULT cleared = run_draw_clears(owner, clears, count);
    if (FAILED(cleared)) hr = cleared;
  }
  if (absorbed) *absorbed = owner->DrawClearsAbsorbed;
  if (reason) *reason = owner->DrawClearReason;
  return hr;
}

/* RC65 (EXP1985): at Execute start, before the replay, move the dirty runs
 * of persistent private-staging heaps into a native ring slice and record
 * GPU copies from it into their canonical BOs; the copies are submitted
 * alone, so that submission names exactly the ring targets as written (the
 * UMD neither marks them GpuWritten nor uploads them again). In GPU order
 * the copy runs after every earlier reader (no WAR) and before this replay.
 * Whatever the ring cannot take keeps the per-run copy escape path. Receipt
 * measure-d3d12-upload-ring {1, ring slots, copies, ring bytes lo/hi,
 * fallback slots, fallback dirty bytes lo/hi, fallback reasons
 * (umd_upload_ring.h), invalidated slots, 1 accepted | 2 refused | 4 ring
 * disabled, ring used, ring capacity, stage us, flush us}, once per Execute
 * with ring activity or a fallback.
 *
 * rc94 (EXP2028a GravityMark D3D12 HD 50k): that submission was a compute
 * job of its own every Execute -- 8 us of GPU work behind 0.31 ms of launch
 * and completion (c_empty), then the Execute's leading compute dispatches
 * paid a second compute launch (0.24 ms). The copies now stay in the
 * context's compute batch and the leading dispatches join it: one CDM
 * stream, Asahi's barrier after every launch (agx_launch_internal), so the
 * copies still complete before any of them starts. The first command that
 * is not a plain dispatch, a dispatch that may write a copy target, and the
 * replay's end submit them (AgxD3d12OwnerUploadBoundary); every later
 * submission is then ordered after them as before. Status bit 8 of the
 * receipt: dispatches joined the copies. APPLE_AGX_D3D12_UPLOAD_RING_ALONE=1
 * restores the RC65 submission. */
#ifdef APPLE_AGX_GPUVA_WINSYS
#define AGX_D3D12_UPLOAD_RING_MERGED 8u
static bool upload_ring_alone() {
  static const int alone = [] {
    char value[2] = {};
    return GetEnvironmentVariableA("APPLE_AGX_D3D12_UPLOAD_RING_ALONE", value, sizeof(value)) == 1 &&
           value[0] == '1' ? 1 : 0;
  }();
  return alone != 0;
}
static void upload_ring_report(AGX_D3D12_OWNER *owner, UINT status, UINT stage_us, LONGLONG flush_ticks) {
  const ADMISSION_UMD_UPLOAD_RING *ring = &owner->UploadRing;
  const UINT values[15] = {1u, ring->Slots, ring->Copies, static_cast<UINT>(ring->Bytes),
      static_cast<UINT>(ring->Bytes >> 32), ring->Fallbacks, static_cast<UINT>(ring->FallbackBytes),
      static_cast<UINT>(ring->FallbackBytes >> 32), ring->FallbackReasons, ring->Invalidated,
      status | (ring->Disabled ? 4u : 0u), ring->Ring.Used, ring->Ring.Capacity,
      stage_us, qpc_us(flush_ticks)};
  AdmissionUmdDiagnostic("measure-d3d12-upload-ring", S_OK, values, 15u);
}
/* After the submission that carried the copies: accepted when the context's
 * newest fence passed the one before them and the context is not faulted. */
static void upload_ring_submitted(AGX_D3D12_OWNER *owner, unsigned long long before, UINT merged,
                                  UINT stage_us, LONGLONG flush_ticks) {
  const unsigned long long fence = AgxWin32AsahiContextNewestFence(owner->Context);
  const int accepted = fence > before && !AgxWin32AsahiContextFaulted(owner->Context);
  (void)AdmissionUmdGpuvaUploadRingFinish(&owner->Runtime, &owner->UploadRing, accepted, accepted ? fence : 0ull);
  upload_ring_report(owner, (accepted ? 1u : 2u) | merged, stage_us, flush_ticks);
}
/* Whether a dispatch with these slot UAVs and compute heap writes may write
 * a deferred copy's target. Its submission could not mark that write
 * (mark_written skips UploadRingPending slots), so it must not share it. */
static bool upload_deferred_written(const AGX_D3D12_OWNER *owner, const AGX_D3D12_UAV *uavs) {
  const AGX_D3D12_HEAP_BINDING &heap = owner->PendingHeaps[AGX_D3D12_HEAP_CS];
  for (UINT c = 0; c < owner->UploadDeferredCopies; ++c) {
    const void *target = owner->UploadTargets[owner->UploadCopies[c].Target].Resource;
    for (unsigned u = 0; u < AGX_D3D12_UAV_SLOTS; ++u)
      if ((uavs[u].Buffer && uavs[u].Buffer->Resource == target) ||
          (uavs[u].Counter && uavs[u].Counter->Resource == target)) return true;
    for (unsigned w = 0; heap.Writes && w < heap.WriteCount; ++w)
      if (heap.Writes[w].Resource == target) return true;
  }
  return false;
}
#endif

/* rc94: Dispatch 1 before a plain dispatch (it may join deferred copies),
 * 0 before any other command and at the replay's end, 2 for a dispatch that
 * may write a copy target. Receipt measure-d3d12-upload-merge {dispatches
 * joined, copies, 1 when a submission the dispatches caused carried them,
 * Dispatch}. */
extern "C" void AgxD3d12OwnerUploadBoundary(AGX_D3D12_OWNER *owner, int dispatch) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!owner || !owner->Context || !owner->UploadDeferred) return;
  const bool submitted = AgxWin32AsahiContextNewestFence(owner->Context) > owner->UploadDeferredBefore;
  if (!submitted && dispatch == 1 && !AgxWin32AsahiContextFaulted(owner->Context)) return;
  LONGLONG flush_ticks = 0;
  if (!submitted) {
    const LONGLONG flush_start = qpc_now();
    owner->Context->flush(owner->Context, NULL, 0);
    flush_ticks = qpc_now() - flush_start;
  }
  owner->UploadDeferred = 0u;
  upload_ring_submitted(owner, owner->UploadDeferredBefore,
                        owner->UploadDeferredJoined ? AGX_D3D12_UPLOAD_RING_MERGED : 0u,
                        owner->UploadDeferredStageUs, flush_ticks);
  const UINT values[4] = {owner->UploadDeferredJoined, owner->UploadDeferredCopies, submitted ? 1u : 0u,
                          static_cast<UINT>(dispatch)};
  AdmissionUmdDiagnostic("measure-d3d12-upload-merge", S_OK, values, 4u);
#endif
  (void)owner;
  (void)dispatch;
}

extern "C" void AgxD3d12OwnerStageUploads(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!owner || !owner->Context || !owner->UploadRingResource || owner->UploadRing.Disabled ||
      !owner->UploadTargetCount) return;
  /* rc94: every replay reaches its boundary; never let copies of one
   * Execute wait into the next one */
  if (owner->UploadDeferred) AgxD3d12OwnerUploadBoundary(owner, 0);
  ADMISSION_UMD_UPLOAD_RING *ring = &owner->UploadRing;
  const LONGLONG start = qpc_now();
  ring->Slots = ring->Copies = ring->Fallbacks = ring->FallbackReasons = ring->Invalidated = 0u;
  ring->Bytes = ring->FallbackBytes = 0ull;
  UINT count = 0u;
  AdmissionUmdGpuvaUploadRingRetire(&owner->Runtime, ring);
  /* Unsubmitted recorded work would share the copy batch. */
  if (owner->PendingDraws || owner->PendingCopies || owner->PendingDispatches) {
    ring->FallbackReasons |= ADMISSION_UMD_UPLOAD_FALLBACK_PENDING;
  } else {
    for (UINT i = 0; i < owner->UploadTargetCount; ++i)
      (void)AdmissionUmdGpuvaUploadRingStage(&owner->Runtime, owner->UploadTargets[i].Token, i, ring,
                                             owner->UploadCopies, ADMISSION_UMD_UPLOAD_RING_COPIES, &count);
  }
  if (count) {
    for (UINT i = 0; i < count; ++i) {
      const ADMISSION_UMD_UPLOAD_COPY &copy = owner->UploadCopies[i];
      struct pipe_box box = {};
      box.x = static_cast<int>(copy.RingOffset);
      box.width = static_cast<int>(copy.Bytes);
      box.height = 1;
      box.depth = 1;
      owner->Context->resource_copy_region(owner->Context, owner->UploadTargets[copy.Target].Resource, 0,
                                           static_cast<unsigned>(copy.Offset), 0, 0, owner->UploadRingResource,
                                           0, &box);
    }
    const unsigned long long before = AgxWin32AsahiContextNewestFence(owner->Context);
    if (!upload_ring_alone()) {
      owner->UploadDeferred = 1u;
      owner->UploadDeferredCopies = count;
      owner->UploadDeferredJoined = 0u;
      owner->UploadDeferredBefore = before;
      owner->UploadDeferredStageUs = qpc_us(qpc_now() - start);
      return;
    }
    const LONGLONG flush_start = qpc_now();
    owner->Context->flush(owner->Context, NULL, 0);
    const LONGLONG flush_ticks = qpc_now() - flush_start;
    upload_ring_submitted(owner, before, 0u, qpc_us(qpc_now() - start), flush_ticks);
    return;
  }
  if (ring->Fallbacks || ring->Invalidated || ring->FallbackReasons)
    upload_ring_report(owner, 0u, qpc_us(qpc_now() - start), 0);
#else
  (void)owner;
#endif
}

static HRESULT submit_owner(AGX_D3D12_OWNER *owner, HANDLE context) {
  OwnerLock lock(owner);
  if (!owner || !owner->Context) return E_INVALIDARG;
#if defined(AGX_D3D12_OWNER_OV3)
  owner_resolve_drain(owner, kResolveDrainUnflushed); /* OV3: normally empty (replay end) */
  owner_occlusion_drain(owner, kResolveDrainUnflushed);
#endif
  if (owner->PendingDraws) {
    /* drop the draw bindings so they never outlive the heaps */
    struct pipe_framebuffer_state empty = {};
    owner->Context->set_framebuffer_state(owner->Context, &empty);
    owner->DrawFramebufferValid = false;
    owner->Context->set_vertex_buffers(owner->Context, 0, NULL);
    owner->PendingDraws = 0;
  }
  const UINT copies = owner->PendingCopies | (owner->PendingDispatches << 16);
  owner->PendingCopies = owner->PendingDispatches = 0;
  const LONGLONG flush_start = qpc_now();
  owner->Context->flush(owner->Context, NULL, 0);
  const LONGLONG flushed = qpc_now();
  const unsigned long long fence = AgxWin32AsahiContextNewestFence(owner->Context);
  const int faulted = AgxWin32AsahiContextFaulted(owner->Context);
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* This cache records completed values, not submitted values. Reading the
   * writable cache with an interlocked operation is also safe on x86; the
   * OS's read-only monitored mapping must never be used with an RMW. */
  const unsigned long long completed = !faulted && context && owner->QueueWaitCompleted
      ? static_cast<unsigned long long>(InterlockedCompareExchange64(
            &owner->Runtime.RenderCompletedFence, 0, 0)) : 0ull;
  const bool already_complete = AgxD3d12OwnerFenceComplete(completed, fence);
  AdmissionUmdKernelEnter(AgxUmdKernelQueueWait);
  const HRESULT wait = already_complete ? S_OK : !faulted && context
      ? AgxD3d12QueueWaitForOwner(owner->Kernel, owner->RuntimeDevice, context, owner->Runtime.RenderSyncObject, fence)
      : S_FALSE;
  AdmissionUmdKernelLeave();
  if (context && owner->QueueWaitCompleted) {
    const UINT values[] = {already_complete ? 1u : 0u,
        static_cast<UINT>(fence), static_cast<UINT>(fence >> 32),
        static_cast<UINT>(completed), static_cast<UINT>(completed >> 32)};
    AdmissionUmdDiagnostic("measure-d3d12-queue-completed", wait, values, 5);
  }
#else
  const HRESULT wait = S_FALSE;
#endif
  const bool ordered = wait == S_OK;
  int retired = 1;
  if (!ordered) {
    AgxUmdWaitScope timing(AgxWaitContextRetire);
    retired = AgxWin32AsahiContextRetire(owner->Context, 5000u);
  }
  if (context) {
    const UINT values[] = {ordered ? 1u : 0u, static_cast<UINT>(fence), static_cast<UINT>(fence >> 32)};
    AdmissionUmdDiagnostic("measure-d3d12-queue-wait", wait, values, 3);
  }
  const UINT times[] = {owner->TimedDraws, qpc_us(owner->TimeBind), qpc_us(owner->TimeDrawVbo), qpc_us(owner->TimeUnbind),
                        qpc_us(flushed - flush_start), qpc_us(qpc_now() - flushed),
                        qpc_us(owner->TimeDrawVboIndirect), qpc_us(owner->MaxDrawVbo), owner->SlowDraws};
  AdmissionUmdDiagnostic("measure-d3d12-owner-time", S_OK, times, 9u);
  const UINT dispatch[] = {owner->TimedDispatches, qpc_us(owner->DispatchTicks[0]),
      qpc_us(owner->DispatchTicks[1]), qpc_us(owner->DispatchTicks[2]), qpc_us(owner->DispatchTicks[3])};
  AdmissionUmdDiagnostic("measure-d3d12-dispatch-time", S_OK, dispatch, 5u);
  /* rc101: {lean mode, lean word, barriers left lean, full barriers} since
   * the last submit */
  UINT cdm_barriers[4];
  AgxWin32AsahiContextCdmBarriers(owner->Context, cdm_barriers);
  AdmissionUmdDiagnostic("measure-d3d12-cdm-barriers", S_OK, cdm_barriers, 4u);
  owner_access_set_receipt(); /* ACCESS-SET receipt (GPU-COLD-3 §4), only with APPLE_AGX_D3D12_ACCESS_SET=1 */
  /* BAR1: per compute job {launches << 16 | app dispatches, omitted
   * barriers}, only with APPLE_AGX_D3D12_CDM_JOB_RECEIPT=1 */
  UINT cdm_jobs[13];
  if (const unsigned jobs = AgxWin32AsahiContextCdmJobs(owner->Context, cdm_jobs))
    AdmissionUmdDiagnostic("measure-d3d12-cdm-jobs", S_OK, cdm_jobs, 1u + 2u * (jobs < 6u ? jobs : 6u));
  /* LAUNCH-KINDS: per compute job its driver launches by kind (same switch) */
  UINT cdm_kinds[25];
  if (const unsigned kjobs = AgxWin32AsahiContextCdmKinds(owner->Context, cdm_kinds))
    AdmissionUmdDiagnostic("measure-d3d12-cdm-kinds", S_OK, cdm_kinds, 1u + 6u * (kjobs < 4u ? kjobs : 4u));
  memset(owner->DispatchTicks, 0, sizeof(owner->DispatchTicks));
  owner->TimedDispatches = 0;
  const UINT fences[] = {static_cast<UINT>(fence - owner->ReportedFence), static_cast<UINT>(fence)};
  AdmissionUmdDiagnostic("measure-d3d12-owner-fences", S_OK, fences, 2u);
  owner->ReportedFence = fence;
  owner->TimeBind = owner->TimeDrawVbo = owner->TimeUnbind = 0;
  owner->TimedDraws = 0;
  owner->TimeDrawVboIndirect = owner->MaxDrawVbo = 0;
  owner->SlowDraws = 0;
  const HRESULT hr = retired && !faulted && !AgxWin32AsahiContextFaulted(owner->Context)
                         ? S_OK : owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);
#ifdef APPLE_AGX_GPUVA_WINSYS
  AdmissionUmdGpuCompletionDrain(&owner->Runtime, &owner->CompletionCursor);
#endif
  AgxD3d12OwnerRecordError(owner, hr);
  receipt("measure-d3d12-owner-submit", hr, copies, static_cast<UINT>(retired), static_cast<UINT>(faulted));
  return hr;
}

/* Explicit CPU consumers retain the synchronous contract. Only Execute
 * supplies a queue context for the experimental outgoing completion bridge. */
extern "C" HRESULT AgxD3d12OwnerSubmitAndWait(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  return submit_owner(owner, NULL);
}
/* Before the first signal behind a queue's wait: from here on the buffers of
 * this device are locked with pfnLock2Cb (umd_lock2.h). Under the owner's lock, so that
 * no such call of a thread that has it is still in the kernel. */
extern "C" void AgxD3d12OwnerDeferredWork(AGX_D3D12_OWNER *owner) {
#ifdef APPLE_AGX_GPUVA_WINSYS
  if (!owner || owner->Runtime.Lock2Ingress) return;
  OwnerLock lock(owner);
  (void)InterlockedExchange(&owner->Runtime.Lock2Ingress, 1);
#else
  (void)owner;
#endif
}
extern "C" HRESULT AgxD3d12OwnerSubmitForQueue(AGX_D3D12_OWNER *owner, HANDLE context) {
  OwnerLock lock(owner);
  return submit_owner(owner, context);
}
