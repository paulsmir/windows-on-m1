#ifndef AGX_WIN32_ASAHI_BO_H
#define AGX_WIN32_ASAHI_BO_H

#include "agx_win32_private_only.h"
#include "agx_win32_native_device.h"
#include "agx_win32_wait.h"
#include "agx_win32_reloc_capture.h"
#include <stdint.h>
#ifdef APPLE_AGX_GPUVA_WINSYS
#include "agx_win32_gpuva.h"
#endif

/* EXP1076: with batches kept open (b77d9373) agx_flush_all retires many
 * batches at once and their pool slabs overflowed 16 entries; DWM then
 * re-created ~42 BOs/s, each a MakeResident + map paging-fence wait (phase 2:
 * 9.4 s of a 60 s window drag, 2880/512/256/64 KiB BOs). */
#define AGX_WIN32_BO_GPU_ONLY (1u << 29)

#define AGX_WIN32_BO_CACHE_LIMIT 128u
/* tries again after a refused GPU VA map or CPU map (low memory) */
#define AGX_WIN32_PRESSURE_ATTEMPTS 6u
/* How long a refused creation is tried again, from its first refusal on; the
 * short time while an earlier one failed for good a moment ago. One creation
 * takes up to 3.1 s (the kernel's wait included), under 0.3 s for each that
 * follows. A creation of the application between executions waits outside the
 * D3D12 owner's lock (AgxWin32CreateOutsideHook): replay and present go on. One
 * inside a replay keeps the lock, and both stand still with it. That bounds one
 * creation, not a row of them: about seven refusals in a row pass the 5 s after
 * which Windows calls a window hung. */
#define AGX_WIN32_CREATE_RETRY_NS 500000000ll
/* What the BOs of this backend are when a creation is refused, before anything
 * is given back (receipt, the first AGX_WIN32_REFUSAL_KINDS refusals). Labels
 * tell them apart, so nothing is counted on the way there. Virtual BOs own no
 * memory of their size and are left out. */
#define AGX_WIN32_REFUSAL_KINDS 4u
#define AGX_WIN32_LABEL_UPLOAD_RING "Upload ring"
#define AGX_WIN32_LABEL_DESCRIPTOR_HEAP "Descriptor heap"
enum {
  AgxWin32KindRetired,     /* the cache of released BOs */
  AgxWin32KindStream,      /* geometry stream outputs: idle ones are the spares */
  AgxWin32KindUploadRing,
  AgxWin32KindDescriptors, /* shader-visible descriptor heaps */
  AgxWin32KindShader,      /* shader code and its open pack */
  AgxWin32KindBuffer,      /* heaps and buffers of the application */
  AgxWin32KindTexture,     /* textures and targets of the application */
  AgxWin32KindOther,       /* command pools and small buffers of the driver */
  AgxWin32KindCount
};
/* leave 1: the calling thread leaves the lock around this backend if its caller
 * allows that; 0: it holds it again. Called in pairs. NULL: always held. */
extern void (*AgxWin32CreateOutsideHook)(int leave);
/* values: {KiB, KiB of those no submission in flight names} of each kind */
extern void (*AgxWin32BoKindsHook)(const unsigned values[2*AgxWin32KindCount]);
#define AGX_WIN32_CREATE_RETRY_SHORT_NS 100000000ll
#define AGX_WIN32_CREATE_SHORT_WINDOW_NS 5000000000ll
#define AGX_WIN32_BO_CACHE_BYTES (64ull << 20)
/* EXP979/RC71: released VAs deferred until their submissions retire */
#define AGX_WIN32_PENDING_VA_LIMIT 64u

#define AGX_WIN32_CODE_SPARES_MAX 16u
#define AGX_WIN32_CODE_SPARE_PAUSE_NS 5000000000ll
/* agx_bo_create for a spare: a refusal ends it, without a retry, a sleep or a
 * receipt of a lost creation. */
