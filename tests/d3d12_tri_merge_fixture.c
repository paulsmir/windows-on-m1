/* TRI-MERGE (test_d3d12_tri_merge.py): small pixel shaders through the Asahi
 * compiler, prolog, epilog and agx_fast_link, then the decision of
 * winsys/agx_win32_tri_merge.h on the linked word. One line per case:
 * CASE <name> samples <n> counted <0|1> main <bit> mark <0|1> prolog <bit>
 *      epilog <bit> mask <writes sample mask> code <fnv of all three parts>
 *      off <word> on <word> <outcome> */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agx_abi.h"
#include "agx_compile.h"
#include "agx_device.h"
#include "agx_linker.h"
#include "agx_nir.h"
#include "agx_pack.h"
#include "agx_scratch.h"
#include "agx_tilebuffer.h"
#include "nir.h"
#include "nir_builder.h"
#include "agx_win32_tri_merge.h"

void (*AgxWin32TriMergeHook)(const uint32_t *values, unsigned count);
static uint32_t hook_values[3];
static unsigned hook_calls;
static void hook(const uint32_t *values, unsigned count)
{
   assert(count == 3);
   memcpy(hook_values, values, sizeof(hook_values));
   ++hook_calls;
}

/* agx_linker.c's only library needs */
static union { uint64_t align; uint8_t code[1 << 20]; } storage;
static struct agx_va storage_va = {.addr = 0x1100000000ull};
static struct agx_bo storage_bo;
struct agx_bo *agx_bo_create(struct agx_device *dev, size_t size, unsigned align,
                             enum agx_bo_flags flags, const char *label)
{
   assert(size <= sizeof(storage));
   storage_bo._map = storage.code;
   storage_bo.va = &storage_va;
   return &storage_bo;
}
uint32_t agx_scratch_get_bucket(uint32_t dwords) { return 1; }

static nir_def *coords(nir_builder *b)
{
   return nir_fmul_imm(b, nir_u2f32(b, nir_load_pixel_coord(b)), 1.0 / 64.0);
}

static nir_def *sample(nir_builder *b, nir_texop op, nir_def *uv)
{
   const bool extra = op == nir_texop_txb || op == nir_texop_txl;
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, extra ? 2 : 1);
   tex->op = op;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->coord_components = 2;
   tex->dest_type = nir_type_float32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, uv);
   if (extra)
      tex->src[1] = nir_tex_src_for_ssa(op == nir_texop_txb ? nir_tex_src_bias : nir_tex_src_lod,
                                        nir_imm_float(b, 1.0f));
   nir_def_init(&tex->instr, &tex->def, op == nir_texop_lod ? 2 : 4, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return nir_channel(b, &tex->def, 0);
}

static nir_shader *pixel_shader(const char *name)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, &agx_nir_options, "tri-merge");
   b.shader->info.internal = false;
   b.shader->info.io_lowered = true;
   BITSET_SET(b.shader->info.textures_used, 0);
   BITSET_SET(b.shader->info.samplers_used, 0);
   nir_def *uv = coords(&b), *x = nir_channel(&b, uv, 0), *v = nir_imm_float(&b, 0.0f);
