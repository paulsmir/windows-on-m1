/* LVL-GPU host proof: the whole-level tiling kernel (agx_win32_level_tile.cl,
 * compiled here as C, every invocation run on the CPU) against the pinned
 * Mesa's own ail_make_miptree + memset + ail_tile, the CPU path of rc103
 * level_upload (native-asahi-level-upload.py AgxWin32AsahiTileLevel). The whole
 * level allocation is compared byte for byte, padding included; the output
 * buffer starts filled with 0xa5 so a byte the kernel never writes fails.
 * -DAGX_WIN32_LEVEL_PLANT=1 (test-only) gives 8-byte-block levels a wrong
 * tiles-per-row: the run must then report a mismatch. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "asahi/layout/layout.h"
#include "util/format/u_format.h"

#define global
#define constant const
static struct {
   uint32_t x;
} cl_global_id;
#include "compiler/libcl/libcl.h"
#undef KERNEL
#define KERNEL(n) static void
#include "agx_win32_level_tile.cl"

#ifndef AGX_WIN32_LEVEL_PLANT
#define AGX_WIN32_LEVEL_PLANT 0
#endif

static unsigned cases, levels_checked, mismatches;
static unsigned long long bytes_checked;

static uint32_t
lg2(uint32_t v)
{
   uint32_t r = 0;
   while ((1u << r) < v)
      ++r;
   return r;
}

static uint32_t rng = 0x12345678u;
static uint8_t
next_byte(void)
{
   rng = rng * 1664525u + 1013904223u;
   return (uint8_t)(rng >> 24);
}

static void
run_kernel(unsigned bs, void *dst, const void *src, uint32_t elements, uint32_t w_el, uint32_t h_el,
           uint32_t lg_tw, uint32_t lg_th, uint32_t tpr, uint32_t pitch_el, bool reverse)
{
   for (uint32_t k = 0; k < elements + 40u; ++k) { /* spare invocations past the end return */
      cl_global_id.x = reverse ? elements + 39u - k : k;
      switch (bs) {
      case 1: libagx_win32_tile_level_u8(dst, src, elements, w_el, h_el, lg_tw, lg_th, tpr, pitch_el); break;
      case 2: libagx_win32_tile_level_u16(dst, src, elements, w_el, h_el, lg_tw, lg_th, tpr, pitch_el); break;
      case 4: libagx_win32_tile_level_u32(dst, src, elements, w_el, h_el, lg_tw, lg_th, tpr, pitch_el); break;
      case 8: libagx_win32_tile_level_u64(dst, src, elements, w_el, h_el, lg_tw, lg_th, tpr, pitch_el); break;
      case 16: libagx_win32_tile_level_u128(dst, src, elements, w_el, h_el, lg_tw, lg_th, tpr, pitch_el); break;
      default: abort();
      }
   }
}

static void
check(enum pipe_format format, unsigned w, unsigned h, unsigned layers, unsigned levels, unsigned pitch_extra,
      unsigned offset, bool reverse)
{
   struct ail_layout a = {.width_px = w, .height_px = h, .depth_px = layers, .sample_count_sa = 1,
                          .levels = levels, .tiling = AIL_TILING_GPU, .format = format};
   ail_make_miptree(&a);
   const unsigned bs = util_format_get_blocksize(format);
   ++cases;
   for (unsigned l = 0; l < levels; ++l) {
      if (!ail_is_level_twiddled_uncompressed(&a, l))
         continue;
      const unsigned wpx = u_minify(w, l), hpx = u_minify(h, l);
      const unsigned w_el = util_format_get_nblocksx(format, wpx), h_el = util_format_get_nblocksy(format, hpx);
      const unsigned row = w_el * bs;
      const unsigned pitch = (row + 255u) / 256u * 256u + pitch_extra;
      const uint64_t level_B = ail_get_level_size_B(&a, l);
      if (!level_B || level_B % bs) {
         printf("LEVEL_TILE_BAD_LEVEL fmt %d %ux%u l%u bytes %llu\n", format, w, h, l, (unsigned long long)level_B);
         ++mismatches;
         continue;
      }
      const size_t src_B = offset + (size_t)pitch * h_el;
      uint8_t *src = malloc(src_B), *ref = calloc(1, level_B), *out = malloc(level_B);
      if (!src || !ref || !out)
         abort();
      for (size_t i = 0; i < src_B; ++i)
         src[i] = next_byte();
      ail_tile(ref, src + offset, &a, l, pitch, 0, 0, wpx, hpx);
      memset(out, 0xa5, level_B);
      const unsigned tw = a.tilesize_el[l].width_el, th = a.tilesize_el[l].height_el;
      uint32_t tpr = (a.stride_el[l] + tw - 1u) / tw;
      if (AGX_WIN32_LEVEL_PLANT && bs == 8)
         ++tpr;
      run_kernel(bs, out, src + offset, (uint32_t)(level_B / bs), w_el, h_el, lg2(tw), lg2(th), tpr, pitch / bs,
                 reverse);
      if (memcmp(out, ref, level_B)) {
         size_t first = 0;
         while (out[first] == ref[first])
            ++first;
         printf("LEVEL_TILE_MISMATCH fmt %s %ux%u layers %u level %u tile %ux%u stride_el %u pitch %u offset %u "
                "first byte %zu of %llu\n",
                util_format_short_name(format), w, h, layers, l, tw, th, a.stride_el[l], pitch, offset, first,
                (unsigned long long)level_B);
         ++mismatches;
      }
      ++levels_checked;
      bytes_checked += level_B;
      free(src);
      free(ref);
      free(out);
   }
}

