#!/usr/bin/env python3
"""veclicm_v2_apply.py <path to native-asahi-latency-schedule.py>
VECLICM v2 (gap review 2026-12-04): backend-only, under the per-function keep rule, default on,
kill switch APPLE_AGX_VEC_LICM=0. Edits the projection script in place; every anchor must occur once."""
import sys

p = sys.argv[1]
s = open(p).read()


def once(old, new):
    global s
    if s.count(old) != 1:
        raise SystemExit(f'anchor occurs {s.count(old)} times: {old[:90]!r}')
    s = s.replace(old, new)


# 1. context fields and the target bit (agx_compiler.h projection)
once('''   unsigned windows_row_candidates;
} agx_context;
''', '''   unsigned windows_row_candidates;

   /* VECLICM: the agx blocks before the loops being emitted (innermost
    * last), the stores whose vector could be built there (counted in every
    * compile, a property of the NIR) and the vectors built there by this
    * compile (AGX_WIN32_VEC_STORE only) */
   agx_block *windows_loop_pre[8];
   unsigned windows_loop_depth;
   unsigned windows_vec_candidates;
   struct {
      const void *def, *loop;
      agx_index vec;
   } windows_vec_hoisted[16];
   unsigned windows_vec_hoisted_count;
} agx_context;
''')
once('''#define AGX_WIN32_SCHED_ROW_PROBE  0x4000u\'\'\'''',
     '''#define AGX_WIN32_SCHED_ROW_PROBE  0x4000u
/* VECLICM: a store in a loop takes a vector built once before the loop */
#define AGX_WIN32_VEC_STORE        0x8000u\'\'\'''')

# 2. the function-level declarations and the candidate count of a compile
once('''FUNCTION = DIAG_CUT + ORDER_DECL + \'\'\'static unsigned''',
     '''# VECLICM (gap review 2026-12-04; default on under the keep rule in
# agx_win32_compile_function, APPLE_AGX_VEC_LICM=0 exactly = kill switch).
# GravityMark's k48 / k49 store nine vec4 records per loop iteration, seven of
# them a vecN of scalars defined before the loop. Asahi's agx_emit_store
# rebuilds the stored vector from its channels at the store
# (agx_recollect_vector); the channels stay live across the back edge, so the
# allocator cannot give the collect their registers and lowers it to four
# moves per store per iteration. With AGX_WIN32_VEC_STORE such a store takes
# a collect emitted once at the end of the block before its innermost loop.
# NIR is not changed, so a compile without the bit is the standing compile.
VEC_DECL = r\'\'\'/* VECLICM: stores of the function compiled last whose vector could be built
 * before their loop (agx_win32_store_vector counts them in every compile) */
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_vec_candidates;

/* Default on; exactly "0" is the production kill switch. Read once. */
static bool
agx_win32_vec_licm_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_VEC_LICM");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

\'\'\'
FUNCTION = DIAG_CUT + ORDER_DECL + VEC_DECL + \'\'\'static unsigned''')
once('''   agx_win32_fn_row_candidates = ctx->windows_row_candidates;
''', '''   agx_win32_fn_row_candidates = ctx->windows_row_candidates;
   agx_win32_fn_vec_candidates = ctx->windows_vec_candidates;
''')

