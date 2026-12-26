/* SPDX-License-Identifier: MIT */
#ifndef AGX_WIN32_TILE_CACHED_H
#define AGX_WIN32_TILE_CACHED_H
/* TILE-CACHED: whole-level CPU writes of a GPU-tiled texture.
 *
 * EXP3268 (eight logged runs): GravityMark's frames 2 and 3 replay 2400 to
 * 2700 CopyTextureRegion uploads into BC texture arrays that are CPU mapped
 * (placed resources), and they take 48 to 56 ms, about 0.23 GB/s. Such a
 * texture misses the rc103 / rc113 / LVL-GPU paths. The upload heap and the
 * texture are both mapped write-combined: agx_transfer_unmap's ail_tile
 * stores the level element by element in tiled order, and scattered stores
 * to such a mapping do not combine (EXP1206, x86 test program: 20 to 24 MB/s
 * for 32-bit stores, at least 15 GB/s for one memcpy). The uncached read of
 * the upload heap remains (about 0.8 GB/s, EXP1171), so this is not free.
 *
 * APPLE_AGX_D3D12_TILE_CACHED=1 (read once per process, exactly "1", default
 * off) tiles a whole level in ordinary memory and stores it with one
 * memcpy, as rc103 does for its ring. The level's padding, which holds no
 * texels, becomes zero, also as rc103 does. Mapping, synchronization and
 * valid-level tracking stay Asahi's. Partial, linear, compressed, shared,
 * depth/stencil, multisampled, 3D, very small and very large levels keep the
 * direct ail_tile, and so does a level whose scratch cannot be allocated.
 *
 * Plain C, C++ for the declarations. */
#ifdef __cplusplus
extern "C" {
#endif
#define AGX_WIN32_TILE_CACHED_MIN 256u            /* bytes; below, stores are few */
#define AGX_WIN32_TILE_CACHED_MAX (1024u * 1024u) /* bytes of scratch */
#define AGX_WIN32_TILE_CACHED_LEVELS 0u /* levels stored by one memcpy */
#define AGX_WIN32_TILE_CACHED_KIB 1u    /* their size */
#define AGX_WIN32_TILE_CACHED_DIRECT 2u /* CPU-tiled the old way with the switch on */
#define AGX_WIN32_TILE_CACHED_FAILED 3u /* of those, scratch allocation failures */
/* 1 when the switch is on. */
int AgxWin32TileCachedEnabled(void);
/* Totals of this process (receipt only); 0, out untouched, when off. */
int AgxWin32TileCachedCounters(unsigned out[4]);
#ifdef __cplusplus
}
#endif

#ifdef AGX_WIN32_TILE_CACHED_IMPLEMENTATION /* agx_pipe.c */
static unsigned long long agx_win32_tile_cached_counts[4]; /* KiB slot: bytes */

int
AgxWin32TileCachedEnabled(void)
{
   static int mode = -1;
   if (mode < 0) {
      const char *value = getenv("APPLE_AGX_D3D12_TILE_CACHED");
      mode = !value || value[0] != '0' || value[1]; /* on unless exactly "0" */
   }
   return mode == 1;
}

int
AgxWin32TileCachedCounters(unsigned out[4])
{
   if (!AgxWin32TileCachedEnabled())
      return 0;
   for (unsigned i = 0; i < 4; ++i)
      out[i] = (unsigned)(agx_win32_tile_cached_counts[i] >>
                          (i == AGX_WIN32_TILE_CACHED_KIB ? 10 : 0));
   return 1;
}

/* Stores the whole level (box) of one layer at map, the level's CPU address;
 * false: nothing was written, the caller tiles directly. */
static bool
agx_win32_tile_cached(struct agx_resource *rsrc, unsigned level,
                      const struct pipe_box *box, unsigned layer, uint8_t *map,
                      const uint8_t *linear, unsigned stride)
{
   if (!AgxWin32TileCachedEnabled())
      return false;
   const uint64_t bytes =
      box->x || box->y || box->width <= 0 || box->height <= 0
         ? 0
         : AgxWin32AsahiLevelUploadBytes(&rsrc->base, level, layer,
                                         (unsigned)box->width,
                                         (unsigned)box->height);
   uint8_t *scratch = NULL;
   if (bytes >= AGX_WIN32_TILE_CACHED_MIN && bytes <= AGX_WIN32_TILE_CACHED_MAX) {
      scratch = (uint8_t *)calloc(1, (size_t)bytes);
      if (!scratch)
         ++agx_win32_tile_cached_counts[AGX_WIN32_TILE_CACHED_FAILED];
   }
   if (!scratch) {
      ++agx_win32_tile_cached_counts[AGX_WIN32_TILE_CACHED_DIRECT];
      return false;
   }
   ail_tile(scratch, (void *)(uintptr_t)linear, &rsrc->layout, level, stride, 0,
            0, box->width, box->height);
   memcpy(map, scratch, (size_t)bytes);
   free(scratch);
   ++agx_win32_tile_cached_counts[AGX_WIN32_TILE_CACHED_LEVELS];
   agx_win32_tile_cached_counts[AGX_WIN32_TILE_CACHED_KIB] += bytes;
   return true;
}
#endif
#endif
