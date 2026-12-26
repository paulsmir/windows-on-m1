/* The real lease functions of agx_win32_gpuva_batch.c (scene_use_functions.inc)
 * over a KMD that has the real scene sizes and the base limit of 246 units:
 * what a full submission window at 2560x1600 with 4 samples waits for, and
 * what AgxWin32SceneUseHook says about it. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "apple_agx_g3_private_abi.h"
#include "agx_win32_lease_reclaim.h"

#define AGX_MAX_BATCHES 32
#define WINDOW 16u
#define LIMIT 246u
#define MANAGER 66u /* the process's page list, block list and TVB */
struct agx_bo;
typedef struct { APPLE_AGX_G4_PRIVATE_LEASE Lease; uint64_t Fence; unsigned Submitted, Retired, Rejected; } AGX_G4_BATCH;
struct agx_context;
struct agx_batch { AGX_G4_BATCH *windows_batch; struct agx_context *ctx; };
struct agx_context { struct { struct agx_batch slots[AGX_MAX_BATCHES]; } batches; };
typedef struct { uint64_t Fence; } SET;
typedef struct {
  struct {
    struct { int (*PrivateEscape)(void *, APPLE_AGX_G3_PRIVATE_REQUEST *); int (*WaitRender)(void *, uint64_t); } Ops;
    void *Context; unsigned Terminal, OlderCount; SET Older[WINDOW];
  } Gpuva;
} AGX_WIN32_ASAHI_BACKEND;
static AGX_G4_BATCH *capsule(struct agx_batch *b) { return b->windows_batch; }
static uint64_t completed;
static int AgxWin32GpuvaComplete(void *space, uint64_t fence) { (void)space; return fence <= completed; }
enum { AgxWaitBatchPoll };
static unsigned AgxWin32WaitBegin(unsigned kind) { return kind; }
static void AgxWin32WaitEnd(unsigned token) { (void)token; }

static unsigned clusters, used, scene_units[64], refused, stuck;
static uint64_t next_scene;
static int escape(void *context, APPLE_AGX_G3_PRIVATE_REQUEST *r) {
  APPLE_AGX_G4_NATIVE_RENDER render = {0};
  unsigned bytes[APPLE_AGX_G4_PROCESS_RANGE_COUNT], units = 0;
  (void)context;
  if (r->Operation == APPLE_AGX_G3_PRIVATE_RELEASE) {
    assert(scene_units[r->SceneId]);
    used -= scene_units[r->SceneId]; scene_units[r->SceneId] = 0;
    return 1;
  }
  render.WidthPx = (unsigned short)r->Width; render.HeightPx = (unsigned short)r->Height;
  render.UtileWidthPx = (unsigned char)r->UtileWidth; render.UtileHeightPx = (unsigned char)r->UtileHeight;
  render.Layers = 1; render.Samples = 1;
  assert(AppleAgxG4SceneRequiredBytes(&render, clusters, bytes));
  for (unsigned i = 3; i < 9; ++i) units += (bytes[i] + 0xffffu) >> 16;
  if (stuck || used + units > LIMIT) { ++refused; return 0; }
  used += units;
  r->ManagerId = r->ManagerGeneration = r->SceneGeneration = 1;
  r->SceneId = ++next_scene;
  scene_units[r->SceneId] = units;
  for (unsigned i = 0; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) r->Ranges[i].Bytes = bytes[i];
  return 1;
}
static int wait_render(void *context, uint64_t fence) { (void)context; completed = fence; return 1; }

static unsigned lines[64][AGX_WIN32_SCENE_USE_WORDS], count;
static void receipt(const unsigned *values, unsigned words) {
  assert(words == AGX_WIN32_SCENE_USE_WORDS && count < 64);
  memcpy(lines[count++], values, words * sizeof(*values));
}
#include "scene_use_functions.inc"

/* Submit `n` renders back to back while the GPU finishes none. */
static unsigned submit(unsigned gpu_clusters, unsigned n) {
  static AGX_G4_BATCH g[AGX_MAX_BATCHES];
  static struct agx_context ctx;
  AGX_WIN32_ASAHI_BACKEND b = {0};
  APPLE_AGX_G4_NATIVE_RENDER render = {0};
  APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  unsigned made = 0;
  memset(g, 0, sizeof(g)); memset(&ctx, 0, sizeof(ctx)); memset(scene_units, 0, sizeof(scene_units));
  b.Gpuva.Ops.PrivateEscape = escape; b.Gpuva.Ops.WaitRender = wait_render;
  clusters = gpu_clusters; used = MANAGER; refused = count = 0; completed = 0; next_scene = 0;
  render.WidthPx = 2560; render.HeightPx = 1600; render.UtileWidthPx = 32; render.UtileHeightPx = 16;
  render.Layers = 1; render.Samples = 1;
  for (unsigned i = 0; i < n; ++i) {
    struct agx_batch *batch = &ctx.batches.slots[i];
    batch->ctx = &ctx; batch->windows_batch = &g[i];
    if (!lease_reclaim_prepare(batch, &b, &g[i], &render, ranges)) break;
    g[i].Submitted = 1; g[i].Fence = 100 + i;
    b.Gpuva.Older[b.Gpuva.OlderCount++].Fence = 100 + i;
    ++made;
  }
  return made;
}
static const unsigned *line(unsigned i) { return lines[i]; }

int main(void) {
  /* Eight clusters reserved: 16 units a scene, the 12th waits for the first. */
  assert(submit(0, 12) == 12 && refused == 1 && count == 12);
  for (unsigned i = 0; i < 11; ++i) /* each scene is a new peak */
    assert(!line(i)[0] && !line(i)[2] && line(i)[3] == i && line(i)[4] == 16 * i && line(i)[5] == 16);
  assert(line(11)[0] == 100 && line(11)[1] == 110 && line(11)[2] == 1 && line(11)[3] == 11 &&
         line(11)[4] == 176 && line(11)[5] == 16);
  assert(line(11)[6] == (2560u | (1600u << 16)) && line(11)[7] == ((32u << 8) | 16u));
  assert(submit(0, 16) == 16 && refused == 5 && count == 5); /* no new peak: the waits only */
  for (unsigned i = 0; i < 5; ++i) assert(line(i)[0] == 100 + i && line(i)[3] == 11);

  /* Sized for the one cluster: 7 units, a full window never waits. */
  assert(submit(1, 16) == 16 && refused == 0 && used == MANAGER + 16 * 7);
  assert(count == 5 && !line(4)[0] && line(4)[3] == 15 && line(4)[4] == 105 && line(4)[5] == 7);

  /* A refusal that no scene can cure says so: no units. */
  stuck = 1;
  assert(submit(1, 1) == 0 && count == 1 && !line(0)[2] && !line(0)[3] && !line(0)[5]);
  stuck = 0;

  /* Nobody listens: no line, the same leases. */
  AgxWin32SceneUseHook = NULL;
  assert(submit(0, 16) == 16 && refused == 5 && count == 0);
  puts("SCENE_USE_OK");
  return 0;
}