#define AGX_WIN32_BO_SPARE (1u << 28)
enum {
  AgxWin32CodeSpareTaken, AgxWin32CodeSpareMissed, /* no spare: made in the replay */
  AgxWin32CodeSpareRefilled, AgxWin32CodeSpareDropped, /* given back at a refusal */
  AgxWin32CodeSpareRefused, AgxWin32CodeSpareStats
};
struct agx_device;
struct agx_bo;
struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct _AGX_WIN32_ASAHI_CAPTURE;
typedef int (*AGX_WIN32_ASAHI_MAP_RELEASE)(
    const void *NativeBo, const void *ExpectedAddress, int Commit);
typedef struct {
  void *PrivateMap; /* stable mapped T13 storage, NULL for other mappings */
  APPLE_AGX_U64 Bytes; /* retained private staging and merge baseline */
} AGX_WIN32_ASAHI_CPU_STORAGE;
typedef struct {
  int (*Enter)(void *, AGX_WIN32_SCREEN *);
  void (*Leave)(void *);
  int (*Associate)(void *, APPLE_AGX_U64, const void *, APPLE_AGX_U64,
                   AGX_WIN32_ASAHI_MAP_RELEASE);
  int (*Detach)(void *, APPLE_AGX_U64, const void *, APPLE_AGX_U64);
  int (*Identity)(void *, const void *, APPLE_AGX_U64, AGX_WIN32_RELOC_ALLOCATION *);
  const void *(*NextBo)(void *, APPLE_AGX_U32 *);
  /* Optional, queried under native-owner serialization; identity must match. */
  int (*CpuStorage)(void *, const void *, APPLE_AGX_U64,
                    AGX_WIN32_ASAHI_CPU_STORAGE *);
} AGX_WIN32_ASAHI_OWNER_OPS;

/* One caller-serialized native device. Screen/owner storage must outlive it.
 * The Windows owner registry is authoritative; this is not another BO table. */
