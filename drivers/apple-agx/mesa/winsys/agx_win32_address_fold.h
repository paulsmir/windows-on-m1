/* M2: shift-scaled buffer offsets folded into the load's scaled index.
 *
 * Asahi's agx_nir_lower_address (compiler/agx_compile.c, rules
 * agx_nir_algebraic.py fuse_lea) turns iadd(base64, u2u64(amul(b, 2^s)))
 * into a device load whose 32-bit index b is scaled by 2^s in the load
 * itself (s <= 4).  The D3D frontends emit structured-buffer offsets as
 * amul(ishl(x, #b), #c) and amul(iadd(ishl(x, #b), #k), #c): the s rule then
 * matches with b = ishl(x, ...), and the shift stays a separate ALU
 * instruction (`iadd r, 0, x, lsl 2`) per load.  Upstream folds amul over a
 * shift only in its 64-bit form (cleanup_amul: amul(ishl(u2u64(a), #b), #c)).
 *
 * agx_win32_fold_address_scale rewrites, on 32-bit scalars:
 *   amul(ishl(x, #b), #c)            -> amul(x, c << b)
 *   amul(iadd(ishl(x, #b), #k), #c)  -> iadd(amul(x, c << b), k * c)
 * and peels a constant out of a uniform-based address:
 *   iadd(U@64, u2u64(iadd(#K, amul(x, #d))))
 *                                    -> iadd(iadd(U, #K), u2u64(amul(x, #d)))
 * where U is a load_preamble (a uniform: the buffer base agx_nir_lower_sysvals
 * reads), so the constant joins the base and the remaining amul is fused
 * into the load.
 *
 * Exactness.  The two folds are equal modulo 2^32 (x * 2^b * c, and the
 * distributed constant).  Asahi already treats amul as a product that does
 * not overflow (it computes the fused index as zext(index) << s in 64 bits),
 * so on hardware the folded and the unfolded load reach the same address
 * whenever the true (unwrapped) byte offset and the intermediate x * 2^b * c
 * stay below 2^32, i.e. for every in-bounds access of a view under 4 GiB.
 * The peel adds K to the 64-bit base instead of the 32-bit offset: equal when
 * K + amul(x, d) does not wrap 32 bits, which is the same assumption.  The
 * constants are restricted so that nothing wraps by construction:
 * c << b < 2^32, k * c < 2^31 and K < 2^31 (a negative k or K, an offset
 * below its base element, is left alone: there the 32-bit sum wraps by
 * design).  Where the 32-bit offset itself wraps (an out-of-bounds index of
 * a root view: undefined in D3D12; or of a checked table view whose wrapped
 * offset passes agx_win32_lower_d3d_buffer_access's 32-bit bounds test)
 * neither form reads the tested address: Asahi's fused index is already not
 * the wrapped value, so the fold adds no new class of out-of-bounds read.
 *
 * Scope.  Only ALU values that feed a device-memory address (load_global,
 * load_global_constant and their bounded forms, store_global,
 * global_atomic, global_atomic_swap) are rewritten: the fold pays off only
 * where agx_nir_lower_address can fuse the scale into the load.  Shared-
 * memory index math has no such target, and folding it only breaks the
 * reuse of ishl(x, #b) between users (GravityMark cf9f8a3ef17a16d1, a
 * shared-memory kernel: 4325 -> 6791 instructions, 183 -> 255 GPRs when
 * folded); such a shader now has no candidate and compiles once.
 *
 * Never worse (agx_win32_compile_address_fold).  The fold keeps x live next
 * to ishl(x, #b) when the shift has other users, so it can raise register
 * pressure.  A shader the pass changes is therefore compiled twice, unfolded
 * and folded, and the folded binary is kept only when it is no worse in
 * threads per core, scratch, spills + fills and instructions and better in
 * threads or instructions, and whose preamble grows by no more than the
 * main-program instructions it saves per workgroup; otherwise the unfolded
 * binary (the compile without this pass, bit for bit) is kept.
 *
 * Preamble bound.  The peel moves base + K into the preamble (a uniform
 * 64-bit add per distinct constant): over the 73 GravityMark kernels the
 * fold improved, the preamble grew by 0..37 instructions and once by 175
 * (9aa3f9aaf71c9106, 32-thread workgroups, 36 main instructions saved).
 * Whether the preamble runs once per dispatch or once per workgroup is not
 * yet measured, so the bound is the per-workgroup break-even: a workgroup
 * of T threads issues the main program once per 32-lane SIMD group, so it
 * saves (instructions saved) * ceil(T / 32) issue slots, and the preamble
 * growth must not exceed that.  If the preamble runs once per dispatch the
 * bound is conservative (it refuses folds that would also pay off).  A
 * variable workgroup size counts as one SIMD group.  A shader without a candidate
 * compiles once.  APPLE_AGX_D3D_ADDRESS_FOLD=0 (read per compile) keeps the
 * unfolded compile.
 */
