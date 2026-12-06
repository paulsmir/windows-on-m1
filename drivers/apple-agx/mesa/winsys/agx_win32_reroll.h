/* SPDX-License-Identifier: MIT
 * REROLL (APPLE_AGX_REROLL=1 every stage, =2 compute shaders only; anything
 * else off; read once): fold a run of k >= 3 adjacent, instruction-for-instruction identical copies of one piece
 * of control flow back into a loop of k trips.
 *
 * Why: DXC unrolls a loop whose counter indexes a resource array (here the
 * eight-cascade shadow loop of GravityMark's planet pixel shader and lighting
 * kernel, texture2DArray[8]) so that the index is constant.  The copies then
 * reach our compiler already unrolled (38 loops in the planet shader before
 * any of our passes).  Apple's Metal compile of the same source keeps the
 * loop.  The unrolled outer bodies are 19.9 / 13.0 KB (planet) and 22.4 KB
 * (lighting) of straight-line code against Apple's 8.9 / 5.4 / 10.7 KB; the
 * M1 GPU core's instruction cache is about 12 KB (third-party measurement).
 * Executed work per copy is unchanged by this pass; only the code footprint
 * and the per-copy register copies change (shader/AB note, 2026-12-06).
 *
 * Runs on the shader's early NIR, before agx_win32_lower_d3d_buffer_access
 * (the same place in the UMD's agx_shader_initialize and in the cost
 * fixture).
 *
 * The match is strict, so the loop computes the same values in the same
 * order as the copies (bit-exact):
 * - a unit is [the tail of the block before an if, the if, the phis at the
 *   head of the block after it]; for every unit but the first the tail is the
 *   whole block, for the first it is the same number of instructions taken
 *   from the end of its block;
 * - units match when their control flow has the same shape and every
 *   instruction has the same kind and attributes (opcode, intrinsic and its
 *   constant indices, texture op / dimension / indices, deref type and
 *   variable, jump type, bit sizes, swizzles); load_const and undef are not
 *   instructions of a unit, their values are compared at each use;
 * - every source position, across the k units, is one of: the same value
 *   inside each unit; the same value from before the run; equal constants;
 *   scalar integer constants c0 + i * d (any bit size 8..64, wrapping, the
 *   bits are reproduced exactly, so the consumer may be a float op); a value
 *   from before the run (or a constant) in the first unit and, in unit i >= 1,
 *   the same value of unit i - 1 (a carried value: a loop phi);
 * - a value of unit i is used only by unit i, by unit i + 1 in a carried
 *   position, or - for the last unit only - after the run (those uses are
 *   rewritten to the loop body's value, which dominates the exit);
 * - break / continue only inside loops of the unit itself.
 * Anything else leaves the copies as they are.
 *
 * The loop: header phis (counter, carried values), the first unit's code with
 * each affine constant computed from the counter at its use, then counter + 1
 * and a break when it reaches k at the bottom.  With an inner loop inside,
 * nir_opt_loop_unroll unrolls it again only when its terminator fires after
 * the first trip, i.e. for a run of two; hence k >= 3.  A run must also remove
 * at least AGX_WIN32_REROLL_MIN_SAVED unit instructions.
 */
#ifndef AGX_WIN32_REROLL_H
#define AGX_WIN32_REROLL_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_control_flow.h"
#include "util/hash_table.h"
#include "util/ralloc.h"

/* "1": every stage; "2": compute shaders only; anything else: off. */
static inline int
agx_win32_reroll_parse(const char *value)
{
   return value && (value[0] == '1' || value[0] == '2') && !value[1] ? value[0] - '0' : 0;
}

/* A benign race: every thread computes the same value. */
static inline bool
agx_win32_reroll_enabled(mesa_shader_stage stage)
{
   static int mode = -1;
   if (mode < 0)
      mode = agx_win32_reroll_parse(getenv("APPLE_AGX_REROLL"));
   return mode == 1 || (mode == 2 && stage == MESA_SHADER_COMPUTE);
}

/* A run is folded only when it removes at least this many unit instructions
 * (load_const / undef not counted): small copies gain nothing from a loop and
 * pay its counter. */
#define AGX_WIN32_REROLL_MIN_SAVED 128u

#define AGX_WIN32_REROLL_MAX_UNITS 64u

/* Host fixture only: define AGX_WIN32_REROLL_TRACE(...) before the include
 * to see why a candidate run was refused. */
#ifndef AGX_WIN32_REROLL_TRACE
#define AGX_WIN32_REROLL_TRACE(...) ((void)0)
#endif

/* Host fixture only (equivalence proof): when this is true, runs are folded
 * two units at a time with no size floor; nir_opt_loop_unroll then expands
 * each 2-trip loop again, and the final binary must equal the unfolded one. */
#ifndef AGX_WIN32_REROLL_PAIRS
#define AGX_WIN32_REROLL_PAIRS() 0
#endif

