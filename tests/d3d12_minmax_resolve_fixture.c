/* The driver's min/max resolve shader on host NIR: the varying and each
 * fetched sample become constants, folding leaves the value of the pixel. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "nir.h"
#include "nir_builder.h"
#include "asahi/compiler/agx_compile.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s (type %u samples %u array %u max %u)\n", __LINE__, #x, type, samples, array, max); return 1; } } while (0)
/* PRODUCTION */
static nir_const_value sample[4][4];
struct seen { unsigned fetches, samples, bad, array; };
static bool to_constants(nir_builder *b, nir_instr *instr, void *data) {
   struct seen *seen = data;
   b->cursor = nir_before_instr(instr);
   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      if (intr->intrinsic != nir_intrinsic_load_deref) return false;
      const nir_variable *var = nir_intrinsic_get_var(intr, 0);
      seen->bad |= var->data.mode != nir_var_shader_in || var->data.location != VARYING_SLOT_VAR0;
      nir_def_replace(&intr->def, nir_imm_vec4(b, 5.5, 7.5, 1.9999, 1.0)); /* layer 2, interpolated */
      return true;
   }
   if (instr->type != nir_instr_type_tex) return false;
   nir_tex_instr *tex = nir_instr_as_tex(instr);
   const int at = nir_tex_instr_src_index(tex, nir_tex_src_ms_index), xy = nir_tex_instr_src_index(tex, nir_tex_src_coord);
   seen->bad |= tex->op != nir_texop_txf_ms || tex->sampler_dim != GLSL_SAMPLER_DIM_MS || tex->is_array != seen->array || tex->texture_index || at < 0 || xy < 0;
   if (seen->bad || !nir_src_is_const(tex->src[xy].src) || !nir_src_is_const(tex->src[at].src)) return false; /* after the next fold */
   nir_def *coord = tex->src[xy].src.ssa;
   if (coord->num_components != 2 + seen->array || nir_src_comp_as_int(tex->src[xy].src, 0) != 5 ||
       nir_src_comp_as_int(tex->src[xy].src, 1) != 7 || (seen->array && nir_src_comp_as_int(tex->src[xy].src, 2) != 2)) { seen->bad = 1; return false; }
   const unsigned n = nir_src_as_uint(tex->src[at].src);
   if (n >= 4) { seen->bad = 1; return false; }
   ++seen->fetches; seen->samples |= 1u << n;
   nir_def_replace(&tex->def, nir_build_imm(b, 4, 32, sample[n]));
   return true;
}
int main(void) {
   glsl_type_singleton_init_or_ref();
   const enum pipe_format formats[] = {PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R8_UINT, PIPE_FORMAT_R16G16B16A16_SINT};
   for (unsigned type = 0; type < 3; ++type) for (unsigned samples = 2; samples <= 4; samples += 2)
   for (unsigned array = 0; array < 2; ++array) for (unsigned max = 0; max < 2; ++max) {
      /* the extreme sits in another sample for every channel; signs tell uint from sint from float */
      for (unsigned n = 0; n < 4; ++n) for (unsigned c = 0; c < 4; ++c) {
         const int v = (int)((n + c) % samples) - 1;
         if (type == 0) sample[n][c].f32 = v * 0.25f; else sample[n][c].i32 = v;
      }
      nir_shader *s = minmax_resolve_shader(formats[type], samples, array, max);
      nir_validate_shader(s, "resolve");
      CHECK(BITSET_TEST(s->info.textures_used, 0) && s->info.num_textures == 1 && (s->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DATA0)));
      struct seen seen = {.array = array};
      nir_shader_instructions_pass(s, to_constants, nir_metadata_control_flow, &seen);
      bool progress;
      do { progress = false; NIR_PASS(progress, s, nir_opt_dce); NIR_PASS(progress, s, nir_opt_constant_folding); NIR_PASS(progress, s, nir_opt_copy_prop);
           nir_shader_instructions_pass(s, to_constants, nir_metadata_control_flow, &seen); } while (progress);
      nir_validate_shader(s, "folded");
      CHECK(!seen.bad && seen.fetches == samples && seen.samples == (1u << samples) - 1);
      unsigned stores = 0;
      nir_foreach_block(block, nir_shader_get_entrypoint(s)) nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic) continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_store_deref) continue;
         ++stores;
         CHECK(nir_intrinsic_get_var(intr, 0)->data.location == FRAG_RESULT_DATA0 && nir_intrinsic_write_mask(intr) == 0xf && nir_src_is_const(intr->src[1]));
         for (unsigned c = 0; c < 4; ++c) {
            nir_const_value want = sample[0][c];
            for (unsigned n = 1; n < samples; ++n) {
               const nir_const_value v = sample[n][c];
               const bool less = type == 0 ? v.f32 < want.f32 : type == 1 ? v.u32 < want.u32 : v.i32 < want.i32;
               const bool same = v.u32 == want.u32;
               if (!same && less != max) want = v;
            }
            CHECK(nir_src_comp_as_uint(intr->src[1], c) == want.u32);
         }
      }
      CHECK(stores == 1);
      ralloc_free(s);
   }
   puts("PASS");
   return 0;
}
