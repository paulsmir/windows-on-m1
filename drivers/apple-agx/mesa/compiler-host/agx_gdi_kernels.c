/* SPDX-License-Identifier: MIT
 * Project-owned generator of the KMD's GDI-acceleration kernels (the
 * operations of DXGK_RENDERKM_COMMAND), built with nir_builder and compiled
 * by the pinned Mesa AGX compiler exactly as agx_present_kernels.c.
 *
 * Arguments are 16-bit uniform registers from u0; offsets are in halfs and
 * mirrored by APPLE_AGX_GDI_ARG_* in the generated header. One invocation
 * (x, y) of the launch grid owns one destination pixel:
 *   0  source address (u64)     4  destination address (u64)
 *   8  source pitch bytes       10 destination pitch bytes
 *   12 rect left   14 rect top  16 rect width   18 rect height
 *   20 source column: B, Q, R0, R, DEN, SIGN (six words)
 *   32 source row:    B, Q, R0, R, DEN, SIGN (six words)
 *   44 P0  46 P1  48 P2  50 P3  52 P4  54 P5   kernel parameters
 * Source position of a stretched column:
 *   B + SIGN * (x * Q + (R0 + x * R) / DEN)
 * The job builder splits the exact rational mapping that way, so no product
 * leaves 32 bits (apple_agx_gdi_job.c). Unstretched kernels use B + x.
 *
 * tests/apple_agx_gdi_job_test.c includes this file and executes the NIR. */
#include "asahi/compiler/agx_compile.h"
#include "compiler/glsl_types.h"
#include "nir_builder.h"
#include "shader_enums.h"
#include "util/macros.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
   ARG_SRC = 0, ARG_DST = 4, ARG_SRC_PITCH = 8, ARG_DST_PITCH = 10,
   ARG_LEFT = 12, ARG_TOP = 14, ARG_WIDTH = 16, ARG_HEIGHT = 18,
   ARG_COLUMN = 20, ARG_ROW = 32,
   ARG_P0 = 44, ARG_P1 = 46, ARG_P2 = 48, ARG_P3 = 50, ARG_P4 = 52,
   ARG_P5 = 54, ARG_HALFS = 56,
};
enum { MAP_B = 0, MAP_Q = 2, MAP_R0 = 4, MAP_R = 6, MAP_DEN = 8, MAP_SIGN = 10 };
enum { LOCAL_X = 32, LOCAL_Y = 8 };

static nir_def *
arg32(nir_builder *b, unsigned half)
{
   return nir_load_preamble(b, 1, 32, .base = half);
}

static nir_def *
arg64(nir_builder *b, unsigned half)
{
   return nir_load_preamble(b, 1, 64, .base = half);
}

static nir_def *
address(nir_builder *b, unsigned base, unsigned pitch, nir_def *x, nir_def *y,
        unsigned shift)
{
   nir_def *offset = nir_iadd(b, nir_imul(b, y, arg32(b, pitch)),
                              nir_ishl_imm(b, x, shift));
   return nir_iadd(b, arg64(b, base), nir_u2u64(b, offset));
}

static nir_def *
source32(nir_builder *b, nir_def *x, nir_def *y)
{
   return nir_load_global(b, 1, 32, address(b, ARG_SRC, ARG_SRC_PITCH, x, y, 2),
                          .align_mul = 4);
}

static nir_def *
destination32(nir_builder *b, nir_def *x, nir_def *y)
{
   return nir_load_global(b, 1, 32, address(b, ARG_DST, ARG_DST_PITCH, x, y, 2),
                          .align_mul = 4);
}

/* The ternary raster operation: bit (P << 2 | S << 1 | D) of the code. */
static nir_def *
rop3(nir_builder *b, nir_def *code, nir_def *p, nir_def *s, nir_def *d)
{
   nir_def *value[8];
   for (unsigned i = 0; i < 8; ++i)
      value[i] = nir_ineg(b, nir_iand_imm(b, nir_ushr_imm(b, code, i), 1));
   nir_def *selector[3] = {d, s, p};
   for (unsigned level = 0, n = 8; level < 3; ++level, n /= 2)
      for (unsigned i = 0; i < n / 2; ++i)
         value[i] = nir_ior(b, nir_iand(b, selector[level], value[2 * i + 1]),
                            nir_iand(b, nir_inot(b, selector[level]),
                                     value[2 * i]));
   return value[0];
}

