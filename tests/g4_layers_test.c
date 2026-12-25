/* Layered rendering through the real job code, up to the copy the firmware
 * reads: builder, the bind path's second relocation pass, the staged job and
 * the active job (apple_agx_render_shared_memory.c), whose third relocation
 * pass is the last writer of every pointer.
 *
 * WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * - any word of a one-layer job that differs from the driver before layered
 *   rendering existed ("golden" prints the digests, taken from that driver);
 * - a layer metadata pointer a later relocation pass puts back to the heap
 *   metadata, so the firmware's layer records overwrite the heap state;
 * - a missing layer count, layered tile flag, or scene range x layers;
 * - an attachment smaller than the layers the GPU will write. */
#include "apple_agx_exp208_dynamic.h"
#include "apple_agx_g4_builder.h"
#include "apple_agx_relocation.h"
#include "apple_agx_render_shared_memory.h"
#include "apple_agx_render_template_rebase.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OBJECTS APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT
#define ARENA_VA 0x1500800000ULL
#define COLOR_VA 0x2000000000ULL
#define DEPTH_VA 0x2800000000ULL
#define STENCIL_VA 0x3000000000ULL

static unsigned allocated;
static unsigned char allocate(void *c, unsigned long long bytes, void **cpu,
                              unsigned long long *device, void **handle) {
  (void)c;
  *cpu = *handle = aligned_alloc(APPLE_AGX_MEMORY_PAGE_SIZE, bytes);
  assert(*cpu);
  memset(*cpu, 0, bytes);
  *device = 0x20000000ULL + allocated++ * 0x20000ULL;
  return 1u;
}
static unsigned char release(void *c, void *handle) { (void)c; free(handle); return 1u; }

static unsigned long long digest(unsigned long long h, const void *data, size_t n) {
  const unsigned char *p = data;
  while (n--) h = (h ^ *p++) * 0x100000001b3ULL;
  return h;
}

typedef struct {
  unsigned w, h, layers, samples, uw, uh, zs;
} SHAPE;
typedef struct {
  unsigned required[9];
  APPLE_AGX_G4_PROCESS_RANGE ranges[9];
  unsigned char *arena;
  APPLE_AGX_RENDER_SHARED_MEMORY_OWNER owner;
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[OBJECTS], active[OBJECTS];
  APPLE_AGX_G4_NATIVE_RENDER render;
  APPLE_AGX_G4_ATTACHMENT attachments[3];
  APPLE_AGX_G4_SUBMIT_VIEW view;
  unsigned step;
} JOB;

static unsigned long long layer_bytes(unsigned w, unsigned h, unsigned bpp, unsigned samples) {
  return ((unsigned long long)((w + 31u) & ~31u) * ((h + 31u) & ~31u) * bpp * samples +
          0x3fffu) & ~0x3fffULL;
}
/* Mesa agx_cmdbuf's words for this shape. */
static void describe(JOB *j, const SHAPE *s) {
  APPLE_AGX_G4_NATIVE_RENDER *r = &j->render;
  float x = 1.732051f / s->w, y = 1.732051f / s->h;
  unsigned long long va = 0x1000000000ULL;
  memset(j, 0, sizeof(*j));
  r->Flags = (1u << 2) | (1u << 1);
  r->WidthPx = (unsigned short)s->w; r->HeightPx = (unsigned short)s->h;
  r->Layers = (unsigned short)s->layers; r->Samples = (unsigned char)s->samples;
  r->UtileWidthPx = (unsigned char)s->uw; r->UtileHeightPx = (unsigned char)s->uh;
  r->SampleSizeBytes = 8;
  r->VdmCtrlStreamBase = 0x30000000ULL; r->IspScissorBase = 0x31000000ULL;
  r->IspDbiasBase = 0x32000000ULL; r->SamplerHeap = 0x34000000ULL; r->SamplerCount = 3;
  r->PppMultisampleCtrl = 0x88ULL; r->PppCtrl = 0x202u; r->IspBgObjVals = 0x300u;
  memcpy(&r->IspMergeUpperX, &x, 4); memcpy(&r->IspMergeUpperY, &y, 4);
  r->Bg.Usc = 0x20004u; r->Bg.ResourceSpec = 0x123u;
  r->Eot.Usc = 0x30004u; r->Eot.ResourceSpec = 0x456u;
  r->PartialBg.Usc = 0x40004u; r->PartialEot.Usc = 0x50004u;
  j->attachments[0].Pointer = COLOR_VA;
  j->attachments[0].Size = layer_bytes(s->w, s->h, 4, s->samples) * s->layers;
  j->view.AttachmentCount = 1;
  if (s->zs) {
    const unsigned long long z = layer_bytes(s->w, s->h, 4, s->samples);
    const unsigned long long st = layer_bytes(s->w, s->h, 1, s->samples);
    r->Depth.Base = DEPTH_VA; r->Stencil.Base = STENCIL_VA;
    r->Depth.Stride = (unsigned)((z / 0x4000u - 1u) << 14 | 1u);
    r->Stencil.Stride = (unsigned)((st / 0x4000u - 1u) << 14 | 1u);
    r->ZlsCtrl = 0x80080ULL;
    r->IspZlsPixels = (s->w - 1u) | ((s->h - 1u) << 15);
    j->attachments[1].Pointer = DEPTH_VA; j->attachments[1].Size = z * s->layers;
    j->attachments[2].Pointer = STENCIL_VA; j->attachments[2].Size = st * s->layers;
    j->view.AttachmentCount = 3;
  }
  assert(AppleAgxG4ProcessRequiredBytes(r, j->required));
  for (unsigned i = 0; i < 9; ++i) {
    j->ranges[i].Va = va; j->ranges[i].Bytes = j->required[i];
    va += 0x10000000ULL;
  }
  j->view.Render = (const void *)r; j->view.RenderBytes = sizeof(*r);
  j->view.Attachments = (const void *)j->attachments;
  j->view.ColorFormat = APPLE_AGX_G4_COLOR_BGRA8;
  memcpy(j->view.Process, j->ranges, sizeof(j->ranges));
}

