/* SPDX-License-Identifier: MIT
 * Original Windows whole-level upload kernel (LVL-GPU). One dispatch writes a
 * whole GPU-tiled level of a 2D (array) texture from a linear source buffer
 * (the D3D12 UPLOAD-heap footprint of CopyTextureRegion), so the CPU no longer
 * reads, tiles and re-copies the level (rc103 / rc113 level_upload).
 *
 * The layout is Asahi's ail GPU tiling (src/asahi/layout/tiling.cc
 * memcpy_small, layout.h ail_space_bits): element (x, y) of a level with a
 * tw x th tile (powers of two) and tpr = DIV_ROUND_UP(stride_el, tw) tiles per
 * row lives at
 *    ((y >> lg th) * tpr + (x >> lg tw)) * tw * th
 *       + space(x mod tw) + (space(y mod th) << 1)
 * where space() moves bit i to bit 2i. Invocation e handles DESTINATION
 * element e of the level allocation and inverts that map: it writes the
 * source element when (x, y) is inside the image and zero otherwise, so the
 * level is byte-identical to a zeroed scratch tiled by ail_tile (the CPU path,
 * padding included). Each element is written exactly once.
 */
#include "compiler/libcl/libcl.h"

/* 16-byte elements (BC2/3/5/6H/7 blocks, RGBA32): a uint4 on the GPU; on the
 * host (the C test harness compiles this file) an equal-sized struct */
#ifdef __OPENCL_VERSION__
typedef uint4 agx_win32_level_b16;
#define AGX_WIN32_LEVEL_B16_ZERO ((uint4)(0u, 0u, 0u, 0u))
#else
typedef struct {
   uint32_t v[4];
} agx_win32_level_b16;
#define AGX_WIN32_LEVEL_B16_ZERO ((agx_win32_level_b16){{0u, 0u, 0u, 0u}})
#endif

/* bits 0, 2, 4, ... of v gathered into bits 0, 1, 2, ... (inverse of
 * ail_space_bits on its 14 coordinate bits) */
static inline uint32_t
agx_win32_level_compact(uint32_t v)
{
   v &= 0x55555555u;
   v = (v | (v >> 1)) & 0x33333333u;
   v = (v | (v >> 2)) & 0x0f0f0f0fu;
   v = (v | (v >> 4)) & 0x00ff00ffu;
   v = (v | (v >> 8)) & 0x0000ffffu;
   return v;
}

/* Source element of destination element e, or false for padding. lg_tw /
 * lg_th: log2 of the tile size in elements; pitch_el: source row pitch in
 * elements. */
static inline bool
agx_win32_level_source(uint32_t e, uint32_t width_el, uint32_t height_el,
                       uint32_t lg_tw, uint32_t lg_th, uint32_t tpr,
                       uint32_t pitch_el, uint64_t *src_el)
{
   const uint32_t area_bits = lg_tw + lg_th;
   const uint32_t tile = e >> area_bits;
   const uint32_t w = e & ((1u << area_bits) - 1u);
   /* ail_space_mask: the even bits below 2 * lg_tw are x, the odd bits below
    * 2 * lg_th are y */
   const uint32_t xmask = 0x55555555u & ((1u << (2u * lg_tw)) - 1u);
   const uint32_t ymask = (0x55555555u & ((1u << (2u * lg_th)) - 1u)) << 1;
   const uint32_t x = ((tile % tpr) << lg_tw) | agx_win32_level_compact(w & xmask);
   const uint32_t y = ((tile / tpr) << lg_th) | agx_win32_level_compact((w & ymask) >> 1);
   if (x >= width_el || y >= height_el)
      return false;
   *src_el = (uint64_t)y * pitch_el + x;
   return true;
}

#define AGX_WIN32_LEVEL_TILE_KERNEL(name, T, zero)                             \
   KERNEL(32)                                                                  \
   name(global T *dst, global const T *src, uint32_t elements, uint32_t width_el, \
        uint32_t height_el, uint32_t lg_tw, uint32_t lg_th, uint32_t tpr,      \
        uint32_t pitch_el)                                                     \
   {                                                                           \
      uint32_t e = cl_global_id.x;                                             \
      if (e >= elements)                                                       \
         return;                                                               \
      uint64_t s = 0;                                                          \
      dst[e] = agx_win32_level_source(e, width_el, height_el, lg_tw, lg_th,   \
                                      tpr, pitch_el, &s)                       \
                  ? src[s]                                                     \
                  : (zero);                                                    \
   }

AGX_WIN32_LEVEL_TILE_KERNEL(libagx_win32_tile_level_u8, uint8_t, (uint8_t)0)
AGX_WIN32_LEVEL_TILE_KERNEL(libagx_win32_tile_level_u16, uint16_t, (uint16_t)0)
AGX_WIN32_LEVEL_TILE_KERNEL(libagx_win32_tile_level_u32, uint32_t, 0u)
AGX_WIN32_LEVEL_TILE_KERNEL(libagx_win32_tile_level_u64, uint64_t, (uint64_t)0)
AGX_WIN32_LEVEL_TILE_KERNEL(libagx_win32_tile_level_u128, agx_win32_level_b16, AGX_WIN32_LEVEL_B16_ZERO)