enum agx_win32_reroll_ev {
   AGX_REROLL_EV_INSTR,
   AGX_REROLL_EV_BLOCK,
   AGX_REROLL_EV_IF,
   AGX_REROLL_EV_ELSE,
   AGX_REROLL_EV_ENDIF,
   AGX_REROLL_EV_LOOP,
   AGX_REROLL_EV_ENDLOOP,
};

struct agx_win32_reroll_entry {
   enum agx_win32_reroll_ev ev;
   void *ptr; /* nir_instr *, nir_block *, nir_if *, nir_loop * */
};

struct agx_win32_reroll_seq {
   struct agx_win32_reroll_entry *e;
   unsigned n, cap;
};

static inline void
agx_win32_reroll_push(void *mem, struct agx_win32_reroll_seq *s, enum agx_win32_reroll_ev ev, void *ptr)
{
   if (s->n == s->cap) {
      s->cap = s->cap ? 2 * s->cap : 256;
      s->e = reralloc(mem, s->e, struct agx_win32_reroll_entry, s->cap);
   }
   s->e[s->n].ev = ev;
   s->e[s->n].ptr = ptr;
   s->n++;
}

static inline bool
agx_win32_reroll_skipped(const nir_instr *instr)
{
   return instr->type == nir_instr_type_load_const || instr->type == nir_instr_type_undef;
}

/* The instructions of a block that belong to a unit: no phis (when
 * skip_phis), no load_const / undef. */
static inline unsigned
agx_win32_reroll_block_count(nir_block *block, bool skip_phis)
{
   unsigned n = 0;
   nir_foreach_instr(instr, block) {
      if ((skip_phis && instr->type == nir_instr_type_phi) || agx_win32_reroll_skipped(instr))
         continue;
      ++n;
   }
   return n;
}

static void
agx_win32_reroll_walk_list(void *mem, struct agx_win32_reroll_seq *s, struct exec_list *list);

static void
agx_win32_reroll_walk_block(void *mem, struct agx_win32_reroll_seq *s, nir_block *block)
{
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_BLOCK, block);
   nir_foreach_instr(instr, block) {
      if (!agx_win32_reroll_skipped(instr))
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_INSTR, instr);
   }
}

static void
agx_win32_reroll_walk_list(void *mem, struct agx_win32_reroll_seq *s, struct exec_list *list)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      switch (node->type) {
      case nir_cf_node_block:
         agx_win32_reroll_walk_block(mem, s, nir_cf_node_as_block(node));
         break;
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_IF, nif);
         agx_win32_reroll_walk_list(mem, s, &nif->then_list);
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_ELSE, nif);
         agx_win32_reroll_walk_list(mem, s, &nif->else_list);
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_ENDIF, nif);
         break;
      }
      case nir_cf_node_loop: {
         nir_loop *loop = nir_cf_node_as_loop(node);
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_LOOP, loop);
         agx_win32_reroll_walk_list(mem, s, &loop->body);
         /* a continue construct is refused by the shape check */
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_ENDLOOP, loop);
         break;
      }
      default:
         break;
      }
   }
}

/* Unit `pre` [tail of tail_len instrs] + `nif` + phis of the following block. */
static void
agx_win32_reroll_unit_seq(void *mem, struct agx_win32_reroll_seq *s, nir_block *pre, unsigned tail_len,
                          nir_if *nif)
{
   s->n = 0;
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_BLOCK, pre);
   unsigned total = agx_win32_reroll_block_count(pre, true), skip = total - tail_len, seen = 0;
   nir_foreach_instr(instr, pre) {
      if (instr->type == nir_instr_type_phi || agx_win32_reroll_skipped(instr))
         continue;
      if (seen++ >= skip)
         agx_win32_reroll_push(mem, s, AGX_REROLL_EV_INSTR, instr);
   }
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_IF, nif);
   agx_win32_reroll_walk_list(mem, s, &nif->then_list);
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_ELSE, nif);
   agx_win32_reroll_walk_list(mem, s, &nif->else_list);
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_ENDIF, nif);
   nir_block *post = nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node));
   agx_win32_reroll_push(mem, s, AGX_REROLL_EV_BLOCK, post);
   nir_foreach_phi(phi, post)
      agx_win32_reroll_push(mem, s, AGX_REROLL_EV_INSTR, &phi->instr);
}

static bool
agx_win32_reroll_def_same(const nir_def *a, const nir_def *b)
{
   return a->bit_size == b->bit_size && a->num_components == b->num_components;
}

