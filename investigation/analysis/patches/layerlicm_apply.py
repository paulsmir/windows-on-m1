#!/usr/bin/env python3
"""layerlicm_apply.py <path to native-asahi-latency-schedule.py with VECLICM v2 applied>
LAYER-LICM (gap review 2026-12-04): the array-layer round / clamp / convert chain of a sample whose layer
coordinate is defined outside the innermost loop is emitted once before that loop. Backend only, NIR untouched,
default off (APPLE_AGX_LAYER_LICM=1), per-function keep rule. Every anchor must occur once."""
import sys

p = sys.argv[1]
s = open(p).read()


def once(old, new):
    global s
    if s.count(old) != 1:
        raise SystemExit(f'anchor occurs {s.count(old)} times: {old[:90]!r}')
    s = s.replace(old, new)


# 1. context fields and the target bit
once('''   unsigned windows_vec_hoisted_count;
} agx_context;
''', '''   unsigned windows_vec_hoisted_count;

   /* LAYER-LICM: the NIR instructions of the innermost loop being emitted
    * that form a loop-invariant array-layer chain (found in every compile,
    * a property of the NIR; emitted before the loop only with
    * AGX_WIN32_LAYER_HOIST), and how many such ALU instructions the
    * function has */
   const void *windows_layer_marks[96];
   unsigned windows_layer_mark_count;
   unsigned windows_layer_candidates;
} agx_context;
''')
once('''#define AGX_WIN32_VEC_STORE        0x8000u\'\'\'''',
     '''#define AGX_WIN32_VEC_STORE        0x8000u
/* LAYER-LICM: emit loop-invariant array-layer chains before their loop */
#define AGX_WIN32_LAYER_HOIST      0x10000u\'\'\'''')

# 2. declarations, switch, per-compile results
once('''FUNCTION = DIAG_CUT + ORDER_DECL + VEC_DECL + \'\'\'static unsigned''',
     '''# LAYER-LICM (gap review 2026-12-04; default OFF, APPLE_AGX_LAYER_LICM=1 exactly
# enables it under the keep rule in agx_win32_compile_function). GravityMark's
# lighting kernel and planet shader sample an array texture in their innermost
# shadow loops; the texture lowering emits round-to-even, clamp at zero,
# convert, clamp at the layer count and the 16-bit split beside every sample,
# on a layer coordinate that does not change inside the loop (4.9 and 6.1
# loop-invariant instructions per iteration; Apple's code has 1 to 2). With
# AGX_WIN32_LAYER_HOIST the chain is emitted once at the end of the block
# before the innermost loop. The clamp is moved, not dropped. NIR is not
# changed, so a compile without the bit is the standing compile.
LAYER_DECL = r\'\'\'/* LAYER-LICM: of the function compiled last, the ALU instructions of
 * loop-invariant array-layer chains (counted in every compile) and the
 * instructions inside loops after the whole back end */
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_layer_candidates;
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_loop_instrs;

/* Default off; exactly "1" enables. Read once. */
static bool
agx_win32_layer_licm_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_LAYER_LICM");
      on = env && env[0] == '1' && !env[1];
   }
   return on;
}

\'\'\'
FUNCTION = DIAG_CUT + ORDER_DECL + VEC_DECL + LAYER_DECL + \'\'\'static unsigned''')
once('''   agx_win32_fn_vec_candidates = ctx->windows_vec_candidates;
''', '''   agx_win32_fn_vec_candidates = ctx->windows_vec_candidates;
   agx_win32_fn_layer_candidates = ctx->windows_layer_candidates;
   /* LAYER-LICM keep rule: instructions inside loops (a loop runs from its
    * header block to the block that holds the back jump) */
   {
      unsigned depth = 0, in_loops = 0;
      agx_foreach_block(ctx, block) {
         bool back = false;
         unsigned n = 0;
         depth += block->loop_header;
         agx_foreach_instr_in_block(block, I) {
            n++;
            back |= I->op == AGX_OPCODE_JMP_EXEC_ANY;
         }
         if (depth)
            in_loops += n;
         if (back && depth)
            depth--;
      }
      agx_win32_fn_loop_instrs = in_loops;
   }
''')