#ifndef AGX_WIN32_ADDRESS_FOLD_H
#define AGX_WIN32_ADDRESS_FOLD_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "asahi/compiler/agx_compile.h"
#include "util/set.h"
#include "util/u_dynarray.h"

static inline bool
agx_win32_fold_scalar_op(nir_scalar s, nir_op op)
{
   return nir_scalar_is_alu(s) && nir_scalar_alu_op(s) == op;
}

static inline bool
agx_win32_fold_amul(nir_builder *b, nir_alu_instr *alu)
{
   for (unsigned i = 0; i < 2; ++i) {
      nir_scalar c = nir_scalar_chase_alu_src(nir_get_scalar(&alu->def, 0), i);
      nir_scalar x = nir_scalar_chase_alu_src(nir_get_scalar(&alu->def, 0), 1 - i);
      if (!nir_scalar_is_const(c))
         continue;
      const uint64_t cv = (uint32_t)nir_scalar_as_uint(c);
      nir_scalar shl = x;
      uint64_t k = 0;
      if (agx_win32_fold_scalar_op(x, nir_op_iadd)) {
         bool found = false;
         for (unsigned j = 0; j < 2 && !found; ++j) {
            nir_scalar kk = nir_scalar_chase_alu_src(x, j);
            nir_scalar y = nir_scalar_chase_alu_src(x, 1 - j);
            if (nir_scalar_is_const(kk) && agx_win32_fold_scalar_op(y, nir_op_ishl)) {
               k = (uint32_t)nir_scalar_as_uint(kk);
               shl = y;
               found = true;
            }
         }
         if (!found)
            continue;
      } else if (!agx_win32_fold_scalar_op(x, nir_op_ishl)) {
         continue;
      }
      nir_scalar s = nir_scalar_chase_alu_src(shl, 1);
      if (!nir_scalar_is_const(s))
         continue;
      const uint64_t sh = nir_scalar_as_uint(s) & 31;
      const uint64_t scale = cv << sh;
      if (scale > UINT32_MAX || k * cv > INT32_MAX)
         continue;
      nir_scalar v = nir_scalar_chase_alu_src(shl, 0);
      b->cursor = nir_before_instr(&alu->instr);
      nir_def *r = nir_amul(b, nir_channel(b, v.def, v.comp), nir_imm_int(b, (uint32_t)scale));
      if (k)
         r = nir_iadd_imm(b, r, (uint32_t)(k * cv));
      nir_def_replace(&alu->def, r);
      return true;
   }
   return false;
}

static inline bool
agx_win32_fold_is_uniform_base(nir_scalar a)
{
   nir_instr *instr = nir_def_instr(a.def);
   return instr->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_preamble;
}