typedef struct {
  struct agx_device *Native;
  AGX_WIN32_NATIVE_DEVICE Buffers;
  AGX_WIN32_ASAHI_OWNER_OPS Ops;
  void *Owner;
  APPLE_AGX_U32 LiveBos;
  void *UnpublishedBo; /* single failed-create rollback, never exposed to Mesa */
  struct _AGX_WIN32_ASAHI_CAPTURE *ActiveCapture;
  void *ActiveEmission;
  const void *BatchOps; /* existing UMD transaction callbacks, caller-owned */
  void *BatchOwner;
  int EncoderAllocationIntent;
  /* Depth/stencil (ZLS) attachments may be submitted: set by the OpenGL ICD
   * (CS 1.6, EXP1149) and the D3D UMD (D3D-G4). */
  int ZlsAttachments;
  /* D3D-G5: the screen advertises 2x/4x multisampling (the D3D UMDs and the
   * OpenGL ICD set it; without it the screen has AGX_DBG_NOMSAA). */
  int Multisample;
  /* D3D-H6: the screen's contexts give D3D10/11 out-of-bounds buffer
   * semantics (D3D UMD only; the OpenGL ICD keeps the robustness its
   * contexts ask for). */
  int D3dRobustness;
  /* T5b step A: the screen's shaders take texture state register c again
   * for samples whose crawl forced the bindless handle of table entry
   * c < 16 (D3D12 owner only, under APPLE_AGX_D3D12_CRAWL_BINDFUL=1;
   * agx_win32_d3d_texture_crawl.h agx_win32_d3d_crawl_bindful). */
  int D3dCrawlBindful;
  int Failed;
  struct pipe_context *(*ContextCreate)(struct pipe_screen *, void *, unsigned);
  void (*ContextDestroy)(struct pipe_context *);
  APPLE_AGX_U32 ContextCount;
  int Closing;
  /* EXP1091: handle -> windows_bo for AgxWin32AsahiLookupBo (open addressing,
   * power-of-two capacity, NULL = empty). */
  void **HandleMap;
  APPLE_AGX_U32 HandleMapCap, HandleMapCount;
#ifdef APPLE_AGX_GPUVA_WINSYS
  AGX_WIN32_GPUVA_SPACE Gpuva;
  /* Q21: D3D12 opt-in; return completed batch BOs before new allocations. */
  unsigned ReclaimBeforeBatch;
  unsigned ValidateRefs;
  /* C2a: the private-only verdict of the compute job being submitted
   * (agx_win32_private_only.h); every reference added counts. */
  AGX_WIN32_PRIVATE_ONLY PrivateOnly;
  AGX_WIN32_REF RefOrigin;
  unsigned char RefRoots[6][3][128]; /* Mesa stage, CBV/SRV/UAV, shader slot; root+1 */
  int GpuvaReady;
  /* EXP1195: completion fence of the newest accepted submission (pipe
   * fences); render fences increase with every submission. */
  APPLE_AGX_U64 NewestFence;
  /* EXP979: VA ranges whose allocation is already destroyed but whose
   * reservation could not be freed yet (submission in flight). */
  AGX_WIN32_GPUVA_BO PendingVa[AGX_WIN32_PENDING_VA_LIMIT];
  APPLE_AGX_U32 PendingVaCount;
  /* RC71 (EXP1990): the newest submission in flight when each PendingVa
   * entry was deferred; the entry is freed once that fence retires. Only
   * AgxWin32AsahiCollect drained the list, and only with no submission in
   * flight, so a GPU kept busy filled it for good and every later release
   * was refused: the BO, its allocation and its VA stayed registered. */
  APPLE_AGX_U64 PendingVaFence[AGX_WIN32_PENDING_VA_LIMIT];
  /* RC71: a release was refused for a full PendingVa; its BO waits for a
   * drain that makes room (AgxWin32AsahiDrainPendingVa). */
  int RefusedRelease;
  int64_t CreateShortUntil; /* AGX_WIN32_CREATE_RETRY_SHORT_NS applies until then */
  unsigned RefusalKinds; /* AgxWin32BoKindsHook receipts written */
  /* C53 B1/B4: distinct backing BOs of live virtual BOs -- an upper bound
   * on the references a submission adds by expanding them. */
  APPLE_AGX_U32 VirtualBackingRefs;
  /* C53 B4: the scratch BO unmapped tiles map (created on first use). */
  struct agx_bo *TileScratch;
  /* C53 Tier 2: the zeroed BO read-only shadows map for unmapped tiles */
  struct agx_bo *TileZero;
  /* The open buffer of small shader programs, its used bytes and the
   * submission count it was opened at (agx_win32_shader_code.h). */
  struct agx_bo *ShaderPack;
  int ShaderPackSerial; /* the front end runs compiles and submissions of
                         * this screen one at a time: programs may share */
  unsigned ShaderPackUsed;
  uint64_t ShaderPackSubmissions;
  /* Empty packs for the next one to open, bound and CPU mapped; all under the
   * owner's lock. Only a pack no program was ever placed in is here: once
   * taken it does not come back. CodeSpareWanted 0: none. After a refused
   * allocation none is made until CodeSpareUntil. */
  struct agx_bo *CodeSpares[AGX_WIN32_CODE_SPARES_MAX];
  unsigned CodeSpareCount, CodeSpareWanted;
  struct agx_bo *CodeSpareUnmapped; /* made, but the GPU was busy for its map */
  int (*CodeSpareIdle)(const void *context); /* no submission is unfinished */
  const void *CodeSpareContext;
  int64_t CodeSpareUntil;
  unsigned CodeSpareStats[AgxWin32CodeSpareStats];
  /* C53 T2D: the next agx_bo_create makes a virtual BO (a reserved
   * texture's image; AgxWin32AsahiArmVirtual) */
  int NextVirtual;
  /* EXP996: released native BOs kept bound, mapped and resident for reuse
   * (Mesa's own BO cache is replaced by agx_bo_create below). */
  void *Cache[AGX_WIN32_BO_CACHE_LIMIT];
  APPLE_AGX_U32 CacheCount;
  APPLE_AGX_U64 CacheBytes;
  /* InitBM owns these TVB lists and blocks for the queue lifetime. */
  /* GPU timestamps: the firmware tick frequency and the firmware-minus-
   * counter offset in nanoseconds of the newest values the KMD returned
   * (0 before the first). */
  APPLE_AGX_U64 TimestampFrequency;
  APPLE_AGX_U64 TimestampOffset;
  /* BO census (receipt-only, AgxWin32BoCensusHook): BOs under
   * AGX_WIN32_CENSUS_LINE_BYTES born while the hook was set, and how many
   * of them a submitted batch has referenced since; BOs at or above it
   * born and first referenced (each of those also has its own lines). */
  APPLE_AGX_U64 CensusSmallBytes, CensusSmallRefBytes;
  APPLE_AGX_U32 CensusSmall, CensusSmallRef, CensusLarge, CensusLargeRef;
#endif
} AGX_WIN32_ASAHI_BACKEND;