# 3. the keep rule: after VECLICM, before RC122
once('''   const unsigned vec_candidates = agx_win32_fn_vec_candidates;
''', '''   const unsigned vec_candidates = agx_win32_fn_vec_candidates;
   /* LAYER-LICM: likewise counted from the NIR */
   const unsigned layer_candidates = agx_win32_fn_layer_candidates;
''')
once('''   /* RC122: the same variant with packed narrow allocations */
''', '''   /* LAYER-LICM (default off, APPLE_AGX_LAYER_LICM=1; functions with at
    * least one loop-invariant array-layer chain only): the variant chosen so
    * far (after the ladder, C-ORDER / C-ROW, O1 and VECLICM) again with the
    * chains emitted before their loops. As for VECLICM both sides are
    * compared as RC122 leaves them. Kept only with fewer instructions inside
    * loops, no more instructions in all, and no cost in threads, registers,
    * spills, fills or scratch. Order: C-ROW fixes the schedule, VECLICM the
    * store form, this the place of the layer chains, RC122 packs the result;
    * each step reads only the previous step's result. */
   if (layer_candidates && agx_win32_layer_licm_enabled()) {
      const unsigned layer_target = chosen_target | AGX_WIN32_LAYER_HOIST;
      const bool pack = agx_win32_ra_pack_enabled();
      unsigned lb = 0;
      binary->size = start;
      *out = before;
      agx_compile_function_nir(nir, impl, key, binary, out, chosen_target, &lb);
      struct agx2_stats plain_final = out->stats;
      unsigned plain_loop = agx_win32_fn_loop_instrs;
      if (pack) {
         binary->size = start;
         *out = before;
         agx_compile_function_nir(nir, impl, key, binary, out, chosen_target | AGX_WIN32_RA_PACK, &lb);
         if (agx_win32_pack_keeps(out, &chosen)) {
            plain_final = out->stats;
            plain_loop = agx_win32_fn_loop_instrs;
         }
      }
      binary->size = start;
      *out = before;
      const unsigned layer_offset = agx_compile_function_nir(nir, impl, key, binary, out, layer_target, &lb);
      const struct agx_shader_info layer = *out;
      const unsigned layer_waits = agx_win32_fn_waits;
      unsigned layer_loop = agx_win32_fn_loop_instrs;
      const unsigned layer_bytes = binary->size - start;
      void *layer_code = malloc(layer_bytes ? layer_bytes : 1);
      if (layer_code) {
         memcpy(layer_code, (uint8_t *)binary->data + start, layer_bytes);
         struct agx2_stats layer_final = layer.stats;
         if (pack) {
            binary->size = start;
            *out = before;
            agx_compile_function_nir(nir, impl, key, binary, out, layer_target | AGX_WIN32_RA_PACK, &lb);
            if (agx_win32_pack_keeps(out, &layer)) {
               layer_final = out->stats;
               layer_loop = agx_win32_fn_loop_instrs;
            }
         }
         if (layer_loop < plain_loop && layer_final.instrs <= plain_final.instrs &&
             layer_final.threads >= plain_final.threads && layer_final.gprs <= plain_final.gprs &&
             layer_final.spills <= plain_final.spills && layer_final.fills <= plain_final.fills &&
             layer_final.scratch <= plain_final.scratch && layer.scratch_size <= chosen.scratch_size &&
             layer.preamble_scratch_size <= chosen.preamble_scratch_size) {
            free(code);
            code = layer_code;
            bytes = layer_bytes;
            chosen_target = layer_target;
            chosen = layer;
            chosen_waits = layer_waits;
            offset = layer_offset;
         } else {
            free(layer_code);
         }
      }
   }

   /* RC122: the same variant with packed narrow allocations */
''')

