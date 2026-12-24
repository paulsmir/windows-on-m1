/* EARLY-BREAK (tests/test_early_break.py): random loops with nests of early-out
 * tests, run by a small one-invocation NIR interpreter before and after the pass.
 * The trace of stores, in order, must not change for any invocation id.
 * Prints "EARLYBREAK seeds <n> changed <n> breaks-added <n> wrong <n>" and per
 * hand-written case "EARLYCASE <name> moved|kept same|WRONG". */
#include "compiler/nir/nir_constant_expressions.h"

__attribute__((weak)) bool
agx_win32_early_break(nir_shader *nir)
{
   return false;
}

#define EB_TRACE 4096
struct eb_run {
   nir_const_value *values; /* 4 per def */
   uint32_t x, trace[EB_TRACE];
   unsigned stores, steps;
   nir_block *pred;
   bool failed;
};
enum eb_flow { EB_NEXT, EB_BREAK, EB_CONTINUE };

static void
eb_block(struct eb_run *r, nir_block *block, enum eb_flow *flow)
{
   nir_const_value phis[64];
   unsigned n = 0;
   nir_foreach_phi(phi, block) {
      bool found = false;
      nir_foreach_phi_src(src, phi) {
         if (src->pred == r->pred) {
            phis[n] = r->values[src->src.ssa->index * 4];
            found = true;
         }
      }
      if (!found || ++n == 64) {
         r->failed = true;
         return;
      }
   }
   n = 0;
   nir_foreach_phi(phi, block)
      r->values[phi->def.index * 4] = phis[n++];

   nir_foreach_instr(instr, block) {
      nir_def *def = nir_instr_def(instr);
      nir_const_value *out = def ? &r->values[def->index * 4] : NULL;
      switch (instr->type) {
      case nir_instr_type_phi:
         break;
      case nir_instr_type_undef:
         memset(out, 0, 4 * sizeof(*out));
         break;
      case nir_instr_type_load_const:
         memcpy(out, nir_instr_as_load_const(instr)->value, def->num_components * sizeof(*out));
         break;
      case nir_instr_type_alu: {
         nir_alu_instr *alu = nir_instr_as_alu(instr);
         nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS], *srcs[NIR_ALU_MAX_INPUTS];
         unsigned bits = def->bit_size;
         for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i) {
            if (!nir_alu_type_get_type_size(nir_op_infos[alu->op].input_types[i]) &&
                !nir_alu_type_get_type_size(nir_op_infos[alu->op].output_type))
               bits = nir_src_bit_size(alu->src[i].src);
            else if (!nir_alu_type_get_type_size(nir_op_infos[alu->op].input_types[i]))
               bits = nir_src_bit_size(alu->src[i].src);
            for (unsigned c = 0; c < nir_ssa_alu_instr_src_components(alu, i); ++c)
               src[i][c] = r->values[alu->src[i].src.ssa->index * 4 + alu->src[i].swizzle[c]];
            srcs[i] = src[i];
         }
         nir_component_mask_t poison = 0;
         nir_eval_const_opcode(alu->op, out, &poison, def->num_components, bits, srcs, 0);
         break;
      }
      case nir_instr_type_jump:
         *flow = nir_instr_as_jump(instr)->type == nir_jump_break ? EB_BREAK : EB_CONTINUE;
         break;
      case nir_instr_type_intrinsic: {
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic == nir_intrinsic_load_global_invocation_id) {
            memset(out, 0, 4 * sizeof(*out));
            out[0].u32 = r->x;
         } else if (intr->intrinsic == nir_intrinsic_store_global && r->stores < EB_TRACE) {
            r->trace[r->stores++] = r->values[intr->src[0].ssa->index * 4].u32;
         } else {
            r->failed = true;
         }
         break;
      }
      case nir_instr_type_tex: { /* any function of its sources */
         nir_tex_instr *tex = nir_instr_as_tex(instr);
         uint32_t hash = 2166136261u;
         for (unsigned i = 0; i < tex->num_srcs; ++i) {
            for (unsigned c = 0; c < nir_src_num_components(tex->src[i].src); ++c)
               hash = (hash ^ r->values[tex->src[i].src.ssa->index * 4 + c].u32) * 16777619u;
         }
         memset(out, 0, 4 * sizeof(*out));
         for (unsigned c = 0; c < def->num_components; ++c)
            out[c].u32 = hash >> (8 + c);
         break;
      }
      default:
         r->failed = true;
      }
   }
   r->pred = block;
   r->failed |= ++r->steps > 100000;
}

