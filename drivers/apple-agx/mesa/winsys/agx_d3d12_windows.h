#ifndef AGX_D3D12_WINDOWS_H
#define AGX_D3D12_WINDOWS_H
/* D3D12 C4b (investigation/analysis/D3D12-C4-copy.md): the native Asahi owner
 * of a D3D12 device -- UMD device storage on its own GPU-VA kernel context,
 * the Asahi screen and context -- built like the D3D10 Windows frontend
 * (agx_d3d10_windows.cpp). D3D12 heaps are buffer resources of this screen
 * and CopyBufferRegion runs through the context's resource_copy_region
 * (Asahi: libagx_copy_uint4/uchar on a compute batch). No Mesa types cross
 * this boundary. */
#include <windows.h>
#include "../dxbc/dxbc_bindings.h"
#include "../dxbc/dxbc_resources.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The largest side of a presentation allocation (ADMISSION_PRESENTATION_MAX_EXTENT). */
#define AGX_D3D12_PRESENTATION_MAX_EXTENT 8192u

typedef struct AGX_D3D12_OWNER AGX_D3D12_OWNER;
#if defined(APPLE_AGX_D3D12_PREPARED_NIR_OWNER) && APPLE_AGX_D3D12_PREPARED_NIR_OWNER
struct AgxOwnedNir;
#endif

typedef struct {
  void *Resource;            /* struct pipe_resource * */
  unsigned long long GpuVa;  /* Asahi's GPU mapping of the buffer */
  void *Cpu;                 /* persistent CPU mapping */
  unsigned long long Bytes;
} AGX_D3D12_BUFFER;

typedef void (*AGX_D3D12_ERROR_CALLBACK)(void *Context, HRESULT Error);

typedef struct {
  const void *AdapterCallbacks; /* const D3DDDI_ADAPTERCALLBACKS * */
  HANDLE RuntimeAdapter;
  const void *KernelCallbacks;  /* const D3DDDI_DEVICECALLBACKS * */
  HANDLE RuntimeDevice;
  AGX_D3D12_ERROR_CALLBACK Error;
  void *ErrorContext;
  /* the D3D12 device's Win32 generation: the KMD accepts only one per kernel
   * device, so the owner's context and every queue context use it */
  unsigned long Generation;
} AGX_D3D12_OWNER_ARGS;

HRESULT AgxD3d12OwnerCreate(const AGX_D3D12_OWNER_ARGS *Args, AGX_D3D12_OWNER **Owner);
/* EXP1822: the owner's recursive lock (ExecuteCommandLists holds it across a replay). */
void AgxD3d12OwnerLock(AGX_D3D12_OWNER *Owner);
void AgxD3d12OwnerUnlock(AGX_D3D12_OWNER *Owner);
void AgxD3d12OwnerMeasureHeapStaging(AGX_D3D12_OWNER *Owner, BOOL Begin);
/* RC65: under the owner lock at Execute start, before the replay: GPU
 * copies of persistent heaps' dirty runs through the native upload ring. */
void AgxD3d12OwnerStageUploads(AGX_D3D12_OWNER *Owner);
/* rc94: under the owner lock, before every replayed command (Dispatch 1 for
 * a plain dispatch, else 0) and at the replay's end (0): submits the staged
 * upload copies unless only plain dispatches followed them so far. */
void AgxD3d12OwnerUploadBoundary(AGX_D3D12_OWNER *Owner, int Dispatch);
/* OV1 receipt-only (d3d12/agx_d3d12_job_barriers.h): TRUE when
 * APPLE_AGX_D3D12_JOB_BARRIERS=1 and the UMD trace file is set. The replay
 * feeds each recorded barrier before its command (type, flags, transition
 * states, AgxD3d12JobBarrierId of the resource) and brackets each command's
 * owner work with JobCommand(kind) ... JobCommand(0); every submitted batch
 * then emits measure-d3d12-job-barriers. */
BOOL AgxD3d12OwnerJobBarriersEnabled(void);
void AgxD3d12OwnerJobBarrier(unsigned Type, unsigned Flags, unsigned Before, unsigned After, unsigned Id);
void AgxD3d12OwnerJobCommand(unsigned Kind);
/* OV2 (agx_d3d12_job_barriers.h): a draw that may write a UAV; a new
 * ExecuteCommandLists (Known = 0: some barrier was not logged) */
void AgxD3d12OwnerJobDrawUav(void);
/* OV2 ranges (agx_d3d12_job_barriers.h): the active draw accesses [Lo, Hi)
 * of Heap (an AgxD3d12Heap identity; NULL = unplaceable), the barrier just
 * fed names [Lo, Hi) of Heap, a resolve writes [Lo, Hi) of Heap */
void AgxD3d12OwnerJobDrawRange(const void *Heap, unsigned long long Lo, unsigned long long Hi, unsigned Uav);
void AgxD3d12OwnerJobBarrierRange(unsigned Type, unsigned Id, const void *Heap, unsigned long long Lo,
                                  unsigned long long Hi);
void AgxD3d12OwnerJobResolveRange(const void *Heap, unsigned long long Lo, unsigned long long Hi);
/* N4c-v2 copy rule (only with AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD): the
 * active buffer copy writes Dst[DstLo, DstHi) and reads Src[SrcLo, SrcHi);
 * call before its owner work (AgxD3d12JobCrossCopy) */
void AgxD3d12OwnerJobCopyRange(const void *DstHeap, unsigned long long DstLo, unsigned long long DstHi,
                               const void *SrcHeap, unsigned long long SrcLo, unsigned long long SrcHi);
/* N4c-v3 (only with AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD): TablePlacement
 * says whether the replay feeds descriptor-table accesses (the heap walk's
 * reads and writes, Flags as the range sinks) to DrawTableRange /
 * DispatchTableRange instead of reporting the stage with JobUnplaced;
 * ResolveHeap names the tracker identity of the next
 * AgxD3d12OwnerResolveQueries destination (its native copy is placed,
 * AgxD3d12JobCrossPlace); HeapBytes gives the receipt the byte size of a
 * tracker heap identity. */
BOOL AgxD3d12OwnerJobTablePlacement(void);
BOOL AgxD3d12OwnerJobTableFeed(void);
BOOL AgxD3d12OwnerJobTableSink(void);
void AgxD3d12OwnerJobDrawTableRange(const void *Heap, unsigned long long Lo, unsigned long long Hi, unsigned Flags);
void AgxD3d12OwnerJobDispatchTableRange(const void *Heap, unsigned long long Lo, unsigned long long Hi,
                                        unsigned Flags);
void AgxD3d12OwnerJobResolveHeap(const void *Heap);
void AgxD3d12OwnerJobHeapBytes(unsigned long long (*Bytes)(const void *Heap));
/* N4c-v4 (receipts, only with AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD):
 * HeapResource gives the receipt the pipe resource of a tracker heap
 * identity (measure-d3d12-ov2-heap-bo); VbDraw: the active draw left Skipped
 * bound vertex-buffer slots its input layout does not name out of its
 * accesses, the first of them Slot of Heap, the draw has Elements input
 * elements, Below: that slot is below its Gallium vertex-buffer count
 * (AgxD3d12JobCrossVbDraw; once per draw). */
void AgxD3d12OwnerJobHeapResource(void *(*Resource)(const void *Heap));
/* R5 overlap (agx_d3d12_ta_proof.h), only for the proof: HeapAlias says
 * whether other heaps may map a heap's memory (AGX_D3D12_TA_HEAP_*); TaRange
 * is an access of the active draw (Dispatch 0) or dispatch (1) that the job
 * tracker does not record (a UAV's counter); TaTableReads: the active
 * dispatch stores through no descriptor table; ResolveWrite: the active
 * query resolve writes exactly [Lo, Hi) of Heap. */
void AgxD3d12OwnerJobHeapAlias(unsigned (*Alias)(const void *Heap));
void AgxD3d12OwnerJobTaRange(unsigned Dispatch, const void *Heap, unsigned long long Lo, unsigned long long Hi,
                             unsigned Flags);
