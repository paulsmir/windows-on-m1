/* M2: the address fold (drivers/apple-agx/mesa/winsys/agx_win32_address_fold.h)
 * on host NIR.
 *
 * Each case builds one device store whose address is
 * iadd(U, u2u64(<offset of x>)) with x = load_preamble(base 0) (32-bit) and
 * U = load_preamble(base 2) (64-bit, a uniform buffer base), runs
 * agx_win32_fold_address_scale on a clone, and prints
 *   "<case> rewrites <n> form <address after the fold> equal <e>/<samples>"
 * where equal counts the samples (x in the case's domain: the true byte
 * offset below 2^32, U a random 16-byte aligned base) at which the folded
 * and the unfolded shader, both constant-folded, store the same values to
 * the same addresses.  "better <case> 0|1" lines exercise the never-worse
 * comparison (agx_win32_address_fold_better) on hand-made statistics.
 * usage: address_fold_fixture */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "nir.h"
#include "nir_builder.h"
#include "asahi/compiler/agx_compile.h"

#include "agx_win32_address_fold.h"

#define SAMPLES 4096

struct env {
   nir_def *x, *u;
   nir_builder *b;
};

typedef nir_def *(*offset_fn)(struct env *e);

static nir_def *
store(struct env *e, nir_def *base, nir_def *offset32)
{
   nir_def *addr = nir_iadd(e->b, base, nir_u2u64(e->b, offset32));
   nir_store_global(e->b, nir_imm_int(e->b, 0x5a5a), addr, .write_mask = 1, .align_mul = 4);
   return addr;
}

/* amul(ishl(x, 2), 4) */
static nir_def *
c_shl(struct env *e)
{
   return nir_amul(e->b, nir_ishl_imm(e->b, e->x, 2), nir_imm_int(e->b, 4));
}

/* amul(iadd(ishl(x, 2), 7), 16) */
static nir_def *
c_add_shl(struct env *e)
{
   return nir_amul(e->b, nir_iadd_imm(e->b, nir_ishl_imm(e->b, e->x, 2), 7), nir_imm_int(e->b, 16));
}

/* amul(16, iadd(7, ishl(x, 3))): constants on the other side */
static nir_def *
c_add_shl_commuted(struct env *e)
{
   nir_def *shl = nir_ishl(e->b, e->x, nir_imm_int(e->b, 3));
   return nir_amul(e->b, nir_imm_int(e->b, 16), nir_iadd(e->b, nir_imm_int(e->b, 7), shl));
}

/* iadd(12, amul(x, 16)): the peel alone */
static nir_def *
c_peel(struct env *e)
{
   return nir_iadd(e->b, nir_imm_int(e->b, 12), nir_amul(e->b, e->x, nir_imm_int(e->b, 16)));
}

/* ishl(x, 2) also stored as a value: the fold keeps it for that user */
static nir_def *
c_shared_shift(struct env *e)
{
   nir_def *shl = nir_ishl_imm(e->b, e->x, 2);
   nir_store_global(e->b, shl, nir_imm_int64(e->b, 0x1000), .write_mask = 1, .align_mul = 4);
   return nir_amul(e->b, shl, nir_imm_int(e->b, 4));
}

/* refused: a negative constant (the 32-bit sum wraps by design) */
static nir_def *
c_negative_k(struct env *e)
{
   return nir_amul(e->b, nir_iadd_imm(e->b, nir_ishl_imm(e->b, e->x, 2), -4), nir_imm_int(e->b, 4));
}

/* refused: a peel constant of 2^31 or more */
static nir_def *
c_big_k(struct env *e)
{
   return nir_iadd(e->b, nir_imm_int(e->b, (int)0x80000000u), nir_amul(e->b, e->x, nir_imm_int(e->b, 4)));
}

/* refused: c << b does not fit 32 bits */
static nir_def *
c_scale_overflow(struct env *e)
{
   return nir_amul(e->b, nir_ishl_imm(e->b, e->x, 30), nir_imm_int(e->b, 8));
}

/* refused: a shift by a value */
static nir_def *
c_variable_shift(struct env *e)
{
   nir_def *y = nir_load_preamble(e->b, 1, 32, .base = 6);
   return nir_amul(e->b, nir_ishl(e->b, e->x, nir_iand_imm(e->b, y, 3)), nir_imm_int(e->b, 4));
}

/* refused: amul(ishl(x, 2), 4) used as a stored value (shared-memory index
 * math in a real shader), not as a device address; the address is x alone */
