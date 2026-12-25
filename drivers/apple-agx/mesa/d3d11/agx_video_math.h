/*
 * Planar video formats and the colour and geometry arithmetic of the D3D11
 * video processor (agx_d3d11_video.cpp), free of Windows and Mesa types:
 * tests/test_d3d11_video_math.py compiles it on the host.
 *
 * Sources: DXGI_FORMAT and DXGI_COLOR_SPACE_TYPE (Microsoft Learn), "10-bit
 * and 16-bit YUV Video Formats" (P010: the ten bits in the high bits of a
 * 16-bit word), ITU-R BT.601/709/2020 (Kr, Kb, quantization ranges).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AGX_VIDEO_MATH_H
#define AGX_VIDEO_MATH_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ----- planar layout: a full-size luma plane, then a half-size plane of
 * interleaved chroma pairs, both with the same row pitch ----- */

struct agx_video_planes {
   unsigned element[2]; /* bytes of a plane 0 and a plane 1 texel */
   unsigned width[2], height[2];
};

/* component: 1 (NV12) or 2 (P010, P016) bytes. False for a size 4:2:0
 * formats do not have. */
static inline bool
agx_video_plane_layout(unsigned component, unsigned width, unsigned height,
                       struct agx_video_planes *out)
{
   if ((component != 1u && component != 2u) || !width || !height || (width & 1u) || (height & 1u))
      return false;
   out->element[0] = component;
   out->element[1] = 2u * component;
   out->width[0] = width;
   out->height[0] = height;
   out->width[1] = width / 2u;
   out->height[1] = height / 2u;
   return true;
}

/* The byte offset of plane p in memory with this row pitch and height. */
static inline uint64_t
agx_video_plane_offset(unsigned p, uint64_t pitch, unsigned height)
{
   return p ? pitch * height : 0u;
}

/* A box in luma texels as the box of plane p; false when it cuts a chroma
 * texel. */
static inline bool
agx_video_plane_box(unsigned p, const unsigned luma[4], unsigned out[4])
{
   for (unsigned i = 0; i < 4u; ++i) {
      if (luma[i] & 1u)
         return false;
      out[i] = p ? luma[i] / 2u : luma[i];
   }
   return true;
}

/* ----- colour spaces ----- */

enum agx_video_matrix { AGX_VIDEO_RGB, AGX_VIDEO_BT601, AGX_VIDEO_BT709, AGX_VIDEO_BT2020 };

struct agx_video_colour {
   enum agx_video_matrix matrix; /* AGX_VIDEO_RGB: no YCbCr */
   bool limited;                 /* 16..235 (chroma 16..240) of 8 bits */
   bool wide;                    /* BT.2020 primaries */
   bool top_left;                /* chroma sited at the top left texel, else at the left */
};

/* DXGI_COLOR_SPACE_TYPE. False for the spaces not converted: linear light
 * (G10), PQ (G2084) and HLG, which need tone mapping. G22 and G24 content is
 * passed as it is, as both are display referred. */