void AgxD3d12OwnerJobTaTableReads(void);
void AgxD3d12OwnerJobResolveWrite(const void *Heap, unsigned long long Lo, unsigned long long Hi);
void AgxD3d12OwnerJobVbDraw(unsigned Skipped, const void *Heap, unsigned Slot, unsigned Elements, unsigned Below);
/* OV5 receipt:the active dispatch accesses [Lo, Hi) of Heap (Flags bit 0: may write) */
void AgxD3d12OwnerJobDispatchRange(const void *Heap, unsigned long long Lo, unsigned long long Hi, unsigned Flags);
/* OV4 (opt-in APPLE_AGX_D3D12_OV4=1 with the OV2 feature): after a barrier
 * is fed between commands, submit the open compute batch when that barrier
 * is the first to order the last render's accesses (AgxD3d12JobSplitHere) */
void AgxD3d12OwnerJobSplit(AGX_D3D12_OWNER *Owner);
void AgxD3d12OwnerJobExecution(unsigned Known);
/* OV2 cross-execution (receipt; agx_d3d12_job_barriers.h AgxD3d12JobCross*):
 * the replay of an ExecuteCommandLists of Queue begins (right after
 * AgxD3d12OwnerJobExecution) and ends (after its submission; Ok 0 = it
 * failed); the active draw (Dispatch 0) or dispatch (1) binds a
 * descriptor-heap table, whose accesses the range sinks do not see */
void AgxD3d12OwnerJobCrossBegin(AGX_D3D12_OWNER *Owner, const void *Queue);
void AgxD3d12OwnerJobCrossEnd(AGX_D3D12_OWNER *Owner, const void *Queue, unsigned Ok);
void AgxD3d12OwnerJobUnplaced(unsigned Dispatch);
/* OV3 (with the OV2 device feature): a pipeline-statistics ResolveQueryData
 * submits the query writers and keeps its copies until the next draw, which
 * puts them in its render batch's compute prelude, so the compute batch after
 * the render that wrote the statistics stays independent of it. The replay
 * brackets each ExecuteCommandLists (Begin = 1 with Known as for
 * JobExecution; Begin = 0 at its end copies any left the native way), calls
 * ResolveAfterDraw after every draw command and ResolveBarrier for every
 * transition, aliasing or ranged barrier (Heap: the barrier resource's heap,
 * NULL when unknown) -- a barrier on a pending destination copies the
 * native way. */
void AgxD3d12OwnerResolveExecution(AGX_D3D12_OWNER *Owner, int Begin, unsigned Known);
void AgxD3d12OwnerResolveBarrier(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Heap);
void AgxD3d12OwnerResolveAfterDraw(AGX_D3D12_OWNER *Owner);
/* OCCLUSION-DEFER: the native resolve of an occlusion query submits the render that counts it. Direct3D 9 on 12 resolves
 * right after every End, inside the pass: N queries, N + 1 render jobs. Asahi counts any number of queries in one
 * render (counting or binary, any sample count), so the results wait and are copied together into the execution's
 * compute batch.
 * Defer: the replay's word for the next ResolveQueries that every barrier after it is replayed and that no other heap
 * maps the destination's memory; without it that resolve is native. The results are copied, in their order, before:
 * a Begin or End of a waiting query; owner work on their bytes (buffer and texture copies, UAV clears, CPU reads,
 * other resolves, what a descriptor table reaches); the destruction of the destination or the query heap; a full
 * queue; AfterEarlierWork; ResolveExecution, Present and every submission.
 * Order: the replay names what the owner does not see before it runs: a barrier's range (Barrier 1), a range a draw
 * or dispatch binds (0). Buffer NULL: everything. Targets: the distinct resources that wait for results, so a draw's
 * bindings are compared without a call each; 0 almost always. */
#define AGX_D3D12_OCCLUSION_TARGET_SLOTS 8u
void AgxD3d12OwnerOcclusionDefer(AGX_D3D12_OWNER *Owner, unsigned Allowed);
unsigned AgxD3d12OwnerOcclusionTargets(AGX_D3D12_OWNER *Owner, const void *Resources[AGX_D3D12_OCCLUSION_TARGET_SLOTS]);
void AgxD3d12OwnerOcclusionOrder(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer, unsigned long long Lo,
                                 unsigned long long Hi, int Barrier);
BOOL AgxD3d12OwnerCpuMapIsPrivate(AGX_D3D12_OWNER *Owner, const void *Cpu);
HRESULT AgxD3d12OwnerDestroy(AGX_D3D12_OWNER *Owner);
/* CpuVisible: the heap's CPU page property is not NOT_AVAILABLE; only such
 * buffers get the persistent CPU mapping (Buffer->Cpu, NULL otherwise). */
HRESULT AgxD3d12OwnerCreateBuffer(AGX_D3D12_OWNER *Owner, unsigned long long Bytes, BOOL CpuVisible,
                                  AGX_D3D12_BUFFER *Buffer);
/* rc99: mark the BOs created next as READBACK-heap storage (native
 * readback reserve). Hold AgxD3d12OwnerLock from TRUE to FALSE. */
void AgxD3d12OwnerLabelDescriptorHeap(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer);
void AgxD3d12OwnerSetReadbackIntent(AGX_D3D12_OWNER *Owner, BOOL Readback);
/* Receipt-only persistent pointer and API MapHeap/UnmapHeap observations. */
void AgxD3d12OwnerRecordHeapMap(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer, BOOL Map);
void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER *Owner, HRESULT Error);
void AgxD3d12OwnerDestroyBuffer(AGX_D3D12_OWNER *Owner, AGX_D3D12_BUFFER *Buffer);
/* C53 B1 (D3D12-C53-tiled-buffers-plan.md): a reserved buffer of 64 KiB
 * tiles, no CPU mapping; every tile starts unmapped (the scratch page).
 * MapReservedTiles maps Tiles tiles from FirstTile onto Backing's tiles
 * from BackingTile (Backing NULL: unmapped again); it first retires the
 * submissions that use the reserved buffer. Destroy with DestroyBuffer. */
HRESULT AgxD3d12OwnerCreateReservedBuffer(AGX_D3D12_OWNER *Owner, unsigned long long Bytes,
                                          AGX_D3D12_BUFFER *Buffer);
HRESULT AgxD3d12OwnerMapReservedTiles(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Reserved,
                                      unsigned FirstTile, unsigned Tiles, const AGX_D3D12_BUFFER *Backing,
                                      unsigned BackingTile);
/* C53 HW1 (APPLE_AGX_D3D12_RESERVED_SELFTEST=1 at CreateDevice): maps a
 * reserved buffer's tiles onto a heap, copies it into a readback buffer and
 * checks the tile contents, then remaps and checks again. S_OK on a match;
 * receipt measure-d3d12-reserved-selftest. */
HRESULT AgxD3d12OwnerReservedSelfTest(AGX_D3D12_OWNER *Owner);
/* The D3DKMT allocation handle behind a buffer (0 when unknown). */
UINT AgxD3d12OwnerBufferAllocation(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer);
/* Records one GPU copy; byte ranges must lie inside both buffers. */
HRESULT AgxD3d12OwnerCopy(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Dst,
                          unsigned long long DstOffset, const AGX_D3D12_BUFFER *Src,
                          unsigned long long SrcOffset, unsigned long long Bytes);
/* K48G (class D diagnostic, APPLE_AGX_D3D12_DIAG_INDIRECT_ARGS): call right
 * after a dispatch whose argument heap has no CPU mapping. Reads the 12-byte
 * record copied SLOTS - 1 calls ago (Values = x, y, z, lag; returns 4) or
 * returns 0 with Values = ~0, ~0, ~0, reason; then records a 12-byte GPU copy
 * of Args + Offset into this call's slot in the open compute batch. Never
 * waits, never flushes: a slot a batch still holds is skipped. */