static enum eb_flow
eb_list(struct eb_run *r, struct exec_list *list)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      enum eb_flow flow = EB_NEXT;
      if (r->failed)
         return EB_NEXT;
      if (node->type == nir_cf_node_block) {
         eb_block(r, nir_cf_node_as_block(node), &flow);
      } else if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         flow = eb_list(r, r->values[nif->condition.ssa->index * 4].b ? &nif->then_list : &nif->else_list);
      } else {
         while (!r->failed && eb_list(r, &nir_cf_node_as_loop(node)->body) != EB_BREAK)
            ;
      }
      if (flow != EB_NEXT)
         return flow;
   }
   return EB_NEXT;
}

/* Same stores in the same order for 64 invocations */
static bool
eb_same(nir_shader *a, nir_shader *b)
{
   nir_shader *nir[2] = {a, b};
   struct eb_run *r = calloc(2, sizeof(*r));
   bool same = true;
   for (unsigned i = 0; i < 2; ++i) {
      nir_index_ssa_defs(nir_shader_get_entrypoint(nir[i]));
      r[i].values = calloc(nir_shader_get_entrypoint(nir[i])->ssa_alloc * 4, sizeof(nir_const_value));
   }
   for (uint32_t x = 0; x < 64; ++x) {
      for (unsigned i = 0; i < 2; ++i) {
         r[i].x = x;
         r[i].stores = r[i].steps = 0;
         r[i].pred = NULL;
         eb_list(&r[i], &nir_shader_get_entrypoint(nir[i])->body);
         same &= !r[i].failed;
      }
      same &= r[0].stores == r[1].stores && !memcmp(r[0].trace, r[1].trace, r[0].stores * 4);
   }
   free(r[0].values);
   free(r[1].values);
   free(r);
   return same;
}

static unsigned
eb_breaks(nir_shader *nir)
{
   unsigned n = 0;
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_instr *last = nir_block_last_instr(block);
      n += last && last->type == nir_instr_type_jump && nir_instr_as_jump(last)->type == nir_jump_break;
   }
   return n;
}

struct eb_gen {
   nir_builder b;
   uint32_t seed;
   nir_def *x;
   nir_variable *i, *acc, *ok;
};

static unsigned
eb_rand(struct eb_gen *g, unsigned n)
{
   g->seed = g->seed * 1664525u + 1013904223u;
   return (g->seed >> 12) % n;
}

static void
eb_store(struct eb_gen *g, nir_def *value)
{
   nir_store_global(&g->b, value, nir_imm_int64(&g->b, 0x1000), .write_mask = 1, .align_mul = 4);
}

static nir_def *
eb_condition(struct eb_gen *g)
{
   nir_builder *b = &g->b;
   nir_def *v = nir_iadd(b, nir_imul_imm(b, g->x, 1 + 2 * eb_rand(g, 9)),
                         nir_imul_imm(b, nir_load_var(b, g->i), 1 + 2 * eb_rand(g, 5)));
   v = nir_iand_imm(b, nir_ushr_imm(b, v, eb_rand(g, 3)), 15);
   switch (eb_rand(g, 4)) {
   case 0:
      return nir_ine_imm(b, nir_iand_imm(b, v, 7), eb_rand(g, 8));
   case 1:
      return nir_ult_imm(b, v, 9 + eb_rand(g, 7));
   default: {
      /* 0 / 0 for one value in 16: every compare with it is false */
      nir_def *f = nir_u2f32(b, v), *zero = nir_imm_float(b, 0);
      f = nir_bcsel(b, nir_ieq_imm(b, v, eb_rand(g, 16)), nir_imm_float(b, NAN), f);
      nir_def *limit = nir_imm_float(b, 2.0f + eb_rand(g, 6));
      return eb_rand(g, 2) ? nir_fge(b, f, nir_fadd(b, zero, limit)) : nir_flt(b, f, nir_fmul_imm(b, limit, 2.0));
   }
   }
}