/* Stretched source position: B + SIGN * (n * Q + (R0 + n * R) / DEN). */
static nir_def *
mapped_index(nir_builder *b, unsigned axis, nir_def *n)
{
   return nir_iadd(b, nir_imul(b, n, arg32(b, axis + MAP_Q)),
      nir_udiv(b, nir_iadd(b, arg32(b, axis + MAP_R0),
                           nir_imul(b, n, arg32(b, axis + MAP_R))),
               arg32(b, axis + MAP_DEN)));
}

static nir_def *
mapped(nir_builder *b, unsigned axis, nir_def *index)
{
   return nir_iadd(b, arg32(b, axis + MAP_B),
                   nir_imul(b, arg32(b, axis + MAP_SIGN), index));
}

/* BLACKONWHITE (P0 = 0, AND) and WHITEONBLACK (P0 = 1, OR). On an axis that
 * shrinks (P1 bit 0 column, bit 1 row) the pixel combines the source range
 * [index(n), index(n + 1)); on the other axis it replicates index(n). P2 and
 * P3 bound the rows of the range one launch combines; P2 = 0 starts from the
 * neutral value, a later launch continues from the destination pixel. */
static void
combine_kernel(nir_builder *b, nir_def *x, nir_def *y, nir_def *dx,
               nir_def *dy)
{
   nir_def *mode = nir_ine_imm(b, arg32(b, ARG_P0), 0);
   nir_def *shrink = arg32(b, ARG_P1);
   nir_def *first[2], *end[2], *position[2] = {x, y};
   for (unsigned i = 0; i < 2; ++i) {
      const unsigned axis = i ? ARG_ROW : ARG_COLUMN;
      first[i] = mapped_index(b, axis, position[i]);
      end[i] = nir_bcsel(b, nir_ine_imm(b, nir_iand_imm(b, shrink, 1u << i), 0),
         mapped_index(b, axis, nir_iadd_imm(b, position[i], 1)),
         nir_iadd_imm(b, first[i], 1));
   }
   nir_def *row_first = nir_iadd(b, first[1], arg32(b, ARG_P2));
   nir_def *row_end = nir_umin(b, end[1],
                               nir_iadd(b, row_first, arg32(b, ARG_P3)));
   nir_push_if(b, nir_ult(b, row_first, row_end));
   nir_variable *value = nir_local_variable_create(b->impl, glsl_uint_type(), "v");
   nir_variable *row = nir_local_variable_create(b->impl, glsl_uint_type(), "r");
   nir_variable *column = nir_local_variable_create(b->impl, glsl_uint_type(), "c");
   nir_store_var(b, value, nir_bcsel(b, nir_ieq_imm(b, arg32(b, ARG_P2), 0),
      nir_bcsel(b, mode, nir_imm_int(b, 0), nir_imm_int(b, -1)),
      destination32(b, dx, dy)), 1);
   nir_store_var(b, row, row_first, 1);
   nir_push_loop(b);
   {
      nir_def *r = nir_load_var(b, row);
      nir_break_if(b, nir_uge(b, r, row_end));
      nir_store_var(b, column, first[0], 1);
      nir_push_loop(b);
      {
         nir_def *c = nir_load_var(b, column);
         nir_break_if(b, nir_uge(b, c, end[0]));
         nir_def *s = source32(b, mapped(b, ARG_COLUMN, c),
                               mapped(b, ARG_ROW, r));
         nir_def *v = nir_load_var(b, value);
         nir_store_var(b, value, nir_bcsel(b, mode, nir_ior(b, v, s),
                                           nir_iand(b, v, s)), 1);
         nir_store_var(b, column, nir_iadd_imm(b, c, 1), 1);
      }
      nir_pop_loop(b, NULL);
      nir_store_var(b, row, nir_iadd_imm(b, r, 1), 1);
   }
   nir_pop_loop(b, NULL);
   nir_store_global(b, nir_load_var(b, value),
                    address(b, ARG_DST, ARG_DST_PITCH, dx, dy, 2),
                    .align_mul = 4);
   nir_pop_if(b, NULL);
}