/* Kind and attributes, not sources. */
static bool
agx_win32_reroll_instr_same(nir_instr *a, nir_instr *b)
{
   if (a->type != b->type)
      return false;
   switch (a->type) {
   case nir_instr_type_alu: {
      nir_alu_instr *x = nir_instr_as_alu(a), *y = nir_instr_as_alu(b);
      if (x->op != y->op || x->no_signed_wrap != y->no_signed_wrap ||
          x->no_unsigned_wrap != y->no_unsigned_wrap || x->fp_math_ctrl != y->fp_math_ctrl ||
          !agx_win32_reroll_def_same(&x->def, &y->def))
         return false;
      for (unsigned i = 0; i < nir_op_infos[x->op].num_inputs; ++i) {
         if (memcmp(x->src[i].swizzle, y->src[i].swizzle, sizeof(x->src[i].swizzle)))
            return false;
      }
      return true;
   }
   case nir_instr_type_intrinsic: {
      nir_intrinsic_instr *x = nir_instr_as_intrinsic(a), *y = nir_instr_as_intrinsic(b);
      const nir_intrinsic_info *info = &nir_intrinsic_infos[x->intrinsic];
      if (x->intrinsic != y->intrinsic || x->num_components != y->num_components ||
          memcmp(x->const_index, y->const_index, sizeof(x->const_index)) || x->name != y->name)
         return false;
      return !info->has_dest || agx_win32_reroll_def_same(&x->def, &y->def);
   }
   case nir_instr_type_tex: {
      nir_tex_instr *x = nir_instr_as_tex(a), *y = nir_instr_as_tex(b);
      if (x->num_srcs != y->num_srcs || !agx_win32_reroll_def_same(&x->def, &y->def))
         return false;
      for (unsigned i = 0; i < x->num_srcs; ++i) {
         if (x->src[i].src_type != y->src[i].src_type)
            return false;
      }
      /* every scalar field: copies with the header, def and source array
       * cleared (both come from zeroed allocations) */
      nir_tex_instr cx = *x, cy = *y;
      memset(&cx.instr, 0, sizeof(cx.instr));
      memset(&cy.instr, 0, sizeof(cy.instr));
      memset(&cx.def, 0, sizeof(cx.def));
      memset(&cy.def, 0, sizeof(cy.def));
      cx.src = cy.src = NULL;
      return !memcmp(&cx, &cy, sizeof(cx));
   }
   case nir_instr_type_deref: {
      nir_deref_instr *x = nir_instr_as_deref(a), *y = nir_instr_as_deref(b);
      if (x->deref_type != y->deref_type || x->modes != y->modes || x->type != y->type ||
          !agx_win32_reroll_def_same(&x->def, &y->def))
         return false;
      switch (x->deref_type) {
      case nir_deref_type_var:
         return x->var == y->var;
      case nir_deref_type_array:
      case nir_deref_type_ptr_as_array:
         return x->arr.in_bounds == y->arr.in_bounds;
      case nir_deref_type_struct:
         return x->strct.index == y->strct.index;
      case nir_deref_type_array_wildcard:
         return true;
      case nir_deref_type_cast:
         return x->cast.ptr_stride == y->cast.ptr_stride && x->cast.align_mul == y->cast.align_mul &&
                x->cast.align_offset == y->cast.align_offset;
      default:
         return false;
      }
   }
   case nir_instr_type_jump:
      return nir_instr_as_jump(a)->type == nir_instr_as_jump(b)->type &&
             (nir_instr_as_jump(a)->type == nir_jump_break || nir_instr_as_jump(a)->type == nir_jump_continue ||
              nir_instr_as_jump(a)->type == nir_jump_halt);
   case nir_instr_type_phi: {
      nir_phi_instr *x = nir_instr_as_phi(a), *y = nir_instr_as_phi(b);
      return exec_list_length(&x->srcs) == exec_list_length(&y->srcs) &&
             agx_win32_reroll_def_same(&x->def, &y->def);
   }
   default:
      return false; /* calls, parallel copies, ... */
   }
}

/* A source's class in one unit. */
enum agx_win32_reroll_cls {
   AGX_REROLL_INT,   /* a value of the same unit: id */
   AGX_REROLL_PREV,  /* a value of the previous unit: id */
   AGX_REROLL_EXT,   /* a value from before the run: def */
   AGX_REROLL_CONST, /* load_const: value(s) */
   AGX_REROLL_UNDEF,
   AGX_REROLL_BAD,
};

struct agx_win32_reroll_src {
   enum agx_win32_reroll_cls cls;
   unsigned id;
   nir_def *def;
   uint64_t value[NIR_MAX_VEC_COMPONENTS];
};

struct agx_win32_reroll_state {
   void *mem;
   unsigned units;                /* k */
   struct agx_win32_reroll_seq seq[AGX_WIN32_REROLL_MAX_UNITS];
   struct hash_table *where;      /* nir_def * / nir_block * / nir_instr * / nir_if * -> (unit + 1) << 20 | (idx + 1) */
   /* actions on unit 0 */
   struct agx_win32_reroll_affine {
      nir_src *src;
      uint64_t c0, d;
      unsigned bit_size;
   } *affine;
   unsigned n_affine;
   struct agx_win32_reroll_carry {
      nir_src *src;
      struct agx_win32_reroll_src init;
      nir_def *back; /* unit 0's value that unit i + 1 reads */
   } *carry;
   unsigned n_carry;
   /* per-position scratch, AGX_WIN32_REROLL_MAX_UNITS entries each, on the
    * heap: the UMD's stack-frame gate allows 16 KiB per function */
   struct agx_win32_reroll_src *cls;
   struct agx_win32_reroll_collect *col;
};

