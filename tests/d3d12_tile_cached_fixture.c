/* TILE-CACHED host proof: the projected agx_transfer_unmap, the projected
 * AgxWin32AsahiLevelUploadBytes and agx_win32_tile_cached.h over the pinned
 * Mesa's own ail layouts and ail_tile, with only the driver structs reduced.
 * Each layer of each level is written twice, with the switch's path and with
 * ail_tile directly, into BOs pre-filled with the same garbage. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asahi/layout/layout.h"
#include "util/bitset.h"
#include "util/format/u_format.h"
#include "util/u_math.h"
#include "pipe/p_state.h"

#define AGX_BO_SHARED 1u
#define AGX_BO_SHAREABLE 2u
struct agx_bo { unsigned flags; uint8_t *cpu; };
struct agx_resource { struct pipe_resource base; struct ail_layout layout; struct agx_bo *bo; void *separate_stencil;
   BITSET_DECLARE(data_valid, 16); };
struct agx_transfer { struct pipe_transfer base; void *map; struct { struct pipe_resource *rsrc; struct pipe_box box; } staging; };
#define agx_transfer(t) ((struct agx_transfer *)(t))
#define agx_resource(r) ((struct agx_resource *)(r))
#define agx_context(c) (c)
#define agx_bo_map(b) ((b)->cpu)
#define agx_blit_from_staging(c, t) abort()
#define agx_flush_readers(c, r, n) abort()
#define pipe_resource_reference(d, s) (*(d) = (s))
#undef FREE
#define FREE free
#define AgxWin32AsahiMarkContextFault(c, v) abort()
static bool fail_calloc;
static void *test_calloc(size_t n, size_t s) { return fail_calloc ? NULL : calloc(n, s); }
static unsigned stores;
static void *test_memcpy(void *d, const void *s, size_t n) { ++stores; return memcpy(d, s, n); }
static uint8_t *agx_map_texture_cpu(struct agx_resource *rsrc, unsigned level, unsigned z)
{ return rsrc->bo->cpu + ail_get_layer_level_B(&rsrc->layout, z, level); }

/* PROJECTED_BYTES */
#define calloc test_calloc
#define memcpy test_memcpy
/* PROJECTED_UNMAP */
#undef calloc
#undef memcpy

static unsigned rng = 1;
static uint8_t next(void) { rng = rng * 1664525u + 1013904223u; return (uint8_t)(rng >> 24); }

static void
write_box(struct agx_resource *r, unsigned level, struct pipe_box box, const uint8_t *src, unsigned stride, unsigned layer_stride)
{
   struct agx_transfer *t = calloc(1, sizeof(*t));
   t->base.resource = &r->base; t->base.level = level; t->base.usage = PIPE_MAP_WRITE; t->base.box = box;
   t->base.stride = stride; t->base.layer_stride = layer_stride;
   t->map = malloc((size_t)layer_stride * box.depth);
   memcpy(t->map, src, (size_t)layer_stride * box.depth);
   agx_transfer_unmap(NULL, &t->base);
}

