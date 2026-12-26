/* NEST-IF (tests/test_nest_if.py): random programs with nests of early-out tests and ifs behind them, run by the
 * one-invocation interpreter of agx_early_break_selftest.h before and after the pass. The trace of stores, in order, must
 * not change for any invocation id.
 * Prints "NESTCASE <name> <ifs moved> same|WRONG" and "NESTIF seeds <n> changed <n> moved <n> wrong <n> before-algebraic <n>". */

__attribute__((weak)) bool
agx_win32_nest_if(nir_shader *nir)
{
   return false;
}

/* An if on ok with work in it, the way inlined code leaves it */
static void
ni_second(struct eb_gen *g, unsigned depth, bool loop)
{
   nir_builder *b = &g->b;
   const bool fail = eb_rand(g, 2), wrong = eb_rand(g, 5) == 0;
   eb_nest(g, eb_rand(g, 4), fail);
   const unsigned between = eb_rand(g, 8);
   if (between == 0) /* every invocation stores before the second if */
      eb_store(g, nir_iadd_imm(b, nir_load_var(b, g->acc), 1000));
   if (between == 1) /* arithmetic that is read behind it */
      nir_store_var(b, g->acc, nir_imul_imm(b, nir_load_var(b, g->acc), 3), 1);
   nir_def *ok = nir_load_var(b, g->ok);
   if (between == 2) /* a condition that is more than the bool */
      ok = nir_ieq_imm(b, nir_b2i32(b, ok), 1);
   nir_push_if(b, fail != wrong ? nir_inot(b, ok) : ok);
   const unsigned kind = eb_rand(g, 8);
   nir_store_var(b, g->acc, nir_iadd(b, nir_load_var(b, g->acc), nir_load_var(b, g->i)), 1);
   if (kind)
      eb_store(g, nir_iadd_imm(b, nir_load_var(b, g->acc), 5));
   if (kind == 1) { /* a loop of its own, left by its own break */
      nir_variable *n = nir_local_variable_create(b->impl, glsl_uint_type(), "n");
      nir_store_var(b, n, nir_imm_int(b, 0), 1);
      nir_push_loop(b);
      nir_store_var(b, n, nir_iadd_imm(b, nir_load_var(b, n), 1), 1);
      eb_store(g, nir_load_var(b, n));
      nir_break_if(b, nir_uge_imm(b, nir_load_var(b, n), 3));
      nir_pop_loop(b, NULL);
   }
   if (depth)
      ni_second(g, depth - 1, loop);
   if (kind == 2 && loop) /* leaves the loop around everything */
      nir_break_if(b, eb_condition(g));
   if (kind == 3) {
      nir_push_else(b, NULL);
      eb_store(g, nir_imm_int(b, 33));
   } else if (kind == 4) {
      nir_push_else(b, NULL);
      nir_store_var(b, g->acc, nir_imm_int(b, 44), 1);
   }
   nir_pop_if(b, NULL);
   if (eb_rand(g, 2))
      eb_store(g, nir_iadd(b, nir_load_var(b, g->i), nir_load_var(b, g->acc)));
   if (eb_rand(g, 3) == 0) /* ok itself is read behind the second if */
      eb_store(g, nir_b2i32(b, nir_load_var(b, g->ok)));
}

static nir_shader *
ni_shader(uint32_t seed)
{
   struct eb_gen gen = {.seed = seed * 7919 + 1}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "nest-if");
   nir_builder *b = &g->b;
   g->x = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
   g->i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
   g->acc = nir_local_variable_create(b->impl, glsl_uint_type(), "acc");
   g->ok = nir_local_variable_create(b->impl, glsl_bool_type(), "ok");
   nir_store_var(b, g->i, nir_imm_int(b, 0), 1);
   nir_store_var(b, g->acc, g->x, 1);
   nir_store_var(b, g->ok, nir_imm_false(b), 1);
   const bool loop = eb_rand(g, 2);
   if (loop)
      nir_push_loop(b);
   for (unsigned n = 1 + eb_rand(g, 2); n; --n)
      ni_second(g, eb_rand(g, 3), loop);
   if (loop) {
      nir_store_var(b, g->i, nir_iadd_imm(b, nir_load_var(b, g->i), 1), 1);
      nir_break_if(b, nir_uge_imm(b, nir_load_var(b, g->i), 4));
      nir_pop_loop(b, NULL);
   }
   eb_store(g, nir_load_var(b, g->acc));
   eb_store(g, nir_load_var(b, g->i));
   nir_lower_vars_to_ssa(b->shader);
   for (unsigned i = 0; i < 3; ++i) {
      nir_opt_copy_prop(b->shader);
      nir_opt_constant_folding(b->shader);
      nir_opt_remove_phis(b->shader);
      nir_opt_dce(b->shader);
   }
   return b->shader;
}