#define AGX_D3D12_DIAG_ARGS_SLOTS 8u
#define AGX_D3D12_DIAG_ARGS_WARMUP 1u      /* slot not written (first SLOTS - 1 calls, or a skipped copy) */
#define AGX_D3D12_DIAG_ARGS_BUSY 2u        /* the slot's batch is not complete: skipped, no wait */
#define AGX_D3D12_DIAG_ARGS_UNAVAILABLE 3u /* no ring (creation failed or private staging) or a bad range */
unsigned AgxD3d12OwnerDiagIndirectArgs(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Args,
                                       unsigned long long Offset, unsigned Values[4]);
/* C5 (investigation/analysis/D3D12-C5-compute.md): a compute shader
 * compiled from its D3D tokenized program (DXBC -> NIR -> Asahi), with the
 * thread-group size the program declares. */
/* The slots a compiled stage accesses without bounds checks (root
 * descriptors, dxbc_nir_mark_root_views): constant buffers b#, shader
 * buffers u# and DXBC_NIR_SRV_SSBO_SLOT + t#. Unbound, such an access would
 * leave Asahi's 16-byte sink: a call with an unbound Buffers slot must not
 * run; an unbound Cbvs slot reads 64 KiB of zeros. */
typedef struct {
  uint32_t Cbvs, Buffers;
} AGX_D3D12_UNCHECKED;
typedef struct {
  void *State;          /* the context's compute state object */
  unsigned Block[3];
  struct dxbc_binding_map Bindings; /* C17: immutable SM5.1 semantic-to-slot map */
  uint8_t UavDimensions[DXBC_UAV_DIMENSION_SLOTS];
  uint8_t SrvDimensions[DXBC_RESOURCE_SLOTS]; /* C19: owned direct-slot requirements */
  /* R5 overlap (job-tracker ranges only, never the command stream): the u#
   * slots this program stores nothing to and DXBC_NIR_NO_TABLE_STORE
   * (dxbc_nir_uav_no_store). 0, as in a zeroed struct: may write. */
  uint32_t UavNoStore;
  AGX_D3D12_UNCHECKED Unchecked;
} AGX_D3D12_COMPUTE;
HRESULT AgxD3d12OwnerCreateCompute(AGX_D3D12_OWNER *Owner, const UINT *Tokens, AGX_D3D12_COMPUTE *Compute);
/* C65V: AGX_D3D12_SHADER_MINMAX translates heap samples with the min/max
 * reduction emulation (DXBC_BINDING_MINMAX): the variant a PSO uses only
 * while a MINIMUM/MAXIMUM sampler is bound; the binding maps are the same */
#define AGX_D3D12_SHADER_MINMAX 1u
/* C65S: SlotMinmax (NULL = none): per sampler slot, dxbc_minmax_bits of the
 * sampler the variant is for; slots with reduction 2/3 get the emulation */
HRESULT AgxD3d12OwnerCreateComputeFlags(AGX_D3D12_OWNER *Owner, const UINT *Tokens, unsigned Flags,
                                        const unsigned char *SlotMinmax, AGX_D3D12_COMPUTE *Compute);
/* RC75: the root descriptors of the root signature a pipeline is compiled
 * for. D3D12 root CBVs/SRVs/UAVs are bare GPU virtual addresses with no size
 * (Resource Binding spec, "Using Descriptors Directly in the Root
 * Arguments"): the shader's accesses through them are compiled without
 * bounds checks (dxbc_nir_mark_root_views). Root SRVs are R32_UINT texel
 * buffers here and are not listed. Stages: bit AGX_D3D12_HEAP_VS..CS per
 * stage that sees the descriptor (compute sees every one). */
#define AGX_D3D12_ROOT_VIEWS_MAX 64
typedef struct AGX_D3D12_ROOT_VIEWS {
  unsigned Count;
  struct {
    unsigned Kind; /* DXBC_BINDING_CBV or DXBC_BINDING_UAV */
    unsigned Space, Register, Stages;
  } View[AGX_D3D12_ROOT_VIEWS_MAX];
} AGX_D3D12_ROOT_VIEWS;
/* AgxD3d12OwnerCreateComputeFlags for a pipeline whose root signature has
 * the root descriptors Root (NULL: none). APPLE_AGX_D3D12_ROOT_BOUNDS=1
 * keeps the checks (read per compile). Receipt measure-d3d12-root-views
 * {stage, CS hash low 32 bits, root CBV slots, root UAV slots, CBV slots,
 * UAV slots, applied}. */
HRESULT AgxD3d12OwnerCreateComputeRoot(AGX_D3D12_OWNER *Owner, const UINT *Tokens, unsigned Flags,
                                       const unsigned char *SlotMinmax, const AGX_D3D12_ROOT_VIEWS *Root,
                                       AGX_D3D12_COMPUTE *Compute);
#if defined(APPLE_AGX_D3D12_PREPARED_NIR_OWNER) && APPLE_AGX_D3D12_PREPARED_NIR_OWNER
/* Unwired prepared-compute boundary. Live caller-serialized owner/screen/context
 * and actual prepared object required. Memberwise-empty output; nonempty live
 * output refused unchanged. Root/device compatibility remains caller-owned. */
HRESULT AgxD3d12OwnerCreateComputePrepared(AGX_D3D12_OWNER *Owner,
 const struct AgxOwnedNir *Prepared, AGX_D3D12_COMPUTE *Compute);
#endif /* APPLE_AGX_D3D12_PREPARED_NIR_OWNER */
void AgxD3d12OwnerDestroyCompute(AGX_D3D12_OWNER *Owner, AGX_D3D12_COMPUTE *Compute);
/* A raw/structured UAV bound at shader-buffer slot u#: Buffer NULL = unbound;
 * the view spans [Offset, Buffer->Bytes) (a D3D12 root descriptor has no
 * size). */
#define AGX_D3D12_UAV_SLOTS 8
typedef struct {
  const AGX_D3D12_BUFFER *Buffer;
  unsigned long long Offset;
  unsigned long long Bytes; /* C5c: a view's size; 0 = to the buffer end */
  /* C9: a typed view instead -- image slot u# of Format (DXGI, non-zero):
   * a buffer range, or a 2D (array) texture level and layer range when
   * Texture (Buffer = the texture) */
  DXGI_FORMAT Format;
  int Texture;
  unsigned Level, FirstLayer, Layers;
  /* C33: a structured UAV's append/consume counter -- one 32-bit word at
   * CounterOffset of Counter, shader-buffer slot DXBC_NIR_UAV_COUNTER_SLOT
   * + u# (NULL = none) */
  const AGX_D3D12_BUFFER *Counter;
  unsigned long long CounterOffset;
} AGX_D3D12_UAV;
/* C5b: a constant buffer at UBO slot b#: a buffer view (Buffer, Offset,
 * Bytes (0 = to the end); up to 64 KiB, the D3D maximum, never past the
 * buffer) or root constants
 * (Data, Bytes; copied when the dispatch is recorded); both NULL = unbound. */
#define AGX_D3D12_CBV_SLOTS 14
typedef struct {
  const AGX_D3D12_BUFFER *Buffer;
  unsigned long long Offset;
  const void *Data;
  unsigned Bytes;
} AGX_D3D12_CBV;
/* C5d: a raw/structured buffer SRV t#, bound as an R32_UINT texel buffer
 * (the dxbc_to_nir convention: one 32-bit word per texel); Bytes 0 = to the
 * buffer end. C9: a typed buffer SRV has its DXGI Format (Texture 0). */