static void
eb_nest(struct eb_gen *g, unsigned depth, bool fail)
{
   nir_builder *b = &g->b;
   nir_def *cond = eb_condition(g);
   const bool flipped = eb_rand(g, 3) == 0, odd = eb_rand(g, 6) == 0;
   nir_push_if(b, cond); /* no inot of a float compare: nir_opt_algebraic would relax its NaN by itself */
   for (unsigned side = 0; side < 2; ++side) {
      if (side)
         nir_push_else(b, NULL);
      if (side == !flipped) {
         nir_store_var(b, g->ok, nir_imm_bool(b, fail), 1);
         if (odd) /* a side that is not empty */
            eb_store(g, nir_imm_int(b, 77));
         continue;
      }
      if (eb_rand(g, 2)) {
         nir_store_var(b, g->acc, nir_iadd_imm(b, nir_load_var(b, g->acc), 1 + eb_rand(g, 9)), 1);
         eb_store(g, nir_load_var(b, g->acc));
      }
      if (depth)
         eb_nest(g, depth - 1, fail);
      else
         nir_store_var(b, g->ok, eb_condition(g), 1);
   }
   nir_pop_if(b, NULL);
}

static nir_shader *
eb_shader(uint32_t seed)
{
   struct eb_gen gen = {.seed = seed * 7919 + 1}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "early-break");
   nir_builder *b = &g->b;
   g->x = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
   g->i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
   g->acc = nir_local_variable_create(b->impl, glsl_uint_type(), "acc");
   g->ok = nir_local_variable_create(b->impl, glsl_bool_type(), "ok");
   nir_store_var(b, g->i, nir_imm_int(b, 0), 1);
   nir_store_var(b, g->acc, g->x, 1);
   nir_store_var(b, g->ok, nir_imm_false(b), 1);
   const bool outer = eb_rand(g, 4) == 0;
   if (outer)
      nir_push_loop(b);
   nir_push_loop(b);
   for (unsigned chain = 1 + eb_rand(g, 3); chain; --chain) {
      const bool fail = eb_rand(g, 2), leave = eb_rand(g, 5) ? fail : !fail;
      eb_nest(g, eb_rand(g, 4), fail);
      const unsigned between = eb_rand(g, 6);
      if (between == 0) /* seen by every invocation, before the break */
         eb_store(g, nir_iadd_imm(b, nir_load_var(b, g->acc), 1000));
      if (between == 1) /* arithmetic whose result leaves the loop */
         nir_store_var(b, g->acc, nir_imul_imm(b, nir_load_var(b, g->acc), 3), 1);
      nir_def *ok = nir_load_var(b, g->ok);
      nir_break_if(b, leave ? ok : nir_inot(b, ok));
      if (eb_rand(g, 2))
         eb_store(g, nir_iadd(b, nir_load_var(b, g->i), nir_load_var(b, g->acc)));
   }
   nir_store_var(b, g->i, nir_iadd_imm(b, nir_load_var(b, g->i), 1), 1);
   nir_break_if(b, nir_uge_imm(b, nir_load_var(b, g->i), 6));
   nir_pop_loop(b, NULL);
   if (outer) {
      eb_store(g, nir_load_var(b, g->acc));
      nir_store_var(b, g->i, nir_iadd_imm(b, nir_load_var(b, g->i), 2), 1);
      nir_break_if(b, nir_uge_imm(b, nir_load_var(b, g->i), 12));
      nir_pop_loop(b, NULL);
   }
   eb_store(g, nir_load_var(b, g->acc));
   eb_store(g, nir_load_var(b, g->i));
   eb_store(g, nir_b2i32(b, nir_load_var(b, g->ok)));
   nir_lower_vars_to_ssa(b->shader);
   for (unsigned i = 0; i < 3; ++i) {
      nir_opt_copy_prop(b->shader);
      nir_opt_constant_folding(b->shader);
      nir_opt_remove_phis(b->shader);
      nir_opt_dce(b->shader);
   }
   return b->shader;
}

/* hand-written: one loop, one test, one break */
enum { EB_PLAIN, EB_THEN_SIDE, EB_NO_BREAK, EB_STORE_BEHIND, EB_FULL_SIDE, EB_USED_AFTER, EB_BALLOT, EB_CASES };
static const char *const eb_names[] = {"plain", "then-side", "false-stays", "store-behind", "side-not-empty",
                                       "sum-used-after", "ballot-behind"};