/* hand-written: one test, a second if on its result */
enum { NI_PLAIN, NI_THEN_SIDE, NI_TRUE, NI_STORE_BETWEEN, NI_FULL_SIDE, NI_IDLE_WORK, NI_READ_BEHIND, NI_BETWEEN_READ, NI_BALLOT,
       NI_ELSE_ONLY, NI_CASES };
static const char *const ni_names[] = {"plain", "then-side", "runs-on-empty", "store-between", "side-not-empty", "else-not-empty",
                                       "read-behind", "sum-read-behind", "ballot-between", "work-in-else"};

static nir_shader *
ni_case(unsigned c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "nest-if");
   nir_def *x = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *at = nir_imm_int64(&b, 0x1000);
   nir_def *no = nir_imm_bool(&b, c == NI_TRUE), *seven = nir_imm_int(&b, 7), *more, *t;
   nir_push_if(&b, c == NI_THEN_SIDE ? nir_uge_imm(&b, x, 40) : nir_ult_imm(&b, x, 40));
   if (c == NI_THEN_SIDE)
      nir_push_else(&b, NULL);
   nir_store_global(&b, x, at, .write_mask = 1, .align_mul = 4);
   more = nir_ine_imm(&b, nir_iand_imm(&b, x, 3), 3);
   t = nir_imul_imm(&b, x, 9);
   if (c != NI_THEN_SIDE)
      nir_push_else(&b, NULL);
   if (c == NI_FULL_SIDE)
      nir_store_global(&b, seven, at, .write_mask = 1, .align_mul = 4);
   nir_pop_if(&b, NULL);
   nir_def *ok = c == NI_THEN_SIDE ? nir_if_phi(&b, no, more) : nir_if_phi(&b, more, no);
   nir_def *value = c == NI_THEN_SIDE ? nir_if_phi(&b, seven, t) : nir_if_phi(&b, t, seven);
   nir_def *sum = nir_iadd_imm(&b, value, 500);
   if (c == NI_STORE_BETWEEN)
      nir_store_global(&b, sum, at, .write_mask = 1, .align_mul = 4);
   if (c == NI_BALLOT)
      sum = nir_channel(&b, nir_ballot(&b, 1, 32, nir_ine_imm(&b, x, 2)), 0);
   nir_push_if(&b, ok);
   nir_def *in = value;
   if (c != NI_ELSE_ONLY) {
      nir_store_global(&b, sum, at, .write_mask = 1, .align_mul = 4);
      in = nir_iadd_imm(&b, value, 3);
   }
   nir_push_else(&b, NULL);
   if (c == NI_IDLE_WORK || c == NI_ELSE_ONLY)
      nir_store_global(&b, x, at, .write_mask = 1, .align_mul = 4);
   nir_pop_if(&b, NULL);
   nir_def *out = nir_if_phi(&b, in, value);
   nir_store_global(&b, nir_iadd(&b, out, value), at, .write_mask = 1, .align_mul = 4);
   if (c == NI_READ_BEHIND)
      nir_store_global(&b, nir_b2i32(&b, ok), at, .write_mask = 1, .align_mul = 4);
   if (c == NI_BETWEEN_READ)
      nir_store_global(&b, sum, at, .write_mask = 1, .align_mul = 4);
   nir_opt_dce(b.shader);
   return b.shader;
}

uint32_t agx_win32_nest_end(void);

static int
selftest_nest_if(void)
{
   for (unsigned c = 0; c < NI_CASES; ++c) {
      nir_shader *old = ni_case(c), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "nest-if case");
      agx_win32_nest_if(new);
      const unsigned moved = agx_win32_nest_end();
      nir_validate_shader(new, "nest-if case after");
      printf("NESTCASE %s %u %s\n", ni_names[c], moved, c == NI_BALLOT || eb_same(old, new) ? "same" : "WRONG");
      ralloc_free(old);
      ralloc_free(new);
   }
   unsigned changed = 0, moved = 0, wrong = 0, before = 0, seeds = 6000;
   for (unsigned seed = 0; seed < seeds; ++seed) {
      nir_shader *old = ni_shader(seed), *new = nir_shader_clone(NULL, old);
      const bool any = agx_win32_nest_if(new);
      const unsigned count = agx_win32_nest_end();
      nir_validate_shader(new, "nest-if random after");
      changed += any;
      moved += count;
      bool same = eb_same(old, new) && any == (count != 0);
      eb_algebraic(old);
      const bool sound = eb_same(old, old); /* the program itself runs to its end */
      nir_opt_dce(new); /* the bool of the old chain; its test then has one use */
      eb_algebraic(new); /* folds the condition into the test: a NaN keeps its answer */
      const bool later = eb_same(old, new);
      before += !sound;
      if (!(same && later) && !wrong++)
         printf("NESTIF first wrong seed %u\n", seed);
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("NESTIF seeds %u changed %u moved %u wrong %u before-algebraic %u\n", seeds, changed, moved, wrong, before);
   return 0;
}
