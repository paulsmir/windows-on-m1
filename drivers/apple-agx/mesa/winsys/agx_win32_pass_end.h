/* SPDX-License-Identifier: MIT
 * PASS-END (receipt only): one submitted render batch, why it ended and the
 * framebuffer key that chose it. Included after agx_state.h.
 *
 * {draws, width | height << 16, clear mask, load mask,
 *  samples | layers << 8 | colour targets << 24,
 *  the cause's first 24 characters in 6 words (0: no cause was given),
 *  depth target {BO handle, view}, each colour target {BO handle, view},
 *  the changes of the views inside the pass (agx_win32_pass_join.h)}
 * view = pipe_format | level << 16 | first layer << 20; {0, 0}: no texture.
 * Two passes that name one BO with two views had two keys. The cause is
 * ctx->windows_flush_cause, set for the length of each flush function that
 * takes a reason (native-asahi-batch-lifecycle.py project_pass_end). */
#ifndef AGX_WIN32_PASS_END_H
#define AGX_WIN32_PASS_END_H
#include <stdint.h>
#include <string.h>

#define AGX_WIN32_PASS_END_CAUSE_WORDS 6u
#define AGX_WIN32_PASS_END_COLORS 8u
#define AGX_WIN32_PASS_END_VALUES (8u + AGX_WIN32_PASS_END_CAUSE_WORDS + 2u * AGX_WIN32_PASS_END_COLORS)

static inline void
agx_win32_pass_end_surface(const struct pipe_surface *surface, uint32_t out[2])
{
   out[0] = out[1] = 0;
   if (!surface->texture)
      return;
   out[0] = agx_resource(surface->texture)->bo->handle;
   out[1] = (uint32_t)surface->format | ((uint32_t)surface->level & 0xfu) << 16 |
            ((uint32_t)surface->first_layer & 0xfffu) << 20;
}

static inline unsigned
agx_win32_pass_end_values(const struct agx_batch *batch,
                          uint32_t values[AGX_WIN32_PASS_END_VALUES])
{
   const struct pipe_framebuffer_state *key = &batch->key;
   const char *cause = batch->ctx->windows_flush_cause;
   const unsigned colors = key->nr_cbufs < AGX_WIN32_PASS_END_COLORS
                              ? key->nr_cbufs : AGX_WIN32_PASS_END_COLORS;
   unsigned n = 5u, length = 0;
   values[0] = batch->draws;
   values[1] = (uint32_t)key->width | (uint32_t)key->height << 16;
   values[2] = batch->clear;
   values[3] = batch->load;
   values[4] = (uint32_t)key->samples | ((uint32_t)key->layers & 0xffffu) << 8 |
               (uint32_t)key->nr_cbufs << 24;
   memset(&values[n], 0, AGX_WIN32_PASS_END_CAUSE_WORDS * sizeof(uint32_t));
   while (cause && cause[length] && length < AGX_WIN32_PASS_END_CAUSE_WORDS * sizeof(uint32_t))
      ++length;
   if (length)
      memcpy(&values[n], cause, length);
   n += AGX_WIN32_PASS_END_CAUSE_WORDS;
   agx_win32_pass_end_surface(&key->zsbuf, &values[n]);
   n += 2u;
   for (unsigned i = 0; i < colors; ++i, n += 2u)
      agx_win32_pass_end_surface(&key->cbufs[i], &values[n]);
   values[n++] = batch->windows_joins;
   return n;
}
#endif
