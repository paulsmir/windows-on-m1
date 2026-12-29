/* SPDX-License-Identifier: MIT
 * PASS-JOIN: one render pass for draws that reach the same colour targets
 * through the sRGB and the linear view of one format.
 *
 * A tile holds the encoded bytes of a target. The format a draw blends, loads
 * and stores with is part of its fragment epilogue (agx_update_fs takes it
 * from ctx->framebuffer), so the two views may alternate inside one pass.
 * What belongs to the pass as a whole reads batch->key, the view that opened
 * it, and moves the same bytes for either view.
 *
 * A pass is joined only when nothing but the views differs AND both sets of
 * views place every target at the same byte of the tile: an sRGB target is
 * aligned to four bytes there and a UNORM one to a single byte, so among
 * several targets the order can change (agx_build_tilebuffer_layout).
 *
 * A pass with joined views ends, as every change of the view ended it before,
 * ahead of a clear (which then opens a pass as its load-op clear) and ahead
 * of a draw that can sample or store one of its targets.
 *
 * APPLE_AGX_PASS_JOIN=0 exactly: a pass never holds two views.
 *
 * STENCIL-CLEAR-JOIN: a stencil clear without a depth clear, asked for ahead
 * of a draw, becomes the clear value of the stencil plane of that draw's pass
 * while no draw of the pass has used stencil. The clear value applies ahead
 * of all draws of the pass, which none of the earlier ones can tell. Until
 * the pass ends the value is not in memory, and the depth the earlier draws
 * wrote is not either; a clear pass of its own used to put both there. So
 * such a pass ends ahead of a draw that can read a target, as one with joined
 * views does. APPLE_AGX_STENCIL_CLEAR_JOIN=0 exactly: a pass of its own.
 * Included by agx_state.h (APPLE_AGX_GPUVA_WINSYS only). */
#ifndef AGX_WIN32_PASS_JOIN_H
#define AGX_WIN32_PASS_JOIN_H
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static inline bool
agx_win32_join_parse_off(const char *value)
{
   return value && value[0] == '0' && !value[1];
}

/* A benign race: every thread computes the same value. */
static inline bool
agx_win32_join_enabled(void)
{
   static int mode = -1;
   if (mode < 0)
      mode = agx_win32_join_parse_off(getenv("APPLE_AGX_PASS_JOIN")) ? 0 : 1;
   return mode == 1;
}

static inline bool
agx_win32_stencil_join_enabled(void)
{
   static int mode = -1;
   if (mode < 0)
      mode = agx_win32_join_parse_off(getenv("APPLE_AGX_STENCIL_CLEAR_JOIN")) ? 0 : 1;
   return mode == 1;
}

/* Two views of the same four 8-bit channels, one of them sRGB. */
static inline bool
agx_win32_join_formats(enum pipe_format a, enum pipe_format b)
{
   return a != b && util_format_linear(a) == util_format_linear(b) &&
          util_format_get_blocksize(a) == 4 &&
          util_format_get_nr_components(a) == 4;
}

/* Whether the epilogues linked for `state` address the tile of `batch`. */
static inline bool
agx_win32_join_layout(struct agx_batch *batch,
                      const struct pipe_framebuffer_state *state)
{
   struct agx_tilebuffer_layout *own = &batch->tilebuffer_layout;
   enum pipe_format formats[PIPE_MAX_COLOR_BUFS] = {0};
   for (unsigned i = 0; i < state->nr_cbufs; ++i)
      formats[i] = state->cbufs[i].format;
   struct agx_tilebuffer_layout tib = agx_build_tilebuffer_layout(
      formats, state->nr_cbufs, util_framebuffer_get_num_samples(state),
      own->layered);
   return !agx_tilebuffer_spills(own) && !agx_tilebuffer_spills(&tib) &&
          tib.sample_size_B == own->sample_size_B &&
          tib.nr_samples == own->nr_samples &&
          !memcmp(tib._offset_B, own->_offset_B, sizeof(tib._offset_B));
}

static inline bool
agx_win32_join_views(struct agx_batch *batch,
                     const struct pipe_framebuffer_state *state)
{
   if (!batch->initialized || agx_batch_is_compute(batch) ||
       batch->key.nr_cbufs != state->nr_cbufs)
      return false;
   struct pipe_framebuffer_state same = *state; /* no reference is taken */
   for (unsigned i = 0; i < state->nr_cbufs; ++i) {
      const enum pipe_format own = batch->key.cbufs[i].format;
      if (own == state->cbufs[i].format)
         continue;
      if (!state->cbufs[i].texture ||
          !agx_win32_join_formats(own, state->cbufs[i].format))
         return false;
      same.cbufs[i].format = own;
   }
   return util_framebuffer_state_equal(&batch->key, &same) &&
          agx_win32_join_layout(batch, state);
}