#define AGX_REROLL_KEY(unit, idx) ((void *)(uintptr_t)((((uintptr_t)(unit) + 1u) << 20) | ((uintptr_t)(idx) + 1u)))

static bool
agx_win32_reroll_lookup(struct agx_win32_reroll_state *st, const void *key, unsigned *unit, unsigned *idx)
{
   struct hash_entry *he = _mesa_hash_table_search(st->where, key);
   if (!he)
      return false;
   uintptr_t v = (uintptr_t)he->data;
   *unit = (unsigned)(v >> 20) - 1u;
   *idx = (unsigned)(v & 0xfffffu) - 1u;
   return true;
}

static void
agx_win32_reroll_classify(struct agx_win32_reroll_state *st, unsigned unit, nir_src *src,
                          struct agx_win32_reroll_src *out)
{
   memset(out, 0, sizeof(*out));
   nir_def *def = src->ssa;
   nir_instr *parent = nir_def_instr(def);
   unsigned u, idx;
   if (parent->type == nir_instr_type_load_const) {
      nir_load_const_instr *lc = nir_instr_as_load_const(parent);
      out->cls = AGX_REROLL_CONST;
      out->def = def;
      for (unsigned c = 0; c < def->num_components; ++c)
         out->value[c] = nir_const_value_as_uint(lc->value[c], def->bit_size);
   } else if (parent->type == nir_instr_type_undef) {
      out->cls = AGX_REROLL_UNDEF;
      out->def = def;
   } else if (agx_win32_reroll_lookup(st, def, &u, &idx)) {
      out->id = idx;
      out->cls = u == unit ? AGX_REROLL_INT : u + 1u == unit ? AGX_REROLL_PREV : AGX_REROLL_BAD;
   } else {
      out->cls = AGX_REROLL_EXT;
      out->def = def;
   }
}

static uint64_t
agx_win32_reroll_mask(unsigned bit_size)
{
   return bit_size >= 64 ? ~0ull : ((1ull << bit_size) - 1ull);
}

/* One source position across all units: true when it is one of the allowed
 * patterns; records the affine / carried action for unit 0's src. */
static bool
agx_win32_reroll_position(struct agx_win32_reroll_state *st, nir_src **srcs)
{
   struct agx_win32_reroll_src *c = st->cls;
   for (unsigned u = 0; u < st->units; ++u) {
      agx_win32_reroll_classify(st, u, srcs[u], &c[u]);
      if (c[u].cls == AGX_REROLL_BAD)
         return false;
   }
   const nir_def *d0 = srcs[0]->ssa;
   bool same = true;
   for (unsigned u = 1; u < st->units && same; ++u) {
      if (c[u].cls != c[0].cls)
         same = false;
      else if (c[0].cls == AGX_REROLL_INT && c[u].id != c[0].id)
         same = false;
      else if (c[0].cls == AGX_REROLL_EXT && c[u].def != c[0].def)
         same = false;
      else if ((c[0].cls == AGX_REROLL_CONST || c[0].cls == AGX_REROLL_UNDEF) &&
               (srcs[u]->ssa->bit_size != d0->bit_size || srcs[u]->ssa->num_components != d0->num_components))
         return false;
      else if (c[0].cls == AGX_REROLL_CONST &&
               memcmp(c[u].value, c[0].value, sizeof(c[0].value[0]) * d0->num_components))
         same = false;
   }
   if (same)
      return c[0].cls != AGX_REROLL_PREV;
   /* affine scalar integer constants */
   bool all_const = true;
   for (unsigned u = 0; u < st->units; ++u)
      all_const &= c[u].cls == AGX_REROLL_CONST;
   if (all_const) {
      const unsigned bs = d0->bit_size;
      if (d0->num_components != 1 || (bs != 8 && bs != 16 && bs != 32 && bs != 64))
         return false;
      const uint64_t m = agx_win32_reroll_mask(bs), d = (c[1].value[0] - c[0].value[0]) & m;
      for (unsigned u = 2; u < st->units; ++u) {
         if (((c[0].value[0] + (uint64_t)u * d) & m) != c[u].value[0])
            return false;
      }
      st->affine = reralloc(st->mem, st->affine, struct agx_win32_reroll_affine, st->n_affine + 1);
      st->affine[st->n_affine++] = (struct agx_win32_reroll_affine){srcs[0], c[0].value[0], d, bs};
      return true;
   }
   /* carried: before the run in unit 0, the same value of the previous unit after */
   if (c[0].cls != AGX_REROLL_EXT && c[0].cls != AGX_REROLL_CONST && c[0].cls != AGX_REROLL_UNDEF)
      return false;
   for (unsigned u = 1; u < st->units; ++u) {
      if (c[u].cls != AGX_REROLL_PREV || c[u].id != c[1].id)
         return false;
   }
   struct agx_win32_reroll_entry *e = &st->seq[0].e[c[1].id];
   if (e->ev != AGX_REROLL_EV_INSTR)
      return false;
   nir_def *back = nir_instr_def((nir_instr *)e->ptr);
   if (!back || back->bit_size != d0->bit_size || back->num_components != d0->num_components)
      return false;
   st->carry = reralloc(st->mem, st->carry, struct agx_win32_reroll_carry, st->n_carry + 1);
   st->carry[st->n_carry++] = (struct agx_win32_reroll_carry){srcs[0], c[0], back};
   return true;
}