#define AGX_D3D12_SRV_SLOTS 128
typedef struct {
  const AGX_D3D12_BUFFER *Buffer;
  unsigned long long Offset;
  unsigned long long Bytes;
  /* C6e: a 2D (array) texture view instead (Buffer = the texture) */
  int Texture;
  DXGI_FORMAT Format;
  unsigned FirstLevel, Levels, FirstLayer, Layers;
  unsigned ComponentMapping; /* C18: encoded WDK SRV component mapping */
  unsigned Cube; /* C19: cube-class view; actual arrayness from compiled shader */
} AGX_D3D12_SRV;
/* C47: the packed AGX texture descriptor (AGX_D3D12_HEAP_TEXTURE_BYTES) of
 * an SRV in a descriptor heap for the view's shader dimension (DXBC_SRV_*),
 * and the layout key the replay compares (AgxD3d12OwnerLayoutKey) to re-pack
 * a descriptor whose texture Asahi re-laid out. */
#define AGX_D3D12_HEAP_TEXTURE_BYTES 24u
HRESULT AgxD3d12OwnerSrvDescriptor(AGX_D3D12_OWNER *Owner, const AGX_D3D12_SRV *Srv, uint8_t Dimension, void *Out,
                                   unsigned long long *Key);
/* Process-wide, before the first shader: DXIL constant buffer ranges beyond
 * the slots, unbounded or indexed in the heap itself (SM 6.6) read the
 * descriptor heap, through the texture-buffer form the caller packs. */
void AgxD3d12OwnerDirectHeaps(BOOL on);
unsigned long long AgxD3d12OwnerLayoutKey(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer);
/* Asahi's null texture descriptor (reads 0): unpopulated heap entries */
void AgxD3d12NullTextureDescriptor(void *Out);
void AgxD3d12NullPbeDescriptor(void *Out);
/* C47: a UAV's heap form: texture and PBE descriptors (24 bytes each) */
HRESULT AgxD3d12OwnerUavDescriptor(AGX_D3D12_OWNER *Owner, const AGX_D3D12_UAV *Uav, void *Texture, void *Pbe,
                                   void *CounterPbe, unsigned long long *Key);
/* C6e: a sampler s# in the D3D10/11/12 DDI encoding (filter bits, address
 * modes 1..5, comparison 1..8) */
#define AGX_D3D12_SAMPLER_SLOTS 16
typedef struct {
  int Valid;
  unsigned Filter, AddressU, AddressV, AddressW, MaxAnisotropy, ComparisonFunc;
  float MipLodBias, MinLod, MaxLod, BorderColor[4];
} AGX_D3D12_SAMPLER;
/* Records one dispatch of x*y*z groups; its writes are ordered before every
 * later recorded command (D3D12 UAV and transition barriers between them
 * need no further AGX work: the launch ends with a full memory barrier). */
/* C14 (D3D12-C14-execute-indirect.md): an indirect argument stream --
 * MaxCount records of Stride bytes at Offset (D3D12_DRAW_ARGUMENTS,
 * _DRAW_INDEXED_ARGUMENTS or _DISPATCH_ARGUMENTS, the Gallium indirect
 * layouts), optionally limited by a UINT count at CountOffset. */
typedef struct {
  const AGX_D3D12_BUFFER *Buffer; /* NULL = a direct draw/dispatch */
  unsigned long long Offset;
  unsigned Stride, MaxCount;
  const AGX_D3D12_BUFFER *CountBuffer;
  unsigned long long CountOffset;
} AGX_D3D12_INDIRECT;
/* C9: CBVs, SRVs (buffers, typed buffers, textures) and samplers bind as a
 * draw stage's do. C14: Indirect (NULL = direct) launches MaxCount grids
 * read from the argument buffer (no count buffer). */
HRESULT AgxD3d12OwnerDispatch(AGX_D3D12_OWNER *Owner, const AGX_D3D12_COMPUTE *Compute,
                              const AGX_D3D12_UAV Uavs[AGX_D3D12_UAV_SLOTS],
                              const AGX_D3D12_CBV Cbvs[AGX_D3D12_CBV_SLOTS],
                              const AGX_D3D12_SRV Srvs[AGX_D3D12_SRV_SLOTS],
                              const AGX_D3D12_SAMPLER Samplers[AGX_D3D12_SAMPLER_SLOTS], unsigned X, unsigned Y,
                              unsigned Z, const AGX_D3D12_INDIRECT *Indirect);
/* C6a (investigation/analysis/D3D12-C6-graphics.md): textures. Bytes of
 * one texel block of a DXGI format the owner can create (uncompressed,
 * 1x1 blocks), 0 otherwise. */
unsigned AgxD3d12FormatBlockBytes(DXGI_FORMAT Format);
/* C29: bytes of one texture element of a format CreateTexture2D accepts --
 * a 1x1 texel or a BC1-BC7 4x4 block (sampler-only) -- with its *Width x
 * *Height in texels; 0 otherwise. */
unsigned AgxD3d12FormatBlock(DXGI_FORMAT Format, unsigned *Width, unsigned *Height);
/* C31: Bytes bytes of a buffer at Offset, read after the work recorded on
 * the owner's context that writes it (a synchronised map) */
HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Buffer, unsigned long long Offset,
                                unsigned Bytes, void *Data);
#define AGX_D3D12_BIND_RENDER_TARGET 0x1u
#define AGX_D3D12_BIND_SAMPLER 0x2u
#define AGX_D3D12_BIND_GPU_ONLY 0x8u /* explicit DEFAULT/NOT_AVAILABLE resource intent */
#define AGX_D3D12_BIND_DEPTH_STENCIL 0x4u /* C6f: also translates typeless formats as depth */
/* A 2D texture (array when Layers > 1) of the owner's screen; Texture->Cpu
 * is NULL, Bytes the caller's allocation size. */
HRESULT AgxD3d12OwnerCreateTexture2D(AGX_D3D12_OWNER *Owner, DXGI_FORMAT Format, unsigned Width, unsigned Height,
                                     unsigned Layers, unsigned Levels, unsigned Bind, unsigned long long Bytes,
                                     AGX_D3D12_BUFFER *Texture, unsigned Samples);
/* C53 T2D (D3D12-C53-tiled-textures.md): a reserved Texture2D (array when
 * Layers > 1) whose tiles all start unmapped, with its D3D12 tiling
 * (StandardMips, standard tiles per mip, packed tiles per layer);
 * E_NOTIMPL for a format or layout that cannot be reserved.
 * MapReservedTextureTile maps standard tile (X, Y) of Mip -- or, Packed,
 * packed tile X -- of Layer onto 64 KiB tile BackingTile of a buffer
 * (Backing NULL: unmapped); recorded work is submitted first. Copies
 * between a reserved texture and a buffer (CopyTexture) go through a
 * committed staging texture and a GPU copy. Destroy with DestroyBuffer. */
typedef struct {
  unsigned StandardMips, PackedTiles;
  unsigned TilesX[16], TilesY[16];
} AGX_D3D12_RESERVED_TILING;
HRESULT AgxD3d12OwnerCreateReservedTexture2D(AGX_D3D12_OWNER *Owner, DXGI_FORMAT Format, unsigned Width,
                                             unsigned Height, unsigned Layers, unsigned Levels, unsigned Bind,
                                             AGX_D3D12_BUFFER *Texture, AGX_D3D12_RESERVED_TILING *Tiling);
HRESULT AgxD3d12OwnerMapReservedTextureTile(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Reserved,
                                            unsigned Layer, BOOL Packed, unsigned Mip, unsigned X, unsigned Y,
                                            const AGX_D3D12_BUFFER *Backing, unsigned BackingTile);
/* C32: whether a format has 2x/4x multisampled textures (the AGX's sample
 * counts, agx_is_format_supported): colour and depth formats of 1x1 texel
 * blocks */
int AgxD3d12FormatMultisample(DXGI_FORMAT Format, unsigned Samples);
/* C32: ResolveSubresource -- the average of a multisampled level's samples
 * into a single-sampled level of the same size (a Gallium resolve blit), or of
 * one source rectangle into a place of any level that holds it (Region) */
