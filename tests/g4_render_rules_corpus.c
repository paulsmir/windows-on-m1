/* What the submit parser accepts, the scene builder must build.
 *
 * Seeded render jobs: `base` composes one as the Mesa winsys does (every size,
 * colour class, sample count, utile, depth/stencil layout, helper, heap and
 * envelope version the drivers use), then up to three fields are replaced with
 * odd values. Each job goes through the parser the KMD's submit entry calls
 * and through the whole production builder, whatever the parser said.
 *
 * usage: corpus <jobs> [dump]   dump: "index changes parse step extra queued" lines
 *        (queued: 1..10 attachments, others the KMD refuses after the parse);
 *        corpus <jobs> time     nanoseconds per parse of an unchanged job */
#include "apple_agx_g4_submit.h"
#include "apple_agx_g4_builder.h"
#include "apple_agx_g13_compute_work.h"
#include "apple_agx_render_template_rebase.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DMA_VA 0x20000ULL
#define HEAP_VA 0x70000000ULL /* 16 KiB mapped, as the drivers' sampler heap */
typedef struct {
  unsigned char Bytes[sizeof(APPLE_AGX_G4_PRIVATE_HEADER_V5) + 1024u];
  unsigned Header, Command, Version, Color, Attachments;
  APPLE_AGX_G4_PROCESS_RANGE Process[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  APPLE_AGX_G4_ATTACHMENT Attachment[11];
  APPLE_AGX_G4_NATIVE_RENDER Render;
} JOB;

static unsigned long long seed;
static unsigned rnd(unsigned n) { /* splitmix64 */
  unsigned long long z = (seed += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return (unsigned)((z ^ (z >> 31)) >> 32) % n;
}
#define PICK(a) ((a)[rnd(sizeof(a) / sizeof((a)[0]))])

static int access_ex(void *context, unsigned long long va, unsigned bytes,
    int write, APPLE_AGX_G4_ACCESS_KIND kind, unsigned ordinal) {
  (void)context; (void)write; (void)kind; (void)ordinal;
  if (va >= HEAP_VA && va < HEAP_VA + 0x1000000ULL)
    return va + bytes <= HEAP_VA + 0x4000ULL;
  return 1;
}

static void base(JOB *job) {
  static const unsigned short sizes[][2] = {{1, 1}, {16, 16}, {31, 17}, {137, 59},
    {512, 512}, {1280, 720}, {1920, 1080}, {2048, 8192}, {2560, 1600}, {4096, 4096},
    {16384, 1}, {1, 16384},
    {16384, 8192}, {8192, 16384}};
  static const unsigned colors[] = {1u, 2u, 3u, 4u, 5u, 6u};
  static const unsigned char sample_bytes[] = {8, 16, 24, 32};
  APPLE_AGX_G4_NATIVE_RENDER *r = &job->Render;
  unsigned required[APPLE_AGX_G4_PROCESS_RANGE_COUNT], depth, count = 0u;
  unsigned long long va = 0x100000000ULL, pixels;
  memset(job, 0, sizeof(*job));
  do {
    const unsigned size = rnd(sizeof(sizes) / sizeof(sizes[0]));
    r->WidthPx = sizes[size][0]; r->HeightPx = sizes[size][1];
    r->Samples = (unsigned char)(1u << rnd(3u));
    r->SampleSizeBytes = PICK(sample_bytes);
    r->UtileWidthPx = rnd(3u) ? 32u : 16u;
    r->UtileHeightPx = r->UtileWidthPx == 32u && rnd(2u) ? 32u : 16u;
    job->Color = PICK(colors);
    pixels = (unsigned long long)r->WidthPx * r->HeightPx * r->Samples;
  } while (!AppleAgxG4TileBufferValid(r->SampleSizeBytes, r->Samples,
               r->UtileWidthPx, r->UtileHeightPx) ||
           pixels * 16u > 0xfffe0000ULL);
  if (job->Color == APPLE_AGX_G4_COLOR_NONE && r->Samples == 1u && rnd(2u))
    r->SampleSizeBytes = 0u;
  r->Layers = 1u;
  r->Flags = (1u << 2) | (rnd(4u) ? 0u : 1u << 1) | (rnd(4u) ? 0u : 1u << 18);
  r->VdmCtrlStreamBase = 0x30000000ULL + rnd(64u) * 4u;
  r->IspScissorBase = 0x31000000ULL + rnd(64u) * 64u;
  r->IspDbiasBase = 0x32000000ULL + rnd(64u) * 64u;
  r->Bg.Usc = 0x20004u; r->Eot.Usc = 0x30004u;
  r->PartialBg.Usc = 0x40004u; r->PartialEot.Usc = 0x50004u;
  r->PppMultisampleCtrl = 0x88u; r->PppCtrl = 0x202u;
  if (!rnd(4u)) r->IspOclQryBase = 0x36000000ULL;
  if (rnd(3u)) { r->SamplerHeap = HEAP_VA; r->SamplerCount = (unsigned short)(1u + rnd(1024u)); }
  if (!rnd(3u)) {
    r->FragmentHelper.Binary = 0x60040u; r->FragmentHelper.Data = 0x35000000ULL;
    r->FragmentHelper.Cfg = rnd(9u) << 16;
  }
  if (!rnd(4u)) {
    r->VertexHelper.Binary = 0x70040u; r->VertexHelper.Data = 0x35010000ULL;
    r->Flags |= 1u;
  }
  if (job->Color != APPLE_AGX_G4_COLOR_NONE) {
    const unsigned targets = 1u + rnd(8u);
    for (; count < targets; ++count) {
      job->Attachment[count].Pointer = 0x1000000000ULL + count * 0x200000000ULL;
      job->Attachment[count].Size = pixels * AppleAgxG4ColorBytes(job->Color) + rnd(3u) * 0x4000u;
    }
  }
  /* A stencil buffer without colour has its depth (rule 2). */
  depth = rnd(4u);
  if (depth == 3u && job->Color == APPLE_AGX_G4_COLOR_NONE) depth = 2u;
  if (depth == 1u || depth == 2u) {
    r->Depth.Base = 0x3000000000ULL; r->Depth.Stride = rnd(2u) ? 0x1400u : 0u;
    if (rnd(2u)) { r->Depth.CompBase = 0x3100000000ULL; r->Depth.CompStride = rnd(2u) * 0x4000u; }
    job->Attachment[count].Pointer = r->Depth.Base;
    job->Attachment[count++].Size = pixels * 4u;
  }
  if (depth >= 2u) {
    r->Stencil.Base = 0x3200000000ULL;
    if (rnd(2u)) r->Stencil.CompBase = 0x3300000000ULL;
    job->Attachment[count].Pointer = r->Stencil.Base;
    job->Attachment[count++].Size = pixels;
  }
  if (depth) {
    r->ZlsCtrl = rnd(4u) ? 0x80080ULL : 0ULL;
    r->IspZlsPixels = (r->WidthPx - 1u) | ((unsigned)(r->HeightPx - 1u) << 15);
  }
  if (!count) { /* the scratch page */
    job->Attachment[0].Pointer = 0x3400000000ULL; job->Attachment[count++].Size = 0x4000u;
  }
  job->Attachments = count;
  assert(AppleAgxG4ProcessRequiredBytes(r, required));
  for (unsigned i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    job->Process[i].Va = va; job->Process[i].Bytes = required[i];
    va += (unsigned long long)required[i] + rnd(2u) * 0x10000u;
  }
  {
    static const unsigned versions[] = {2u, 3u, 3u, 5u};
    job->Version = PICK(versions);
  }
}

static unsigned long long odd(void) {
  static const unsigned long long values[] = {0, 1, 2, 3, 4, 7, 8, 12, 15, 16, 24, 31, 32,
    33, 40, 48, 63, 64, 65, 127, 128, 255, 256, 1023, 1024, 1025, 0x4000, 0x4001, 0x7fff,
    0x8000, 0xffff, 0x10000, 0x10001, 0x10040, 0x3fffffff, 0x40000000, 0x80000000,
    0xffffffff, 0x100000000ULL, HEAP_VA, HEAP_VA + 16, 0x3000000000ULL, 0x3000000010ULL,
    (1ULL << 39) - 1, 1ULL << 39, ~0ULL};
  return PICK(values);
}

static void change(JOB *job) {
  APPLE_AGX_G4_NATIVE_RENDER *r = &job->Render;
  const unsigned long long v = odd();
  APPLE_AGX_G4_ATTACHMENT *a = &job->Attachment[rnd(2u) ? 0u : rnd(job->Attachments ? job->Attachments : 1u)];
  switch (rnd(40u)) {
  case 0: r->Flags ^= 1u << rnd(32u); break;
  case 1: r->Flags = (unsigned)v; break;
  case 2: r->IspZlsPixels = (unsigned)v; break;
  case 3: r->IspZlsPixels ^= 1u << rnd(32u); break;
  case 4: r->VdmCtrlStreamBase = v; break;
  case 5: r->VertexHelper.Binary = (unsigned)v; break;
  case 6: r->VertexHelper.Data = v; break;
  case 7: r->FragmentHelper.Binary = (unsigned)v; break;
  case 8: r->FragmentHelper.Data = v; break;
  case 9: r->IspScissorBase = v; break;
  case 10: r->IspScissorBase += v & 63u; break;
  case 11: r->IspDbiasBase = v; break;
  case 12: r->IspDbiasBase += v & 63u; break;
  case 13: r->IspOclQryBase = v; break;
  case 14: r->Depth.Base = v; break;
  case 15: r->Depth.CompBase = v; break;
  case 16: r->Depth.Stride = (unsigned)v; break;
  case 17: r->Depth.CompStride = (unsigned)v; break;
  case 18: r->Stencil.Base = v; break;
  case 19: r->Stencil.CompBase = v; break;
  case 20: r->Stencil.Stride = (unsigned)v; break;
  case 21: r->Stencil.CompStride = (unsigned)v; break;
  case 22: r->ZlsCtrl = v; break;
  case 23: r->SamplerHeap = v; break;
  case 24: r->SamplerCount = (unsigned short)v; break;
  case 25: r->WidthPx = (unsigned short)v; break;
  case 26: r->HeightPx = (unsigned short)v; break;
  case 27: r->Layers = (unsigned short)v; break;
  case 28: r->Samples = (unsigned char)v; break;
  case 29: r->SampleSizeBytes = (unsigned char)v; break;
  case 30: r->UtileWidthPx = (unsigned char)v; break;
  case 31: r->UtileHeightPx = (unsigned char)v; break;
  case 32: job->Color = rnd(8u); break;
  case 33: a->Pointer = v; break;
  case 34: a->Size = v; break;
  case 35: a->Size -= a->Size ? 1u : 0u; break;
  case 36: if (rnd(2u)) a->Pad = (unsigned)v; else a->Flags = (unsigned)v; break;
  case 37: job->Attachments = rnd(12u); break;
  case 38: { /* the size of one process range */
    APPLE_AGX_G4_PROCESS_RANGE *p = &job->Process[rnd(9u)];
    p->Bytes = rnd(2u) ? p->Bytes + 0x10000u : (unsigned)v; break; }
  default: job->Version = 1u + rnd(5u); break;
  }
}

static void put(JOB *job, const void *bytes, unsigned count) {
  memcpy(job->Bytes + job->Header + job->Command, bytes, count);
  job->Command += count;
}
static void compose(JOB *job) {
  APPLE_AGX_G4_PRIVATE_HEADER_V5 h;
  const int v5 = job->Version == 5u;
  memset(&h, 0, sizeof(h));
  job->Header = v5 ? sizeof(h) : job->Version >= 3u ? sizeof(h.V3) :
      job->Version == 2u ? sizeof(h.V3.V2) : sizeof(h.V3.V2.Base);
  job->Command = 0u;
  if (v5) {
    APPLE_AGX_G4_NATIVE_HEADER n = {APPLE_AGX_G4_COMPUTE, sizeof(APPLE_AGX_G4_NATIVE_COMPUTE), 0, 0};
    APPLE_AGX_G4_NATIVE_COMPUTE c;
    memset(&c, 0, sizeof(c));
    c.CdmCtrlStreamBase = 0x40000000ULL; c.CdmCtrlStreamEnd = 0x40000040ULL;
    put(job, &n, sizeof(n)); put(job, &c, sizeof(c));
  }
  if (job->Attachments) {
    APPLE_AGX_G4_NATIVE_HEADER n = {APPLE_AGX_G4_FRAGMENT_ATTACHMENTS, 0, 0xffffu, 0xffffu};
    n.Size = (unsigned short)(job->Attachments * sizeof(job->Attachment[0]));
    put(job, &n, sizeof(n)); put(job, job->Attachment, n.Size);
  }
  {
    APPLE_AGX_G4_NATIVE_HEADER n = {APPLE_AGX_G4_RENDER, sizeof(job->Render), 0, 0};
    if (v5) { n.VdmBarrier = 0xffffu; n.CdmBarrier = 1u; }
    put(job, &n, sizeof(n)); put(job, &job->Render, sizeof(job->Render));
  }
  h.V3.V2.Base.Magic = APPLE_AGX_G4_PRIVATE_MAGIC;
  h.V3.V2.Base.Version = (unsigned short)job->Version;
  h.V3.V2.Base.HeaderBytes = (unsigned short)job->Header;
  h.V3.V2.Base.CommandBytes = job->Command;
  h.V3.V2.Base.CommandVa = DMA_VA;
  h.V3.V2.Base.Reserved = job->Version == 1u ? 0u : job->Color;
  memcpy(h.V3.V2.Process, job->Process, sizeof(job->Process));
  h.V3.Lease.ManagerId = h.V3.Lease.ManagerGeneration = 1u;
  h.V3.Lease.SceneId = h.V3.Lease.SceneGeneration = 1u;
  h.Preemption.Va = 0x50000000ULL; h.Preemption.Bytes = 0x10000u;
  memcpy(job->Bytes, &h, job->Header);
}

/* The rules only the parser has (nothing here is in the builder). */
static int extra(const JOB *job) {
  const APPLE_AGX_G4_NATIVE_RENDER *r = &job->Render;
  const unsigned w = r->IspZlsPixels & 0x7fffu, h = (r->IspZlsPixels >> 15) & 0x7fffu;
  return r->IspScissorBase % 64u || r->IspDbiasBase % 64u || w > 16383u || h > 16383u ||
      r->IspZlsPixels > 0x3fffffffu || r->SamplerCount > 1024u ||
      !r->SamplerCount != !r->SamplerHeap ||
      (r->SamplerCount && r->SamplerHeap + r->SamplerCount * 16u > 1ULL << 39) ||
      (r->SamplerCount && !access_ex(0, r->SamplerHeap, r->SamplerCount * 16u, 0,
                                     AppleAgxG4AccessRender, 0u)) ||
      !r->FragmentHelper.Binary != !r->FragmentHelper.Data;
}

static APPLE_AGX_G4_PARSE_RESULT parse(const JOB *job, APPLE_AGX_G4_SUBMIT_VIEW *view) {
  APPLE_AGX_G4_FAILURE failure;
  const unsigned bytes = job->Header + job->Command;
  return AppleAgxG4ParseSubmitComputeEx(job->Bytes, bytes, bytes, DMA_VA, job->Command,
      APPLE_AGX_G13_COMPUTE_PREEMPT_BYTES, access_ex, 0, view, &failure);
}

/* AdmissionBackendImageBindG4Submission: 0, or the refusing step. */
static unsigned build(const JOB *job) {
  static unsigned char *arena;
  static int dirty, prepared;
  static unsigned slot[64], slots;
  static APPLE_AGX_EXP208_RELOCATION_OBJECT clean[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  static APPLE_AGX_EXP208_RELOCATION_OBJECT ready[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  static unsigned char output[16];
  APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
  APPLE_AGX_G4_PRIVATE_HEADER_V2 header;
  APPLE_AGX_G4_SUBMIT_VIEW view;
  APPLE_AGX_G4_NATIVE_RENDER render;
  unsigned step = 0u;
  if (!arena) {
    arena = malloc(AppleAgxRenderTemplateBytes());
    for (unsigned i = 0u; i < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT; ++i) {
      clean[i].Data = output; clean[i].Size = 1u;
    }
  }
  memset(&view, 0, sizeof(view));
  view.Native = job->Bytes + job->Header;
  view.CommandBytes = job->Command; view.CommandVa = DMA_VA;
  view.Render = job->Bytes + job->Header + job->Command - sizeof(render);
  view.RenderBytes = sizeof(render);
  view.Attachments = job->Attachments ? (const APPLE_AGX_G4_ATTACHMENT *)(const void *)
      (view.Render - sizeof(APPLE_AGX_G4_NATIVE_HEADER) -
       job->Attachments * sizeof(APPLE_AGX_G4_ATTACHMENT)) : 0;
  view.AttachmentCount = job->Attachments;
  if (job->Version != 1u) {
    view.ColorFormat = job->Color;
    memcpy(view.Process, job->Process, sizeof(view.Process));
  }
  /* The template is 6 MiB. The next job reuses the arena with the VM slot
   * fields put back (the builder wants the template's 63 there); the template
   * is written again after a build that used it was refused, so that no
   * refusal is the previous job's. */
  for (int again = 0;; ++again) {
    if (dirty || !prepared) {
      memcpy(ready, clean, sizeof(ready));
      assert(arena && AppleAgxRenderTemplateMaterialize(arena, AppleAgxRenderTemplateBytes(), &roots) &&
          AppleAgxRenderTemplateBuildRelocationObjectsRebased(arena, AppleAgxRenderTemplateBytes(),
              0x800000000ULL, 0x1503800000ULL, 0x1503800000ULL, AppleAgxRenderTemplateBytes(),
              ready, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
      dirty = 0; prepared = 1;
    }
    memcpy(objects, ready, sizeof(objects));
    for (unsigned i = 0u; i < slots; ++i) arena[slot[i]] = 63u;
    if (AppleAgxG4BuildTa3dEx(&view, arena, AppleAgxRenderTemplateBytes(), 1u, objects,
            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &step)) {
      if (!slots) {
        unsigned char *before = malloc(AppleAgxRenderTemplateBytes());
        assert(before && AppleAgxRenderTemplateMaterialize(before, AppleAgxRenderTemplateBytes(), &roots));
        for (unsigned i = 0u; i < AppleAgxRenderTemplateBytes(); i += 4u)
          if (before[i] == 63u && arena[i] == 1u) {
            assert(slots < sizeof(slot) / sizeof(slot[0]));
            slot[slots++] = i;
          }
        free(before);
        assert(slots);
      }
      break;
    }
    if (step < 4u || step >= 300u) return step; /* before the arena is written */
    dirty = 1;
    if (again) return step;
  }
  memcpy(&render, view.Render, sizeof(render));
  return AppleAgxG4ComposeHeaderV2(&header, &render, view.CommandVa, view.CommandBytes,
      view.ColorFormat, view.Process) ? 0u : 99u;
}

int main(int argc, char **argv) {
  const unsigned jobs = argc > 1 ? (unsigned)atoi(argv[1]) : 20000u;
  const int dump = argc > 2 && !strcmp(argv[2], "dump");
  unsigned accepted = 0u, unchanged = 0u, only_builder = 0u;
  static JOB job;
  APPLE_AGX_G4_SUBMIT_VIEW view;
  if (argc > 2 && !strcmp(argv[2], "time")) {
    static JOB set[64];
    struct timespec a, b;
    unsigned good = 0u;
    for (unsigned i = 0u; i < 64u; ++i) { seed = i; base(&set[i]); compose(&set[i]); }
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (unsigned i = 0u; i < jobs; ++i) good += parse(&set[i % 64u], &view) == AppleAgxG4ParseOk;
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("%.1f ns per parse, %u of %u accepted\n", ((double)(b.tv_sec - a.tv_sec) * 1e9 +
        (double)(b.tv_nsec - a.tv_nsec)) / jobs, good, jobs);
    return good != jobs;
  }
  for (unsigned i = 0u; i < jobs; ++i) {
    unsigned changes, step;
    APPLE_AGX_G4_PARSE_RESULT result;
    seed = i;
    base(&job);
    changes = rnd(4u);
    for (unsigned c = 0u; c < changes; ++c) change(&job);
    compose(&job);
    result = parse(&job, &view);
    step = build(&job);
    if (dump) {
      printf("%u %u %u %u %d %d\n", i, changes, (unsigned)result, step, extra(&job),
          job.Attachments && job.Attachments <= APPLE_AGX_G4_MAX_ATTACHMENTS);
      continue;
    }
    if (!changes) ++unchanged;
    /* The KMD refuses 0 and more than 10 attachments itself, before it queues. */
    if (!job.Attachments || job.Attachments > APPLE_AGX_G4_MAX_ATTACHMENTS) continue;
    if (result == AppleAgxG4ParseOk && step) {
      printf("job %u accepted by the parser, refused by the builder at %u\n", i, step);
      return 1;
    }
    if (result == AppleAgxG4ParseOk && extra(&job)) {
      printf("job %u accepted against a parser-only rule\n", i);
      return 1;
    }
    if (!changes && result != AppleAgxG4ParseOk) {
      printf("unchanged job %u refused by the parser: %u\n", i, (unsigned)result);
      return 1;
    }
    if (result == AppleAgxG4ParseOk) ++accepted;
    else if (!step && extra(&job)) ++only_builder;
  }
  if (!dump) printf("g4 render rules: %u jobs, %u unchanged, %u accepted and built, "
      "%u refused by a parser-only rule: PASS\n", jobs, unchanged, accepted, only_builder);
  return 0;
}