# 3. the keep rule: after C-ROW's decision (and O1), compared after RC122
once('''   unsigned chosen_waits = agx_win32_fn_waits; /* C-ORDER: raw waits of the kept compile */
''', '''   unsigned chosen_waits = agx_win32_fn_waits; /* C-ORDER: raw waits of the kept compile */
   /* VECLICM: counted at emit time from the NIR, the same in every variant */
   const unsigned vec_candidates = agx_win32_fn_vec_candidates;
''')
once('''   /* RC122: the same variant with packed narrow allocations */
''', '''   /* VECLICM (default on, APPLE_AGX_VEC_LICM=0 kills it; compute functions
    * with at least one candidate store only): the variant chosen so far
    * (after the ladder, C-ORDER / C-ROW and O1) again with the stored
    * vectors built before their loops. RC122 packs whatever is chosen below,
    * so both sides are compared as they end up after it. Kept only with
    * fewer instructions and no cost in threads, registers, spills, fills or
    * scratch. Order of the three rules: C-ROW decides the schedule first,
    * this decides the store form on that schedule, RC122 packs the result;
    * each step reads only the previous step's result, so the outcome is a
    * function of the NIR and the switches alone. */
   if (nir->info.stage == MESA_SHADER_COMPUTE && vec_candidates && agx_win32_vec_licm_enabled()) {
      const unsigned vec_target = chosen_target | AGX_WIN32_VEC_STORE;
      const bool pack = agx_win32_ra_pack_enabled();
      struct agx2_stats plain_final = chosen.stats;
      unsigned vb = 0;
      if (pack) {
         binary->size = start;
         *out = before;
         agx_compile_function_nir(nir, impl, key, binary, out, chosen_target | AGX_WIN32_RA_PACK, &vb);
         if (agx_win32_pack_keeps(out, &chosen))
            plain_final = out->stats;
      }
      binary->size = start;
      *out = before;
      const unsigned vec_offset = agx_compile_function_nir(nir, impl, key, binary, out, vec_target, &vb);
      const struct agx_shader_info vec = *out;
      const unsigned vec_bytes = binary->size - start;
      void *vec_code = malloc(vec_bytes ? vec_bytes : 1);
      if (vec_code) {
         memcpy(vec_code, (uint8_t *)binary->data + start, vec_bytes);
         struct agx2_stats vec_final = vec.stats;
         if (pack) {
            binary->size = start;
            *out = before;
            agx_compile_function_nir(nir, impl, key, binary, out, vec_target | AGX_WIN32_RA_PACK, &vb);
            if (agx_win32_pack_keeps(out, &vec))
               vec_final = out->stats;
         }
         if (vec_final.instrs < plain_final.instrs && vec_final.threads >= plain_final.threads &&
             vec_final.gprs <= plain_final.gprs && vec_final.spills <= plain_final.spills &&
             vec_final.fills <= plain_final.fills && vec_final.scratch <= plain_final.scratch &&
             vec.scratch_size <= chosen.scratch_size &&
             vec.preamble_scratch_size <= chosen.preamble_scratch_size) {
            free(code);
            code = vec_code;
            bytes = vec_bytes;
            chosen_target = vec_target;
            chosen = vec;
            offset = vec_offset;
         } else {
            free(vec_code);
         }
      }
   }

   /* RC122: the same variant with packed narrow allocations */
''')