static inline bool
agx_video_dxgi_colour(unsigned space, struct agx_video_colour *out)
{
   static const struct { uint8_t space, matrix, limited, wide, top_left; } known[] = {
      {0, AGX_VIDEO_RGB, 0, 0, 0},     /* RGB_FULL_G22_NONE_P709 */
      {2, AGX_VIDEO_RGB, 1, 0, 0},     /* RGB_STUDIO_G22_NONE_P709 */
      {3, AGX_VIDEO_RGB, 1, 1, 0},     /* RGB_STUDIO_G22_NONE_P2020 */
      {5, AGX_VIDEO_BT601, 0, 0, 0},   /* YCBCR_FULL_G22_NONE_P709_X601 */
      {6, AGX_VIDEO_BT601, 1, 0, 0},   /* YCBCR_STUDIO_G22_LEFT_P601 */
      {7, AGX_VIDEO_BT601, 0, 0, 0},   /* YCBCR_FULL_G22_LEFT_P601 */
      {8, AGX_VIDEO_BT709, 1, 0, 0},   /* YCBCR_STUDIO_G22_LEFT_P709 */
      {9, AGX_VIDEO_BT709, 0, 0, 0},   /* YCBCR_FULL_G22_LEFT_P709 */
      {10, AGX_VIDEO_BT2020, 1, 1, 0}, /* YCBCR_STUDIO_G22_LEFT_P2020 */
      {11, AGX_VIDEO_BT2020, 0, 1, 0}, /* YCBCR_FULL_G22_LEFT_P2020 */
      {15, AGX_VIDEO_BT2020, 1, 1, 1}, /* YCBCR_STUDIO_G22_TOPLEFT_P2020 */
      {17, AGX_VIDEO_RGB, 0, 1, 0},    /* RGB_FULL_G22_NONE_P2020 */
      {20, AGX_VIDEO_RGB, 1, 0, 0},    /* RGB_STUDIO_G24_NONE_P709 */
      {21, AGX_VIDEO_RGB, 1, 1, 0},    /* RGB_STUDIO_G24_NONE_P2020 */
      {22, AGX_VIDEO_BT709, 1, 0, 0},  /* YCBCR_STUDIO_G24_LEFT_P709 */
      {23, AGX_VIDEO_BT2020, 1, 1, 0}, /* YCBCR_STUDIO_G24_LEFT_P2020 */
      {24, AGX_VIDEO_BT2020, 1, 1, 1}, /* YCBCR_STUDIO_G24_TOPLEFT_P2020 */
   };
   for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i)
      if (known[i].space == space) {
         out->matrix = (enum agx_video_matrix)known[i].matrix;
         out->limited = known[i].limited != 0;
         out->wide = known[i].wide != 0;
         out->top_left = known[i].top_left != 0;
         return true;
      }
   return false;
}

/* D3D11_VIDEO_PROCESSOR_COLOR_SPACE: its RGB_Range (1: 16-235) describes RGB
 * content, YCbCr_Matrix (0: BT.601, 1: BT.709) and Nominal_Range (2: 0-255,
 * else 16-235) YCbCr content; the caller's format says which it is. */
static inline struct agx_video_colour
agx_video_legacy_colour(bool ycbcr, unsigned rgb_range, unsigned ycbcr_matrix, unsigned nominal_range)
{
   struct agx_video_colour out;
   memset(&out, 0, sizeof(out));
   if (ycbcr) {
      out.matrix = ycbcr_matrix ? AGX_VIDEO_BT709 : AGX_VIDEO_BT601;
      out.limited = nominal_range != 2u;
   } else {
      out.matrix = AGX_VIDEO_RGB;
      out.limited = rgb_range != 0u;
   }
   return out;
}

/* How a format stores a code value: the sampled unorm value is
 * code * step, with codes of `bits` bits (P010: ten bits in the high bits of
 * sixteen, step 64/65535). */
struct agx_video_depth {
   unsigned bits;
   double step;
};

static inline struct agx_video_depth
agx_video_unorm_depth(unsigned bits, unsigned padding)
{
   struct agx_video_depth out;
   out.bits = bits;
   out.step = (double)(1u << padding) / (double)((1ull << (bits + padding)) - 1ull);
   return out;
}

/* Rows of m: {R', G', B'} in 0..1 = m * {c0, c1, c2, 1}, where c is the
 * sampled {Y', Cb, Cr} or {R', G', B'}. */
static inline void
agx_video_to_rgb(const struct agx_video_colour *colour, struct agx_video_depth depth, float m[3][4])
{
   const double codes = (double)(1ull << depth.bits), scale = codes / 256.0;
   const double low = colour->limited ? 16.0 * scale : 0.0;
   const double luma = colour->limited ? 219.0 * scale : codes - 1.0;
   const double chroma = colour->limited ? 224.0 * scale : codes - 1.0;
   const double y = 1.0 / (luma * depth.step), y0 = -low / luma;
   if (colour->matrix == AGX_VIDEO_RGB) {
      for (unsigned r = 0; r < 3u; ++r)
         for (unsigned c = 0; c < 4u; ++c)
            m[r][c] = (float)(c == 3u ? y0 : c == r ? y : 0.0);
      return;
   }
   const double kr = colour->matrix == AGX_VIDEO_BT601 ? 0.299 :
                     colour->matrix == AGX_VIDEO_BT709 ? 0.2126 : 0.2627;
   const double kb = colour->matrix == AGX_VIDEO_BT601 ? 0.114 :
                     colour->matrix == AGX_VIDEO_BT709 ? 0.0722 : 0.0593;
   const double kg = 1.0 - kr - kb;
   const double coefficient[3][2] = {
      {0.0, 2.0 * (1.0 - kr)},
      {-2.0 * kb * (1.0 - kb) / kg, -2.0 * kr * (1.0 - kr) / kg},
      {2.0 * (1.0 - kb), 0.0}};
   const double s = 1.0 / (chroma * depth.step), s0 = -(codes / 2.0) / chroma;
   for (unsigned r = 0; r < 3u; ++r) {
      m[r][0] = (float)y;
      m[r][1] = (float)(coefficient[r][0] * s);
      m[r][2] = (float)(coefficient[r][1] * s);
      m[r][3] = (float)(y0 + (coefficient[r][0] + coefficient[r][1]) * s0);
   }
}