static nir_shader *
eb_case(unsigned c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "early-break");
   nir_def *x = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *at = nir_imm_int64(&b, 0x1000);
   nir_def *no = nir_imm_false(&b);
   nir_variable *i = nir_local_variable_create(b.impl, glsl_uint_type(), "i");
   nir_variable *after = nir_local_variable_create(b.impl, glsl_uint_type(), "after");
   nir_store_var(&b, i, x, 1);
   nir_store_var(&b, after, x, 1);
   nir_push_loop(&b);
   nir_def *n = nir_load_var(&b, i), *test = nir_ult_imm(&b, n, 40);
   nir_push_if(&b, c == EB_THEN_SIDE ? nir_uge_imm(&b, n, 40) : test);
   if (c == EB_THEN_SIDE)
      nir_push_else(&b, NULL);
   nir_store_global(&b, n, at, .write_mask = 1, .align_mul = 4);
   nir_def *more = nir_ine_imm(&b, nir_iand_imm(&b, n, 3), 3);
   if (c != EB_THEN_SIDE)
      nir_push_else(&b, NULL);
   if (c == EB_FULL_SIDE)
      nir_store_global(&b, nir_imm_int(&b, 7), at, .write_mask = 1, .align_mul = 4);
   nir_pop_if(&b, NULL);
   nir_def *ok = c == EB_THEN_SIDE ? nir_if_phi(&b, no, more) : nir_if_phi(&b, more, no);
   if (c == EB_STORE_BEHIND)
      nir_store_global(&b, nir_iadd_imm(&b, n, 500), at, .write_mask = 1, .align_mul = 4);
   if (c == EB_USED_AFTER)
      nir_store_var(&b, after, nir_imul_imm(&b, n, 5), 1);
   if (c == EB_BALLOT)
      nir_store_var(&b, after, nir_channel(&b, nir_ballot(&b, 1, 32, nir_ine_imm(&b, n, 2)), 0), 1);
   nir_break_if(&b, c == EB_NO_BREAK ? ok : nir_inot(&b, ok));
   nir_store_var(&b, i, nir_iadd_imm(&b, n, 1), 1);
   nir_break_if(&b, nir_uge_imm(&b, n, 60));
   nir_pop_loop(&b, NULL);
   nir_store_global(&b, nir_load_var(&b, after), at, .write_mask = 1, .align_mul = 4);
   nir_store_global(&b, nir_load_var(&b, i), at, .write_mask = 1, .align_mul = 4);
   nir_lower_vars_to_ssa(b.shader);
   nir_opt_dce(b.shader);
   return b.shader;
}

static void
eb_algebraic(nir_shader *nir)
{
   for (unsigned i = 0; i < 4; ++i) {
      nir_opt_algebraic(nir);
      nir_opt_constant_folding(nir);
      nir_opt_copy_prop(nir);
      nir_opt_dce(nir);
   }
}

static int
selftest_early_break(void)
{
   for (unsigned c = 0; c < EB_CASES; ++c) {
      nir_shader *old = eb_case(c), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "early-break case");
      const bool moved = agx_win32_early_break(new);
      nir_validate_shader(new, "early-break case after");
      const bool same = c == EB_BALLOT ? !moved : eb_same(old, new);
      printf("EARLYCASE %s %s %s\n", eb_names[c], moved ? "moved" : "kept", same ? "same" : "WRONG");
      ralloc_free(old);
      ralloc_free(new);
   }
   unsigned changed = 0, added = 0, wrong = 0, wrong_before = 0, seeds = 3000;
   for (unsigned seed = 0; seed < seeds; ++seed) {
      nir_shader *old = eb_shader(seed), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "early-break random");
      const unsigned before = eb_breaks(old);
      const bool moved = agx_win32_early_break(new);
      nir_validate_shader(new, "early-break random after");
      changed += moved;
      added += eb_breaks(new) - before;
      bool same = eb_same(old, new);
      if (moved) {
         /* what the compiler runs next, on both: a NaN must keep its answer */
         wrong_before += !same;
         eb_algebraic(new);
         const bool alone = eb_same(old, new);
         eb_algebraic(old);
         same &= alone || eb_same(old, new);
      }
      if (!same) {
         if (!wrong++)
            printf("EARLYBREAK first wrong seed %u\n", seed);
      }
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("EARLYBREAK seeds %u changed %u breaks-added %u wrong %u before-algebraic %u\n", seeds, changed, added, wrong, wrong_before);
   return 0;
}