struct agx_batch;
struct pipe_grid_info;
#ifdef APPLE_AGX_GPUVA_WINSYS
/* Snapshots do not add BO references or repair the set being checked. */
void AgxWin32AsahiCaptureComputeRefs(struct agx_batch *, const struct pipe_grid_info *);
void AgxWin32AsahiExpectDescriptors(struct pipe_context *, int Compute,
    const void *PackedTexturePbeCounter, unsigned Stage, unsigned Slot, uint64_t Object);
void AgxWin32AsahiExpectBo(struct agx_batch *, struct agx_bo *, unsigned Kind,
                          unsigned Slot, unsigned Path);
void AgxWin32AsahiExpectResource(struct pipe_context *, int Compute,
    struct pipe_resource *, unsigned Kind, unsigned Stage, unsigned Slot,
    uint64_t Object);
#endif

/* EXP1056 receipt-only: the first transition of a backend to Failed reports
 * (file << 16) | line through an optional hook; the result is unchanged.
 * Files: 1 asahi_bo.c, 2 asahi_capture.c, 3 asahi_pipeline.c,
 * 4 gpuva_batch.c. */
extern void (*AgxWin32BackendFailHook)(unsigned site);
#define AGX_WIN32_ASAHI_FAIL(backend, file) do {                          \
    AGX_WIN32_ASAHI_BACKEND *agx_fail_backend_ = (backend);               \
    if (!agx_fail_backend_->Failed && AgxWin32BackendFailHook)            \
      AgxWin32BackendFailHook(((unsigned)(file) << 16) | (unsigned)__LINE__); \
    agx_fail_backend_->Failed = 1;                                        \
  } while (0)


/* EXP1069: publish the device's zero/scratch page VAs to this thread. */
void AgxWin32AsahiPublishPages(struct agx_device *native);
/* EXP1070: per-process perf_debug counter, installed by the UMD. */
extern void (*AgxWin32PerfHook)(const char *message);
void AgxWin32PerfNote(const char *fmt, ...);
int AgxWin32AsahiAttach(AGX_WIN32_ASAHI_BACKEND *, struct agx_device *,
    AGX_WIN32_SCREEN *, const AGX_WIN32_ASAHI_OWNER_OPS *, void *, APPLE_AGX_U64);
int AgxWin32AsahiCollect(AGX_WIN32_ASAHI_BACKEND *);
/* RC71: free the VA of every deferred release whose fence has retired, then
 * retry the releases a full list refused. Every BO creation and release
 * drains first, so the list stays bounded by the releases of the
 * submissions in flight. */
void AgxWin32AsahiDrainPendingVa(AGX_WIN32_ASAHI_BACKEND *);
int AgxWin32AsahiDetach(AGX_WIN32_ASAHI_BACKEND *);
int AgxWin32AsahiIdentity(AGX_WIN32_ASAHI_BACKEND *, struct agx_bo *,
    AGX_WIN32_RELOC_ALLOCATION *);
/* Caller-serialized native construction lookup; never a PA/GPUVA resolver.
 * Returned BO is borrowed until caller immediately registers/retains it. */