# 4. the backend half
once('''VEC_STORE_ANCHOR = \'\'\'''', '''LAYER_SCAN = r\'\'\'/* LAYER-LICM (native-asahi-latency-schedule.py). Called when an innermost
 * loop is about to be emitted: marks the loop-invariant array-layer chains of
 * its body. A chain starts at an fround_even whose operand is defined outside
 * the loop (the texture lowering's first step for an array layer) and goes on
 * through fmax / fmin / f2u32 / umin / the 16-bit split / u2u32 while every
 * other operand is defined outside the loop, is a constant, or is a
 * load_preamble (a value fixed for the shader). Constants and load_preamble
 * that sit inside the loop and feed a marked instruction are marked with it. */
static bool
agx_win32_layer_marked(const agx_context *ctx, const nir_instr *instr)
{
   for (unsigned i = 0; i < ctx->windows_layer_mark_count; ++i) {
      if (ctx->windows_layer_marks[i] == instr)
         return true;
   }
   return false;
}

static bool
agx_win32_layer_chain_op(nir_op op)
{
   switch (op) {
   case nir_op_fmax:
   case nir_op_fmin:
   case nir_op_fmax_agx:
   case nir_op_fmin_agx:
   case nir_op_f2u32:
   case nir_op_umin:
   case nir_op_unpack_32_2x16_split_x:
   case nir_op_u2u16:
   case nir_op_u2u32:
      return true;
   default:
      return false;
   }
}

static void
agx_win32_layer_scan(agx_context *ctx, nir_loop *loop)
{
   ctx->windows_layer_mark_count = 0;
   if (ctx->is_preamble || ctx->windows_loop_depth > ARRAY_SIZE(ctx->windows_loop_pre))
      return;
   /* innermost loops only */
   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      for (nir_cf_node *n = block->cf_node.parent; n && n != &loop->cf_node; n = n->parent) {
         if (n->type == nir_cf_node_loop)
            return;
      }
   }
   unsigned alu = 0;
   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_alu)
            continue;
         nir_alu_instr *a = nir_instr_as_alu(instr);
         const bool seed = a->op == nir_op_fround_even;
         if (!seed && !agx_win32_layer_chain_op(a->op))
            continue;
         const nir_instr *extra[4];
         unsigned extras = 0;
         bool ok = true, chained = false;
         for (unsigned i = 0; ok && i < nir_op_infos[a->op].num_inputs; ++i) {
            nir_instr *src = nir_def_instr(a->src[i].src.ssa);
            if (agx_win32_layer_marked(ctx, src)) {
               chained = true;
            } else if (agx_win32_block_in_loop(src->block, loop)) {
               const bool fixed = src->type == nir_instr_type_load_const ||
                                  (src->type == nir_instr_type_intrinsic &&
                                   nir_instr_as_intrinsic(src)->intrinsic == nir_intrinsic_load_preamble);
               if (fixed && extras < ARRAY_SIZE(extra))
                  extra[extras++] = src;
               else
                  ok = false;
            }
         }
         if (!ok || (!seed && !chained) ||
             ctx->windows_layer_mark_count + extras + 1 > ARRAY_SIZE(ctx->windows_layer_marks))
            continue;
         for (unsigned i = 0; i < extras; ++i) {
            if (!agx_win32_layer_marked(ctx, extra[i]))
               ctx->windows_layer_marks[ctx->windows_layer_mark_count++] = extra[i];
         }
         ctx->windows_layer_marks[ctx->windows_layer_mark_count++] = instr;
         alu++;
      }
   }
   /* a lone fround_even with nothing after it is not a layer chain */
   if (alu < 2)
      ctx->windows_layer_mark_count = 0;
   else
      ctx->windows_layer_candidates += alu;
}

\'\'\'
VEC_STORE_ANCHOR = \'\'\'''')
once('''VEC_STORE + 'static void\\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)')
''', '''VEC_STORE + LAYER_SCAN + 'static void\\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)')
''')
once('''    text = once(text, VEC_LOOP_END_ANCHOR, VEC_LOOP_END)
''', '''    text = once(text, VEC_LOOP_END_ANCHOR, VEC_LOOP_END)
    text = once(text, LAYER_BLOCK_ANCHOR, LAYER_BLOCK)
    text = once(text, LAYER_LOOP_ANCHOR, LAYER_LOOP)
''')
once('''REMAT_PASS_ANCHOR = \'\'\'''', '''LAYER_BLOCK_ANCHOR = \'\'\'   nir_foreach_instr(instr, block) {
      agx_emit_instr(&_b, instr);
   }
\'\'\'
LAYER_BLOCK = \'\'\'   nir_foreach_instr(instr, block) {
      /* LAYER-LICM: a marked instruction of the innermost loop goes to the
       * end of the block before that loop (NIR order is kept there) */
      if ((ctx->windows_latency_target & AGX_WIN32_LAYER_HOIST) && ctx->windows_layer_mark_count &&
          ctx->windows_loop_depth && agx_win32_layer_marked(ctx, instr)) {
         agx_builder hoist = agx_init_builder(
            ctx, agx_after_block_logical(ctx->windows_loop_pre[ctx->windows_loop_depth - 1]));
         agx_emit_instr(&hoist, instr);
         continue;
      }
      agx_emit_instr(&_b, instr);
   }
\'\'\'
LAYER_LOOP_ANCHOR = \'\'\'   ctx->windows_loop_depth++;
\'\'\'
LAYER_LOOP = \'\'\'   ctx->windows_loop_depth++;
   agx_win32_layer_scan(ctx, nloop);
\'\'\'
REMAT_PASS_ANCHOR = \'\'\'''')
# the marks of an inner loop must not outlive it
once('''   ctx->after_block = ctx->break_block;
   ctx->windows_loop_depth--;
''', '''   ctx->after_block = ctx->break_block;
   ctx->windows_loop_depth--;
   ctx->windows_layer_mark_count = 0;
''')
open(p, 'w').write(s)
print('applied')
