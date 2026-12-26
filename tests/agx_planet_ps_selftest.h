/* PARTIAL-UNROLL and NEG-PRODUCT (tests/test_partial_unroll.py): the NIR
 * interpreter of agx_early_break_selftest.h runs each shader before and after
 * the pass; the trace of stores must not change for any invocation id.
 * "UNROLLCASE <name> moved|kept same|WRONG",
 * "UNROLL seeds <n> changed <n> wrong <n>", the same with NEG. */
__attribute__((weak)) bool
agx_win32_partial_unroll(nir_shader *nir, unsigned copies)
{
   return false;
}
__attribute__((weak)) bool
agx_win32_neg_product(nir_shader *nir)
{
   return false;
}

static nir_def *
pu_read(nir_builder *b, nir_def *at)
{
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, 1);
   tex->op = nir_texop_txf;
   tex->sampler_dim = GLSL_SAMPLER_DIM_1D;
   tex->coord_components = 1;
   tex->dest_type = nir_type_uint32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, at);
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return nir_channel(b, &tex->def, 1);
}

static void
pu_clean(nir_shader *nir)
{
   nir_lower_vars_to_ssa(nir);
   for (unsigned i = 0; i < 3; ++i) {
      nir_opt_copy_prop(nir);
      nir_opt_constant_folding(nir);
      nir_opt_remove_phis(nir);
      nir_opt_dce(nir);
   }
}

/* A loop with a counter, values that go round (some swap places), a read, code
 * before and behind the exit test, and readers of everything behind the loop */
static nir_shader *
pu_shader(uint32_t seed)
{
   struct eb_gen gen = {.seed = seed * 7919 + 1}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "partial-unroll");
   nir_builder *b = &g->b;
   g->x = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
   nir_variable *v[3], *n = nir_local_variable_create(b->impl, glsl_uint_type(), "n");
   for (unsigned i = 0; i < 3; ++i) {
      v[i] = nir_local_variable_create(b->impl, glsl_uint_type(), "v");
      nir_store_var(b, v[i], nir_iadd_imm(b, nir_imul_imm(b, g->x, 3 + i), eb_rand(g, 50)), 1);
   }
   const bool real = eb_rand(g, 2), outer = eb_rand(g, 5) == 0, open = eb_rand(g, 8) == 0;
   const bool seen = eb_rand(g, 3) == 0, chained = eb_rand(g, 6) == 0;
   const unsigned trips = 1 + eb_rand(g, 30), order = eb_rand(g, 3), test = eb_rand(g, 3);
   const float step = 0.5f * (1 + eb_rand(g, 4));
   nir_def *one = real ? nir_imm_float(b, step) : nir_imm_int(b, 1 + eb_rand(g, 5));
   const uint32_t istep = nir_src_as_uint(nir_src_for_ssa(one)), start = eb_rand(g, 9);
   nir_def *end = real ? nir_imm_float(b, step * trips) : nir_imm_int(b, start + istep * trips);
   if (open) /* a bound only the invocation knows */
      end = real ? nir_fadd(b, end, nir_u2f32(b, nir_iand_imm(b, g->x, 3))) : nir_iadd(b, end, nir_iand_imm(b, g->x, 3));
   if (outer) {
      nir_store_var(b, n, nir_imm_int(b, 0), 1);
      nir_push_loop(b);
   }
   nir_variable *i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
   nir_store_var(b, i, real ? nir_imm_float(b, 0) : nir_imm_int(b, start), 1);
   nir_push_loop(b);
   for (unsigned part = 0; part < 2; ++part) {
      if (order != part || order == 2) {
         nir_def *a = nir_load_var(b, v[0]), *c = nir_load_var(b, v[1]), *d = nir_load_var(b, v[2]);
         nir_def *texel = pu_read(b, chained ? d : a);
         nir_store_var(b, v[0], nir_iadd_imm(b, eb_rand(g, 3) ? a : c, 1 + eb_rand(g, 9)), 1);
         nir_store_var(b, v[1], eb_rand(g, 3) ? nir_ixor(b, c, a) : a, 1);
         nir_store_var(b, v[2], nir_iadd(b, nir_imul_imm(b, d, 3), texel), 1);
         if (seen)
            nir_store_var(b, v[2], nir_ixor(b, nir_load_var(b, v[2]), nir_load_var(b, i)), 1);
      }
      if (part)
         break;
      nir_def *next = nir_load_var(b, i);
      if (test) /* else the counter moves behind the test */
         next = real ? nir_fadd(b, next, one) : nir_iadd(b, next, one);
      if (test)
         nir_store_var(b, i, next, 1);
      nir_break_if(b, real ? nir_fge(b, next, end) : test == 1 && !open ? nir_ieq(b, next, end) : nir_uge(b, next, end));
      if (!test)
         nir_store_var(b, i, real ? nir_fadd(b, next, one) : nir_iadd(b, next, one), 1);
   }
   nir_pop_loop(b, NULL);
   if (outer) {
      eb_store(g, nir_load_var(b, v[0]));
      nir_store_var(b, n, nir_iadd_imm(b, nir_load_var(b, n), 1), 1);
      nir_break_if(b, nir_uge_imm(b, nir_load_var(b, n), 3));
      nir_pop_loop(b, NULL);
   }
   for (unsigned k = 0; k < 3; ++k)
      eb_store(g, nir_load_var(b, v[k]));
   if (eb_rand(g, 2))
      eb_store(g, nir_load_var(b, i));
   pu_clean(b->shader);
   return b->shader;
}