typedef struct {
  unsigned DstX, DstY, SrcX, SrcY, Width, Height;
} AGX_D3D12_RESOLVE_REGION;
typedef enum { AgxD3d12ResolveAverage, AgxD3d12ResolveMin, AgxD3d12ResolveMax } AGX_D3D12_RESOLVE_KIND;
/* DstPlane, SrcPlane: 1 = the stencil of a combined depth/stencil texture. */
HRESULT AgxD3d12OwnerResolve(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Dst, unsigned DstLevel, unsigned DstLayer,
                             unsigned DstPlane, const AGX_D3D12_BUFFER *Src, unsigned SrcLayer, unsigned SrcPlane, DXGI_FORMAT Format,
                             const AGX_D3D12_RESOLVE_REGION *Region, AGX_D3D12_RESOLVE_KIND Kind);
/* C21 LIMITED: POT square1..32,depth1..2048,levels1/2,R32_UINT/RGBA8.
 * Pure allocation query; no owner/Screen/device creation.
 * Actual creation uses the same uncompressed one-BO modifier and64KiB size. */
typedef struct {
    unsigned long long Bytes, NativeBytes, DepthStride, MipOffsets[16];
    /* C21G (Texture3D only): log2 of the element bytes and each requested
     * level's tile, stride and height in elements, which the DDI's layout
     * registry (agx_d3d12_volume_registry.h) describes */
    unsigned ElementLog2;
    unsigned TileWidth[16], TileHeight[16], StrideEl[16], HeightEl[16];
} AGX_D3D12_VOLUME_LAYOUT;
/* C23: same pointer-free native extent/mip record, ordinary nonarray Texture1D. */
HRESULT AgxD3d12QueryTexture1DArrayLayout(DXGI_FORMAT Format,unsigned Width,unsigned Layers,unsigned Levels,unsigned Bind,AGX_D3D12_VOLUME_LAYOUT *Layout);
HRESULT AgxD3d12OwnerCreateTexture1DArray(AGX_D3D12_OWNER *Owner,DXGI_FORMAT Format,unsigned Width,unsigned Layers,unsigned Levels,unsigned Bind,unsigned long long Bytes,AGX_D3D12_BUFFER *Texture);
HRESULT AgxD3d12QueryTexture1DLayout(DXGI_FORMAT Format,unsigned Width,unsigned Levels,unsigned Bind,AGX_D3D12_VOLUME_LAYOUT *Layout);
HRESULT AgxD3d12OwnerCreateTexture1D(AGX_D3D12_OWNER *Owner,DXGI_FORMAT Format,unsigned Width,unsigned Levels,unsigned Bind,unsigned long long Bytes,AGX_D3D12_BUFFER *Texture);
HRESULT AgxD3d12QueryTexture3DLayout(DXGI_FORMAT Format,unsigned Width,unsigned Height,unsigned Depth,
    unsigned Levels,unsigned Bind,AGX_D3D12_VOLUME_LAYOUT *Layout);
HRESULT AgxD3d12QueryTexture3D(DXGI_FORMAT Format,unsigned Width,unsigned Height,unsigned Depth,
    unsigned Levels,unsigned Bind,unsigned long long *Bytes,unsigned long long *MipOffsets /* NULL or16entries */);
HRESULT AgxD3d12OwnerCreateTexture3D(AGX_D3D12_OWNER *Owner,DXGI_FORMAT Format,unsigned Width,
    unsigned Height,unsigned Depth,unsigned Levels,unsigned Bind,unsigned long long Bytes,AGX_D3D12_BUFFER *Texture);
/* Clears layers [FirstLayer, FirstLayer + Layers) of a mip level in the view
 * format; Rects NULL = the whole level. */
HRESULT AgxD3d12OwnerClearRenderTarget(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Texture, DXGI_FORMAT ViewFormat,
                                       unsigned Level, unsigned FirstLayer, unsigned Layers, const float Color[4],
                                       const RECT *Rects, unsigned RectCount);
/* A copy between a texture region (Level, Layer, X/Y, Width x Height
 * texels, Depth layers) and a pitched buffer footprint starting at Offset. */
typedef struct {
  const AGX_D3D12_BUFFER *Texture;
  unsigned Level, Layer, X, Y;
  unsigned Width, Height, Depth;
  const AGX_D3D12_BUFFER *Buffer;
  unsigned long long Offset;
  unsigned Pitch, SlicePitch;
  int ToBuffer; /* 1: texture -> buffer, 0: buffer -> texture */
  unsigned Plane; /* of a combined depth/stencil texture: 0 depth (4 bytes a texel), 1 stencil (1 byte) */
} AGX_D3D12_TEXTURE_COPY;
HRESULT AgxD3d12OwnerCopyTexture(AGX_D3D12_OWNER *Owner, const AGX_D3D12_TEXTURE_COPY *Copy);
/* C10 (D3D12-C10-uav-clears.md): ClearUnorderedAccessView{Uint,Float} of
 * one view (the D3D11 path's clear_typed/pack_uint_bits): untyped views
 * take Values[0] in every 32-bit word (Uint only); typed views one pixel of
 * their format (Uint: the low bits of each value per channel; Float: the
 * values converted) over the view, or over each rect (textures: x/y
 * rects; buffers: [left, right) elements). */
HRESULT AgxD3d12OwnerClearUav(AGX_D3D12_OWNER *Owner, const AGX_D3D12_UAV *Uav, const void *Values, int Float,
                              const RECT *Rects, unsigned RectCount);
/* The next compute work runs after every command recorded so far: open draws
 * are submitted first (it ends their render pass). Nothing without draws. */
void AgxD3d12OwnerAfterEarlierWork(AGX_D3D12_OWNER *Owner);
/* C11 (D3D12-C11-queries.md): a query heap of Gallium queries created on
 * first use -- HeapType 0 occlusion (OCCLUSION_COUNTER, and
 * OCCLUSION_PREDICATE for binary occlusion), 1 timestamp (TIMESTAMP),
 * 2 pipeline statistics (11 PIPELINE_STATISTICS_SINGLE counters in the
 * D3D12_QUERY_DATA_PIPELINE_STATISTICS order). QueryType is the D3D12 DDI
 * query type; Resolve writes UINT64 results (statistics: 11 UINT64) for
 * [Start, Start + Count) at Offset, zero for queries never used. */
typedef struct AGX_D3D12_QUERY_HEAP AGX_D3D12_QUERY_HEAP;
HRESULT AgxD3d12OwnerCreateQueryHeap(AGX_D3D12_OWNER *Owner, unsigned HeapType, unsigned Count,
                                     AGX_D3D12_QUERY_HEAP **Heap);
void AgxD3d12OwnerDestroyQueryHeap(AGX_D3D12_OWNER *Owner, AGX_D3D12_QUERY_HEAP *Heap);
HRESULT AgxD3d12OwnerQuery(AGX_D3D12_OWNER *Owner, AGX_D3D12_QUERY_HEAP *Heap, unsigned QueryType, unsigned Index,
                           int Begin);
HRESULT AgxD3d12OwnerResolveQueries(AGX_D3D12_OWNER *Owner, AGX_D3D12_QUERY_HEAP *Heap, unsigned QueryType,
                                    unsigned Start, unsigned Count, const AGX_D3D12_BUFFER *Dst,
                                    unsigned long long Offset);
/* C7b (D3D12-C7-present.md): a 2D render target DXGI can share -- a kernel
 * allocation of the runtime resource (the D3D10/11 presentation-resource
 * path: AdmissionUmdCreateResource with the runtime handle, BGRA8/RGBA8,
 * one mip/layer) imported into the owner as a linear texture. C40/C66: a
 * 10-bit or multisampled (2x/4x) target renders into its own texture of
 * Bytes, converted or resolved into the allocation at each present.
 * *Allocation receives the D3DKMT allocation, *Presentation the record the
 * destroy call takes. BP-1: RuntimePrimary (the heap carries
 * D3D12DDI_HEAP_FLAG_PRIMARY) makes that allocation a kernel primary
 * (umd_primary_backbuffer.h). */
