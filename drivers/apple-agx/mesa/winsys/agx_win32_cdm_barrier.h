/* SPDX-License-Identifier: MIT
 * rc101: lean CDM barriers between consecutive application dispatches.
 * Included by the projected agx_state.c after libagx_dgc.h
 * (mesa/scripts/native-asahi-lean-cdm-barrier.py).
 *
 * Asahi emits agx_cdm_barrier (libagx_dgc.h) after every CDM launch: on G13G
 * the word 0x600fffff, Unk 0..19 including the USC cache invalidate, set "to
 * be safe" because blits need the PBE cache flushed and the texture cache
 * invalidated between dispatches and nobody knows which bits do that. The
 * bits that Asahi sets on purpose are the ones it uses at the start of every
 * compute batch (agx_batch_init_state, for GPU-CPU coherency): USC cache
 * invalidate and Unk 5/6/8 (plus Unk 4 on G13X), 0x60000168 on G13G. That
 * was the first lean barrier (rc101); the promoted lean word is Apple's
 * (AGX_WIN32_LEAN_CDM_DEFAULT_BITS below).
 *
 * APPLE_AGX_D3D12_LEAN_CDM_BARRIER (read once per process):
 *   unset, 1 or anything but 0 / 2: THE DEFAULT since 30.0.3047.0 (EXP3098
 *        KIT-BAR3 KEEP, compute exact -0.185 ms/frame, 0 resets, suite 119
 *        under it): every barrier between two consecutive application
 *        dispatches of one CDM stream is lean, with Apple's word (bits 5, 6,
 *        8, 10, 12: 0x60001560, the reviewer's RE of AGXMetal13_3; Apple
 *        never emits 0x600fffff in a compute encoder);
 *   0    the kill switch: Asahi's full barrier after every launch, the
 *        control stream is byte-identical to the unprojected producer;
 *   2    conservative: lean only when the earlier dispatch writes no image
 *        (no image store or atomic: no PBE write) and the later reads no
 *        texture or image and has a direct grid (its indirect arguments are
 *        not fetched behind a lean barrier).
 *   3    CLOSED (EXP2862 hung the GPU; parsed as the full barrier since the
 *        promotion commit). It was the BAR1 measurement switch (GPU-COLD-3): NO barrier between two
 *        consecutive application dispatches when the later one has a direct
 *        grid. It suspends D3D12's ordering of dependent dispatches (the
 *        app's UAV barrier between a writer and a reader in one command list
 *        is not honoured inside a CDM stream); it is a bound on the barrier
 *        cost, not a correctness claim. Every other barrier is Asahi's full
 *        word: before an indirect-grid dispatch (its arguments are never
 *        fetched early), on both sides of precompiled kernels and compute
 *        blits, and at the end of every CDM stream. The omitted barrier is
 *        never written: the launch after it emits the full word first when
 *        the pair needs one, and agx_win32_cdm_finish emits it before the
 *        terminator, so no other word ever sits behind a missing barrier.
 * APPLE_AGX_D3D12_CDM_JOB_RECEIPT=1 (receipt only, any mode): per CDM stream
 *   (one compute job) its launches, application dispatches and omitted
 *   barriers, reported at the next submit (AgxWin32AsahiContextCdmJobs).
 * APPLE_AGX_D3D12_LEAN_CDM_BITS=0xNNNNN (optional, not with 0): bits 0..19
 *   of the lean barrier after a buffer-only application dispatch (no texture
 *   or image read, no image store or atomic); APPLE_AGX_D3D12_LEAN_CDM_BITS_IMG
 *   the same after a dispatch that read a texture or image or wrote an image
 *   (Apple's split: 0x160 / 0x1560 by the earlier kernel's texture-path use).
 *   Both default to the measured 0x1560 (AGX_WIN32_LEAN_CDM_DEFAULT_BITS), so
 *   with COPY=0 and SPLIT=0 the stream is exactly what the EXP3098 b arms ran; 0xfffff makes
 *   that lean word the full one. Other values (above 0xfffff, empty, not a
 *   number) are ignored (the default).
 * APPLE_AGX_D3D12_LEAN_CDM_COPY (default on, exactly "0" off, mode 1 only):
 *   libagx_copy_uint4 / _uchar (CopyBufferRegion and the buffer copies of the
 *   driver) load and store global memory and nothing else, the class of a
 *   buffer-only application dispatch, so their barriers follow the same rule:
 *   lean towards application dispatches and other copies, full towards every
 *   other driver launch and at the stream end. They are still counted as
 *   driver launches (jobs, kinds, unexplained).
 * APPLE_AGX_D3D12_LEAN_CDM_SPLIT (default on, exactly "0" off): Apple's second
 *   word, 0x60000160, between a buffer-only launch and a launch that reads no
 *   texture or image. Apple picks it by the earlier kernel alone; D3D12 may
 *   read a buffer through the texture unit (typed SRV), so a later texture or
 *   image reader keeps the word it has without the switch.
 * Receipt with either on (measure-d3d12-cdm-barriers): mode | 0x100 (COPY) |
 *   0x200 (SPLIT), and the lean count is narrow words << 16 | all lean words.
 * Everything else keeps the full barrier: the other precompiled libagx kernels
 * (queries, decompression, the indirect stream; copies with COPY=0), blits and
 * geometry/tessellation launches, on both sides of them, and the last barrier
 * of every CDM stream (batch end, before any render job, copy, CPU access or
 * other submission that depends on it).
 *
 * The barrier after a launch is written lean provisionally; the next launch
 * of the batch keeps it lean or rewrites it in place to the full word (same
 * length), and agx_win32_cdm_finish rewrites it before the stream is
 * terminated.
 */