static inline bool
agx_win32_fold_peel(nir_builder *b, nir_alu_instr *alu)
{
   for (unsigned i = 0; i < 2; ++i) {
      nir_scalar a = nir_scalar_chase_alu_src(nir_get_scalar(&alu->def, 0), i);
      nir_scalar u = nir_scalar_chase_alu_src(nir_get_scalar(&alu->def, 0), 1 - i);
      if (!agx_win32_fold_is_uniform_base(a) || !agx_win32_fold_scalar_op(u, nir_op_u2u64))
         continue;
      nir_scalar s = nir_scalar_chase_alu_src(u, 0);
      if (!agx_win32_fold_scalar_op(s, nir_op_iadd))
         continue;
      for (unsigned j = 0; j < 2; ++j) {
         nir_scalar k = nir_scalar_chase_alu_src(s, j);
         nir_scalar m = nir_scalar_chase_alu_src(s, 1 - j);
         if (!nir_scalar_is_const(k) || !agx_win32_fold_scalar_op(m, nir_op_amul))
            continue;
         const uint64_t kv = (uint32_t)nir_scalar_as_uint(k);
         if (kv > INT32_MAX)
            continue;
         b->cursor = nir_before_instr(&alu->instr);
         nir_def *base = nir_iadd_imm(b, nir_channel(b, a.def, a.comp), kv);
         nir_def_replace(&alu->def, nir_iadd(b, base, nir_u2u64(b, nir_channel(b, m.def, m.comp))));
         return true;
      }
   }
   return false;
}

/* the address source of a device-memory access, NULL for anything else */
static inline nir_src *
agx_win32_fold_device_address(nir_intrinsic_instr *intr)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_constant:
   case nir_intrinsic_load_global_bounded:
   case nir_intrinsic_load_global_constant_bounded:
   case nir_intrinsic_global_atomic:
   case nir_intrinsic_global_atomic_swap:
      return &intr->src[0];
   case nir_intrinsic_store_global:
      return &intr->src[1];
   default:
      return NULL;
   }
}

/* every ALU value a device-memory address is computed from */
static inline void
agx_win32_fold_device_values(nir_shader *nir, struct set *values)
{
   struct util_dynarray stack;
   util_dynarray_init(&stack, NULL);
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_src *address = agx_win32_fold_device_address(nir_instr_as_intrinsic(instr));
            if (address)
               util_dynarray_append(&stack, address->ssa);
         }
      }
   }
   while (stack.size) {
      nir_def *def = util_dynarray_pop(&stack, nir_def *);
      nir_instr *instr = nir_def_instr(def);
      if (instr->type != nir_instr_type_alu || _mesa_set_search(values, def))
         continue;
      _mesa_set_add(values, def);
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i)
         util_dynarray_append(&stack, alu->src[i].src.ssa);
   }
   util_dynarray_fini(&stack);
}

struct agx_win32_fold_state {
   struct set *device; /* agx_win32_fold_device_values */
   unsigned *count;
};

static inline bool
agx_win32_fold_address_instr(nir_builder *b, nir_alu_instr *alu, void *data)
{
   struct agx_win32_fold_state *state = (struct agx_win32_fold_state *)data;
   unsigned *count = state->count;
   if (alu->def.num_components != 1 || !_mesa_set_search(state->device, &alu->def))
      return false;
   bool progress = false;
   if (alu->op == nir_op_amul && alu->def.bit_size == 32)
      progress = agx_win32_fold_amul(b, alu);
   else if (alu->op == nir_op_iadd && alu->def.bit_size == 64)
      progress = agx_win32_fold_peel(b, alu);
   *count += progress;
   return progress;
}

/* the rewrites above, on device-address values, to a fixed point; *count:
 * rewrites made */
static inline bool
agx_win32_fold_address_scale(nir_shader *nir, unsigned *count)
{
   bool any = false, progress;
   struct set *device = _mesa_pointer_set_create(NULL);
   do {
      progress = false;
      _mesa_set_clear(device, NULL);
      agx_win32_fold_device_values(nir, device);
      struct agx_win32_fold_state state = {device, count};
      NIR_PASS(progress, nir, nir_shader_alu_pass, agx_win32_fold_address_instr,
               nir_metadata_control_flow, &state);
      if (progress) {
         NIR_PASS(_, nir, nir_opt_constant_folding);
         NIR_PASS(_, nir, nir_opt_dce);
      }
      any |= progress;
   } while (progress);
   _mesa_set_destroy(device, NULL);
   return any;
}