HRESULT AgxD3d12OwnerCreatePresentationTexture(AGX_D3D12_OWNER *Owner, DXGI_FORMAT Format, unsigned Width,
                                               unsigned Height, int ShaderResource, unsigned Samples,
                                               unsigned long long Bytes, HANDLE RuntimeResource, int RuntimePrimary,
                                               AGX_D3D12_BUFFER *Texture, void **Presentation, UINT *Allocation);
/* C76: handles have already been opened by the runtime on this device.
 * The returned record uses DestroyPresentationTexture's runtime lifetime. */
HRESULT AgxD3d12OwnerOpenSharedTexture(AGX_D3D12_OWNER *Owner, UINT KernelResource, UINT Allocation,
                                      const void *AllocationData, UINT AllocationDataBytes,
                                      const void *ResourceData, UINT ResourceDataBytes, HANDLE RuntimeResource,
                                      AGX_D3D12_BUFFER *Texture, void **Presentation);
void AgxD3d12OwnerDestroyPresentationTexture(AGX_D3D12_OWNER *Owner, void *Presentation);
/* C7c: makes a presentation texture's rendering visible to the kernel
 * present (agx_d3d10_windows.cpp AgxD3d10WindowsPresentationSubmitSurfaces:
 * flush for present, publish the allocation's direct map) and returns its
 * D3DKMT allocation in *Allocation. */
HRESULT AgxD3d12OwnerPreparePresent(AGX_D3D12_OWNER *Owner, void *Presentation, UINT *Allocation);
/* GDI-2: the KMD's Wom1GdiAccel is effective. */
BOOL AgxD3d12OwnerGdiAccel(AGX_D3D12_OWNER *Owner);
/* GDI-2: a blt present of Source into the window's shared surface Presentation:
 * its D3DKMT allocation, mapped and resident, in *Allocation; 0 on a refusal.
 * The runtime queues the kernel's copy on Context after this call. */
HRESULT AgxD3d12OwnerPresentDestination(AGX_D3D12_OWNER *Owner, void *Source, void *Presentation, HANDLE Context,
                                        UINT *Allocation);
/* GDI-2: before Presentation is released (or, with NULL, before Context goes):
 * waits for the kernel's copies that name it. The caller does not hold the
 * owner lock, which a queue may need to come to them. */
void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER *Owner, void *Presentation, HANDLE Context);
/* C8b: a GPU copy between texture regions of the same format class
 * (resource_copy_region); Layers counts array layers from each layer start. */
HRESULT AgxD3d12OwnerCopyTextureRegion(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Dst, unsigned DstLevel,
                                       unsigned DstLayer, unsigned DstX, unsigned DstY, const AGX_D3D12_BUFFER *Src,
                                       unsigned SrcLevel, unsigned SrcLayer, unsigned SrcX, unsigned SrcY,
                                       unsigned Width, unsigned Height, unsigned Layers);
/* One plane of a combined depth/stencil texture to or from a plane of
 * another one, or a colour or depth texture of the same element (R32, R8). */
typedef struct {
  const AGX_D3D12_BUFFER *Texture;
  unsigned Level, Layer, X, Y, Plane;
} AGX_D3D12_PLANE_POINT;
HRESULT AgxD3d12OwnerCopyPlane(AGX_D3D12_OWNER *Owner, const AGX_D3D12_PLANE_POINT *Dst, const AGX_D3D12_PLANE_POINT *Src,
                               unsigned Width, unsigned Height);
/* C6f: clears depth (Flags bit 0) and/or stencil (bit 1) of a depth view */
HRESULT AgxD3d12OwnerClearDepthStencil(AGX_D3D12_OWNER *Owner, const AGX_D3D12_BUFFER *Texture, DXGI_FORMAT ViewFormat,
                                       unsigned Level, unsigned FirstLayer, unsigned Layers, unsigned Flags,
                                       float Depth, unsigned Stencil, const RECT *Rects, unsigned RectCount);
/* C6b (D3D12-C6-graphics.md): a graphics pipeline. State fields carry the
 * D3D10/11/12 DDI numeric values (D3D12DDI_BLEND_* == D3D10_DDI_BLEND_*,
 * comparison/stencil/cull/fill likewise); Vs/Ps are tokenized programs. */
#define AGX_D3D12_MAX_ELEMENTS 16
/* C39: a pipeline's stream-output declaration as the DDI passes it
 * (D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY: Register 0xffffffff is a
 * hole; Mask is xyzw in its 4 LSBs). Rasterized 0xffffffff: no stream is
 * rasterized. Strides in bytes per output slot (NumStrides of them). */
#define AGX_D3D12_SO_ENTRIES 64
typedef struct AGX_D3D12_SO_DECL {
  unsigned Entries, Rasterized, NumStrides, Strides[4];
  unsigned PositionRegisters; /* output-signature registers holding SV_Position */
  struct {
    unsigned Stream, Slot, Register, Mask;
  } Entry[AGX_D3D12_SO_ENTRIES];
} AGX_D3D12_SO_DECL;
typedef struct {
  const UINT *Vs;
  const UINT *Ps; /* NULL = no pixel shader */
  const UINT *Gs; /* C27: NULL = no geometry shader */
  /* C37: hull and domain shaders (both or neither); the hull shader's
   * output-signature registers (and which hold SV_Position) that a
   * pass-through control point phase copies */
  const UINT *Hs, *Ds;
  unsigned HsPassthroughRegisters, HsPassthroughPositions;
  /* C39: stream output of the geometry shader (or, without one, of the
   * vertex shader); NULL = none */
  const struct AGX_D3D12_SO_DECL *So;
  int AlphaToCoverage, IndependentBlend;
  struct {
    int BlendEnable;
    unsigned Src, Dst, Op, SrcAlpha, DstAlpha, OpAlpha, WriteMask;
  } Rt[8];
  /* C57: one D3D12DDI_LOGIC_OP for every render target (OutputMergerLogicOp) */
  int LogicOpEnable;
  unsigned LogicOp;
  unsigned SampleMask;
  unsigned SampleCount; /* C32: the PSO's SampleDesc.Count */
  /* FL 11_1: RasterizerState.ForcedSampleCount (TIR, UAV-only rendering) */
  unsigned ForcedSampleCount;
  /* 12_1: RasterizerState.ConservativeRasterizationMode ON (Tier 1) */
  int ConservativeRaster;
  unsigned FillMode, CullMode;
  int FrontCounterClockwise, DepthBias, DepthClipEnable;
  float DepthBiasClamp, SlopeScaledDepthBias;
  int DepthEnable, DepthWrite, StencilEnable;
  unsigned DepthFunc, StencilReadMask, StencilWriteMask;
  struct {
    unsigned Fail, DepthFail, Pass, Func;
  } Front, Back;
  unsigned NumElements;
  struct {
    unsigned Slot, Offset, Register, PerInstance, StepRate;
    DXGI_FORMAT Format;
  } Element[AGX_D3D12_MAX_ELEMENTS];
  unsigned Flags; /* C65V: AGX_D3D12_SHADER_MINMAX */
  /* C65S: per stage (AGX_D3D12_HEAP_VS..DS) and sampler slot, the
   * dxbc_minmax_bits of the slot sampler the variant is for (0 = standard) */
  unsigned char SlotMinmax[5][AGX_D3D12_SAMPLER_SLOTS];
  /* RC75: the pipeline's root descriptors (NULL: none), as for compute */
  const struct AGX_D3D12_ROOT_VIEWS *Root;
} AGX_D3D12_GRAPHICS_DESC;
typedef struct {
  void *Vs, *Fs, *Blend, *DepthStencil, *Rasterizer;
  void *Gs; /* C27 */
  void *Hs, *Ds; /* C37: TCS and TES */
  int Xfb; /* C39: the last vertex stage captures stream output */
  unsigned SampleMask; /* C32 */
  /* FL 11_1: the forced sample count the TIR variant (Gs = the expansion
   * GS, Fs = the coverage variant) implements; 0 without */
  unsigned TirSamples;
  /* 12_1: conservative rasterization (Gs = the expansion GS, Fs = the
   * touched-pixel variant) */
  int Conservative;
  unsigned NumElements;
  struct {
    unsigned Slot, Offset, Register, Divisor, Format; /* pipe format */
  } Element[AGX_D3D12_MAX_ELEMENTS];
  /* the vertex-elements CSO of the last strides drawn (D3D12 strides come
   * from IASetVertexBuffers) */
  void *Velems;
  unsigned VelemsStrides[16];
  struct dxbc_binding_map VsBindings, PsBindings, GsBindings, HsBindings, DsBindings;
  uint8_t VsSrvDimensions[DXBC_RESOURCE_SLOTS], PsSrvDimensions[DXBC_RESOURCE_SLOTS], GsSrvDimensions[DXBC_RESOURCE_SLOTS],
          HsSrvDimensions[DXBC_RESOURCE_SLOTS], DsSrvDimensions[DXBC_RESOURCE_SLOTS];
  uint8_t VsUavDimensions[DXBC_UAV_DIMENSION_SLOTS], PsUavDimensions[DXBC_UAV_DIMENSION_SLOTS],
          GsUavDimensions[DXBC_UAV_DIMENSION_SLOTS], HsUavDimensions[DXBC_UAV_DIMENSION_SLOTS],
          DsUavDimensions[DXBC_UAV_DIMENSION_SLOTS];
  /* RC74 receipt-only: FNV-1a 64 hash and size of the VS, HS, DS, GS and PS
   * tokens, which tag their compiled statistics (0 bytes: no stage) */
  unsigned long long StatsHash[5];
  unsigned StatsBytes[5];
  /* OV6c (job-tracker ranges only, never the command stream): how the
   * compiled VS reaches UAV-class memory (dxbc_nir_memory_access): 0 none
   * (its UAV bindings are not accessed), 1 reads only, 2 writes. Read only
   * when Vs is set; a zeroed struct (not compiled) is treated as writing. */
  unsigned VsMemoryAccess;
  AGX_D3D12_UNCHECKED Unchecked[5]; /* per stage (AGX_D3D12_HEAP_VS..DS) */
  /* receipt-only: bit 0 depth test, 1 depth write, 2 stencil, from bit 4 the
   * D3D12 comparison */
  unsigned DepthReceipt;
  /* receipt-only, render target 0 in D3D12's numbers: bit 0 blending, 1 Src,
   * 6 Dst, 11 Op, 14 SrcAlpha, 19 DstAlpha, 24 OpAlpha, 27 write mask, 31 a
   * logic operation or alpha to coverage */
  unsigned BlendReceipt;
} AGX_D3D12_GRAPHICS;
HRESULT AgxD3d12OwnerCreateGraphics(AGX_D3D12_OWNER *Owner, const AGX_D3D12_GRAPHICS_DESC *Desc,
                                    AGX_D3D12_GRAPHICS *Graphics);
