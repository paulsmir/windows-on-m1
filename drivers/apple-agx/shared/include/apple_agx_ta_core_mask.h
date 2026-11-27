#ifndef APPLE_AGX_TA_CORE_MASK_H
#define APPLE_AGX_TA_CORE_MASK_H

#include "apple_agx_core_topology.h"

/* B8 (B6 audit 2026-11-26, CM-3; the default since EXP3016-3019 C4 NO_EFFECT, KEEP on parity / portability).
 *
 * The TA work item (RunVertex) carries the GPU's present-core mask. Asahi
 * drm/asahi queue/render.rs passes gpu.core_masks_packed() there, and
 * regs.rs get_gpu_id fills core_masks_packed with the raw CORE_MASK
 * registers (G13/G14G: CORE_MASK_0 0xd01500, CORE_MASK_1 0xd01514). Our
 * render template (EXP208 capture) carries {0xffffffff, 0xffffffff} and was
 * never patched. This J313 is a 7-core part: EXP1317 read CoreMask 0xfe
 * (core 0 fused off).
 *
 * Layout, per firmware version, not logic: the field exists only before
 * G14X (fw/vertex.rs JobParameters1 #[ver(G < G14)] core_mask: Array<2,
 * u32>). In the G13 / V13_5 RunVertex, JobParameters1 starts at +0x40, and
 * core_mask is at JobParameters1 +0x68 = RunVertex +0xa8 (utile_config at
 * +0x88 and ppp_multisamplectl at +0x90 are already patched at those offsets
 * by apple_agx_g4_builder.c). Another firmware or GPU generation needs its
 * own table entry. A G14X+ part has no field, so the lever must refuse there.
 *
 * Portability: the mask is computed from the ID registers of the running
 * GPU, never a constant. Only the one-cluster G13 model is accepted today
 * (AppleAgxG13CoreTopology). A multi-cluster SoC (M1 Pro/Max, M4 Pro) packs
 * one mask word per register exactly as Asahi does, and needs its topology
 * model plus its layout entry before the lever accepts it.
 *
 * Fail-closed:
 * - Before writing, the two template words must hold either the captured
 *   all-ones form or exactly the mask this lever writes. Anything else means
 *   a different layout, and nothing is written.
 * - A mask that fails the topology check (wrong generation, cluster count,
 *   no core, a bit outside the core count, a second-register bit on a
 *   one-cluster part) is never written.
 * - Byte stores only: the arena is write-combined shared memory (EXP2270). */
#define APPLE_AGX_G13_V13_5_TA_CORE_MASK_OFFSET 0xa8u
#define APPLE_AGX_G13_V13_5_TA_CORE_MASK_WORDS 2u
#define APPLE_AGX_TA_CORE_MASK_TEMPLATE_WORD 0xffffffffu

#define APPLE_AGX_TA_CORE_MASK_OK 0u
#define APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY 1u
#define APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT 2u
#define APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT 3u

static inline APPLE_AGX_U32 AppleAgxTaCoreMaskRd(const unsigned char *p) {
  return (APPLE_AGX_U32)p[0] | ((APPLE_AGX_U32)p[1] << 8) |
      ((APPLE_AGX_U32)p[2] << 16) | ((APPLE_AGX_U32)p[3] << 24);
}

/* The packed masks Asahi writes: the raw CORE_MASK registers, accepted only
 * when they describe a valid topology. Returns APPLE_AGX_TA_CORE_MASK_OK and
 * fills Packed[2], otherwise REFUSE_TOPOLOGY with Packed zeroed. */
static inline APPLE_AGX_U32 AppleAgxTaCoreMaskPacked(
    APPLE_AGX_U32 IdVersion, APPLE_AGX_U32 IdCounts1, APPLE_AGX_U32 IdClusters,
    APPLE_AGX_U32 CoreMask0, APPLE_AGX_U32 CoreMask1, APPLE_AGX_U32 *Packed) {
  APPLE_AGX_U32 cores = 0u, mask = 0u;
  if (Packed == 0) return APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY;
  Packed[0] = 0u;
  Packed[1] = 0u;
  if (!AppleAgxG13CoreTopology(IdVersion, IdCounts1, IdClusters, CoreMask0,
          CoreMask1, &cores, &mask))
    return APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY;
  Packed[0] = CoreMask0;
  Packed[1] = CoreMask1;
  return APPLE_AGX_TA_CORE_MASK_OK;
}

/* Writes Packed into a G13 / V13_5 RunVertex. The current words must be the
 * template's all-ones form or already Packed. Returns OK or a REFUSE code;
 * a refusal writes nothing. */
static inline APPLE_AGX_U32 AppleAgxTaCoreMaskApply(
    unsigned char *Ta, APPLE_AGX_U32 TaBytes, const APPLE_AGX_U32 *Packed) {
  APPLE_AGX_U32 i, j, word;
  unsigned char *field;
  int template_form = 1, applied_form = 1;
  if (Packed == 0 || Packed[0] == 0u)
    return APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY;
  if (Ta == 0 || TaBytes < APPLE_AGX_G13_V13_5_TA_CORE_MASK_OFFSET +
          4u * APPLE_AGX_G13_V13_5_TA_CORE_MASK_WORDS)
    return APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT;
  field = Ta + APPLE_AGX_G13_V13_5_TA_CORE_MASK_OFFSET;
  for (i = 0u; i < APPLE_AGX_G13_V13_5_TA_CORE_MASK_WORDS; ++i) {
    word = AppleAgxTaCoreMaskRd(field + 4u * i);
    if (word != APPLE_AGX_TA_CORE_MASK_TEMPLATE_WORD) template_form = 0;
    if (word != Packed[i]) applied_form = 0;
  }
  if (!template_form && !applied_form)
    return APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT;
  for (i = 0u; i < APPLE_AGX_G13_V13_5_TA_CORE_MASK_WORDS; ++i)
    for (j = 0u; j < 4u; ++j)
      field[4u * i + j] = (unsigned char)(Packed[i] >> (8u * j));
  return APPLE_AGX_TA_CORE_MASK_OK;
}

#endif