enum agx_win32_address_fold_result {
   AGX_WIN32_ADDRESS_FOLD_NONE = 0,     /* no candidate (or disabled): one compile */
   AGX_WIN32_ADDRESS_FOLD_KEPT = 1,     /* compiled twice, folded binary kept */
   AGX_WIN32_ADDRESS_FOLD_REJECTED = 2, /* compiled twice, unfolded binary kept */
};

/* SIMD groups of 32 lanes per workgroup (1 when the size is variable) */
static inline unsigned
agx_win32_address_fold_simdgroups(const nir_shader *nir)
{
   if (nir->info.workgroup_size_variable)
      return 1;
   const unsigned threads = (unsigned)nir->info.workgroup_size[0] * nir->info.workgroup_size[1] *
                            nir->info.workgroup_size[2];
   return threads ? (threads + 31) / 32 : 1;
}

/* the folded compile is no worse anywhere and better somewhere; its
 * preamble grows by at most the main instructions saved per workgroup */
static inline bool
agx_win32_address_fold_better(const struct agx2_stats *f, const struct agx2_stats *u,
                              unsigned simdgroups)
{
   if (f->threads < u->threads || f->scratch > u->scratch ||
       f->spills + f->fills > u->spills + u->fills || f->instrs > u->instrs)
      return false;
   if (f->preamble_inst > u->preamble_inst &&
       (uint64_t)(f->preamble_inst - u->preamble_inst) >
          (uint64_t)(u->instrs - f->instrs) * simdgroups)
      return false;
   return f->threads > u->threads || f->instrs < u->instrs;
}

static inline bool
agx_win32_address_fold_enabled(void)
{
   const char *env = getenv("APPLE_AGX_D3D_ADDRESS_FOLD");
   return !(env && env[0] == '0' && !env[1]);
}

/* agx_compile_shader_nir with the never-worse address fold, the fold tried
 * only when enabled. nir is compiled unfolded as before (and is left as
 * that compile leaves it); a clone is compiled folded when the fold changes
 * it, and out receives the better binary. *rewrites (may be NULL): the
 * fold's rewrite count. */
static inline enum agx_win32_address_fold_result
agx_win32_compile_address_fold_mode(nir_shader *nir, struct agx_shader_key *key,
                                    struct agx_shader_part *out, unsigned *rewrites, bool enabled)
{
   unsigned count = 0;
   nir_shader *folded = NULL;
   if (enabled) {
      folded = nir_shader_clone(NULL, nir);
      if (!agx_win32_fold_address_scale(folded, &count)) {
         ralloc_free(folded);
         folded = NULL;
      }
   }
   if (rewrites)
      *rewrites = count;
   struct agx_shader_key folded_key = *key;
   const unsigned simdgroups = agx_win32_address_fold_simdgroups(nir);
   agx_compile_shader_nir(nir, key, out);
   if (!folded)
      return AGX_WIN32_ADDRESS_FOLD_NONE;
   struct agx_shader_part alt;
   agx_compile_shader_nir(folded, &folded_key, &alt);
   ralloc_free(folded);
   if (!agx_win32_address_fold_better(&alt.info.stats, &out->info.stats, simdgroups)) {
      free(alt.binary);
      return AGX_WIN32_ADDRESS_FOLD_REJECTED;
   }
   free(out->binary);
   *out = alt;
   return AGX_WIN32_ADDRESS_FOLD_KEPT;
}

/* the production entry: the fold unless APPLE_AGX_D3D_ADDRESS_FOLD=0 */
static inline enum agx_win32_address_fold_result
agx_win32_compile_address_fold(nir_shader *nir, struct agx_shader_key *key,
                               struct agx_shader_part *out, unsigned *rewrites)
{
   return agx_win32_compile_address_fold_mode(nir, key, out, rewrites, agx_win32_address_fold_enabled());
}

#endif