#define HAS(what) (strstr(name, what) != NULL)
   if (HAS("plain")) v = nir_fadd(&b, v, x);
   if (HAS("tex")) v = nir_fadd(&b, v, sample(&b, nir_texop_tex, uv));
   if (HAS("bias")) v = nir_fadd(&b, v, sample(&b, nir_texop_txb, uv));
   if (HAS("level")) v = nir_fadd(&b, v, sample(&b, nir_texop_txl, uv));
   if (HAS("gather")) v = nir_fadd(&b, v, sample(&b, nir_texop_tg4, uv));
   if (HAS("query")) v = nir_fadd(&b, v, sample(&b, nir_texop_lod, uv));
   if (HAS("ddx")) v = nir_fadd(&b, v, nir_ddx(&b, nir_fmul(&b, x, x)));
   if (HAS("ddy_fine")) v = nir_fadd(&b, v, nir_ddy_fine(&b, nir_fmul(&b, x, x)));
   if (HAS("swap")) v = nir_fadd(&b, v, nir_quad_swap_horizontal(&b, x));
   if (HAS("vote")) v = nir_fadd(&b, v, nir_b2f32(&b, nir_quad_vote_any(&b, 1, nir_flt_imm(&b, x, 0.5))));
   if (HAS("wave")) v = nir_fadd(&b, v, nir_reduce(&b, x, .reduction_op = nir_op_fadd));
   if (HAS("write")) nir_store_global(&b, x, nir_imm_int64(&b, 0x1500000000ll), .align_mul = 4);
   if (HAS("discard")) {
      nir_demote_if(&b, nir_flt_imm(&b, v, 0.25));
      b.shader->info.fs.uses_discard = true;
   }
   nir_store_output(&b, nir_vec4(&b, v, x, v, nir_imm_float(&b, 0.5f)), nir_imm_int(&b, 0),
                    .io_semantics.location = FRAG_RESULT_DATA0, .src_type = nir_type_float32);
   if (HAS("depth")) {
      nir_store_output(&b, x, nir_imm_int(&b, 0), .io_semantics.location = FRAG_RESULT_DEPTH,
                       .src_type = nir_type_float32);
      b.shader->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DEPTH);
   }
   nir_shader_gather_info(b.shader, b.impl);
   /* agx_state.c agx_shader_initialize serializes after these */
   if (HAS("persample")) b.shader->info.fs.uses_sample_shading = true;
   if (HAS("fullquads")) b.shader->info.fs.require_full_quads = true;
   if (HAS("quadderiv")) b.shader->info.fs.quad_derivatives = true;
   NIR_PASS(_, b.shader, nir_lower_tex, &(nir_lower_tex_options){.lower_index_to_offset = true});
   NIR_PASS(_, b.shader, agx_nir_lower_texture);
   agx_preprocess_nir(b.shader);
   return b.shader;
}

static bool stat_address(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_stat_query_address_poly)
      return false;
   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_load_preamble(b, 1, 64, .base = AGX_ABI_FUNI_ROOT));
   return true;
}

static uint32_t fnv(uint32_t h, const struct agx_shader_part *p)
{
   for (unsigned i = 0; i < p->info.main_size; ++i)
      h = (h ^ ((const uint8_t *)p->binary)[p->info.main_offset + i]) * 16777619u;
   return h;
}