#ifndef AGX_WIN32_CDM_BARRIER_H
#define AGX_WIN32_CDM_BARRIER_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
   AGX_WIN32_LEAN_CDM_OFF = 0,
   AGX_WIN32_LEAN_CDM_ALL = 1,
   AGX_WIN32_LEAN_CDM_MEMORY = 2,
   AGX_WIN32_LEAN_CDM_OMIT = 3,
};

/* AgxWin32AsahiContextCdmJobs: {jobs since the last call, then per job (at
 * most AGX_WIN32_CDM_JOB_SLOTS, oldest first) launches << 16 | application
 * dispatches, omitted barriers} */
#define AGX_WIN32_CDM_JOB_SLOTS 6
#define AGX_WIN32_CDM_JOB_WORDS (1 + 2 * AGX_WIN32_CDM_JOB_SLOTS)
/* LAUNCH-KINDS (GPU-COLD-3 §8, receipt only, with APPLE_AGX_D3D12_CDM_JOB_RECEIPT=1): what each driver launch of a CDM
 * stream (one compute job) was. AgxWin32AsahiContextCdmKinds: {jobs since the last call, then per job (at most
 * AGX_WIN32_CDM_KIND_SLOTS, oldest first) launches << 16 | application dispatches, blits << 20 | further programs << 10 |
 * other, then AGX_WIN32_CDM_KIND_PROGRAMS words program << 16 | launches (the first distinct precompiled libagx programs
 * in launch order; program = enum libagx_program of the build, 0 = slot unused)} */
#define AGX_WIN32_CDM_KIND_SLOTS 4
#define AGX_WIN32_CDM_KIND_PROGRAMS 4
#define AGX_WIN32_CDM_KIND_JOB_WORDS (2 + AGX_WIN32_CDM_KIND_PROGRAMS)
#define AGX_WIN32_CDM_KIND_WORDS (1 + AGX_WIN32_CDM_KIND_JOB_WORDS * AGX_WIN32_CDM_KIND_SLOTS)

/* Launch class bits. 0 = not an application dispatch: always full. */
#define AGX_WIN32_CDM_APP              (1u << 0)
#define AGX_WIN32_CDM_NO_TEXTURE_READS (1u << 1) /* no tex instr, no image read */
#define AGX_WIN32_CDM_NO_IMAGE_WRITES  (1u << 2) /* no image store or atomic */
#define AGX_WIN32_CDM_INDIRECT         (1u << 3) /* the grid is fetched from memory */
#define AGX_WIN32_CDM_COPY             (1u << 4) /* a driver buffer copy, only with LEAN_CDM_COPY */
#define AGX_WIN32_CDM_BUFFER_ONLY      (AGX_WIN32_CDM_NO_TEXTURE_READS | AGX_WIN32_CDM_NO_IMAGE_WRITES)

#define AGX_WIN32_CDM_RECEIPT_COPY  0x100u
#define AGX_WIN32_CDM_RECEIPT_SPLIT 0x200u
/* Apple's word after a kernel without texture-path use: 0x60000160 */
#define AGX_WIN32_LEAN_CDM_NARROW_BITS 0x160u