static nir_def *
c_not_an_address(struct env *e)
{
   nir_def *index = nir_amul(e->b, nir_ishl_imm(e->b, e->x, 2), nir_imm_int(e->b, 4));
   nir_store_global(e->b, index, nir_imm_int64(e->b, 0x1000), .write_mask = 1, .align_mul = 4);
   return e->x;
}

struct fold_case {
   const char *name;
   offset_fn offset;
   uint32_t x_limit;    /* x < x_limit keeps the true byte offset below 2^32 */
   bool uniform_base;   /* U is a load_preamble; else a load_global (not uniform) */
};

static const struct fold_case cases[] = {
   {"shl", c_shl, 1u << 28, true},
   {"add_shl", c_add_shl, (1u << 26) - 2, true},
   {"add_shl_commuted", c_add_shl_commuted, (1u << 25) - 1, true},
   {"peel", c_peel, (1u << 28) - 1, true},
   {"shared_shift", c_shared_shift, 1u << 28, true},
   {"peel_non_uniform_base", c_peel, (1u << 28) - 1, false},
   {"negative_k", c_negative_k, 1u << 28, true},
   {"big_k", c_big_k, 1u << 29, true},
   {"scale_overflow", c_scale_overflow, 1u << 2, true},
   {"variable_shift", c_variable_shift, 1u << 26, true},
   {"not_an_address", c_not_an_address, 1u << 28, true},
};

static nir_shader *
build(const struct fold_case *c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "address-fold");
   struct env e = {.b = &b};
   e.x = nir_load_preamble(&b, 1, 32, .base = 0);
   e.u = c->uniform_base ? nir_load_preamble(&b, 1, 64, .base = 2)
                         : nir_load_global(&b, 1, 64, nir_imm_int64(&b, 0x2000), .align_mul = 8);
   store(&e, e.u, c->offset(&e));
   return b.shader;
}

struct sample {
   uint32_t x, y;
   uint64_t u;
};

static bool
substitute(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct sample *s = (const struct sample *)data;
   b->cursor = nir_before_instr(&intr->instr);
   if (intr->intrinsic == nir_intrinsic_load_preamble) {
      const unsigned base = nir_intrinsic_base(intr);
      nir_def *v = base == 0 ? nir_imm_int(b, (int)s->x)
                   : base == 2 ? nir_imm_int64(b, (int64_t)s->u)
                               : nir_imm_int(b, (int)s->y);
      nir_def_replace(&intr->def, v);
      return true;
   }
   if (intr->intrinsic == nir_intrinsic_load_global) {
      nir_def_replace(&intr->def, nir_imm_int64(b, (int64_t)s->u));
      return true;
   }
   return false;
}

/* the (address, value) pairs of every store after constant folding; false
 * when one does not fold to constants */
static bool
evaluate(nir_shader *shader, const struct sample *s, uint64_t *out, unsigned *count)
{
   nir_shader *clone = nir_shader_clone(NULL, shader);
   nir_shader_intrinsics_pass(clone, substitute, nir_metadata_control_flow, (void *)s);
   bool progress;
   do {
      progress = false;
      NIR_PASS(progress, clone, nir_opt_copy_prop);
      NIR_PASS(progress, clone, nir_opt_constant_folding);
      NIR_PASS(progress, clone, nir_opt_dce);
   } while (progress);
   *count = 0;
   bool ok = true;
   nir_foreach_function_impl(impl, clone) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *st = nir_instr_as_intrinsic(instr);
            if (st->intrinsic != nir_intrinsic_store_global)
               continue;
            if (!nir_src_is_const(st->src[0]) || !nir_src_is_const(st->src[1])) {
               ok = false;
               continue;
            }
            out[(*count)++] = nir_src_as_uint(st->src[1]);
            out[(*count)++] = nir_src_as_uint(st->src[0]);
         }
      }
   }
   ralloc_free(clone);
   return ok;
}

static void
form(nir_scalar s, nir_def *x, nir_def *u)
{
   s = nir_scalar_chase_movs(s);
   if (s.def == x) {
      printf("x");
      return;
   }
   if (s.def == u) {
      printf("U");
      return;
   }
   if (nir_scalar_is_const(s)) {
      printf("%" PRIu64, nir_scalar_as_uint(s));
      return;
   }
   if (!nir_scalar_is_alu(s)) {
      printf("?");
      return;
   }
   const nir_op op = nir_scalar_alu_op(s);
   printf("%s(", nir_op_infos[op].name);
   for (unsigned i = 0; i < nir_op_infos[op].num_inputs; ++i) {
      if (i)
         printf(",");
      form(nir_scalar_chase_alu_src(s, i), x, u);
   }
   printf(")");
}