/* Output {scale, offset}: stored = rgb * scale + offset. */
static inline void
agx_video_from_rgb(const struct agx_video_colour *colour, unsigned bits, float out[2])
{
   const double codes = (double)(1ull << bits), scale = codes / 256.0;
   out[0] = (float)(colour->limited ? 219.0 * scale / (codes - 1.0) : 1.0);
   out[1] = (float)(colour->limited ? 16.0 * scale / (codes - 1.0) : 0.0);
}

/* Linear-light primaries conversion (BT.2087 and its inverse); false when
 * both sides have the same primaries. */
static inline bool
agx_video_primaries(bool from_wide, bool to_wide, float m[3][4])
{
   static const float narrow[3][4] = {{1.660491f, -0.587641f, -0.072850f, 0.0f},
                                      {-0.124550f, 1.132900f, -0.008349f, 0.0f},
                                      {-0.018151f, -0.100579f, 1.118730f, 0.0f}};
   static const float widen[3][4] = {{0.627404f, 0.329283f, 0.043313f, 0.0f},
                                     {0.069097f, 0.919540f, 0.011362f, 0.0f},
                                     {0.016391f, 0.088013f, 0.895595f, 0.0f}};
   if (from_wide == to_wide)
      return false;
   memcpy(m, from_wide ? narrow : widen, sizeof(narrow));
   return true;
}

/* ----- blending ----- */

/* VideoProcessorSetStreamAlpha: blending is off until it is enabled, and then
 * a stream weighs its pixels' alpha times the planar alpha. out: the planar
 * weight, and 1 when the pixels' alpha counts. True when the stream blends,
 * false when it replaces what is below it. */
static inline bool
agx_video_blend(bool enabled, bool pixel_alpha, float planar, float out[2])
{
   out[0] = enabled ? planar : 1.0f;
   out[1] = enabled && pixel_alpha ? 1.0f : 0.0f;
   return out[1] != 0.0f || out[0] < 1.0f;
}

/* ----- geometry ----- */

struct agx_video_rect {
   int32_t left, top, right, bottom;
};

static inline bool
agx_video_rect_empty(const struct agx_video_rect *r)
{
   return r->right <= r->left || r->bottom <= r->top;
}

static inline struct agx_video_rect
agx_video_rect_clip(struct agx_video_rect a, struct agx_video_rect b)
{
   struct agx_video_rect out;
   out.left = a.left > b.left ? a.left : b.left;
   out.top = a.top > b.top ? a.top : b.top;
   out.right = a.right < b.right ? a.right : b.right;
   out.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
   return out;
}

/* The affine map from an output position (pixel centres at .5) to a source
 * position in luma texels: u = map[0] . {x, y, 1}, v = map[1] . {x, y, 1}.
 * rotation: quarter turns clockwise (D3D11_VIDEO_PROCESSOR_ROTATION). */
static inline void
agx_video_map(struct agx_video_rect source, struct agx_video_rect dest, unsigned rotation,
              float map[2][3])
{
   const double sw = (double)source.right - source.left, sh = (double)source.bottom - source.top;
   const double dw = (double)dest.right - dest.left, dh = (double)dest.bottom - dest.top;
   /* p = (x - left) / dw, q = (y - top) / dh; s and t in 0..1 of the source */
   static const int turn[4][2][3] = {{{1, 0, 0}, {0, 1, 0}},
                                     {{0, 1, 0}, {-1, 0, 1}},
                                     {{-1, 0, 1}, {0, -1, 1}},
                                     {{0, -1, 1}, {1, 0, 0}}};
   const double origin[2] = {(double)source.left, (double)source.top}, size[2] = {sw, sh};
   for (unsigned axis = 0; axis < 2u; ++axis) {
      const int *t = turn[rotation & 3u][axis];
      const double px = size[axis] * t[0] / dw, py = size[axis] * t[1] / dh;
      map[axis][0] = (float)px;
      map[axis][1] = (float)py;
      map[axis][2] = (float)(origin[axis] + size[axis] * t[2] - px * dest.left - py * dest.top);
   }
}