#define AGX_WIN32_CDM_BARRIER_BITS 0xfffffu /* Unk 0..19, the full barrier's bits */
/* The measured lean bits (EXP3098 KIT-BAR3 KEEP): Apple's 0x60001560 */
#define AGX_WIN32_LEAN_CDM_DEFAULT_BITS 0x1560u

static inline unsigned
agx_win32_lean_cdm_parse(const char *value)
{
   /* Exactly "0" is the kill switch (the full word), exactly "2" the
    * conservative diagnostic mode; everything else, unset included, is the
    * promoted default. BAR1 closed (EXP2862): mode 3 hung the GPU (TDR ->
    * 0x116); the omit enum value is produced by no input ("3" is the
    * default). */
   if (value && value[0] && !value[1]) {
      if (value[0] == '0')
         return AGX_WIN32_LEAN_CDM_OFF;
      if (value[0] == '2')
         return AGX_WIN32_LEAN_CDM_MEMORY;
   }
   return AGX_WIN32_LEAN_CDM_ALL;
}

/* A bits override, or the measured default when absent or invalid. */
static inline uint32_t
agx_win32_lean_cdm_parse_bits(const char *value)
{
   if (!value || !value[0])
      return AGX_WIN32_LEAN_CDM_DEFAULT_BITS;
   char *end = NULL;
   unsigned long bits = strtoul(value, &end, 0);
   if (!end || *end || bits > AGX_WIN32_CDM_BARRIER_BITS)
      return AGX_WIN32_LEAN_CDM_DEFAULT_BITS;
   return (uint32_t)bits;
}

/* A benign race: every thread computes the same values. */
static inline unsigned
agx_win32_lean_cdm_mode(void)
{
   static int mode = -1;
   if (mode < 0)
      mode = (int)agx_win32_lean_cdm_parse(getenv("APPLE_AGX_D3D12_LEAN_CDM_BARRIER"));
   return (unsigned)mode;
}

static inline bool
agx_win32_cdm_job_receipt(void)
{
   static int on = -1;
   if (on < 0) {
      const char *v = getenv("APPLE_AGX_D3D12_CDM_JOB_RECEIPT");
      on = v && v[0] == '1' && !v[1];
   }
   return on != 0;
}

static inline bool
agx_win32_cdm_switch_is_on(const char *v)
{
   return !(v && v[0] == '0' && !v[1]);
}

static inline bool
agx_win32_lean_cdm_copy(void)
{
   static int on = -1;
   if (on < 0)
      on = agx_win32_cdm_switch_is_on(getenv("APPLE_AGX_D3D12_LEAN_CDM_COPY"));
   return on != 0;
}

static inline bool
agx_win32_lean_cdm_split(void)
{
   static int on = -1;
   if (on < 0)
      on = agx_win32_cdm_switch_is_on(getenv("APPLE_AGX_D3D12_LEAN_CDM_SPLIT"));
   return on != 0;
}

/* The lean bits after an application dispatch of class `writer`: _BITS
 * after a buffer-only one, _BITS_IMG after one that used the texture path. */
static inline uint32_t
agx_win32_lean_cdm_bits(unsigned writer)
{
   static int parsed;
   static uint32_t bits, bits_img;
   if (!parsed) {
      bits = agx_win32_lean_cdm_parse_bits(getenv("APPLE_AGX_D3D12_LEAN_CDM_BITS"));
      bits_img = agx_win32_lean_cdm_parse_bits(getenv("APPLE_AGX_D3D12_LEAN_CDM_BITS_IMG"));
      parsed = 1;
   }
   return (writer & AGX_WIN32_CDM_BUFFER_ONLY) == AGX_WIN32_CDM_BUFFER_ONLY ? bits : bits_img;
}

/* SPLIT: may the lean barrier of this pair be the narrow word? */
static inline bool
agx_win32_cdm_pair_narrow(unsigned writer, unsigned reader)
{
   return agx_win32_lean_cdm_split() && (reader & AGX_WIN32_CDM_NO_TEXTURE_READS) &&
          (writer & AGX_WIN32_CDM_BUFFER_ONLY) == AGX_WIN32_CDM_BUFFER_ONLY;
}

/* May the barrier after a launch of class `writer` be lean at all? */
static inline bool
agx_win32_cdm_writer_lean(unsigned mode, unsigned writer)
{
   if (writer & AGX_WIN32_CDM_COPY)
      return mode == AGX_WIN32_LEAN_CDM_ALL;
   if (!(writer & AGX_WIN32_CDM_APP))
      return false;
   if (mode == AGX_WIN32_LEAN_CDM_ALL || mode == AGX_WIN32_LEAN_CDM_OMIT)
      return true;
   return mode == AGX_WIN32_LEAN_CDM_MEMORY && (writer & AGX_WIN32_CDM_NO_IMAGE_WRITES);
}