void AgxD3d12OwnerDestroyGraphics(AGX_D3D12_OWNER *Owner, AGX_D3D12_GRAPHICS *Graphics);
/* ASYNC_PSO (agx_d3d12_async_pso.h), from any thread, without the owner's lock.
 * Map*: into a zeroed record the slot maps, dimensions, unchecked slots and
 * memory access that the matching Create* gives the finished pipeline.
 * CompileOutside(owner)..CompileOutside(NULL): this thread's Create* calls in
 * between hold the owner's lock only for what needs it. */
HRESULT AgxD3d12OwnerMapGraphics(AGX_D3D12_OWNER *Owner, const AGX_D3D12_GRAPHICS_DESC *Desc, AGX_D3D12_GRAPHICS *Graphics);
HRESULT AgxD3d12OwnerMapCompute(AGX_D3D12_OWNER *Owner, const UINT *Tokens, const AGX_D3D12_ROOT_VIEWS *Root,
                                AGX_D3D12_COMPUTE *Compute);
void AgxD3d12OwnerCompileOutside(AGX_D3D12_OWNER *Owner);
/* APPLE_AGX_D3D12_DISK_CACHE: names this build, GPU and set of switches to
 * agx_win32_disk_cache.h, once per process. FALSE: no such cache. */
BOOL AgxD3d12OwnerDiskIdentity(AGX_D3D12_OWNER *Owner);
#define AGX_D3D12_VB_SLOTS 16
#define AGX_D3D12_VIEWPORTS 16
#define AGX_D3D12_ZERO_INDICES_MAX (1u << 24) /* 32 MiB of zeros for one draw */
typedef struct {
  AGX_D3D12_GRAPHICS *Pipeline;
  unsigned NumRtvs;
  struct {
    const AGX_D3D12_BUFFER *Texture; /* NULL = unbound slot */
    DXGI_FORMAT Format;
    unsigned Level, FirstLayer, Layers;
  } Rtv[8];
  struct {
    const AGX_D3D12_BUFFER *Texture; /* C6f: NULL = no depth-stencil view */
    DXGI_FORMAT Format;
    unsigned Level, FirstLayer, Layers;
  } Dsv;
  float Viewport[6]; /* TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth */
  RECT Scissor;
  /* viewports and scissors 1..MoreViewportCount (SV_ViewportArrayIndex), in
   * Viewport's layout; 0 and NULL with one viewport */
  unsigned MoreViewportCount;
  const float (*MoreViewports)[6];
  const RECT *MoreScissors;
  unsigned Topology; /* D3D_PRIMITIVE_TOPOLOGY (C37: 33..64 = 1..32 control point patch lists) */
  struct {
    const AGX_D3D12_BUFFER *Buffer; /* NULL = unbound */
    unsigned long long Offset;
    unsigned Stride;
  } Vb[AGX_D3D12_VB_SLOTS];
  float BlendFactor[4];
  unsigned StencilRef;
  /* SetSamplePositions: PPP_MULTISAMPLECTL for targets of SampleCount
   * samples; SampleCount 0 = the standard positions */
  unsigned SampleCount, SampleWord;
  unsigned VertexCount, InstanceCount, StartVertex, StartInstance;
  /* C6d: an indexed draw (IndexSize 2 or 4): VertexCount/StartVertex count
   * indices; RestartIndex 0 = no strip cut. IndexBuffer NULL (a direct draw,
   * IndexSize 2, at most AGX_D3D12_ZERO_INDICES_MAX indices): every index is 0 */
  const AGX_D3D12_BUFFER *IndexBuffer;
  unsigned long long IndexOffset;
  unsigned IndexSize;
  int BaseVertex;
  unsigned RestartIndex;
  /* C6c: per-stage constant buffers and buffer SRVs: arrays of
   * AGX_D3D12_CBV_SLOTS, _SRV_SLOTS, _SAMPLER_SLOTS (C6e) and _UAV_SLOTS
   * (C13: graphics UAVs, u# in every stage) records the caller keeps alive
   * for the call (EXP1838: referenced, not copied into the draw) */
  struct {
    const AGX_D3D12_CBV *Cbvs;
    const AGX_D3D12_SRV *Srvs;
    const AGX_D3D12_SAMPLER *Samplers;
    const AGX_D3D12_UAV *Uavs;
    unsigned SrvCount; /* Srvs[0, SrvCount) are read; later slots are unbound */
  } Vs, Ps, Gs, Hs, Ds; /* C27: Gs only when the pipeline has a geometry shader; C37: Hs/Ds likewise */
  /* Indirect.Buffer NULL = direct. IndexOffset is the IB view base;
   * GPU StartIndexLocation is relative to it. */
  AGX_D3D12_INDIRECT Indirect;
  /* C39: stream-output targets (Buffer NULL = unbound slot); the filled
   * size (bytes written from Offset) lives at Filled + FilledOffset */
  struct {
    const AGX_D3D12_BUFFER *Buffer, *Filled;
    unsigned long long Offset, Size, FilledOffset;
  } So[4];
} AGX_D3D12_DRAW;
/* C47: a stage's descriptor-heap binding (heap ranges, dxbc_bindings.h): the
 * shader-visible CBV/SRV/UAV heap (bound as constant buffer
 * DXBC_HEAP_MIRROR_CB), each range's first heap index (.x of constant buffer
 * DXBC_HEAP_TABLE_CB, vec4 per range) and the textures its descriptors read
 * (batch reads: residency and hazards). Set for every stage before the Draw
 * or Dispatch that uses it, which consumes it; records the caller keeps
 * alive until that call returns. Heap NULL = none. */