enum { PU_FLOAT24, PU_INT8, PU_ODD, PU_OPEN, PU_CHAINED, PU_STORE, PU_NO_READ, PU_TWO_EXITS, PU_TINY, PU_CASES };
static const char *const pu_names[] = {"float-24", "int-8", "trips-25", "open-bound", "read-of-read", "store",
                                       "no-read", "two-exits", "denormal-counter"};

static nir_shader *
pu_case(unsigned c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "partial-unroll");
   nir_def *x = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0), *at = nir_imm_int64(&b, 0x1000);
   nir_variable *i = nir_local_variable_create(b.impl, glsl_uint_type(), "i");
   nir_variable *sum = nir_local_variable_create(b.impl, glsl_uint_type(), "sum");
   const float step = c == PU_TINY ? 0x1p-130f : 1.0f;
   nir_store_var(&b, i, nir_imm_int(&b, 0), 1);
   nir_store_var(&b, sum, x, 1);
   nir_push_loop(&b);
   nir_def *n = nir_load_var(&b, i), *s = nir_load_var(&b, sum);
   nir_def *texel = c == PU_NO_READ ? n : pu_read(&b, c == PU_CHAINED ? s : nir_iadd(&b, x, n));
   s = nir_iadd(&b, nir_imul_imm(&b, s, 5), texel);
   nir_store_var(&b, sum, s, 1);
   if (c == PU_STORE)
      nir_store_global(&b, s, at, .write_mask = 1, .align_mul = 4);
   if (c == PU_TWO_EXITS)
      nir_break_if(&b, nir_ieq_imm(&b, nir_iand_imm(&b, s, 63), 5));
   nir_def *next = c == PU_INT8 ? nir_iadd_imm(&b, n, 1) : nir_fadd_imm(&b, n, step);
   nir_def *end = nir_imm_float(&b, c == PU_ODD ? 25.0f : 24.0f * step);
   if (c == PU_OPEN)
      end = nir_u2f32(&b, nir_iadd_imm(&b, x, 2));
   nir_store_var(&b, i, next, 1);
   nir_break_if(&b, c == PU_INT8 ? nir_uge_imm(&b, next, 8) : nir_fge(&b, next, end));
   nir_pop_loop(&b, NULL);
   nir_store_global(&b, nir_load_var(&b, sum), at, .write_mask = 1, .align_mul = 4);
   pu_clean(b.shader);
   return b.shader;
}