/* May the barrier between `writer` and the next launch `reader` stay lean? */
static inline bool
agx_win32_cdm_pair_lean(unsigned mode, unsigned writer, unsigned reader)
{
   if (!agx_win32_cdm_writer_lean(mode, writer) ||
       !(reader & (AGX_WIN32_CDM_APP | AGX_WIN32_CDM_COPY)))
      return false;
   if (mode == AGX_WIN32_LEAN_CDM_ALL)
      return true;
   if (mode == AGX_WIN32_LEAN_CDM_OMIT)
      return !(reader & AGX_WIN32_CDM_INDIRECT);
   return (reader & AGX_WIN32_CDM_NO_TEXTURE_READS) && !(reader & AGX_WIN32_CDM_INDIRECT);
}

#ifndef AGX_WIN32_CDM_BARRIER_NO_STREAM
/* The lean word: a barrier block with bits 0..19 = `bits` (one word, the
 * full barrier's length, so it can be rewritten in place). */
static inline uint32_t *
agx_win32_cdm_lean_barrier(uint32_t *out, uint32_t bits)
{
   uint32_t word = ((uint32_t)AGX_CDM_BLOCK_TYPE_BARRIER << 29) | (bits & AGX_WIN32_CDM_BARRIER_BITS);
   memcpy(out, &word, sizeof(word));
   return out + 1;
}

/* COPY: the class of the launch being emitted; a driver buffer copy is known
 * by its program (ctx->windows_cdm_precomp = program + 1). Mode 1 only. */
static inline unsigned
agx_win32_cdm_copy_class(const struct agx_context *ctx, unsigned mode, unsigned cls)
{
   const unsigned precomp = ctx->windows_cdm_precomp;
   if (mode != AGX_WIN32_LEAN_CDM_ALL || (cls & AGX_WIN32_CDM_APP) || !agx_win32_lean_cdm_copy())
      return cls;
   if (precomp != (unsigned)LIBAGX_COPY_UINT4 + 1u && precomp != (unsigned)LIBAGX_COPY_UCHAR + 1u)
      return cls;
   return cls | AGX_WIN32_CDM_COPY | AGX_WIN32_CDM_BUFFER_ONLY;
}

/* LAUNCH-KINDS: a driver launch (not an application dispatch): a precompiled libagx program (ctx->windows_cdm_precomp =
 * program + 1, set around agx_launch_precomp), a compute blit (ctx->windows_cdm_blit) or anything else */
static inline void
agx_win32_cdm_note_driver_launch(struct agx_batch *batch)
{
   const unsigned precomp = batch->ctx->windows_cdm_precomp;
   unsigned i;
   if (!precomp) {
      if (batch->ctx->windows_cdm_blit)
         ++batch->windows_cdm_job_blits;
      else
         ++batch->windows_cdm_job_others;
      return;
   }
   for (i = 0; i < AGX_WIN32_CDM_KIND_PROGRAMS; ++i) {
      if (batch->windows_cdm_job_prog[i] == precomp) {
         ++batch->windows_cdm_job_prog_n[i];
         return;
      }
      if (!batch->windows_cdm_job_prog[i]) {
         batch->windows_cdm_job_prog[i] = precomp;
         batch->windows_cdm_job_prog_n[i] = 1u;
         return;
      }
   }
   ++batch->windows_cdm_job_prog_more;
}

/* Before a launch of class `cls` written at `out`: keep or upgrade the
 * batch's provisional lean barrier (modes 1, 2: rewritten in place), or in
 * mode 3 emit the held-back full barrier at `out` unless the pair may go
 * without. ctx->windows_cdm_barriers: barriers left lean (mode 3: omitted),
 * full ones. Returns where the launch goes. */