struct agx_win32_reroll_collect {
   nir_src *src[NIR_MAX_VEC_COMPONENTS * 4 + 16];
   unsigned n;
   bool overflow;
};

static bool
agx_win32_reroll_collect_cb(nir_src *src, void *data)
{
   struct agx_win32_reroll_collect *c = data;
   if (c->n == ARRAY_SIZE(c->src)) {
      c->overflow = true;
      return false;
   }
   c->src[c->n++] = src;
   return true;
}

/* Shapes and attributes of units 0..k-1 equal; ids assigned. */
static bool
agx_win32_reroll_shapes(struct agx_win32_reroll_state *st)
{
   _mesa_hash_table_clear(st->where, NULL);
   const struct agx_win32_reroll_seq *s0 = &st->seq[0];
   for (unsigned u = 0; u < st->units; ++u) {
      const struct agx_win32_reroll_seq *s = &st->seq[u];
      if (s->n != s0->n) {
         AGX_WIN32_REROLL_TRACE("reroll: unit %u has %u entries, unit 0 %u\n", u, s->n, s0->n);
         return false;
      }
      unsigned depth = 0;
      for (unsigned i = 0; i < s->n; ++i) {
         if (s->e[i].ev != s0->e[i].ev) {
            AGX_WIN32_REROLL_TRACE("reroll: unit %u entry %u kind %d vs %d\n", u, i, s->e[i].ev, s0->e[i].ev);
            return false;
         }
         switch (s->e[i].ev) {
         case AGX_REROLL_EV_INSTR: {
            nir_instr *instr = s->e[i].ptr;
            if (!agx_win32_reroll_instr_same(s0->e[i].ptr, instr)) {
               AGX_WIN32_REROLL_TRACE("reroll: unit %u entry %u/%u differs\n", u, i, s->n);
#ifdef AGX_WIN32_REROLL_TRACE_INSTR
               AGX_WIN32_REROLL_TRACE_INSTR((nir_instr *)s0->e[i].ptr, instr);
#endif
               return false;
            }
            if (instr->type == nir_instr_type_jump && depth == 0 &&
                nir_instr_as_jump(instr)->type != nir_jump_halt)
               return false; /* a break / continue of an enclosing loop */
            _mesa_hash_table_insert(st->where, instr, AGX_REROLL_KEY(u, i));
            nir_def *def = nir_instr_def(instr);
            if (def)
               _mesa_hash_table_insert(st->where, def, AGX_REROLL_KEY(u, i));
            break;
         }
         case AGX_REROLL_EV_BLOCK:
            /* the first block (pre) is outside the unit's values but its id
             * maps phi predecessors */
            _mesa_hash_table_insert(st->where, s->e[i].ptr, AGX_REROLL_KEY(u, i));
            break;
         case AGX_REROLL_EV_IF:
            _mesa_hash_table_insert(st->where, s->e[i].ptr, AGX_REROLL_KEY(u, i));
            break;
         case AGX_REROLL_EV_LOOP: {
            nir_loop *loop = s->e[i].ptr;
            if (nir_loop_has_continue_construct(loop))
               return false;
            ++depth;
            break;
         }
         case AGX_REROLL_EV_ENDLOOP:
            --depth;
            break;
         default:
            break;
         }
      }
   }
   return true;
}

/* Sources of every position; the actions for unit 0. */
static bool
agx_win32_reroll_sources(struct agx_win32_reroll_state *st)
{
   st->n_affine = st->n_carry = 0;
   const struct agx_win32_reroll_seq *s0 = &st->seq[0];
   nir_src *pos[AGX_WIN32_REROLL_MAX_UNITS];
   for (unsigned i = 0; i < s0->n; ++i) {
      if (s0->e[i].ev == AGX_REROLL_EV_IF) {
         for (unsigned u = 0; u < st->units; ++u)
            pos[u] = &((nir_if *)st->seq[u].e[i].ptr)->condition;
         if (!agx_win32_reroll_position(st, pos))
            return false;
         continue;
      }
      if (s0->e[i].ev != AGX_REROLL_EV_INSTR)
         continue;
      nir_instr *i0 = s0->e[i].ptr;
      if (i0->type == nir_instr_type_phi) {
         nir_foreach_phi_src(ps0, nir_instr_as_phi(i0)) {
            unsigned pu, pidx;
            if (!agx_win32_reroll_lookup(st, ps0->pred, &pu, &pidx) || pu != 0)
               return false;
            for (unsigned u = 0; u < st->units; ++u) {
               nir_phi_src *found = NULL;
               nir_foreach_phi_src(ps, nir_instr_as_phi((nir_instr *)st->seq[u].e[i].ptr)) {
                  unsigned qu, qidx;
                  if (agx_win32_reroll_lookup(st, ps->pred, &qu, &qidx) && qu == u && qidx == pidx)
                     found = ps;
               }
               if (!found)
                  return false;
               pos[u] = &found->src;
            }
            if (!agx_win32_reroll_position(st, pos))
               return false;
         }
         continue;
      }
      struct agx_win32_reroll_collect *col = st->col;
      for (unsigned u = 0; u < st->units; ++u) {
         col[u].n = 0;
         col[u].overflow = false;
         nir_foreach_src((nir_instr *)st->seq[u].e[i].ptr, agx_win32_reroll_collect_cb, &col[u]);
         if (col[u].overflow || col[u].n != col[0].n)
            return false;
      }
      for (unsigned j = 0; j < col[0].n; ++j) {
         for (unsigned u = 0; u < st->units; ++u)
            pos[u] = col[u].src[j];
         if (!agx_win32_reroll_position(st, pos))
            return false;
      }
   }
   return true;
}