static int
selftest_partial_unroll(void)
{
   for (unsigned c = 0; c < PU_CASES; ++c) {
      nir_shader *old = pu_case(c), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "partial-unroll case");
      const bool moved = agx_win32_partial_unroll(new, 4);
      nir_validate_shader(new, "partial-unroll case after");
      nir_opt_dce(new);
      printf("UNROLLCASE %s %s %s\n", pu_names[c], moved ? "moved" : "kept", eb_same(old, new) ? "same" : "WRONG");
      ralloc_free(old);
      ralloc_free(new);
   }
   unsigned changed = 0, wrong = 0, seeds = 6000;
   for (unsigned seed = 0; seed < seeds; ++seed) {
      nir_shader *old = pu_shader(seed), *new = nir_shader_clone(NULL, old);
      const bool moved = agx_win32_partial_unroll(new, 2 + seed % 3);
      nir_validate_shader(new, "partial-unroll random after");
      nir_opt_dce(new);
      nir_opt_cse(new);
      changed += moved;
      if (!eb_same(old, new) && !wrong++)
         printf("UNROLL first wrong seed %u\n", seed);
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("UNROLL seeds %u changed %u wrong %u\n", seeds, changed, wrong);
   return 0;
}

/* Random float arithmetic with negated products in every kind of reader */
static nir_shader *
np_shader(uint32_t seed)
{
   struct eb_gen gen = {.seed = seed * 7919 + 1}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "neg-product");
   nir_builder *b = &g->b;
   g->x = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
   nir_def *pool[24], *bits = nir_iadd_imm(b, nir_ishl_imm(b, g->x, 26), eb_rand(g, 1 << 20) << 3);
   unsigned n = 0;
   pool[n++] = nir_u2f32(b, g->x);
   pool[n++] = nir_fadd_imm(b, pool[0], -31.0);
   pool[n++] = nir_imm_float(b, 0.0f);
   pool[n++] = nir_imm_float(b, 0.75f);
   pool[n++] = nir_iand_imm(b, bits, 0xff7fffff); /* every exponent but infinity */
   while (n < 24) {
      nir_def *p = pool[eb_rand(g, n)], *q = pool[eb_rand(g, n)], *r = pool[eb_rand(g, n)];
      nir_def *product = nir_fmul(b, p, q), *neg = nir_fneg(b, product);
      switch (eb_rand(g, 7)) {
      case 0: pool[n++] = nir_bcsel(b, nir_flt(b, neg, r), neg, r); break;
      case 1: pool[n++] = nir_fadd(b, neg, r); break;
      case 2: pool[n++] = nir_bcsel(b, nir_flt(b, p, r), neg, product); break;
      case 3: pool[n++] = nir_fneg(b, nir_ffma(b, p, q, r)); break;
      case 4: pool[n++] = nir_fneg(b, nir_fadd(b, p, r)); break;
      default: pool[n++] = neg; break;
      }
      if (eb_rand(g, 3) == 0)
         eb_store(g, nir_bcsel(b, nir_feq(b, pool[n - 1], pool[n - 1]), pool[n - 1], nir_imm_float(b, 7)));
   }
   nir_opt_dce(b->shader);
   return b->shader;
}

static int
selftest_neg_product(void)
{
   unsigned changed = 0, wrong = 0, seeds = 3000;
   for (unsigned seed = 0; seed < seeds; ++seed) {
      nir_shader *old = np_shader(seed), *new = nir_shader_clone(NULL, old);
      changed += agx_win32_neg_product(new);
      nir_validate_shader(new, "neg-product random after");
      wrong += !eb_same(old, new);
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("NEG seeds %u changed %u wrong %u\n", seeds, changed, wrong);
   return 0;
}