/* Bilinear samples along one output axis so that no source texel between
 * two samples is skipped when shrinking: a sample covers two texels. */
#define AGX_VIDEO_MAX_TAPS 8u
static inline unsigned
agx_video_taps(const float map[2][3], unsigned axis)
{
   const double step = fabs((double)map[0][axis]) + fabs((double)map[1][axis]);
   const double taps = ceil(step / 2.0 - 1e-6);
   return taps <= 1.0 ? 1u : taps >= AGX_VIDEO_MAX_TAPS ? AGX_VIDEO_MAX_TAPS : (unsigned)taps;
}

/* ----- the constants of agx_video_cs.hlsl (register b0, 16 vectors) ----- */

struct agx_video_constants {
   float map_u[4];        /* map[0], horizontal taps */
   float map_v[4];        /* map[1], vertical taps */
   float clamp_luma[4];   /* {u, v} minimum, maximum in luma texels */
   float clamp_chroma[4]; /* the same in chroma texels */
   float scale_luma[4];   /* 1 / size of plane 0; chroma siting offset in chroma texels */
   float scale_chroma[4]; /* 1 / size of plane 1; planar (1) or not; primaries (1) or not */
   float to_rgb[3][4];
   float primaries[3][4];
   float output[4];       /* scale, offset, planar alpha, per-pixel alpha (1) or not */
   float fill[4];         /* the colour of a fill pass */
   int32_t area[4];       /* first output pixel {x, y}, width, height */
   int32_t mode[4];       /* {fill (1) or not, blend (1) or not, target origin x, y} */
};

/* The sampling part of the constants: rectangles in texels and pixels, the
 * plane 0 texture size, planar 4:2:0 or packed content. */
static inline void
agx_video_sampling(struct agx_video_constants *c, struct agx_video_rect source,
                   struct agx_video_rect dest, unsigned rotation, unsigned width, unsigned height,
                   bool planar, bool top_left)
{
   float map[2][3];
   agx_video_map(source, dest, rotation, map);
   for (unsigned i = 0; i < 3u; ++i) {
      c->map_u[i] = map[0][i];
      c->map_v[i] = map[1][i];
   }
   c->map_u[3] = (float)agx_video_taps((const float(*)[3])map, 0);
   c->map_v[3] = (float)agx_video_taps((const float(*)[3])map, 1);
   c->clamp_luma[0] = (float)source.left + 0.5f;
   c->clamp_luma[1] = (float)source.top + 0.5f;
   c->clamp_luma[2] = (float)source.right - 0.5f;
   c->clamp_luma[3] = (float)source.bottom - 0.5f;
   c->scale_luma[0] = 1.0f / (float)width;
   c->scale_luma[1] = 1.0f / (float)height;
   /* chroma texel i sits on luma texel 2i: position u / 2 + 1/4; between the
    * rows 2i and 2i + 1 (top_left: on row 2i) */
   c->scale_luma[2] = 0.25f;
   c->scale_luma[3] = top_left ? 0.25f : 0.0f;
   if (planar) {
      /* the chroma texels the source rectangle touches */
      c->clamp_chroma[0] = floorf((float)source.left / 2.0f) + 0.5f;
      c->clamp_chroma[1] = floorf((float)source.top / 2.0f) + 0.5f;
      c->clamp_chroma[2] = ceilf((float)source.right / 2.0f) - 0.5f;
      c->clamp_chroma[3] = ceilf((float)source.bottom / 2.0f) - 0.5f;
      c->scale_chroma[0] = 2.0f / (float)width;
      c->scale_chroma[1] = 2.0f / (float)height;
      c->scale_chroma[2] = 1.0f;
   }
}

#endif /* AGX_VIDEO_MATH_H */