/* Uses of unit values: inside the run (own unit, or carried by the next) or,
 * for the last unit, after the run. Fills `rewrite` with (last def, unit-0 def)
 * pairs. */
static bool
agx_win32_reroll_uses(struct agx_win32_reroll_state *st, nir_def ***rewrite, unsigned *n_rewrite)
{
   *n_rewrite = 0;
   for (unsigned u = 0; u < st->units; ++u) {
      const struct agx_win32_reroll_seq *s = &st->seq[u];
      for (unsigned i = 0; i < s->n; ++i) {
         if (s->e[i].ev != AGX_REROLL_EV_INSTR)
            continue;
         nir_def *def = nir_instr_def((nir_instr *)s->e[i].ptr);
         if (!def)
            continue;
         bool outside = false;
         nir_foreach_use_including_if(use, def) {
            const void *user = nir_src_is_if(use) ? (const void *)nir_src_use_if(use)
                                                  : (const void *)nir_src_use_instr(use);
            unsigned qu, qidx;
            if (agx_win32_reroll_lookup(st, user, &qu, &qidx)) {
               if (qu != u && qu != u + 1u)
                  return false;
            } else {
               outside = true;
            }
         }
         if (!outside)
            continue;
         if (u + 1u != st->units)
            return false;
         *rewrite = reralloc(st->mem, *rewrite, nir_def *, 2 * (*n_rewrite + 1));
         (*rewrite)[2 * *n_rewrite] = def;
         (*rewrite)[2 * *n_rewrite + 1] = nir_instr_def((nir_instr *)st->seq[0].e[i].ptr);
         ++*n_rewrite;
      }
   }
   return true;
}

/* nir_phi_instr_add_src on a phi already in the IR: link the use as the
 * instruction insertion would. */
static void
agx_win32_reroll_phi_src(nir_phi_instr *phi, nir_block *pred, nir_def *value)
{
   nir_phi_src *ps = nir_phi_instr_add_src(phi, pred, value);
   list_addtail(&ps->src.use_link, &value->uses);
}

/* Every initial value dominates the loop: a value from before the run, or a
 * constant / undef that step 1 moved in front of it. */
static nir_def *
agx_win32_reroll_init_value(const struct agx_win32_reroll_src *init)
{
   return init->def;
}

/* The transform for a validated run of st->units units starting with `nif0`;
 * `first` is the first instruction of unit 0's tail (NULL when empty). */