int
main(void)
{
   /* GravityMark EXP3130 p1: every UNMAPPABLE texture level_upload takes */
   static const struct {
      enum pipe_format f;
      unsigned w, h, layers, levels;
   } gm[] = {
      {PIPE_FORMAT_BPTC_RGBA_UNORM, 1024, 1024, 96, 11}, {PIPE_FORMAT_BPTC_RGBA_UNORM, 512, 512, 96, 10},
      {PIPE_FORMAT_BPTC_RGB_UFLOAT, 512, 512, 48, 10},   {PIPE_FORMAT_DXT1_RGBA, 4096, 4096, 6, 13},
      {PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 6, 12},         {PIPE_FORMAT_RGTC1_UNORM, 4096, 4096, 6, 13},
      {PIPE_FORMAT_RGTC1_UNORM, 2048, 2048, 6, 12},       {PIPE_FORMAT_BPTC_RGBA_UNORM, 4, 4, 2, 3},
      {PIPE_FORMAT_BPTC_RGB_UFLOAT, 4, 4, 12, 3},         {PIPE_FORMAT_R16G16B16A16_FLOAT, 512, 512, 6, 10},
   };
   for (unsigned i = 0; i < sizeof(gm) / sizeof(gm[0]); ++i)
      check(gm[i].f, gm[i].w, gm[i].h, gm[i].layers, gm[i].levels, 0, 0, i & 1);
   /* odd extents, block sizes 1..16, pitches above the minimum, 512-aligned offsets */
   static const struct {
      enum pipe_format f;
      unsigned w, h, levels;
   } odd[] = {
      {PIPE_FORMAT_BPTC_RGBA_UNORM, 1000, 600, 10}, {PIPE_FORMAT_DXT1_RGBA, 300, 20, 9},
      {PIPE_FORMAT_DXT1_RGBA, 4, 1024, 11},         {PIPE_FORMAT_BPTC_RGBA_UNORM, 2048, 4, 12},
      {PIPE_FORMAT_R8_UNORM, 333, 129, 9},          {PIPE_FORMAT_R16_UNORM, 130, 70, 8},
      {PIPE_FORMAT_R32_UINT, 77, 1, 7},             {PIPE_FORMAT_R32G32B32A32_UINT, 33, 33, 6},
      {PIPE_FORMAT_R16G16B16A16_FLOAT, 1, 257, 9},  {PIPE_FORMAT_R8G8B8A8_UNORM, 129, 129, 8},
   };
   const unsigned extras[] = {0, 256, 512}, offsets[] = {0, 512, 3 * 512};
   for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); ++i)
      for (unsigned p = 0; p < 3; ++p)
         check(odd[i].f, odd[i].w, odd[i].h, 1, odd[i].levels, extras[p], offsets[p], (i + p) & 1);
   printf("LEVEL_TILE_%s cases %u levels %u bytes %llu mismatches %u\n", mismatches ? "FAIL" : "PASS", cases,
          levels_checked, bytes_checked, mismatches);
   return mismatches ? 1 : 0;
}
