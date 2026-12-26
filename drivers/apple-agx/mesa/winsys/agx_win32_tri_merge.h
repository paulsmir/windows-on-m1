/* SPDX-License-Identifier: MIT
 * TRI-MERGE: may the hardware merge adjacent triangles into one 2x2 pixel
 * group? Included by the projected agx_state.c
 * (mesa/scripts/native-asahi-tri-merge.py).
 *
 * Asahi sets "Disable tri merging" (FRAGMENT_CONTROL bit 26) for every pixel
 * shader with an automatic-LOD sample (agx_compile.c, info->disable_tri_merging;
 * agx_fast_link takes the OR of the program's parts).
 *
 * APPLE_AGX_D3D12_TRI_MERGE (read once per process):
 *   0    Asahi's word, bit for bit;
 *   anything else, or unset: clear the bit when automatic LOD is the only
 *        reason for it (EXP3257: -0.308 ms per frame).
 *
 * The pixel shader invocation counter is no reason for the bit, in Asahi
 * either: it writes memory in the prolog, but nothing gathers the prolog's info
 * after agx_nir_lower_stats_fs, so writes_memory and the bit stay clear there.
 * Counted programs without automatic LOD are merged today. That the count is
 * the same with merging is not stated by any source; the receipt says which
 * programs count.
 *
 * Kept with the switch on:
 *   - derivatives and quad operations of the shader itself, LOD queries, wide
 *     subgroup operations, memory writes, sample shading, required full quads:
 *     agx_compile.c marks only the automatic-LOD case (native-asahi-latency-
 *     schedule.py TRI_MERGE). Asahi's own reason for derivatives is at the
 *     draw word: "This avoids broken derivatives along primitive edges";
 *   - lines and points: the draw word, repeated in the second word;
 *   - more than one sample: a pixel on a shared edge holds samples of both
 *     triangles, and one merged invocation would colour both;
 *   - a program that writes the sample mask (discard, depth or stencil
 *     output, alpha to coverage): Apple's driver sets the bit for the punch
 *     through pass type, and for translucent punch through in some states.
 *
 * No key needs the setting: it is fixed for the process, the linked programs
 * live in the shader object and the variant store in process memory, and the
 * stored variant (code and info) does not depend on it.
 */
#ifndef AGX_WIN32_TRI_MERGE_H
#define AGX_WIN32_TRI_MERGE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define AGX_WIN32_TRI_MERGE_DISABLE_BIT (1u << 26)
/* agx_shader_info::workgroup_size[0] of a FRAGMENT part (nothing else uses the
 * field there, and the layout stays Asahi's): the part needs the bit for
 * automatic LOD only. The same value is in native-asahi-latency-schedule.py. */
#define AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY 0x4c4fu

enum agx_win32_tri_merge_mode {
   AGX_WIN32_TRI_MERGE_OFF = 0,
   AGX_WIN32_TRI_MERGE_LOD = 1,
};

/* What happened to one linked pixel program */
enum agx_win32_tri_merge_outcome {
   AGX_WIN32_TRI_MERGE_NOT_SET,          /* Asahi leaves the bit clear */
   AGX_WIN32_TRI_MERGE_CLEARED,          /* the switch cleared it */
   AGX_WIN32_TRI_MERGE_KEPT_MAIN,        /* the shader needs it */
   AGX_WIN32_TRI_MERGE_KEPT_PART,        /* the prolog or the epilog needs it */
   AGX_WIN32_TRI_MERGE_KEPT_SAMPLES,     /* multisampled */
   AGX_WIN32_TRI_MERGE_KEPT_SAMPLE_MASK, /* sample mask, depth or stencil written */
   AGX_WIN32_TRI_MERGE_OUTCOMES
};

static inline unsigned
agx_win32_tri_merge_parse(const char *value)
{
   return value && value[0] == '0' && !value[1] ? AGX_WIN32_TRI_MERGE_OFF
                                                : AGX_WIN32_TRI_MERGE_LOD;
}

/* A benign race: every thread computes the same value. */
static inline unsigned
agx_win32_tri_merge_mode(void)
{
   static int mode = -1;
   if (mode < 0)
      mode = (int)agx_win32_tri_merge_parse(getenv("APPLE_AGX_D3D12_TRI_MERGE"));
   return (unsigned)mode;
}

static inline enum agx_win32_tri_merge_outcome
agx_win32_tri_merge_decide(const struct agx_shader_info *main,
                           const struct agx_shader_info *prolog,
                           const struct agx_shader_info *epilog,
                           unsigned nr_samples)
{
   const bool part_bit = (prolog && prolog->disable_tri_merging) ||
                         (epilog && epilog->disable_tri_merging);

   if (!main->disable_tri_merging && !part_bit)
      return AGX_WIN32_TRI_MERGE_NOT_SET;
   if (main->disable_tri_merging &&
       main->workgroup_size[0] != AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY)
      return AGX_WIN32_TRI_MERGE_KEPT_MAIN;
   if (part_bit)
      return AGX_WIN32_TRI_MERGE_KEPT_PART;
   if (nr_samples > 1)
      return AGX_WIN32_TRI_MERGE_KEPT_SAMPLES;
   if (main->writes_sample_mask || (prolog && prolog->writes_sample_mask) ||
       (epilog && epilog->writes_sample_mask))
      return AGX_WIN32_TRI_MERGE_KEPT_SAMPLE_MASK;
   return AGX_WIN32_TRI_MERGE_CLEARED;
}

/* Receipt {outcome, 1 when the prolog counts invocations, code bytes of the main
 * shader}, once per linked pixel program (link cache miss) and only with the
 * switch on. Defined by the projected agx_state.c, installed by the D3D12 owner. */
extern void (*AgxWin32TriMergeHook)(const uint32_t *values, unsigned count);
#define AGX_WIN32_TRI_MERGE_HOOK_WORDS 3u

/* After agx_fast_link of a pixel program, with the switch on */
static inline void
agx_win32_tri_merge_link(struct agx_linked_shader *linked,
                         const struct agx_shader_info *main,
                         const struct agx_shader_info *prolog,
                         const struct agx_shader_info *epilog, bool counted,
                         unsigned nr_samples)
{
   const enum agx_win32_tri_merge_outcome outcome =
      agx_win32_tri_merge_decide(main, prolog, epilog, nr_samples);
   if (outcome == AGX_WIN32_TRI_MERGE_CLEARED)
      linked->fragment_control.opaque[0] &= ~AGX_WIN32_TRI_MERGE_DISABLE_BIT;

   void (*hook)(const uint32_t *, unsigned) = AgxWin32TriMergeHook;
   if (hook) {
      const uint32_t values[AGX_WIN32_TRI_MERGE_HOOK_WORDS] = {
         (uint32_t)outcome, counted, main->main_size};
      hook(values, AGX_WIN32_TRI_MERGE_HOOK_WORDS);
   }
}

#endif
