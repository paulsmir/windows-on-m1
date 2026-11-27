/* B23 (D1c static check): a G3 G4-native job, bound as the KMD binds it
 * (process ranges, native objects, firmware copies of the command objects),
 * names no address in the context-63 ranges D1c removed. REMOVED_RANGES is
 * supplied by tests/test_b23_context63_static.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_g4_builder.h"
#include "apple_agx_render_template.h"
static const unsigned long long removed[][2] = { REMOVED_RANGES };
static int in_removed(unsigned long long va) {
  unsigned i;
  for (i = 0; i < sizeof(removed)/sizeof(removed[0]); ++i)
    if (va >= removed[i][0] && va < removed[i][0] + removed[i][1]) return 1;
  return 0;
}
int main(void) {
  unsigned bytes = AppleAgxRenderTemplateBytes(), i, required[9], hits = 0, checked = 0;
  unsigned char *arena = calloc(1, bytes);
  APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
  static APPLE_AGX_EXP208_RELOCATION_OBJECT o[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
  APPLE_AGX_G4_NATIVE_RENDER r; APPLE_AGX_G4_ATTACHMENT a; APPLE_AGX_G4_SUBMIT_VIEW v;
  APPLE_AGX_G4_PROCESS_RANGE p[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  const APPLE_AGX_EXP208_RELOCATION *rel = AppleAgxRenderTemplateRelocations();
  unsigned n = AppleAgxRenderTemplateRelocationCount();
  assert(arena && AppleAgxRenderTemplateMaterialize(arena, bytes, &roots));
  assert(AppleAgxRenderTemplateBuildRelocationObjects(arena, bytes, 0x8e0000000ULL, o,
         APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  memset(&r, 0, sizeof(r)); memset(&a, 0, sizeof(a)); memset(&v, 0, sizeof(v));
  r.Flags = 1u << 2; r.WidthPx = 64; r.HeightPx = 64; r.Layers = 1; r.Samples = 1;
  r.UtileWidthPx = 32; r.UtileHeightPx = 32; r.SampleSizeBytes = 8;
  r.VdmCtrlStreamBase = 0x40000; r.IspScissorBase = 0x44000; r.IspDbiasBase = 0x48000;
  r.SamplerHeap = 0x4c000;
  a.Pointer = 0x50000; a.Size = 0x10000;
  assert(AppleAgxG4ProcessRequiredBytes(&r, required));
  for (i = 0; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    p[i].Va = 0x200000000ULL + i * 0x4000000ULL;
    p[i].Bytes = (required[i] + 0xffffu) & ~0xffffu; p[i].Reserved = 0;
  }
  p[2].Bytes = 32u * 0x20000u;
  v.Render = (const unsigned char *)&r; v.RenderBytes = sizeof(r);
  v.Attachments = &a; v.AttachmentCount = 1; v.ColorFormat = APPLE_AGX_G4_COLOR_BGRA8;
  /* The G3 G4-native bind: process ranges, then the native objects. */
  assert(AppleAgxG4BindProcessObjects(&r, p, o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  { APPLE_AGX_U32 refused = 0; int ok = AppleAgxG4BindNativeObjectsEx(&v, o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &refused); if (!ok) printf("refused %u\n", refused); assert(ok); }
  /* build_active_job (bind_relocation_objects) copies the command objects
   * (< 36) into firmware-shared memory and names those copies (context 0,
   * upper half), then relocates: model the copy addresses. */
  for (i = 0; i < 36u; ++i) o[i].GpuVa = 0xffffffa000000000ULL + (unsigned long long)i * 0x10000ULL;
  assert(AppleAgxG4ApplySceneRelocations(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  /* Every address a relocation writes into an object the job's firmware
   * commands are copied from (< 36) or that the bind gave a process VA. */
  for (i = 0; i < n; ++i) {
    const APPLE_AGX_EXP208_RELOCATION *x = &rel[i];
    unsigned long long target;
    int job_visible = x->SourceObject < 36u ||
        (o[x->SourceObject].GpuVa && !in_removed(o[x->SourceObject].GpuVa) &&
         x->SourceObject != 63u);
    if (!job_visible || !o[x->TargetObject].GpuVa) continue;
    target = o[x->TargetObject].GpuVa + x->TargetOffset;
    ++checked;
    if (in_removed(target)) {
      printf("REMOVED src %u off 0x%x -> tgt %u 0x%llx\n", x->SourceObject,
             x->SourceOffset, x->TargetObject, target);
      ++hits;
    }
  }
  /* The one remaining arena-window target: object 63's arena copy names
   * object 36, but a G4 job's object 63 is the process sampler heap. */
  assert(o[63].GpuVa == r.SamplerHeap);
  /* Raw words: no 64-bit value in a removed range anywhere in the command
   * objects the firmware is handed (copied from these after the bind). */
  for (i = 0; i < 36u; ++i) {
    unsigned off;
    for (off = 0; o[i].Data && off + 8u <= o[i].Size; off += 4u) {
      unsigned long long w; memcpy(&w, o[i].Data + off, 8u);
      if (in_removed(w)) { printf("WORD obj %u off 0x%x 0x%llx\n", i, off, w); ++hits; }
    }
  }
  printf("checked %u hits %u\n", checked, hits);
  return hits ? 1 : 0;
}