static inline uint32_t *
agx_win32_cdm_before_launch(struct agx_batch *batch, uint32_t *out,
                            enum agx_chip chip, unsigned mode, unsigned cls)
{
   ++batch->windows_cdm_job_launches;
   ++batch->ctx->windows_cdm_total;
   if (!(cls & AGX_WIN32_CDM_APP) && batch->ctx->windows_cdm_resolve)
      ++batch->windows_cdm_job_resolves;
   else if (!(cls & AGX_WIN32_CDM_APP) && batch->ctx->windows_cdm_named)
      ++batch->windows_cdm_job_named;
   if (cls & AGX_WIN32_CDM_APP)
      ++batch->windows_cdm_job_apps;
   else if (agx_win32_cdm_job_receipt())
      agx_win32_cdm_note_driver_launch(batch);
   cls = agx_win32_cdm_copy_class(batch->ctx, mode, cls);
   if (mode == AGX_WIN32_LEAN_CDM_ALL)
      batch->ctx->windows_cdm_barriers[2] |= (agx_win32_lean_cdm_copy() ? AGX_WIN32_CDM_RECEIPT_COPY : 0u) |
                                             (agx_win32_lean_cdm_split() ? AGX_WIN32_CDM_RECEIPT_SPLIT : 0u);
   uint32_t *pending = batch->windows_cdm_lean;
   if (!pending)
      return out;
   batch->windows_cdm_lean = NULL;
   if (agx_win32_cdm_pair_lean(mode, batch->windows_cdm_lean_writer, cls)) {
      ++batch->ctx->windows_cdm_barriers[0];
      if (mode == AGX_WIN32_LEAN_CDM_OMIT)
         ++batch->windows_cdm_job_omitted;
      if (mode == AGX_WIN32_LEAN_CDM_ALL && agx_win32_cdm_pair_narrow(batch->windows_cdm_lean_writer, cls)) {
         agx_win32_cdm_lean_barrier(pending, AGX_WIN32_LEAN_CDM_NARROW_BITS);
         memcpy(&batch->ctx->windows_cdm_barriers[3], pending, sizeof(uint32_t));
         batch->ctx->windows_cdm_barriers[0] += 1u << 16;
      }
      return out;
   }
   ++batch->ctx->windows_cdm_barriers[1];
   if (mode == AGX_WIN32_LEAN_CDM_OMIT)
      return agx_cdm_barrier(out, chip);
   agx_cdm_barrier(pending, chip);
   return out;
}

/* After a launch of class `cls`: its barrier, lean only provisionally. */
static inline uint32_t *
agx_win32_cdm_after_launch(struct agx_batch *batch, uint32_t *out,
                           enum agx_chip chip, unsigned mode, unsigned cls)
{
   cls = agx_win32_cdm_copy_class(batch->ctx, mode, cls);
   if (!agx_win32_cdm_writer_lean(mode, cls)) {
      ++batch->ctx->windows_cdm_barriers[1];
      return agx_cdm_barrier(out, chip);
   }
   batch->windows_cdm_lean = out;
   batch->windows_cdm_lean_writer = cls;
   if (mode == AGX_WIN32_LEAN_CDM_OMIT) {
      batch->ctx->windows_cdm_barriers[3] = 0; /* no word is written */
      return out;
   }
   uint32_t *end = agx_win32_cdm_lean_barrier(out, agx_win32_lean_cdm_bits(cls));
   memcpy(&batch->ctx->windows_cdm_barriers[3], out, sizeof(uint32_t));
   return end;
}

/* R5 overlap (agx_d3d12_ta_proof.h): launches of this CDM stream that are
 * neither an application dispatch nor the native copy of a ResolveQueryData
 * (ctx->windows_cdm_resolve, set by the D3D12 owner around the resolve). They
 * write memory the D3D12 replay did not name. */
static inline unsigned
agx_win32_cdm_unexplained(const struct agx_batch *batch)
{
   return batch->windows_cdm_job_launches - batch->windows_cdm_job_apps - batch->windows_cdm_job_resolves;
}

/* CROSS-FOLD (AgxD3d12JobCrossFold): the unexplained launches less those whose
 * accesses the cross-execution verdict compares under another name
 * (ctx->windows_cdm_named, set around the launch only): the stream-expansion
 * kernels and the copy of a CopyBufferRegion. The R5 overlap proof does not
 * know them and keeps the count above. */
static inline unsigned
agx_win32_cdm_unnamed(const struct agx_batch *batch)
{
   return agx_win32_cdm_unexplained(batch) - batch->windows_cdm_job_named;
}