static void
agx_win32_reroll_apply(struct agx_win32_reroll_state *st, nir_function_impl *impl, nir_block *pre0,
                       nir_instr *first, nir_if *nif0, nir_if *nif_last, nir_def **rewrite, unsigned n_rewrite)
{
   /* 1. Constants and undefs inside the run move in front of it, so they
    *    dominate the loop and everything after the run. */
   nir_cursor front = first ? nir_before_instr(first) : nir_after_block_before_jump(pre0);
   nir_block *end_block = nir_cf_node_as_block(nir_cf_node_next(&nif_last->cf_node));
   {
      bool in = !first;
      nir_foreach_instr_safe(instr, pre0) {
         if (instr == first)
            in = true;
         if (in && agx_win32_reroll_skipped(instr) && instr != first)
            nir_instr_move(front, instr);
      }
      for (nir_cf_node *node = &nif0->cf_node; node; node = nir_cf_node_next(node)) {
         nir_foreach_block_in_cf_node_safe(block, node) {
            if (block == end_block)
               break;
            nir_foreach_instr_safe(instr, block) {
               if (agx_win32_reroll_skipped(instr))
                  nir_instr_move(front, instr);
            }
         }
         if (node == &end_block->cf_node)
            break;
      }
   }
   /* 2. Uses after the run read the loop body's value. */
   for (unsigned r = 0; r < n_rewrite; ++r)
      nir_def_rewrite_uses(rewrite[2 * r], rewrite[2 * r + 1]);

   /* 3. Unit 0 out, units 1..k-1 out and deleted. */
   nir_block *post0 = nir_cf_node_as_block(nir_cf_node_next(&nif0->cf_node));
   nir_cf_list a, rest;
   nir_cursor where = nir_cf_extract(&a, first ? nir_before_instr(first) : nir_after_block_before_jump(pre0),
                                     nir_after_phis(post0));
   nir_cursor where2 = nir_cf_extract(&rest, where, nir_after_phis(end_block));
   nir_cf_delete(&rest);

   /* 4. The loop. */
   nir_builder b = nir_builder_at(where2);
   nir_loop *loop = nir_push_loop(&b);
   nir_phi_instr *counter = nir_phi_instr_create(b.shader);
   nir_def_init(&counter->instr, &counter->def, 1, 32);
   nir_builder_instr_insert(&b, &counter->instr);
   nir_phi_instr **carried = ralloc_array(st->mem, nir_phi_instr *, st->n_carry ? st->n_carry : 1);
   for (unsigned c = 0; c < st->n_carry; ++c) {
      carried[c] = nir_phi_instr_create(b.shader);
      nir_def_init(&carried[c]->instr, &carried[c]->def, st->carry[c].back->num_components,
                   st->carry[c].back->bit_size);
      nir_builder_instr_insert(&b, &carried[c]->instr);
   }
   nir_cf_reinsert(&a, b.cursor);
   b.cursor = nir_after_cf_list(&loop->body);
   nir_def *next = nir_iadd_imm(&b, &counter->def, 1);
   nir_break_if(&b, nir_uge_imm(&b, next, st->units));
   nir_pop_loop(&b, loop);

   nir_block *preheader = nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   nir_block *latch = nir_loop_last_block(loop);
   b.cursor = nir_after_block_before_jump(preheader);
   agx_win32_reroll_phi_src(counter, preheader, nir_imm_int(&b, 0));
   agx_win32_reroll_phi_src(counter, latch, next);
   for (unsigned c = 0; c < st->n_carry; ++c) {
      agx_win32_reroll_phi_src(carried[c], preheader, agx_win32_reroll_init_value(&st->carry[c].init));
      agx_win32_reroll_phi_src(carried[c], latch, st->carry[c].back);
   }
   /* each affine value right before its use (at the end of the predecessor
    * for a phi), so none is live across the body */
   for (unsigned f = 0; f < st->n_affine; ++f) {
      const struct agx_win32_reroll_affine *af = &st->affine[f];
      nir_instr *user = nir_src_use_instr(af->src); /* if conditions are 1-bit: never affine */
      if (user->type == nir_instr_type_phi) {
         nir_foreach_phi_src(ps, nir_instr_as_phi(user)) {
            if (&ps->src == af->src)
               b.cursor = nir_after_block_before_jump(ps->pred);
         }
      } else {
         b.cursor = nir_before_instr(user);
      }
      nir_def *i = nir_u2uN(&b, &counter->def, af->bit_size);
      nir_def *v = af->d ? nir_iadd(&b, nir_imm_intN_t(&b, (int64_t)af->c0, af->bit_size),
                                    nir_imul(&b, i, nir_imm_intN_t(&b, (int64_t)af->d, af->bit_size)))
                         : nir_imm_intN_t(&b, (int64_t)af->c0, af->bit_size);
      nir_src_rewrite(af->src, v);
   }
   for (unsigned c = 0; c < st->n_carry; ++c)
      nir_src_rewrite(st->carry[c].src, &carried[c]->def);
   (void)impl;
}

/* A candidate run starting at the if `nif0` in a CF list: the number of
 * units kept (0 when nothing is rerolled). */