# 4. the backend half (agx_compile.c projection)
once('''REMAT_PASS_ANCHOR = \'\'\'''', '''VEC_STORE = r\'\'\'/* VECLICM (native-asahi-latency-schedule.py): the innermost NIR loop of a block */
static nir_loop *
agx_win32_block_loop(nir_block *block)
{
   for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent) {
      if (n->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(n);
   }
   return NULL;
}

static bool
agx_win32_block_in_loop(nir_block *block, nir_loop *loop)
{
   for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent) {
      if (n == &loop->cf_node)
         return true;
   }
   return false;
}

/* The value of a device store. Asahi rebuilds it from its channels at the
 * store. A candidate is a store in a loop whose value is a 32-bit vecN of
 * channels that are constants or defined outside that loop and not read by
 * anything else inside it: its vector can be built once at the end of the
 * block before the loop (the channels dominate that block, a collect is
 * pure). Candidates are counted in every compile; only a compile with
 * AGX_WIN32_VEC_STORE builds the vector there. */
static agx_index
agx_win32_store_vector(agx_builder *b, nir_intrinsic_instr *instr)
{
   agx_context *ctx = b->shader;
   nir_def *value = instr->src[0].ssa;
   nir_instr *def = nir_def_instr(value);
   nir_loop *loop = agx_win32_block_loop(instr->instr.block);
   if (!loop || ctx->stage != MESA_SHADER_COMPUTE || ctx->is_preamble || !ctx->windows_loop_depth ||
       ctx->windows_loop_depth > ARRAY_SIZE(ctx->windows_loop_pre) || def->type != nir_instr_type_alu ||
       !nir_op_is_vec(nir_instr_as_alu(def)->op) || value->bit_size != 32 || value->num_components > 4)
      return agx_recollect_vector(b, instr->src[0]);

   nir_alu_instr *vec = nir_instr_as_alu(def);
   const unsigned nr = value->num_components;
   for (unsigned c = 0; c < nr; ++c) {
      nir_def *channel = vec->src[c].src.ssa;
      nir_instr *ci = nir_def_instr(channel);
      if (ci->type == nir_instr_type_load_const)
         continue;
      if (agx_win32_block_in_loop(ci->block, loop))
         return agx_recollect_vector(b, instr->src[0]);
      nir_foreach_use_including_if(use, channel) {
         if (nir_src_is_if(use))
            return agx_recollect_vector(b, instr->src[0]);
         nir_instr *user = nir_src_use_instr(use);
         if (user != def && agx_win32_block_in_loop(user->block, loop))
            return agx_recollect_vector(b, instr->src[0]);
      }
   }
   for (unsigned i = 0; i < ctx->windows_vec_hoisted_count; ++i) {
      if (ctx->windows_vec_hoisted[i].def == value && ctx->windows_vec_hoisted[i].loop == loop)
         return ctx->windows_vec_hoisted[i].vec;
   }
   if (ctx->windows_vec_hoisted_count == ARRAY_SIZE(ctx->windows_vec_hoisted))
      return agx_recollect_vector(b, instr->src[0]);
   ctx->windows_vec_candidates++;
   if (!(ctx->windows_latency_target & AGX_WIN32_VEC_STORE))
      return agx_recollect_vector(b, instr->src[0]);

   agx_block *pre = ctx->windows_loop_pre[ctx->windows_loop_depth - 1];
   agx_builder pb = agx_init_builder(ctx, agx_after_block_logical(pre));
   agx_index comps[4];
   for (unsigned c = 0; c < nr; ++c) {
      nir_def *channel = vec->src[c].src.ssa;
      if (nir_def_instr(channel)->type == nir_instr_type_load_const)
         comps[c] = agx_mov_imm(&pb, 32, nir_src_comp_as_uint(vec->src[c].src, vec->src[c].swizzle[0]));
      else
         comps[c] = agx_extract_nir_src(&pb, vec->src[c].src, vec->src[c].swizzle[0]);
   }
   agx_index built = agx_emit_collect(&pb, nr, comps);
   ctx->windows_vec_hoisted[ctx->windows_vec_hoisted_count].def = value;
   ctx->windows_vec_hoisted[ctx->windows_vec_hoisted_count].loop = loop;
   ctx->windows_vec_hoisted[ctx->windows_vec_hoisted_count++].vec = built;
   return built;
}

\'\'\'
VEC_STORE_ANCHOR = \'\'\'   agx_device_store(b, agx_recollect_vector(b, instr->src[0]), addr, offset,\'\'\'
VEC_STORE_CALL = \'\'\'   agx_device_store(b, agx_win32_store_vector(b, instr), addr, offset,\'\'\'
VEC_LOOP_ANCHOR = \'\'\'   agx_block *popped_break = ctx->break_block;
\'\'\'
VEC_LOOP = \'\'\'   agx_block *popped_break = ctx->break_block;
   /* VECLICM: the block before this loop */
   if (ctx->windows_loop_depth < ARRAY_SIZE(ctx->windows_loop_pre))
      ctx->windows_loop_pre[ctx->windows_loop_depth] = ctx->current_block;
   ctx->windows_loop_depth++;
\'\'\'
VEC_LOOP_END_ANCHOR = \'\'\'   /* Pop off */
   ctx->after_block = ctx->break_block;
\'\'\'
VEC_LOOP_END = \'\'\'   /* Pop off */
   ctx->after_block = ctx->break_block;
   ctx->windows_loop_depth--;
\'\'\'
REMAT_PASS_ANCHOR = \'\'\'''')
once('''    text = once(text, REMAT_PASS_ANCHOR, REMAT_PASS)
''', '''    text = once(text, REMAT_PASS_ANCHOR, REMAT_PASS)
    text = once(text, 'static void\\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)',
                VEC_STORE + 'static void\\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)')
    text = once(text, VEC_STORE_ANCHOR, VEC_STORE_CALL)
    text = once(text, VEC_LOOP_ANCHOR, VEC_LOOP)
    text = once(text, VEC_LOOP_END_ANCHOR, VEC_LOOP_END)
''')
open(p, 'w').write(s)
print('applied')