/* round(n / 255) for n <= 255 * 255. */
static nir_def *
div255(nir_builder *b, nir_def *n)
{
   nir_def *t = nir_iadd_imm(b, n, 128);
   return nir_ushr_imm(b, nir_iadd(b, t, nir_ushr_imm(b, t, 8)), 8);
}

static nir_def *
channel(nir_builder *b, nir_def *pixel, unsigned i)
{
   return nir_iand_imm(b, nir_ushr_imm(b, pixel, 8 * i), 0xff);
}

/* BLENDFUNCTION AC_SRC_OVER: P0 = SourceConstantAlpha, P1 = the source has
 * premultiplied alpha. All four channels, the destination's alpha too. */
static nir_def *
alpha_blend(nir_builder *b, nir_def *s, nir_def *d)
{
   nir_def *constant = arg32(b, ARG_P0);
   nir_def *per_pixel = nir_ine_imm(b, arg32(b, ARG_P1), 0);
   nir_def *inverse_constant = nir_isub_imm(b, 255, constant);
   nir_def *inverse_alpha = nir_isub_imm(b, 255,
      div255(b, nir_imul(b, channel(b, s, 3), constant)));
   nir_def *out = nir_imm_int(b, 0);
   for (unsigned i = 0; i < 4; ++i) {
      nir_def *sc = nir_imul(b, channel(b, s, i), constant);
      nir_def *dc = channel(b, d, i);
      nir_def *over = nir_umin(b, nir_imm_int(b, 255),
         nir_iadd(b, div255(b, sc), div255(b, nir_imul(b, inverse_alpha, dc))));
      nir_def *mix = div255(b, nir_iadd(b, sc,
                                        nir_imul(b, inverse_constant, dc)));
      out = nir_ior(b, out,
                    nir_ishl_imm(b, nir_bcsel(b, per_pixel, over, mix), 8 * i));
   }
   return out;
}

/* ClearType: the source surface holds the coverage A, one byte per channel.
 * P0/P1 = address of the gamma row (256 gamma, then 256 inverse gamma
 * entries), P2 = Color, P3 = Color2. */
static nir_def *
table8(nir_builder *b, nir_def *index)
{
   return nir_u2u32(b, nir_load_global(b, 1, 8,
      nir_iadd(b, arg64(b, ARG_P0), nir_u2u64(b, index)), .align_mul = 1));
}

static nir_def *
clear_type(nir_builder *b, nir_def *a, nir_def *d, bool gamma)
{
   nir_def *out = nir_iand_imm(b, d, 0xff000000u);
   for (unsigned i = 0; i < 3; ++i) {
      nir_def *dc = channel(b, d, i), *cc = channel(b, arg32(b, ARG_P2), i);
      nir_def *from = dc, *coverage = channel(b, a, i);
      if (gamma)
         from = table8(b, dc);
      else
         coverage = nir_bcsel(b, nir_uge(b, cc, dc), channel(b, a, 2),
                              channel(b, a, 1));
      nir_def *blend = div255(b, nir_iadd(b,
         nir_imul(b, from, nir_isub_imm(b, 255, coverage)),
         nir_imul(b, cc, coverage)));
      if (gamma)
         blend = table8(b, nir_iadd_imm(b, blend, 256));
      blend = nir_bcsel(b, nir_ieq_imm(b, coverage, 0), dc,
         nir_bcsel(b, nir_ieq_imm(b, coverage, 255),
                   channel(b, arg32(b, ARG_P3), i), blend));
      out = nir_ior(b, out, nir_ishl_imm(b, blend, 8 * i));
   }
   return out;
}

enum kernel {
   KERNEL_COPY, KERNEL_COPY8, KERNEL_ROP,
   KERNEL_FILL, KERNEL_FILL_ROP,
   KERNEL_STRETCH, KERNEL_COMBINE,
   KERNEL_ALPHA,
   KERNEL_TRANSPARENT,
   KERNEL_CLEAR_TYPE, KERNEL_CLEAR_TYPE_GAMMA,
   KERNEL_COUNT
};
static const char *const kernel_names[KERNEL_COUNT] = {
   "copy", "copy8", "rop",
   "fill", "fill_rop",
   "stretch", "combine",
   "alpha",
   "transparent",
   "clear_type", "clear_type_gamma",
};