int AgxWin32AsahiFindAddress(AGX_WIN32_ASAHI_BACKEND *, APPLE_AGX_U64 Owner,
    APPLE_AGX_U32 Generation, APPLE_AGX_U64 Address, APPLE_AGX_U64 Bytes,
    struct agx_bo **Bo, APPLE_AGX_U64 *Offset);
/* Validates an exact mapped CPU interval against the same current owner and
 * returns its construction coordinate. It never scans emitted command bytes. */
int AgxWin32AsahiFindCpuAddress(AGX_WIN32_ASAHI_BACKEND *, APPLE_AGX_U64 Owner,
    APPLE_AGX_U32 Generation, const void *Cpu, APPLE_AGX_U64 Bytes,
    struct agx_bo **Bo, APPLE_AGX_U64 *Address, APPLE_AGX_U64 *Offset);
/* Explicit source-level intent for native initial VDM/CDM allocation. This
 * must be called only by the transformed agx_encoder_allocate site. */
struct agx_bo *AgxWin32AsahiEncoderCreate(struct agx_device *, size_t,
    unsigned, const char *);
int AgxWin32AsahiClass(AGX_WIN32_ASAHI_BACKEND *, struct agx_bo *,
    APPLE_AGX_U32 *ClassId);
#ifdef APPLE_AGX_GPUVA_WINSYS
/* The CPU map of a BO, or NULL when memory is short: no backend fault, the
 * caller goes on without it. */
void *AgxWin32AsahiTryMap(struct agx_device *native,struct agx_bo *base);
#endif
struct agx_bo *AgxWin32AsahiImportBo(
    AGX_WIN32_ASAHI_BACKEND *, const AGX_WIN32_SCREEN_BUFFER *,
    const char *Label);
#ifdef APPLE_AGX_GPUVA_WINSYS
const AGX_WIN32_GPUVA_BO *AgxWin32AsahiGpuvaBo(
    AGX_WIN32_ASAHI_BACKEND *, struct agx_bo *);
/* C53 B1 (D3D12-C53-tiled-buffers-plan.md): a reserved buffer of 64 KiB
 * tiles. Its handle, residency and in-flight tracking come from its own
 * 64 KiB anchor allocation; its VA is a reserved range whose tiles map the
 * backend's tile scratch BO until MapVirtualTiles maps backing BO tiles
 * (NULL backing: scratch again). A remap first retires the submissions
 * naming it. Submissions naming it also hold its backing BOs. It has no CPU
 * map. */
struct agx_bo *AgxWin32AsahiCreateVirtualBo(struct agx_device *, size_t Bytes,
                                            const char *Label);
int AgxWin32AsahiMapVirtualTiles(struct agx_bo *Virtual, unsigned FirstTile,
                                 unsigned Tiles, struct agx_bo *Backing,
                                 unsigned BackingTile);
/* C53 T2D: the same in 16 KiB AGX pages (a reserved texture's hardware
 * tiles); MapVirtualTiles maps 4 pages per tile. */
int AgxWin32AsahiMapVirtualPages(struct agx_bo *Virtual, unsigned FirstPage,
                                 unsigned Pages, struct agx_bo *Backing,
                                 unsigned BackingPage);
/* C53 B4: the distinct BOs a virtual BO's tiles map, the tile scratch
 * included (0 for an ordinary BO); IsTileScratch tells the scratch and the
 * shadow zero BO apart (never CPU-read, so never marked written). */
unsigned AgxWin32AsahiVirtualBackingCount(struct agx_bo *);
/* C2a: 1 only for a BO this backend allocated itself (never imported: no
 * runtime resource, not opened); 0 for anything else or unknown. */