#define AGX_D3D12_HEAP_RANGES 64u /* DXBC_HEAP_RANGE_NEAR */
enum { AGX_D3D12_HEAP_VS, AGX_D3D12_HEAP_PS, AGX_D3D12_HEAP_GS, AGX_D3D12_HEAP_HS, AGX_D3D12_HEAP_DS,
       AGX_D3D12_HEAP_CS, AGX_D3D12_HEAP_STAGES };
typedef struct {
  const AGX_D3D12_BUFFER *Heap;
  uint32_t First[AGX_D3D12_HEAP_RANGES][4];
  unsigned Ranges;
  const AGX_D3D12_BUFFER *Textures;
  unsigned TextureCount;
  const AGX_D3D12_BUFFER *Writes; /* resources its UAV descriptors let the shader write */
  unsigned WriteCount;
  /* heap sampler ranges: the sampler-heap entries from the lowest range
   * start (First[range][1]), each becoming one dword of the map after
   * First in constant buffer DXBC_HEAP_TABLE_CB */
  const struct AGX_D3D12_HEAP_SAMPLER *Samplers;
  unsigned SamplerCount;
  const unsigned *ReadSlots, *WriteSlots; /* original descriptor indices */
  const void *RefDescriptorData; /* actual CPU-visible GPU heap mirror, diagnostic only */
  /* Not 0: Textures and Writes are everything a whole heap reaches, and the
   * same number always means the same lists: a batch they joined needs them
   * once. */
  unsigned long long WholeSerial;
  /* the ranges from AGX_D3D12_HEAP_RANGES on, as First: .x and .y are read */
  const uint32_t (*MoreFirst)[4];
} AGX_D3D12_HEAP_BINDING;
/* C47: a sampler-heap entry's heap form (AgxD3d12OwnerSamplerDescriptor) */
typedef struct AGX_D3D12_HEAP_SAMPLER {
  uint8_t Packed[8];
  uint16_t Bias;  /* MipLODBias, fp16 */
  uint16_t Valid;
} AGX_D3D12_HEAP_SAMPLER;
/* C47: a sampler's heap form; S_FALSE when it needs a custom border colour,
 * which the heap path reads as transparent black */
void AgxD3d12OwnerRefCommand(AGX_D3D12_OWNER *, UINT List, UINT Command);
void AgxD3d12OwnerRefRoots(AGX_D3D12_OWNER *, unsigned Stage,
                          const uint8_t *Cbv, const uint8_t *Srv, const uint8_t *Uav);
HRESULT AgxD3d12OwnerSamplerDescriptor(AGX_D3D12_OWNER *Owner, const AGX_D3D12_SAMPLER *Sampler,
                                       AGX_D3D12_HEAP_SAMPLER *Out);
HRESULT AgxD3d12OwnerSetHeap(AGX_D3D12_OWNER *Owner, unsigned Stage, const AGX_D3D12_HEAP_BINDING *Binding);
/* Records one draw; bindings that reference heaps are dropped by the next
 * AgxD3d12OwnerSubmitAndWait. */
HRESULT AgxD3d12OwnerDraw(AGX_D3D12_OWNER *Owner, const AGX_D3D12_DRAW *Draw);
/* rc76: a ClearRenderTargetView (Depth 0) or ClearDepthStencilView (Depth 1,
 * Flags as AgxD3d12OwnerClearDepthStencil) recorded just before a draw with
 * nothing but other such clears between them. */
typedef struct {
  const AGX_D3D12_BUFFER *Texture;
  DXGI_FORMAT Format;
  unsigned Level, FirstLayer, Layers;
  int Depth;
  unsigned Flags;
  float Color[4];
  float DepthValue;
  unsigned Stencil;
  const RECT *Rects; /* NULL = the whole level */
  unsigned RectCount;
} AGX_D3D12_DRAW_CLEAR;
/* rc76 (EXP2000: GravityMark's 8 clear-only render passes a frame, ~0.6 ms
 * of GPU span each): Draw after Clears[0, Count). When every clear covers
 * its whole level, is one layer of exactly one attachment of the draw's
 * framebuffer in that view's format, level and layer (rc76b: each colour
 * attachment keeps its own value), a stencil clear goes with a depth clear
 * (or APPLE_AGX_STENCIL_CLEAR_JOIN is not 0: agx_win32_pass_join.h)
 * and the draw's batch has
 * neither drawn nor loaded those attachments, the clears become that render
 * pass's load-op clears (one pipe->clear on the draw framebuffer): no
 * clear-only render pass and no reload of its targets. Otherwise every clear
 * first runs on its own one-layer framebuffer, in order
 * (AgxD3d12OwnerClearRenderTarget / AgxD3d12OwnerClearDepthStencil), as it
 * would without this call; Draw NULL runs only the clears that way.
 * *Absorbed: the clears absorbed (0 or Count); *Reason: why not (an
 * AGX_D3D12_ABSORB_* value; AGX_D3D12_ABSORB_OK when absorbed). */
enum {
  AGX_D3D12_ABSORB_OK, AGX_D3D12_ABSORB_ATTACHMENT, AGX_D3D12_ABSORB_EXTENT, AGX_D3D12_ABSORB_RECT,
  AGX_D3D12_ABSORB_VALUE /* rc76 only: colours differed (rc76b absorbs them) */, AGX_D3D12_ABSORB_STENCIL, AGX_D3D12_ABSORB_BUSY,
  AGX_D3D12_ABSORB_EARLY /* the draw returned before binding its framebuffer */
};
HRESULT AgxD3d12OwnerDrawWithClears(AGX_D3D12_OWNER *Owner, const AGX_D3D12_DRAW *Draw,
                                    const AGX_D3D12_DRAW_CLEAR *Clears, unsigned Count,
                                    unsigned *Absorbed, unsigned *Reason);
/* Submits the recorded work and waits for it (C4b orders it before the
 * runtime's later queue signal by completing it first). */
HRESULT AgxD3d12OwnerSubmitAndWait(AGX_D3D12_OWNER *Owner);
/* C83: caller holds the owner lock across replay.
 * Flush then queue a GPU wait, or CPU-retire on unavailable/failed GPU wait. */
HRESULT AgxD3d12OwnerSubmitForQueue(AGX_D3D12_OWNER *Owner, HANDLE Context);
/* C84: a queue may hold work behind a wait from now on: no CPU lock may wait for
 * the whole device any more. Caller holds no lock the owner's holder needs. */
void AgxD3d12OwnerDeferredWork(AGX_D3D12_OWNER *Owner);
/* rc125 diagnostic (APPLE_AGX_D3D12_SPLIT_TAGS): ends the current batch so
 * the next command starts a new KMD job; the firmware times each job.
 * Caller holds the owner lock across replay. */
void AgxD3d12OwnerSplitBatch(AGX_D3D12_OWNER *Owner);
/* EXP3286: the command just replayed was refused and will be left out: drops
 * the heap bindings and clears staged for it, which point into the caller's
 * freed scratch. 0: the context is faulted, no command after it may run. */
int AgxD3d12OwnerCommandRefused(AGX_D3D12_OWNER *Owner);

#ifdef __cplusplus
}
#endif
#endif