static nir_shader *
build_nir(enum kernel kernel)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, &agx_nir_options, "apple_agx_gdi_%s",
      kernel_names[kernel]);
   b.shader->info.workgroup_size[0] = LOCAL_X;
   b.shader->info.workgroup_size[1] = LOCAL_Y;
   b.shader->info.workgroup_size[2] = 1;
   nir_def *gid = nir_load_global_invocation_id(&b, 32);
   nir_def *x = nir_channel(&b, gid, 0), *y = nir_channel(&b, gid, 1);
   nir_push_if(&b, nir_iand(&b, nir_ult(&b, x, arg32(&b, ARG_WIDTH)),
                            nir_ult(&b, y, arg32(&b, ARG_HEIGHT))));
   nir_def *dx = nir_iadd(&b, arg32(&b, ARG_LEFT), x);
   nir_def *dy = nir_iadd(&b, arg32(&b, ARG_TOP), y);
   nir_def *sx = nir_iadd(&b, arg32(&b, ARG_COLUMN + MAP_B), x);
   nir_def *sy = nir_iadd(&b, arg32(&b, ARG_ROW + MAP_B), y);
   nir_def *value = NULL;
   switch (kernel) {
   case KERNEL_COPY:
      value = source32(&b, sx, sy);
      break;
   case KERNEL_COPY8:
      nir_store_global(&b,
         nir_load_global(&b, 1, 8,
                         address(&b, ARG_SRC, ARG_SRC_PITCH, sx, sy, 0),
                         .align_mul = 1),
         address(&b, ARG_DST, ARG_DST_PITCH, dx, dy, 0), .align_mul = 1);
      break;
   case KERNEL_ROP:
      value = rop3(&b, arg32(&b, ARG_P0), arg32(&b, ARG_P1),
                   source32(&b, sx, sy), destination32(&b, dx, dy));
      break;
   case KERNEL_FILL:
      value = arg32(&b, ARG_P1);
      break;
   case KERNEL_FILL_ROP:
      value = rop3(&b, arg32(&b, ARG_P0), arg32(&b, ARG_P1),
                   nir_imm_int(&b, 0), destination32(&b, dx, dy));
      break;
   case KERNEL_STRETCH:
      value = source32(&b, mapped(&b, ARG_COLUMN, mapped_index(&b, ARG_COLUMN, x)),
                       mapped(&b, ARG_ROW, mapped_index(&b, ARG_ROW, y)));
      break;
   case KERNEL_COMBINE:
      combine_kernel(&b, x, y, dx, dy);
      break;
   case KERNEL_ALPHA:
      value = alpha_blend(&b,
         source32(&b, mapped(&b, ARG_COLUMN, mapped_index(&b, ARG_COLUMN, x)),
                  mapped(&b, ARG_ROW, mapped_index(&b, ARG_ROW, y))),
         destination32(&b, dx, dy));
      break;
   case KERNEL_TRANSPARENT:
      /* P0 = the key, P1 = the bits of the source pixel compared with it. */
      value = source32(&b, mapped(&b, ARG_COLUMN, mapped_index(&b, ARG_COLUMN, x)),
                       mapped(&b, ARG_ROW, mapped_index(&b, ARG_ROW, y)));
      nir_push_if(&b, nir_ine(&b, nir_iand(&b, value, arg32(&b, ARG_P1)),
                              arg32(&b, ARG_P0)));
      nir_store_global(&b, value,
                       address(&b, ARG_DST, ARG_DST_PITCH, dx, dy, 2),
                       .align_mul = 4);
      nir_pop_if(&b, NULL);
      value = NULL;
      break;
   case KERNEL_CLEAR_TYPE:
   case KERNEL_CLEAR_TYPE_GAMMA:
      value = clear_type(&b, source32(&b, sx, sy), destination32(&b, dx, dy),
                         kernel == KERNEL_CLEAR_TYPE_GAMMA);
      break;
   default:
      return NULL;
   }
   if (value)
      nir_store_global(&b, value,
                       address(&b, ARG_DST, ARG_DST_PITCH, dx, dy, 2),
                       .align_mul = 4);
   nir_pop_if(&b, NULL);
   nir_lower_vars_to_ssa(b.shader);
   return b.shader;
}