static nir_intrinsic_instr *
address_store(nir_shader *shader)
{
   nir_intrinsic_instr *last = NULL;
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_global)
               last = nir_instr_as_intrinsic(instr);
         }
      }
   }
   return last;
}

static nir_def *
find_x(nir_shader *shader, unsigned base, unsigned bits)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if ((intr->intrinsic == nir_intrinsic_load_preamble && nir_intrinsic_base(intr) == base &&
                 intr->def.bit_size == bits) ||
                (bits == 64 && intr->intrinsic == nir_intrinsic_load_global))
               return &intr->def;
         }
      }
   }
   return NULL;
}

static uint64_t
next(uint64_t *state)
{
   *state = *state * 6364136223846793005ull + 1442695040888963407ull;
   return *state >> 11;
}

static void
run_case(const struct fold_case *c)
{
   nir_shader *before = build(c);
   nir_shader *after = nir_shader_clone(NULL, before);
   unsigned rewrites = 0;
   agx_win32_fold_address_scale(after, &rewrites);
   nir_validate_shader(after, "address fold");
   printf("%s rewrites %u form ", c->name, rewrites);
   form(nir_get_scalar(address_store(after)->src[1].ssa, 0), find_x(after, 0, 32), find_x(after, 2, 64));
   uint64_t state = 0x9e3779b97f4a7c15ull ^ (uint64_t)strlen(c->name);
   unsigned equal = 0;
   for (unsigned i = 0; i < SAMPLES; ++i) {
      struct sample s;
      /* the domain's ends, then random points */
      s.x = i == 0 ? 0 : i == 1 ? c->x_limit - 1 : (uint32_t)(next(&state) % c->x_limit);
      s.y = (uint32_t)next(&state);
      s.u = (next(&state) << 4) & 0x0000fffffffffff0ull;
      uint64_t a[8], b[8];
      unsigned na, nb;
      if (evaluate(before, &s, a, &na) && evaluate(after, &s, b, &nb) && na == nb && na &&
          !memcmp(a, b, na * sizeof(a[0])))
         ++equal;
   }
   printf(" equal %u/%u\n", equal, SAMPLES);
   ralloc_free(after);
   ralloc_free(before);
}

struct stats {
   unsigned threads, instrs, scratch, spills, preamble;
};

static void
better(const char *name, struct stats folded, struct stats unfolded, unsigned simdgroups)
{
   struct agx2_stats f, u;
   memset(&f, 0, sizeof(f));
   memset(&u, 0, sizeof(u));
   f.threads = folded.threads, f.instrs = folded.instrs, f.scratch = folded.scratch;
   f.spills = folded.spills, f.preamble_inst = folded.preamble;
   u.threads = unfolded.threads, u.instrs = unfolded.instrs, u.scratch = unfolded.scratch;
   u.spills = unfolded.spills, u.preamble_inst = unfolded.preamble;
   printf("better %s %d\n", name, agx_win32_address_fold_better(&f, &u, simdgroups));
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
      run_case(&cases[i]);
   /* {threads, instrs, scratch, spills, preamble}: folded, unfolded, SIMD groups per workgroup */
   better("fewer_instrs", (struct stats){832, 789, 0, 0, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("more_threads", (struct stats){896, 801, 0, 0, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("fewer_threads_fewer_instrs", (struct stats){832, 790, 0, 0, 22}, (struct stats){896, 810, 0, 0, 22}, 8);
   better("equal", (struct stats){832, 801, 0, 0, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("more_instrs", (struct stats){832, 802, 0, 0, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("more_scratch", (struct stats){832, 790, 64, 0, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("more_spills", (struct stats){832, 790, 0, 2, 22}, (struct stats){832, 801, 0, 0, 22}, 8);
   /* preamble growth against main instructions saved per workgroup (k48:
    * +30 preamble, 12 saved x 8 groups = 96) */
   better("preamble_within_bound", (struct stats){832, 789, 0, 0, 52}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("preamble_at_bound", (struct stats){832, 789, 0, 0, 118}, (struct stats){832, 801, 0, 0, 22}, 8);
   better("preamble_past_bound", (struct stats){832, 789, 0, 0, 119}, (struct stats){832, 801, 0, 0, 22}, 8);
   /* 9aa3f9aaf71c9106: +175 preamble, 36 saved x 1 group */
   better("preamble_one_group", (struct stats){1024, 907, 0, 0, 175}, (struct stats){1024, 943, 0, 0, 0}, 1);
   better("preamble_shrinks", (struct stats){832, 789, 0, 0, 10}, (struct stats){832, 801, 0, 0, 22}, 1);
   glsl_type_singleton_decref();
   return 0;
}