static int build(JOB *j) {
  APPLE_AGX_MEMORY_IO io = {0};
  APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
  APPLE_AGX_EXP208_JOB_PARAMETERS p = {0};
  APPLE_AGX_BACKEND_JOB_IMAGE staged = {0}, job = {0};
  APPLE_AGX_RENDER_RUNTIME_BINDINGS bindings = {0};
  j->arena = aligned_alloc(APPLE_AGX_MEMORY_PAGE_SIZE, APPLE_AGX_EXP208_ARENA_BYTES);
  assert(j->arena);
  assert(AppleAgxRenderTemplateMaterialize(j->arena, APPLE_AGX_EXP208_ARENA_BYTES, &roots));
  assert(AppleAgxRenderTemplateBuildRelocationObjectsRebased(j->arena,
      APPLE_AGX_EXP208_ARENA_BYTES, 0x9d5000000ULL, ARENA_VA, 0x1500000000ULL,
      0x01000000ULL, j->objects, OBJECTS, &roots));
  if (!AppleAgxG4BuildTa3dEx(&j->view, j->arena, APPLE_AGX_EXP208_ARENA_BYTES, 1u,
                             j->objects, OBJECTS, &j->step)) return 0;
  /* AdmissionBackendImageBindG4Submission: the output object, then again. */
  j->objects[40].Data = 0; j->objects[40].PhysicalAddress = 0;
  j->objects[40].Size = (unsigned)j->attachments[0].Size;
  assert(AppleAgxG4ApplySceneRelocations(j->objects, OBJECTS));
  p.ArenaGpuAddress = ARENA_VA; p.ArenaBytes = APPLE_AGX_EXP208_ARENA_BYTES;
  p.D3Event = 1; p.TaExpectedStamp = 0x7a000100u; p.D3ExpectedStamp = 0x3d000100u;
  p.TaExpectedDonePointer = p.D3ExpectedDonePointer = 2;
  assert(AppleAgxG4StageJob(&p, j->objects, OBJECTS, &staged));
  io.AllocateContiguous = allocate; io.FreeContiguous = release;
  allocated = 0;
  assert(AppleAgxRenderSharedMemoryBuild(&j->owner, &io, 0xffffffa001000000ULL) ==
         AppleAgxRenderSharedMemoryResultOk);
  bindings.StatsTaOwnerGpuAddress = 0xffffffa000304000ULL;
  bindings.StatsTaOwnerBytes = J313_AGX_G2_REGIONB_STATS_TA_SIZE;
  bindings.Stats3dOwnerGpuAddress = 0xffffffa00030c000ULL;
  bindings.Stats3dOwnerBytes = J313_AGX_G2_REGIONB_STATS_3D_SIZE;
  assert(AppleAgxRenderSharedMemoryBuildActiveG4Job(&j->owner, j->arena,
      APPLE_AGX_EXP208_ARENA_BYTES, j->objects, OBJECTS, ARENA_VA, APPLE_AGX_TRUE,
      &bindings, &staged, j->active, &job));
  return 1;
}
static void drop(JOB *j) {
  for (unsigned i = 0; i < APPLE_AGX_RENDER_SHARED_MEMORY_OBJECT_COUNT; ++i)
    free(j->owner.Objects[i].CpuAddress);
  free(j->arena);
}

static const SHAPE plain[] = {
  {1, 1, 1, 1, 32, 32, 0}, {32, 32, 1, 1, 32, 32, 1}, {1024, 1024, 1, 1, 32, 32, 1},
  {1280, 720, 1, 1, 32, 32, 0}, {2560, 1600, 1, 1, 32, 32, 1}, {2560, 1600, 1, 4, 16, 16, 1},
  {2048, 2048, 1, 2, 32, 16, 1}, {4096, 4096, 1, 1, 16, 16, 1}, {8192, 2048, 1, 1, 32, 32, 0},
};
static unsigned long long one(const SHAPE *s) {
  static JOB j;
  unsigned long long h = 0xcbf29ce484222325ULL;
  describe(&j, s);
  assert(build(&j));
  h = digest(h, j.required, sizeof(j.required));
  h = digest(h, j.arena, APPLE_AGX_EXP208_ARENA_BYTES);
  for (unsigned i = 0; i < 36; ++i)
    if (j.active[i].Data) h = digest(h, j.active[i].Data, (size_t)j.active[i].Size);
  drop(&j);
  return h;
}

#ifdef LAYERS
#include "g4_layers_cases.inc"
#endif

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "golden")) {
    for (unsigned i = 0; i < sizeof(plain) / sizeof(plain[0]); ++i)
      printf("%016llx\n", one(&plain[i]));
    return 0;
  }
#ifdef LAYERS
  layered();
#endif
  puts("PASS");
  return 0;
}