static unsigned
agx_win32_reroll_try(struct agx_win32_reroll_state *st, nir_function_impl *impl, nir_if *nif0)
{
   nir_if *ifs[AGX_WIN32_REROLL_MAX_UNITS];
   unsigned found = 0;
   for (nir_cf_node *node = &nif0->cf_node; node && found < AGX_WIN32_REROLL_MAX_UNITS;) {
      if (node->type != nir_cf_node_if)
         break;
      ifs[found++] = nir_cf_node_as_if(node);
      nir_cf_node *block = nir_cf_node_next(node);
      node = block ? nir_cf_node_next(block) : NULL;
   }
   AGX_WIN32_REROLL_TRACE("reroll: candidate with %u sibling ifs\n", found);
   const bool pairs = AGX_WIN32_REROLL_PAIRS();
   if (pairs && found > 2)
      found = 2;
   if (found < (pairs ? 2u : 3u))
      return 0;
   nir_block *pre0 = nir_cf_node_as_block(nir_cf_node_prev(&nif0->cf_node));
   /* the tail length every unit but the first has */
   nir_block *pre1 = nir_cf_node_as_block(nir_cf_node_prev(&ifs[1]->cf_node));
   const unsigned tail = agx_win32_reroll_block_count(pre1, true);
   if (agx_win32_reroll_block_count(pre0, true) < tail) {
      AGX_WIN32_REROLL_TRACE("reroll: found=%u first tail %u < %u\n", found,
                             agx_win32_reroll_block_count(pre0, true), tail);
      return 0;
   }
   for (unsigned k = found; k >= (pairs ? 2u : 3u); --k) {
      st->units = k;
      for (unsigned u = 0; u < k; ++u) {
         nir_block *pre = nir_cf_node_as_block(nir_cf_node_prev(&ifs[u]->cf_node));
         if (u && agx_win32_reroll_block_count(pre, true) != tail) {
            AGX_WIN32_REROLL_TRACE("reroll: k=%u unit %u tail %u != %u\n", k, u,
                                   agx_win32_reroll_block_count(pre, true), tail);
            goto next_k;
         }
         agx_win32_reroll_unit_seq(st->mem, &st->seq[u], pre, tail, ifs[u]);
      }
      {
         unsigned instrs = 0;
         for (unsigned i = 0; i < st->seq[0].n; ++i)
            instrs += st->seq[0].e[i].ev == AGX_REROLL_EV_INSTR;
         if (!pairs && instrs * (k - 1u) < AGX_WIN32_REROLL_MIN_SAVED) {
            AGX_WIN32_REROLL_TRACE("reroll: k=%u saves %u < %u\n", k, instrs * (k - 1u), AGX_WIN32_REROLL_MIN_SAVED);
            goto next_k;
         }
      }
      if (!agx_win32_reroll_shapes(st)) {
         AGX_WIN32_REROLL_TRACE("reroll: k=%u found=%u tail=%u shapes differ\n", k, found, tail);
         goto next_k;
      }
      if (!agx_win32_reroll_sources(st)) {
         AGX_WIN32_REROLL_TRACE("reroll: k=%u found=%u tail=%u sources refused\n", k, found, tail);
         goto next_k;
      }
      {
         nir_def **rewrite = NULL;
         unsigned n_rewrite = 0;
         if (!agx_win32_reroll_uses(st, &rewrite, &n_rewrite)) {
            AGX_WIN32_REROLL_TRACE("reroll: k=%u uses refused\n", k);
            goto next_k;
         }
         nir_instr *first = NULL;
         if (tail) {
            /* the first tail instruction of unit 0 */
            for (unsigned i = 0; i < st->seq[0].n; ++i) {
               if (st->seq[0].e[i].ev == AGX_REROLL_EV_INSTR) {
                  first = st->seq[0].e[i].ptr;
                  break;
               }
            }
         }
         agx_win32_reroll_apply(st, impl, pre0, first, nif0, ifs[k - 1], rewrite, n_rewrite);
         return k;
      }
   next_k:;
   }
   return 0;
}

static unsigned
agx_win32_reroll_list(struct agx_win32_reroll_state *st, nir_function_impl *impl, struct exec_list *list,
                      unsigned *units)
{
   unsigned runs = 0;
   bool progress = true;
   while (progress) {
      progress = false;
      foreach_list_typed(nir_cf_node, node, node, list) {
         if (node->type == nir_cf_node_if) {
            const unsigned k = agx_win32_reroll_try(st, impl, nir_cf_node_as_if(node));
            if (k) {
               ++runs;
               *units += k;
               progress = true; /* the list changed: start over */
               break;
            }
         }
      }
   }
   /* nested lists (the new loops' bodies included: a run of runs is not
    * folded again, its units are no longer siblings) */
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         runs += agx_win32_reroll_list(st, impl, &nif->then_list, units);
         runs += agx_win32_reroll_list(st, impl, &nif->else_list, units);
      } else if (node->type == nir_cf_node_loop) {
         runs += agx_win32_reroll_list(st, impl, &nir_cf_node_as_loop(node)->body, units);
      }
   }
   return runs;
}

/* The pass. `runs` / `units` (may be NULL): runs folded and units in them. */
static bool
agx_win32_reroll_unrolled(nir_shader *nir, unsigned *runs_out, unsigned *units_out)
{
   unsigned runs = 0, units = 0;
   if (agx_win32_reroll_enabled(nir->info.stage)) {
      nir_foreach_function_impl(impl, nir) {
         struct agx_win32_reroll_state st;
         memset(&st, 0, sizeof(st));
         st.mem = ralloc_context(NULL);
         st.where = _mesa_pointer_hash_table_create(st.mem);
         st.cls = ralloc_array(st.mem, struct agx_win32_reroll_src, AGX_WIN32_REROLL_MAX_UNITS);
         st.col = ralloc_array(st.mem, struct agx_win32_reroll_collect, AGX_WIN32_REROLL_MAX_UNITS);
         const unsigned r = agx_win32_reroll_list(&st, impl, &impl->body, &units);
         runs += r;
         nir_progress(r > 0, impl, nir_metadata_none);
         ralloc_free(st.mem);
      }
   }
   if (runs_out)
      *runs_out = runs;
   if (units_out)
      *units_out = units;
   return runs > 0;
}

#endif