/* The job's counts into the receipt ring (APPLE_AGX_D3D12_CDM_JOB_RECEIPT). */
static inline void
agx_win32_cdm_record_job(struct agx_batch *batch)
{
   if (!batch->windows_cdm_job_launches || !agx_win32_cdm_job_receipt())
      return;
   uint32_t *jobs = batch->ctx->windows_cdm_jobs;
   const uint32_t slot = jobs[0] % AGX_WIN32_CDM_JOB_SLOTS;
   if (jobs[0] < AGX_WIN32_CDM_JOB_SLOTS) {
      jobs[1 + 2 * slot] = (batch->windows_cdm_job_launches << 16) |
                           (batch->windows_cdm_job_apps & 0xffffu);
      jobs[2 + 2 * slot] = batch->windows_cdm_job_omitted;
   }
   ++jobs[0];
   { /* LAUNCH-KINDS */
      uint32_t *kinds = batch->ctx->windows_cdm_kinds;
      if (kinds[0] < AGX_WIN32_CDM_KIND_SLOTS) {
         uint32_t *k = kinds + 1 + AGX_WIN32_CDM_KIND_JOB_WORDS * kinds[0];
         unsigned i;
         k[0] = (batch->windows_cdm_job_launches << 16) | (batch->windows_cdm_job_apps & 0xffffu);
         k[1] = ((batch->windows_cdm_job_blits & 0x3ffu) << 20) | ((batch->windows_cdm_job_prog_more & 0x3ffu) << 10) |
                (batch->windows_cdm_job_others & 0x3ffu);
         for (i = 0; i < AGX_WIN32_CDM_KIND_PROGRAMS; ++i)
            k[2 + i] = batch->windows_cdm_job_prog[i]
                          ? (((batch->windows_cdm_job_prog[i] - 1u) & 0xffffu) << 16) | (batch->windows_cdm_job_prog_n[i] & 0xffffu)
                          : 0u;
      }
      ++kinds[0];
   }
}

/* The last barrier of a CDM stream is always the full one: rewritten in
 * place (modes 1, 2) or, held back (mode 3), written now at the stream's end
 * before the terminator. */
static inline void
agx_win32_cdm_finish(struct agx_batch *batch, enum agx_chip chip)
{
   if (batch->windows_cdm_lean) {
      if (agx_win32_lean_cdm_mode() == AGX_WIN32_LEAN_CDM_OMIT)
         batch->cdm.current = (void *)agx_cdm_barrier((uint32_t *)batch->cdm.current, chip);
      else
         agx_cdm_barrier(batch->windows_cdm_lean, chip);
      batch->windows_cdm_lean = NULL;
      ++batch->ctx->windows_cdm_barriers[1];
   }
   agx_win32_cdm_record_job(batch);
   /* the submission of this stream reads it after this reset */
   batch->windows_cdm_stream_unexplained = agx_win32_cdm_unexplained(batch);
   batch->windows_cdm_stream_unnamed = agx_win32_cdm_unnamed(batch);
   batch->windows_cdm_job_resolves = batch->windows_cdm_job_named = 0;
   batch->windows_cdm_job_launches = 0;
   batch->windows_cdm_job_apps = 0;
   batch->windows_cdm_job_omitted = 0;
   batch->windows_cdm_job_blits = batch->windows_cdm_job_others = batch->windows_cdm_job_prog_more = 0;
   for (unsigned k = 0; k < AGX_WIN32_CDM_KIND_PROGRAMS; ++k)
      batch->windows_cdm_job_prog[k] = batch->windows_cdm_job_prog_n[k] = 0;
}
#endif /* !AGX_WIN32_CDM_BARRIER_NO_STREAM */

#ifndef AGX_WIN32_CDM_BARRIER_NO_NIR
/* The class bits of a compute shader, from its NIR after the early texture
 * and binding lowering (agx_shader_initialize): any texture instruction and
 * any image intrinsic (bindful, deref or bindless) other than a plain store
 * reads through the texture unit; an image store or atomic writes an image.
 * The bindless handle producer (bindless_image_agx) accesses nothing. */
static inline unsigned
agx_win32_cdm_shader_class(nir_shader *nir)
{
   bool texture = false, image_write = false;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_tex) {
               texture = true;
               continue;
            }
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            const char *name =
               nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].name;
            if (!strstr(name, "image") || !strcmp(name, "bindless_image_agx"))
               continue;
            const bool atomic = strstr(name, "atomic") != NULL;
            if (atomic || strstr(name, "store"))
               image_write = true;
            if (atomic || !strstr(name, "store"))
               texture = true;
         }
      }
   }
   return (texture ? 0u : AGX_WIN32_CDM_NO_TEXTURE_READS) |
          (image_write ? 0u : AGX_WIN32_CDM_NO_IMAGE_WRITES);
}
#endif

#endif