#ifndef AGX_GDI_KERNELS_NO_MAIN
static uint64_t
fnv1a64(const unsigned char *data, size_t bytes)
{
   uint64_t hash = UINT64_C(0xcbf29ce484222325);
   for (size_t i = 0; i < bytes; ++i) {
      hash ^= data[i];
      hash *= UINT64_C(0x100000001b3);
   }
   return hash;
}

static int
emit(const char *directory, enum kernel kernel)
{
   char path[1024];
   nir_shader *nir = build_nir(kernel);
   agx_preprocess_nir(nir);
   struct agx_shader_key key = {
      .promote_constants = true,
      .promote_textures = true,
      .reserved_preamble = ARG_HALFS,
   };
   struct agx_shader_part part = {0};
   agx_compile_shader_nir(nir, &key, &part);
   if (!part.binary || !part.info.binary_size || part.info.scratch_size ||
       part.info.preamble_scratch_size || part.info.uses_txf)
      return 0;
   if (snprintf(path, sizeof(path), "%s/%s.bin", directory,
                kernel_names[kernel]) < 0)
      return 0;
   FILE *file = fopen(path, "wb");
   if (!file ||
       fwrite(part.binary, 1, part.info.binary_size, file) !=
          part.info.binary_size ||
       fclose(file) != 0)
      return 0;
   printf("%s\"%s\":{\"binary_bytes\":%u,\"main_offset\":%u,"
          "\"preamble_offset\":%u,\"gprs\":%u,\"preamble_gprs\":%u,"
          "\"push_count\":%u,\"rodata_offset\":%u,\"rodata_base_uniform\":%u,"
          "\"rodata_halfs\":%u,\"workgroup\":[%u,%u,%u],\"local_size\":%u,"
          "\"fnv1a64\":\"0x%016llx\"}",
          kernel ? "," : "", kernel_names[kernel], part.info.binary_size,
          part.info.main_offset, part.info.preamble_offset, part.info.nr_gprs,
          part.info.nr_preamble_gprs, part.info.push_count,
          part.info.rodata.offset, part.info.rodata.base_uniform,
          part.info.rodata.size_16, part.info.workgroup_size[0],
          part.info.workgroup_size[1], part.info.workgroup_size[2],
          part.info.local_size,
          (unsigned long long)fnv1a64(part.binary, part.info.binary_size));
   free(part.binary);
   ralloc_free(nir);
   return 1;
}

int
main(int argc, char **argv)
{
   if (argc != 2)
      return 2;
   glsl_type_singleton_init_or_ref();
   printf("{\"schema\":1,\"arg_halfs\":%u,\"workgroup\":[%u,%u,1],"
          "\"args\":{\"SRC\":%u,\"DST\":%u,\"SRC_PITCH\":%u,"
          "\"DST_PITCH\":%u,\"LEFT\":%u,\"TOP\":%u,\"WIDTH\":%u,"
          "\"HEIGHT\":%u,\"COLUMN\":%u,\"ROW\":%u,\"P0\":%u,\"P1\":%u,"
          "\"P2\":%u,\"P3\":%u,\"P4\":%u,\"P5\":%u},\"kernels\":{",
          ARG_HALFS, LOCAL_X, LOCAL_Y, ARG_SRC, ARG_DST, ARG_SRC_PITCH,
          ARG_DST_PITCH, ARG_LEFT, ARG_TOP, ARG_WIDTH, ARG_HEIGHT, ARG_COLUMN,
          ARG_ROW, ARG_P0, ARG_P1, ARG_P2, ARG_P3, ARG_P4, ARG_P5);
   int ok = 1;
   for (unsigned kernel = 0; ok && kernel < KERNEL_COUNT; ++kernel)
      ok = emit(argv[1], (enum kernel)kernel);
   printf("}}\n");
   glsl_type_singleton_decref();
   return ok ? 0 : 1;
}
#endif