/* agx_compile_variant, then agx_build_meta_shader_internal twice */
static void run(const char *name, unsigned samples, bool counted, unsigned stage_mask)
{
   struct agx_shader_part main = {0}, prolog = {0}, epilog = {0};
   struct agx_fs_epilog_link_info link = {0};
   nir_shader *nir = pixel_shader(name);
   NIR_PASS(_, nir, agx_nir_lower_discard_zs_emit);
   NIR_PASS(_, nir, agx_nir_lower_fs_output_to_epilog, &link);
   if (nir->info.fs.uses_sample_shading) {
      nir_builder b = nir_builder_at(nir_after_impl(nir_shader_get_entrypoint(nir)));
      nir_export_agx(&b, nir_load_exported_agx(&b, 1, 16, .base = AGX_ABI_FIN_SAMPLE_MASK),
                     .base = AGX_ABI_FOUT_SAMPLE_MASK);
      NIR_PASS(_, nir, agx_nir_lower_to_per_sample);
   }
   NIR_PASS(_, nir, agx_nir_lower_sample_mask);
   NIR_PASS(_, nir, agx_nir_lower_fs_active_samples_to_register);
   NIR_PASS(_, nir, agx_nir_lower_interpolation);
   /* two uniforms of the driver: "the epilog discards" and "depth never" */
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic) continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_load_shader_part_tests_zs_agx &&
             intr->intrinsic != nir_intrinsic_load_depth_never_agx) continue;
         nir_builder b = nir_builder_at(nir_before_instr(instr));
         nir_def_replace(&intr->def, nir_load_preamble(&b, 1, 16, .base = 20));
      }
   }
   struct agx_shader_key key = {.dev = {.needs_g13x_coherency = U_TRISTATE_NO}, .has_scratch = true,
                                .promote_constants = true, .reserved_preamble = 64, .no_stop = true};
   key.fs.inside_sample_loop = nir->info.fs.uses_sample_shading;
   agx_compile_shader_nir(nir, &key, &main);

   struct agx_shader_key part_key = {.dev = {.needs_g13x_coherency = U_TRISTATE_NO}, .promote_constants = true,
                                     .no_stop = true, .secondary = true};
   struct agx_fs_prolog_key pk = {.api_sample_mask = (stage_mask & 1) ? 0x1 : 0xff, .statistics = counted,
                                  .run_zs_tests = stage_mask & 1};
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "meta");
   agx_nir_fs_prolog(&b, &pk);
   NIR_PASS(_, b.shader, nir_shader_intrinsics_pass, stat_address, nir_metadata_control_flow, NULL);
   agx_compile_shader_nir(b.shader, &part_key, &prolog);

   struct agx_fs_epilog_key ek = {.link = link, .nr_samples = samples};
   for (unsigned i = 0; i < 8; ++i) ek.remap[i] = i;
   ek.rt_formats[0] = PIPE_FORMAT_R16G16B16A16_FLOAT;
   ek.blend.rt[0].colormask = PIPE_MASK_RGBA;
   ek.blend.alpha_to_coverage = (stage_mask & 2) != 0;
   /* source over, as the planet: the program reads the target */
   ek.blend.rt[0].mode = agx_pack_blend_standard(PIPE_BLEND_ADD, PIPE_BLENDFACTOR_SRC_ALPHA, PIPE_BLENDFACTOR_INV_SRC_ALPHA,
                                                 PIPE_BLEND_ADD, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_INV_SRC_ALPHA);
   nir_builder e = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "meta");
   agx_nir_fs_epilog(&e, &ek);
   agx_preprocess_nir(e.shader);
   NIR_PASS(_, e.shader, agx_nir_lower_texture);
   part_key.no_stop = link.sample_shading;
   part_key.fs.inside_sample_loop = link.sample_shading;
   agx_compile_shader_nir(e.shader, &part_key, &epilog);

   uint32_t words[2], outcome = 0;
   for (unsigned mode = 0; mode < 2; ++mode) {
      static struct agx_device dev = {.shader_base = 0x1100000000ull};
      struct agx_linked_shader linked = {0};
      agx_fast_link(&linked, &dev, true, &main, &prolog, &epilog, link.sample_shading ? samples : 0);
      if (mode) {
         const unsigned calls = hook_calls;
         agx_win32_tri_merge_link(&linked, &main.info, &prolog.info, &epilog.info, counted, samples);
         assert(hook_calls == calls + 1 && hook_values[1] == counted && hook_values[2] == main.info.main_size);
         outcome = hook_values[0];
      }
      words[mode] = linked.fragment_control.opaque[0];
   }
   printf("CASE %s samples %u counted %u main %u mark %u prolog %u epilog %u mask %u code %08x off %08x on %08x %u\n",
          name, samples, counted, main.info.disable_tri_merging, main.info.workgroup_size[0] == AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY,
          prolog.info.disable_tri_merging, epilog.info.disable_tri_merging,
          main.info.writes_sample_mask || prolog.info.writes_sample_mask || epilog.info.writes_sample_mask,
          fnv(fnv(fnv(2166136261u, &main), &prolog), &epilog), words[0], words[1], outcome);
   free(main.binary); free(prolog.binary); free(epilog.binary);
   ralloc_free(nir); ralloc_free(b.shader); ralloc_free(e.shader);
}

int main(int argc, char **argv)
{
   if (argc > 1 && !strcmp(argv[1], "mode")) {
      printf("%u\n", agx_win32_tri_merge_mode());
      return 0;
   }
   glsl_type_singleton_init_or_ref();
   AgxWin32TriMergeHook = hook;
   struct agx_fragment_control_packed bit, none;
   agx_pack(&bit, FRAGMENT_CONTROL, cfg) { cfg.disable_tri_merging = true; }
   agx_pack(&none, FRAGMENT_CONTROL, cfg) { }
   assert((bit.opaque[0] ^ none.opaque[0]) == AGX_WIN32_TRI_MERGE_DISABLE_BIT);
   /* argv: name samples counted parts (1: API sample mask in the prolog, 2: alpha to coverage) */
   for (int a = 1; a + 3 < argc; a += 4)
      run(argv[a], atoi(argv[a + 1]), atoi(argv[a + 2]), atoi(argv[a + 3]));
   glsl_type_singleton_decref();
   return 0;
}