int AgxWin32AsahiBoPrivate(const AGX_WIN32_ASAHI_BACKEND *, const struct agx_bo *);
int AgxWin32AsahiVirtualContains(struct agx_bo *, uint64_t Va, uint64_t Bytes);
struct agx_bo *AgxWin32AsahiVirtualBacking(struct agx_bo *, unsigned Index);
int AgxWin32AsahiIsTileScratch(AGX_WIN32_ASAHI_BACKEND *, struct agx_bo *);
/* C53 T2D (D3D12-C53-tiled-textures.md): a reserved texture. Arm makes the
 * next agx_bo_create (the resource's image BO) a virtual BO; Disarm clears
 * an unused arm. AttachSparseTable gives a virtual BO its zeroed Sparse
 * Block table of Bytes (held by submissions naming it: VirtualTable), whose
 * VA the texture descriptor points at (SparseTableVa, 0 for other BOs).
 * AgxWin32AsahiMapVirtualTilePages (agx_win32_sparse.h) binds one tile. */
int AgxWin32AsahiArmVirtual(struct agx_device *);
void AgxWin32AsahiDisarmVirtual(struct agx_device *);
int AgxWin32AsahiIsVirtual(struct agx_bo *);
int AgxWin32AsahiAttachSparseTable(struct agx_bo *Virtual, size_t Bytes);
APPLE_AGX_U64 AgxWin32AsahiSparseTableVa(struct agx_bo *);
/* C53 Tier 2: a reserved buffer's read-only shadow, whose unmapped tiles
 * read 0 (attach at creation); ReadShadowVa is its VA, 0 without one. */
int AgxWin32AsahiAttachReadShadow(struct agx_bo *Virtual);
APPLE_AGX_U64 AgxWin32AsahiReadShadowVa(struct agx_bo *);
struct agx_bo *AgxWin32AsahiVirtualTable(struct agx_bo *);
/* EXP1207: winsys creation flag beside enum agx_bo_flags. The BO's CPU map
 * (agx_bo_map) is a cached shadow of the allocation; nothing reaches the
 * allocation the GPU reads until AgxWin32AsahiShadowPublish copies the
 * shadow's first Bytes into its write-combined view (Bytes is clamped to the
 * BO size). A BO without the flag, or never CPU-mapped, publishes nothing. */
#define AGX_WIN32_BO_SHADOW (1u << 30)
/* Bytes past an encoder's current pointer that the flush writes without
 * advancing it: agx_flush_render's 5 + 64 byte stream terminator. */
#define AGX_WIN32_ENCODER_TAIL 0x100u
int AgxWin32AsahiShadowPublish(struct agx_bo *, size_t Bytes);
/* BO census (receipt-only): stamp the first reference of every census BO
 * named by a batch that AgxWin32GpuvaSubmit accepted (Kind 1 render, 2
 * compute). Refs are the batch's add_bo views (&windows_bo.Gpuva) of this
 * backend. The caller calls it only while AgxWin32BoCensusHook is set. */
void AgxWin32AsahiCensusRefs(AGX_WIN32_ASAHI_BACKEND *,
    const AGX_WIN32_GPUVA_BO *const *Refs, unsigned Count, unsigned Kind);
#endif
/* BO census (receipt-only; the owner formats the lines: agx_d3d12_windows.cpp
 * owner_bo_census). Event 1 born (returns the serial the line got), 2 first
 * reference by a submitted batch, 3 backend teardown aggregate. Values are
 * the line's values without its trailing process-time value; the owner
 * writes the serial into values[0] of event 1. NULL (the default) = off. */
#define AGX_WIN32_CENSUS_LINE_BYTES (1ull << 20)
extern unsigned (*AgxWin32BoCensusHook)(unsigned Event, uint32_t *Values,
                                        unsigned Count);
struct agx_bo *AgxWin32AsahiLookupBo(struct agx_device *, uint32_t);
/* Makes one spare; the caller holds the owner's lock and may leave it in the
 * waits. 1: call again, 0: enough for now. One thread at a time. */
/* One more spare. 1: call again at once, 0: none is wanted now or it was
 * refused, -1: the GPU is busy, call again soon. */
int AgxWin32AsahiCodeSpareFill(AGX_WIN32_ASAHI_BACKEND *);
/* of a struct agx_bo, for receipts */
const char *AgxWin32AsahiBoLabel(const void *Bo);

#endif