/* agx_get_batch_for_framebuffer, after no open batch has exactly this key. */
static inline struct agx_batch *
agx_win32_join_find(struct agx_context *ctx,
                    const struct pipe_framebuffer_state *state)
{
   unsigned i;
   if (!state->nr_cbufs || !agx_win32_join_enabled())
      return NULL;
   BITSET_FOREACH_SET(i, ctx->batches.active, AGX_MAX_BATCHES) {
      struct agx_batch *candidate = &ctx->batches.slots[i];
      if (agx_win32_join_views(candidate, state)) {
         candidate->seqnum = ++ctx->batches.seqnum;
         return candidate;
      }
   }
   return NULL;
}

/* agx_get_batch, when the bound framebuffer has got its batch: counts the
 * changes of the views inside the pass, each of which was a pass of its own. */
static inline void
agx_win32_join_note(struct agx_batch *batch,
                    const struct pipe_framebuffer_state *state)
{
   unsigned view = 0;
   for (unsigned i = 0; i < state->nr_cbufs; ++i)
      if (batch->key.cbufs[i].format != state->cbufs[i].format)
         view |= 1u << i;
   if (view != batch->windows_join_view) {
      batch->windows_join_view = view;
      ++batch->windows_joins;
   }
}

/* The bound framebuffer's batch while it holds joined views, or would with
 * the next draw, or a stencil clear that joined it, else NULL. Opens no
 * batch: that stays where it was. */
static inline struct agx_batch *
agx_win32_join_batch(struct agx_context *ctx)
{
   const bool views = agx_win32_join_enabled() && ctx->framebuffer.nr_cbufs;
   if ((!views && !agx_win32_stencil_join_enabled()) || ctx->any_faults)
      return NULL;
   if (!ctx->batch || agx_batch_is_compute(ctx->batch)) {
      bool open = false;
      unsigned i;
      BITSET_FOREACH_SET(i, ctx->batches.active, AGX_MAX_BATCHES) {
         struct agx_batch *candidate = &ctx->batches.slots[i];
         open |= views ? agx_win32_join_views(candidate, &ctx->framebuffer)
                       : candidate->windows_stencil_clear &&
                            util_framebuffer_state_equal(&candidate->key,
                                                         &ctx->framebuffer);
      }
      if (!open)
         return NULL;
   }
   struct agx_batch *batch = agx_get_batch(ctx);
   return batch && (batch->windows_joins || batch->windows_stencil_clear)
             ? batch : NULL;
}

/* Ahead of a clear of `buffers`, before its batch is taken. A fast clear of
 * the stencil alone has no colour to encode: the pass goes on. */
static inline void
agx_win32_join_clear(struct agx_context *ctx, unsigned buffers)
{
   struct agx_batch *batch = agx_win32_join_batch(ctx);
   if (batch && !(buffers == PIPE_CLEAR_STENCIL &&
                  agx_win32_stencil_join_enabled() &&
                  !(buffers & (batch->draw | batch->load))))
      agx_flush_batch_for_reason(ctx, batch, "Joined views: clear");
}

static inline bool
agx_win32_join_target(const struct agx_batch *batch,
                      const struct pipe_resource *resource)
{
   const struct pipe_resource *zs = batch->key.zsbuf.texture;
   if (!resource)
      return false;
   if (zs == resource ||
       (zs && agx_resource((struct pipe_resource *)zs)->separate_stencil ==
                 agx_resource((struct pipe_resource *)resource)))
      return true;
   for (unsigned i = 0; i < batch->key.nr_cbufs; ++i)
      if (batch->key.cbufs[i].texture == resource)
         return true;
   return false;
}

/* Ahead of a draw, before feedback loops are legalized and before anything of
 * the draw joins the batch: the textures and images bound by slot. What a
 * descriptor table reaches is asked for by the D3D12 owner (join_heaps). */
static inline void
agx_win32_join_draw(struct agx_context *ctx)
{
   struct agx_batch *batch = agx_win32_join_batch(ctx);
   if (!batch)
      return;
   for (unsigned s = 0; s < ARRAY_SIZE(ctx->stage); ++s) {
      const struct agx_stage *stage = &ctx->stage[s];
      bool reads = false;
      for (unsigned i = 0; i < stage->texture_count && !reads; ++i)
         reads = stage->textures[i] &&
                 agx_win32_join_target(batch, &stage->textures[i]->rsrc->base);
      for (uint32_t mask = stage->image_mask; mask && !reads; mask &= mask - 1)
         reads = agx_win32_join_target(
            batch, stage->images[ffs(mask) - 1].resource);
      if (reads) {
         agx_flush_batch_for_reason(ctx, batch, "Joined views: read");
         return;
      }
   }
}
#endif