static unsigned levels_checked, cached;
/* expect: 1 = every whole level in [MIN, MAX] takes the one-memcpy path, 0 = none does */
static void
check(enum pipe_format f, unsigned w, unsigned h, unsigned layers, unsigned levels, unsigned depth, unsigned flags, int expect)
{
   struct agx_resource r = {0};
   r.base.target = layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D; r.base.format = f;
   r.base.width0 = w; r.base.height0 = h; r.base.depth0 = 1; r.base.array_size = layers; r.base.last_level = levels - 1;
   r.layout = (struct ail_layout){.width_px = w, .height_px = h, .depth_px = layers, .sample_count_sa = 1, .levels = levels,
                                  .tiling = AIL_TILING_GPU, .format = f};
   ail_make_miptree(&r.layout);
   uint8_t *now = malloc(r.layout.size_B), *ref = malloc(r.layout.size_B);
   for (uint64_t i = 0; i < r.layout.size_B; ++i) now[i] = ref[i] = next();
   struct agx_bo bo = {flags, now}; r.bo = &bo;
   for (unsigned l = 0; l < levels; ++l) {
      const unsigned wpx = u_minify(w, l), hpx = u_minify(h, l);
      const unsigned stride = util_format_get_stride(f, wpx), slice = util_format_get_2d_size(f, stride, hpx);
      const uint64_t level_B = ail_get_level_size_B(&r.layout, l);
      for (unsigned z = 0; z + depth <= layers; z += depth) {
         uint8_t *src = malloc((size_t)slice * depth);
         for (size_t i = 0; i < (size_t)slice * depth; ++i) src[i] = next();
         const unsigned before = stores;
         write_box(&r, l, (struct pipe_box){.z = z, .width = wpx, .height = hpx, .depth = depth}, src, stride, slice);
         const bool took = expect && level_B >= AGX_WIN32_TILE_CACHED_MIN && level_B <= AGX_WIN32_TILE_CACHED_MAX;
         if (stores - before != (took ? depth : 0u)) { printf("PATH level %u stores %u\n", l, stores - before); exit(1); }
         cached += stores - before;
         for (unsigned d = 0; d < depth; ++d) {
            uint8_t *at = ref + ail_get_layer_level_B(&r.layout, z + d, l);
            if (took) memset(at, 0, level_B); /* only the padding differs */
            ail_tile(at, src + (size_t)slice * d, &r.layout, l, stride, 0, 0, wpx, hpx);
         }
         free(src);
         if (!BITSET_TEST(r.data_valid, l)) { puts("VALID"); exit(1); }
         ++levels_checked;
      }
      /* the whole BO: other levels, layers and page padding keep their bytes */
      if (memcmp(now, ref, r.layout.size_B)) { printf("BYTES fmt %s %ux%u level %u\n", util_format_short_name(f), w, h, l); exit(1); }
   }
   if (w >= 64 && h >= 64) {
      /* a partial box must keep the texels around it */
      const struct util_format_description *desc = util_format_description(f);
      const unsigned bw = desc->block.width, bh = desc->block.height;
      const struct pipe_box box = {.x = bw, .y = bh, .width = w / 2 / bw * bw, .height = h / 2 / bh * bh, .depth = 1};
      const unsigned stride = util_format_get_stride(f, box.width), slice = util_format_get_2d_size(f, stride, box.height);
      uint8_t *src = malloc(slice);
      for (unsigned i = 0; i < slice; ++i) src[i] = next();
      const unsigned before = stores;
      write_box(&r, 0, box, src, stride, slice);
      ail_tile(ref + ail_get_layer_level_B(&r.layout, 0, 0), src, &r.layout, 0, stride, box.x, box.y, box.width, box.height);
      if (stores != before || memcmp(now, ref, r.layout.size_B)) { puts("PARTIAL"); exit(1); }
      free(src);
   }
   free(now); free(ref);
}

int
main(int argc, char **argv)
{
   const int on = atoi(argv[1]);
   static const enum pipe_format formats[] = {PIPE_FORMAT_BPTC_RGBA_UNORM, PIPE_FORMAT_DXT1_RGBA, PIPE_FORMAT_R8_UNORM,
      PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R16G16B16A16_FLOAT, PIPE_FORMAT_R32G32B32A32_UINT};
   for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
      check(formats[i], 128, 128, 6, 8, 1, 0, on);
      check(formats[i], 200, 76, 4, 7, 2, 0, on);
      check(formats[i], 1024, 512, 1, 11, 1, 0, on);
   }
   check(PIPE_FORMAT_BPTC_RGBA_UNORM, 128, 128, 2, 8, 1, AGX_BO_SHARED, 0);
   check(PIPE_FORMAT_Z32_FLOAT, 128, 128, 2, 8, 1, 0, 0);
   unsigned c[4] = {9, 9, 9, 9};
   const int counted = AgxWin32TileCachedCounters(c);
   if (counted != on || (on ? c[0] != cached || !c[1] || !c[2] || c[3] : c[0] != 9)) { puts("COUNTERS"); return 1; }
   fail_calloc = true; /* no scratch: the old way, same picture, counted */
   check(PIPE_FORMAT_BPTC_RGBA_UNORM, 128, 128, 2, 8, 1, 0, 0);
   if (on && (!AgxWin32TileCachedCounters(c) || !c[3] || c[0] != cached)) { puts("FAILED COUNT"); return 1; }
   printf("TILE_CACHED PASS layers %u cached %u\n", levels_checked, cached);
   return 0;
}
