/* SHARED-NARROW (tests/test_shared_narrow.py): random compute shaders and hand-written cases, one workgroup of 8
 * invocations run by a small NIR interpreter before and after the pass. What every invocation writes to device memory
 * must not change. Threadgroup memory starts with zeros, and again with random bytes; with random bytes a shader that
 * reads a byte nobody stored is not compared, but the pass may not make a shader do so.
 * Prints "SHAREDNARROW seeds <n> narrowed <n> wrong <n> compared-random <n>" and per hand-written case
 * "NARROWCASE <name> narrowed|kept same|WRONG", and "UNDEFINED one-value|WRONG" (sn_undefined_is_one_value). */

__attribute__((weak)) bool
agx_win32_shared_narrow(nir_shader *nir)
{
   return false;
}

#define SN_LANES 8
#define SN_BYTES 512
#define SN_TRACE 256
struct sn_run {
   nir_const_value *values; /* per invocation, 4 per def */
   unsigned defs, shared_size, steps;
   uint8_t mem[SN_BYTES], stored[SN_BYTES];
   uint32_t trace[SN_LANES][SN_TRACE];
   unsigned stores[SN_LANES];
   nir_block *pred[SN_LANES];
   uint32_t left, again; /* invocations at a break, a continue of the innermost loop */
   bool failed, undefined;
};

static nir_const_value *
sn_value(struct sn_run *r, unsigned lane, nir_def *def)
{
   return &r->values[(lane * r->defs + def->index) * 4];
}

/* What a buffer holds: the compiler knows nothing about it, invocations differ */
static uint32_t
sn_buffer(uint32_t address, unsigned lane)
{
   uint32_t v = (address + 1) * 2654435761u ^ (lane + 1) * 40503u;
   v ^= v >> 15;
   return address >= 0x4000 ? 2 * (v & 3) : address >= 0x3000 ? v % 40 : address >= 0x2000 ? v & 7 : v * 2246822519u;
}

static void
sn_shared(struct sn_run *r, unsigned lane, nir_intrinsic_instr *intr)
{
   const bool store = intr->intrinsic == nir_intrinsic_store_shared, atomic = intr->intrinsic == nir_intrinsic_shared_atomic;
   nir_const_value *value = store ? sn_value(r, lane, intr->src[0].ssa) : sn_value(r, lane, &intr->def);
   nir_def *data = store ? intr->src[0].ssa : &intr->def;
   const unsigned bytes = data->bit_size / 8;
   const unsigned at = sn_value(r, lane, intr->src[store].ssa)->u16 + nir_intrinsic_base(intr);
   if (at % bytes || at + bytes * data->num_components > r->shared_size ||
       (!atomic && at % nir_intrinsic_align_mul(intr) != nir_intrinsic_align_offset(intr) % nir_intrinsic_align_mul(intr))) {
      r->failed = true;
      return;
   }
   for (unsigned c = 0; c < data->num_components; ++c) {
      if (store && !(nir_intrinsic_write_mask(intr) & (1u << c)))
         continue;
      uint8_t *mem = &r->mem[at + c * bytes], *stored = &r->stored[at + c * bytes];
      if (!store) {
         for (unsigned i = 0; i < bytes; ++i)
            r->undefined |= !stored[i];
         memset(&value[c], 0, sizeof(*value));
         memcpy(&value[c], mem, bytes);
      }
      if (atomic) {
         const uint32_t sum = value[c].u32 + sn_value(r, lane, intr->src[1].ssa)->u32;
         memcpy(mem, &sum, bytes);
      } else if (store) {
         memcpy(mem, &value[c], bytes);
      }
      if (store || atomic)
         memset(stored, 1, bytes);
   }
}

static void
sn_block(struct sn_run *r, nir_block *block, uint32_t *mask)
{
   for (unsigned lane = 0; lane < SN_LANES; ++lane) {
      nir_const_value phis[64];
      unsigned n = 0;
      if (!(*mask & (1u << lane)))
         continue;
      nir_foreach_phi(phi, block) {
         nir_foreach_phi_src(src, phi) {
            if (src->pred == r->pred[lane] && n < 64)
               phis[n] = *sn_value(r, lane, src->src.ssa);
         }
         ++n;
      }
      n = 0;
      nir_foreach_phi(phi, block)
         *sn_value(r, lane, &phi->def) = phis[n++];
      r->pred[lane] = block;
   }

   nir_foreach_instr(instr, block) {
      if (instr->type == nir_instr_type_jump) {
         *(nir_instr_as_jump(instr)->type == nir_jump_break ? &r->left : &r->again) |= *mask;
         *mask = 0;
         return;
      }
      nir_def *def = nir_instr_def(instr);
      for (unsigned lane = 0; lane < SN_LANES; ++lane) {
         if (!(*mask & (1u << lane)) || instr->type == nir_instr_type_phi)
            continue;
         nir_const_value *out = def ? sn_value(r, lane, def) : NULL;
         if (instr->type == nir_instr_type_load_const) {
            memcpy(out, nir_instr_as_load_const(instr)->value, def->num_components * sizeof(*out));
         } else if (instr->type == nir_instr_type_undef) {
            memset(out, 0, 4 * sizeof(*out));
         } else if (instr->type == nir_instr_type_alu) {
            eb_alu(&r->values[lane * r->defs * 4], nir_instr_as_alu(instr));
         } else if (instr->type == nir_instr_type_intrinsic) {
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_load_local_invocation_id:
               memset(out, 0, 4 * sizeof(*out));
               out[0].u32 = lane;
               break;
            case nir_intrinsic_load_global:
               out[0].u32 = sn_buffer(sn_value(r, lane, intr->src[0].ssa)->u64, lane);
               break;
            case nir_intrinsic_store_global:
               if (r->stores[lane] < SN_TRACE)
                  r->trace[lane][r->stores[lane]++] = sn_value(r, lane, intr->src[0].ssa)->u32;
               else
                  r->failed = true;
               break;
            case nir_intrinsic_load_shared:
            case nir_intrinsic_store_shared:
            case nir_intrinsic_shared_atomic:
               sn_shared(r, lane, intr);
               break;
            case nir_intrinsic_barrier:
               break; /* the invocations run in step */
            default:
               r->failed = true;
            }
         } else {
            r->failed = true;
         }
      }
   }
   r->failed |= ++r->steps > 100000;
}

/* Runs the list for the invocations of mask, returns those that reach its end */
static uint32_t
sn_list(struct sn_run *r, struct exec_list *list, uint32_t mask)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (r->failed || !mask)
         return mask;
      if (node->type == nir_cf_node_block) {
         sn_block(r, nir_cf_node_as_block(node), &mask);
      } else if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         uint32_t yes = 0;
         for (unsigned lane = 0; lane < SN_LANES; ++lane)
            yes |= (uint32_t)sn_value(r, lane, nif->condition.ssa)->b << lane;
         const uint32_t behind = sn_list(r, &nif->then_list, mask & yes);
         mask = behind | sn_list(r, &nif->else_list, mask & ~yes);
      } else {
         const uint32_t left = r->left, again = r->again;
         r->left = 0;
         while (mask && !r->failed) {
            r->again = 0;
            mask = sn_list(r, &nir_cf_node_as_loop(node)->body, mask) | r->again;
         }
         mask = r->left;
         r->left = left;
         r->again = again;
      }
   }
   return mask;
}

static void
sn_start(struct sn_run *r, nir_shader *nir, const uint8_t *memory)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_index_ssa_defs(impl);
   memset(r, 0, sizeof(*r));
   r->defs = impl->ssa_alloc;
   r->shared_size = nir->info.shared_size;
   r->values = calloc(SN_LANES * r->defs * 4, sizeof(nir_const_value));
   memcpy(r->mem, memory, SN_BYTES);
   sn_list(r, &impl->body, BITFIELD_MASK(SN_LANES));
   free(r->values);
}

/* fill 0: zeros. *compared: false when the old shader leaves its memory, or reads random bytes that nobody stored */
static bool
sn_same(nir_shader *a, nir_shader *b, uint32_t fill, bool *compared)
{
   struct sn_run *r = malloc(2 * sizeof(*r));
   uint8_t memory[SN_BYTES];
   for (unsigned i = 0; i < SN_BYTES; ++i)
      memory[i] = (fill * (i + 3) * 2654435761u) >> 23;
   sn_start(&r[0], a, memory);
   *compared = !r[0].failed && (!fill || !r[0].undefined);
   bool same = false;
   if (*compared) {
      sn_start(&r[1], b, memory);
      same = !r[1].failed && r[0].undefined >= r[1].undefined && !memcmp(r[0].stores, r[1].stores, sizeof(r[0].stores)) &&
             !memcmp(r[0].trace, r[1].trace, sizeof(r[0].trace));
   }
   free(r);
   return same;
}

static unsigned
sn_narrow_accesses(nir_shader *nir)
{
   unsigned n = 0;
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         n += (intr->intrinsic == nir_intrinsic_load_shared && intr->def.bit_size == 16) ||
              (intr->intrinsic == nir_intrinsic_store_shared && nir_src_bit_size(intr->src[0]) == 16);
      }
   }
   return n;
}

/* ---- random shaders ---- */
struct sn_array {
   unsigned base, stride, count; /* bytes, words, elements */
   uint8_t small;                /* fields that should get small values */
};
struct sn_gen {
   nir_builder b;
   uint32_t seed;
   nir_def *x;
   nir_variable *sum;
   struct sn_array array[3];
   unsigned arrays;
   bool faults; /* now and then something the pass must refuse */
};

static unsigned
sn_rand(struct sn_gen *g, unsigned n)
{
   g->seed = g->seed * 1664525u + 1013904223u;
   return (g->seed >> 12) % n;
}

static nir_def *
sn_load(nir_builder *b, nir_def *offset, unsigned comps, unsigned bits)
{
   return nir_load_shared(b, comps, bits, offset, .align_mul = bits / 8);
}

static void
sn_store(nir_builder *b, nir_def *value, nir_def *offset)
{
   nir_store_shared(b, value, offset, .write_mask = BITFIELD_MASK(value->num_components), .align_mul = value->bit_size / 8);
}

static nir_def *
sn_unknown(nir_builder *b, unsigned address)
{
   return nir_load_global(b, 1, 32, nir_imm_int64(b, address), .align_mul = 4);
}

static void
sn_out(struct sn_gen *g, nir_def *value)
{
   nir_builder *b = &g->b;
   nir_store_var(b, g->sum, nir_iadd(b, nir_imul_imm(b, nir_load_var(b, g->sum), 31), value), 1);
}

static nir_def *
sn_address(struct sn_gen *g, const struct sn_array *a, nir_def *index, unsigned field)
{
   nir_builder *b = &g->b;
   switch (sn_rand(g, 4)) {
   case 0: /* 4 (field + stride index) + base */
      index = nir_iadd(b, nir_imm_int(b, field), nir_imul_imm(b, index, a->stride));
      return nir_u2u16(b, nir_iadd(b, nir_imm_int(b, a->base), nir_ishl_imm(b, index, 2)));
   case 1: /* in 16 bits */
      return nir_iadd_imm(b, nir_imul_imm(b, nir_u2u16(b, index), a->stride * 4), a->base + 4 * field);
   case 2: { /* from behind: base + 4 field + 4 stride (count - 1) - 4 stride (count - 1 - index) */
      nir_def *back = nir_isub(b, nir_imm_int(b, a->count - 1), index);
      back = nir_iadd(b, nir_imul_imm(b, back, -4 * (int)a->stride), nir_imm_int(b, a->base + 4 * (field + a->stride * (a->count - 1))));
      return nir_u2u16(b, back);
   }
   default:
      return nir_u2u16(b, nir_iadd_imm(b, nir_amul_imm(b, index, a->stride * 4), a->base + 4 * field));
   }
}

/* 0..65535, in a way the pass can see */
static nir_def *
sn_small(struct sn_gen *g, nir_def *index, unsigned depth)
{
   nir_builder *b = &g->b;
   nir_def *any = sn_unknown(b, 4 * sn_rand(g, 64));
   static const uint32_t edge[] = {0, 1, 2, 255, 256, 65535};
   switch (sn_rand(g, depth ? 11 : 7)) {
   case 0:
      return nir_b2i32(b, nir_flt(b, nir_imm_float(b, 0), any));
   case 1:
      return nir_b2i32(b, nir_ult_imm(b, any, 1u << 31));
   case 2:
      return nir_imm_int(b, edge[sn_rand(g, ARRAY_SIZE(edge))]);
   case 3:
      return nir_iand_imm(b, any, sn_rand(g, 2) ? 0xffff : 0x8001);
   case 4:
      return nir_ushr_imm(b, any, 16 + sn_rand(g, 8));
   case 5:
      return nir_umin_imm(b, any, 65535);
   case 6: /* the condition of the select is the proof */
      return nir_bcsel(b, nir_uge_imm(b, any, 65536), nir_imm_int(b, 65535), any);
   case 7:
      return nir_bcsel(b, nir_ult_imm(b, any, 1u << 30), sn_small(g, index, depth - 1), sn_small(g, index, depth - 1));
   case 8: {
      nir_push_if(b, nir_ult_imm(b, any, 1u << 31));
      nir_def *yes = sn_small(g, index, depth - 1);
      nir_push_else(b, NULL);
      nir_def *no = sn_small(g, index, depth - 1);
      nir_pop_if(b, NULL);
      return nir_if_phi(b, yes, no);
   }
   case 9:
      return nir_iadd(b, nir_iand_imm(b, any, 0x7fff), nir_ushr_imm(b, any, 17));
   default: { /* a phi whose large side an if excludes */
      nir_def *zero = nir_imm_int(b, 0);
      nir_push_if(b, nir_ult_imm(b, any, 65536));
      nir_def *same = nir_mov(b, any);
      nir_pop_if(b, NULL);
      return nir_if_phi(b, same, zero);
   }
   }
}

/* reaches 65536 or more, some just so */
static nir_def *
sn_large(struct sn_gen *g)
{
   nir_builder *b = &g->b;
   nir_def *any = sn_unknown(b, 4 * sn_rand(g, 64));
   nir_def *low = nir_iand_imm(b, any, 0xffff), *high = nir_ult_imm(b, any, 1u << 31);
   switch (sn_rand(g, 11)) {
   case 0:
      return nir_imm_int(b, 65536);
   case 1:
      return nir_imm_int(b, -1);
   case 2:
      return nir_u2f32(b, low);
   case 3:
      return any;
   case 4:
      return nir_ineg(b, nir_b2i32(b, high));
   case 5: /* wraps past 2^32: 0xffffffff + 0..65535 */
      return nir_iadd_imm(b, low, -1);
   case 6:
      return nir_bcsel(b, high, nir_imm_int(b, 65536), nir_imm_int(b, 3));
   case 7: /* the wrong side of the proof */
      return sn_rand(g, 2) ? nir_bcsel(b, nir_uge_imm(b, any, 65536), any, nir_imm_int(b, 1))
                           : nir_bcsel(b, nir_ult_imm(b, any, 65536), nir_imm_int(b, 1), any);
   case 8:
      return nir_iadd_imm(b, low, 1);
   case 9: {
      nir_def *zero = nir_imm_int(b, 0);
      const bool other = sn_rand(g, 2);
      nir_push_if(b, high);
      if (other)
         nir_push_else(b, NULL);
      nir_def *big = nir_ushr_imm(b, any, 14);
      nir_pop_if(b, NULL);
      return other ? nir_if_phi(b, zero, big) : nir_if_phi(b, big, zero);
   }
   default:
      return nir_ushr_imm(b, any, 15);
   }
}

/* What makes the bound of an index: none is known without it. Opens at most one if. */
static nir_def *
sn_index(struct sn_gen *g, const struct sn_array *a, bool *open)
{
   nir_builder *b = &g->b;
   nir_def *wild = sn_unknown(b, 0x3000 + 4 * sn_rand(g, 8)); /* 0..39 */
   *open = false;
   switch (sn_rand(g, 7)) {
   case 0:
      if (a->count >= SN_LANES)
         return g->x;
      FALLTHROUGH;
   case 1:
      *open = true;
      nir_push_if(b, nir_ult_imm(b, g->x, a->count));
      return g->x;
   case 2:
      return nir_umin_imm(b, wild, a->count - 1);
   case 3: /* the other side of the if */
      *open = true;
      nir_push_if(b, nir_uge_imm(b, wild, a->count));
      nir_push_else(b, NULL);
      return wild;
   case 4: /* one of two conditions */
      *open = true;
      nir_push_if(b, nir_iand(b, nir_ult_imm(b, wild, a->count), nir_ine_imm(b, g->x, 3)));
      return wild;
   case 5:
      *open = true;
      nir_push_if(b, nir_inot(b, nir_ult(b, nir_imm_int(b, a->count - 1), wild)));
      return wild;
   default:
      return nir_umod_imm(b, wild, a->count);
   }
}

static void
sn_use(struct sn_gen *g, nir_def *value)
{
   nir_builder *b = &g->b;
   switch (sn_rand(g, g->faults ? 16 : 5)) {
   case 0:
      sn_out(g, nir_bcsel(b, nir_ine_imm(b, value, 0), nir_imm_int(b, 5), g->x));
      break;
   case 1:
      sn_out(g, nir_b2i32(b, nir_ult_imm(b, value, 65535)));
      break;
   case 2:
      sn_out(g, nir_b2i32(b, nir_uge(b, sn_unknown(b, 0x100), value)));
      break;
   case 3:
      sn_out(g, nir_iadd_imm(b, value, 0x7fffffff));
      break;
   case 5: /* no instruction for a 16-bit source */
      sn_out(g, nir_fadd_imm(b, value, 1.0));
      break;
   default:
      sn_out(g, nir_imul_imm(b, value, 65537));
   }
}

static void
sn_statement(struct sn_gen *g, unsigned depth)
{
   nir_builder *b = &g->b;
   const struct sn_array *a = &g->array[sn_rand(g, g->arrays)];
   bool open = false;
   const unsigned kind = sn_rand(g, g->faults ? 40 : 14);
   if (kind < 5) { /* stores of an element, or a part of it */
      nir_def *index = sn_index(g, a, &open);
      for (unsigned f = 0; f < a->stride; ++f) {
         if (sn_rand(g, 5) == 0)
            continue;
         const bool small = a->small & (1u << f);
         nir_def *value = small && !(g->faults && sn_rand(g, 30) == 0) ? sn_small(g, index, 2) : sn_large(g);
         sn_store(b, value, sn_address(g, a, index, f));
      }
   } else if (kind < 10) { /* loads of neighbours, the element known or not */
      nir_def *index = sn_rand(g, 2) ? nir_imm_int(b, sn_rand(g, a->count)) : sn_index(g, a, &open);
      nir_def *value[4] = {0};
      for (unsigned f = 0; f < a->stride; ++f) {
         if ((a->small & (1u << f)) || sn_rand(g, 8) == 0)
            value[f] = sn_load(b, sn_address(g, a, index, f), 1, 32);
      }
      for (unsigned f = 0; f < a->stride; ++f) {
         if (value[f])
            sn_use(g, value[f]);
      }
   } else if (kind == 10) {
      nir_barrier(b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP,
                  .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
   } else if (kind == 11 && depth) {
      nir_push_if(b, nir_ult_imm(b, g->x, 1 + sn_rand(g, 7)));
      sn_statement(g, depth - 1);
      if (sn_rand(g, 2)) {
         nir_push_else(b, NULL);
         sn_statement(g, depth - 1);
      }
      nir_pop_if(b, NULL);
   } else if (kind == 12 || kind == 13) { /* a loop over the elements, bounded by its break */
      nir_variable *i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
      nir_store_var(b, i, kind == 12 ? nir_imm_int(b, 0) : g->x, 1);
      nir_push_loop(b);
      nir_def *n = nir_load_var(b, i);
      nir_break_if(b, nir_uge_imm(b, n, a->count));
      const unsigned f = sn_rand(g, a->stride);
      if (depth && sn_rand(g, 2))
         sn_statement(g, 0);
      if (a->small & (1u << f))
         sn_store(b, sn_small(g, n, 1), sn_address(g, a, n, f));
      sn_use(g, sn_load(b, sn_address(g, a, n, f), 1, 32));
      nir_store_var(b, i, nir_iadd_imm(b, n, 1 + sn_rand(g, 2)), 1);
      nir_pop_loop(b, NULL);
   } else if (g->faults && kind >= 34) { /* what the pass must see */
      const unsigned f = sn_rand(g, a->stride), e = sn_rand(g, a->count);
      const unsigned at = a->base + 4 * (e * a->stride + f);
      nir_def *any = sn_unknown(b, 4 * sn_rand(g, 64));
      switch (kind) {
      case 34:
         sn_out(g, nir_shared_atomic(b, 32, nir_imm_intN_t(b, at, 16), any, .atomic_op = nir_atomic_op_iadd));
         break;
      case 35: /* another width */
         sn_store(b, nir_u2u16(b, any), nir_imm_intN_t(b, at + 2 * sn_rand(g, 2), 16));
         break;
      case 36:
         sn_out(g, nir_u2u32(b, sn_load(b, nir_imm_intN_t(b, at + 2 * sn_rand(g, 2), 16), 1, 16)));
         break;
      case 37: /* a vector */
         if (at + 8 <= b->shader->info.shared_size)
            sn_store(b, nir_vec2(b, any, nir_imm_int(b, 9)), nir_imm_intN_t(b, at, 16));
         break;
      case 38: /* an index in range that nothing bounds */
         if (a->count == 8)
            sn_store(b, any, sn_address(g, a, sn_unknown(b, 0x2000), 0));
         break;
      default: { /* 8-bit arithmetic wraps: 64 (x + 4) of 256 */
         nir_def *w = nir_u2u16(b, nir_ishl_imm(b, nir_iadd_imm(b, nir_u2u8(b, g->x), 4), 6));
         if (b->shader->info.shared_size >= 196)
            sn_store(b, any, w);
      }
      }
   }
   if (open)
      nir_pop_if(b, NULL);
}

static void
sn_ssa(nir_shader *nir)
{
   nir_lower_vars_to_ssa(nir);
   for (unsigned i = 0; i < 3; ++i) {
      nir_opt_copy_prop(nir);
      nir_opt_constant_folding(nir);
      nir_opt_remove_phis(nir);
      nir_opt_cse(nir);
      nir_opt_dce(nir);
   }
}

static nir_shader *
sn_shader(uint32_t seed)
{
   struct sn_gen gen = {.seed = seed * 7919 + 1}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "shared-narrow");
   nir_builder *b = &g->b;
   b->shader->info.workgroup_size[0] = SN_LANES;
   b->shader->info.workgroup_size[1] = b->shader->info.workgroup_size[2] = 1;
   g->faults = seed % 3 == 0;
   g->arrays = 1 + sn_rand(g, 3);
   unsigned at = 4 * sn_rand(g, 3);
   for (unsigned i = 0; i < g->arrays; ++i) {
      static const unsigned counts[] = {1, 3, 6, 8};
      struct sn_array *a = &g->array[i];
      a->base = at;
      a->stride = 1 + sn_rand(g, 4);
      a->count = counts[sn_rand(g, 4)];
      a->small = sn_rand(g, 4) ? 0xf : sn_rand(g, 16);
      at += 4 * a->stride * a->count + 4 * sn_rand(g, 2);
   }
   b->shader->info.shared_size = at;
   g->x = nir_channel(b, nir_load_local_invocation_id(b), 0);
   g->sum = nir_local_variable_create(b->impl, glsl_uint_type(), "sum");
   nir_store_var(b, g->sum, g->x, 1);
   if (sn_rand(g, 3)) { /* every word gets a value: comparable with random memory */
      for (unsigned i = 0; i < g->arrays; ++i) {
         struct sn_array *a = &g->array[i];
         nir_variable *n = nir_local_variable_create(b->impl, glsl_uint_type(), "n");
         nir_store_var(b, n, nir_imm_int(b, 0), 1);
         nir_push_loop(b);
         nir_def *e = nir_load_var(b, n);
         nir_break_if(b, nir_uge_imm(b, e, a->count));
         for (unsigned f = 0; f < a->stride; ++f)
            sn_store(b, a->small & (1u << f) ? sn_small(g, e, 1) : sn_large(g), sn_address(g, a, e, f));
         nir_store_var(b, n, nir_iadd_imm(b, e, 1), 1);
         nir_pop_loop(b, NULL);
      }
   }
   for (unsigned n = 3 + sn_rand(g, 8); n; --n)
      sn_statement(g, 2);
   /* every word, each in a block of its own */
   for (unsigned i = 0; i < g->arrays; ++i) {
      struct sn_array *a = &g->array[i];
      for (unsigned w = 0; w < a->stride * a->count; ++w) {
         nir_push_if(b, nir_ieq_imm(b, g->x, w % SN_LANES));
         sn_out(g, nir_iadd_imm(b, sn_load(b, nir_imm_intN_t(b, a->base + 4 * w, 16), 1, 32), 1));
         nir_pop_if(b, NULL);
      }
   }
   nir_store_global(b, nir_load_var(b, g->sum), nir_imm_int64(b, 0x1000), .write_mask = 1, .align_mul = 4);
   sn_ssa(b->shader);
   return b->shader;
}

/* ---- hand-written: triples of words from byte 16 on, stored by invocation, then compared with 0 ---- */
enum {
   SNC_TRIPLE, SNC_65535, SNC_IF_BOUND, SNC_LOOP_BOUND, SNC_REVERSED, SNC_NOT_STORED, SNC_PAIR_OF_TWO,
   SNC_65536, SNC_NEGATIVE, SNC_FLOAT, SNC_FROM_SHARED, SNC_ONE_LARGE_STORE, SNC_ATOMIC, SNC_HALF_LOAD, SNC_VECTOR_STORE,
   SNC_UNKNOWN_INDEX, SNC_OTHER_ARRAY_UNKNOWN, SNC_BEHIND_THE_END, SNC_WRONG_SIDE, SNC_WRAPS_IN_8_BITS, SNC_TWO_WORD_ACCESS,
   SNC_HALF_WORD_STEPS, SNC_SINGLE_WORDS, SNC_ONE_ARRAY, SNC_WIDE_NEIGHBOUR, SNC_USED_AS_FLOAT, SNC_NEVER_STORED,
   SNC_WRONG_SIDE_OF_BREAK, SNC_UNEQUAL_CLASSES, SNC_CASES
};
static const char *const sn_names[] = {
   "triple", "value-65535", "bound-by-if", "bound-by-break", "index-backwards", "read-before-written", "only-two-small",
   "value-65536", "value-negative", "value-float", "value-from-shared", "one-large-store", "atomic", "half-load",
   "vector-store", "unknown-index", "other-array-unknown", "behind-the-end", "wrong-side-of-if", "wraps-in-8-bits",
   "two-word-access", "half-word-steps", "single-words", "one-array", "wide-neighbour", "used-as-float", "never-stored",
   "wrong-side-of-break", "unequal-classes"};

static nir_shader *
sn_case(unsigned c)
{
   struct sn_gen gen = {0}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "shared-narrow");
   nir_builder *b = &g->b;
   b->shader->info.workgroup_size[0] = SN_LANES;
   b->shader->info.workgroup_size[1] = b->shader->info.workgroup_size[2] = 1;
   const unsigned base = c == SNC_WRAPS_IN_8_BITS ? 200 : 16;
   b->shader->info.shared_size = base + 8 * 12 + 32;
   nir_def *x = g->x = nir_channel(b, nir_load_local_invocation_id(b), 0);
   g->sum = nir_local_variable_create(b->impl, glsl_uint_type(), "sum");
   nir_store_var(b, g->sum, x, 1);
   const struct sn_array a = {.base = base, .stride = c == SNC_ONE_ARRAY ? 1 : 3, .count = 8};
   nir_def *any = sn_unknown(b, 64), *index = x, *flag = nir_b2i32(b, nir_ult_imm(b, any, 1u << 31));
   nir_variable *i = nir_local_variable_create(b->impl, glsl_uint_type(), "i");
   const bool ifs = c == SNC_IF_BOUND || c == SNC_NOT_STORED || c == SNC_WRONG_SIDE;
   nir_def *wild = sn_unknown(b, 0x2000);
   if (c == SNC_IF_BOUND)
      nir_push_if(b, nir_ult_imm(b, index = sn_unknown(b, 0x3000), 8));
   if (c == SNC_NOT_STORED)
      nir_push_if(b, nir_ult_imm(b, x, 6));
   if (c == SNC_WRONG_SIDE) /* in bounds for every value the buffer has, not for all it could have */
      nir_push_if(b, nir_uge_imm(b, index = wild, 1));
   if (c == SNC_LOOP_BOUND) {
      nir_store_var(b, i, x, 1);
      nir_push_loop(b);
      index = nir_load_var(b, i);
      nir_break_if(b, nir_uge_imm(b, index, 8));
   }
   if (c == SNC_WRONG_SIDE_OF_BREAK) {
      nir_push_loop(b);
      nir_break_if(b, nir_ult_imm(b, index = wild, 1));
   }
   if (c == SNC_UNKNOWN_INDEX)
      index = wild;
   if (c == SNC_REVERSED)
      index = nir_isub(b, nir_imm_int(b, 7), x);
   for (unsigned f = 0; f < 3; ++f) {
      nir_def *value = flag;
      if (c == SNC_65535)
         value = nir_bcsel(b, nir_ult_imm(b, any, 1u << 31), nir_imm_int(b, 65535), nir_ushr_imm(b, any, 16));
      if (c == SNC_65536)
         value = nir_bcsel(b, nir_ult_imm(b, any, 1u << 31), nir_imm_int(b, 65536), flag);
      if (c == SNC_NEGATIVE)
         value = nir_ineg(b, flag);
      if (c == SNC_FLOAT)
         value = nir_u2f32(b, flag);
      if (c == SNC_FROM_SHARED)
         value = sn_load(b, nir_imm_intN_t(b, 0, 16), 1, 32);
      if (c == SNC_PAIR_OF_TWO && f == 2)
         value = any;
      if (c == SNC_NEVER_STORED)
         continue;
      nir_def *at = nir_iadd_imm(b, nir_imul_imm(b, index, a.stride * 4), a.base + (c == SNC_ONE_ARRAY ? 0 : 4 * f));
      if (c == SNC_WRAPS_IN_8_BITS) /* the last elements go to byte 0 and up */
         at = nir_u2u32(b, nir_iadd_imm(b, nir_imul_imm(b, nir_u2u8(b, x), 12), base + 4 * f));
      if (c == SNC_SINGLE_WORDS)
         at = nir_imm_int(b, 16 + 24 * f);
      if (c == SNC_UNEQUAL_CLASSES && f == 0) /* x of elements 0..3 only; those of 4..7 stay wide */
         nir_push_if(b, nir_ult_imm(b, x, 4));
      sn_store(b, value, nir_u2u16(b, at));
      if (c == SNC_UNEQUAL_CLASSES && f == 0)
         nir_pop_if(b, NULL);
   }
   for (unsigned e = 4; e < 8 && c == SNC_UNEQUAL_CLASSES; ++e)
      sn_store(b, any, nir_imm_intN_t(b, 16 + 12 * e, 16));
   if (c == SNC_WRONG_SIDE_OF_BREAK) {
      nir_jump(b, nir_jump_break);
      nir_pop_loop(b, NULL);
   }
   if (c == SNC_LOOP_BOUND) {
      nir_store_var(b, i, nir_iadd_imm(b, index, 3), 1);
      nir_pop_loop(b, NULL);
   }
   if (ifs)
      nir_pop_if(b, NULL);
   if (c == SNC_WIDE_NEIGHBOUR || c == SNC_FROM_SHARED)
      sn_store(b, any, nir_imm_intN_t(b, c == SNC_WIDE_NEIGHBOUR ? 12 : 0, 16));
   if (c == SNC_ONE_LARGE_STORE)
      sn_store(b, any, nir_imm_intN_t(b, 16 + 12 * 4, 16));
   if (c == SNC_ATOMIC)
      sn_out(g, nir_shared_atomic(b, 32, nir_imm_intN_t(b, 16 + 12 * 5, 16), any, .atomic_op = nir_atomic_op_iadd));
   if (c == SNC_VECTOR_STORE)
      sn_store(b, nir_vec2(b, flag, any), nir_imm_intN_t(b, 16 + 12, 16));
   if (c == SNC_OTHER_ARRAY_UNKNOWN)
      sn_store(b, any, nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, wild, 4), 16 + 96)));
   if (c == SNC_BEHIND_THE_END) /* the buffer has no index past the end, but could */
      sn_store(b, any, nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, nir_umin_imm(b, wild, 100), 12), 16)));
   if (c == SNC_HALF_WORD_STEPS)
      sn_store(b, any, nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, nir_umin_imm(b, sn_unknown(b, 0x4000), 7), 2), 16)));
   if (c == SNC_TWO_WORD_ACCESS)
      sn_out(g, nir_channel(b, sn_load(b, nir_imm_intN_t(b, 16 + 12, 16), 2, 32), 1));
   nir_barrier(b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
   if (c == SNC_HALF_LOAD)
      sn_out(g, nir_u2u32(b, sn_load(b, nir_imm_intN_t(b, 16 + 14, 16), 1, 16)));
   for (unsigned e = 0; e < 8; e += 1 + (c == SNC_SINGLE_WORDS)) {
      nir_push_if(b, nir_ine_imm(b, x, e)); /* one block per element */
      nir_def *v[4];
      const unsigned from = c == SNC_UNEQUAL_CLASSES && e >= 4;
      for (unsigned f = from; f < 3; ++f)
         v[f] = sn_load(b, nir_imm_intN_t(b, c == SNC_ONE_ARRAY ? 16 + 4 * ((e + f) % 8) : c == SNC_SINGLE_WORDS ? 16 + 24 * f : base + 12 * e + 4 * f, 16), 1, 32);
      if (c == SNC_WIDE_NEIGHBOUR && e == 0)
         sn_out(g, sn_load(b, nir_imm_intN_t(b, 12, 16), 1, 32));
      for (unsigned f = from; f < 3; ++f)
         sn_out(g, c == SNC_USED_AS_FLOAT ? nir_fadd_imm(b, v[f], 1.0)
                                         : nir_bcsel(b, nir_ine_imm(b, v[f], 0), nir_imm_int(b, 5 + f), nir_imm_int(b, 0)));
      if (c == SNC_65535 || c == SNC_65536)
         sn_out(g, nir_iadd(b, v[0], v[2]));
      nir_pop_if(b, NULL);
   }
   for (unsigned w = 0; w < (c == SNC_WRAPS_IN_8_BITS ? 10 : c == SNC_UNEQUAL_CLASSES ? 4 : 0); ++w) {
      nir_push_if(b, nir_ine_imm(b, x, w));
      sn_out(g, nir_iadd_imm(b, sn_load(b, nir_imm_intN_t(b, c == SNC_WRAPS_IN_8_BITS ? 4 * w : 16 + 12 * (4 + w), 16), 1, 32), 1));
      nir_pop_if(b, NULL);
   }
   nir_store_global(b, nir_load_var(b, g->sum), nir_imm_int64(b, 0x1000), .write_mask = 1, .align_mul = 4);
   sn_ssa(b->shader);
   return b->shader;
}

/* Words that nobody stored: whatever memory holds, the narrowed shader does what the old one does with one certain
 * content of the same words (0..65535 each). Pairs of flags, invocations 0..2 store theirs, all are read twice. */
static bool
sn_undefined_is_one_value(void)
{
   struct sn_gen gen = {0}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "shared-narrow");
   nir_builder *b = &g->b;
   b->shader->info.workgroup_size[0] = SN_LANES;
   b->shader->info.workgroup_size[1] = b->shader->info.workgroup_size[2] = 1;
   b->shader->info.shared_size = 64;
   nir_def *x = nir_channel(b, nir_load_local_invocation_id(b), 0), *e = sn_unknown(b, 0x2000);
   nir_push_if(b, nir_ult_imm(b, e, 8)); /* stores to elements 0..7 are possible, not all happen */
   nir_push_if(b, nir_ult_imm(b, x, 3));
   for (unsigned f = 0; f < 2; ++f)
      sn_store(b, nir_b2i32(b, nir_ieq_imm(b, x, f)), nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, e, 8), 4 * f)));
   nir_pop_if(b, NULL);
   nir_pop_if(b, NULL);
   for (unsigned n = 0; n < 16; ++n) {
      nir_push_if(b, nir_ine_imm(b, x, n));
      nir_def *v[2];
      for (unsigned f = 0; f < 2; ++f)
         v[f] = sn_load(b, nir_imm_intN_t(b, n % 8 * 8 + 4 * f, 16), 1, 32);
      for (unsigned f = 0; f < 2; ++f)
         nir_store_global(b, nir_iadd_imm(b, v[f], 7), nir_imm_int64(b, 0x1000), .write_mask = 1, .align_mul = 4);
      nir_pop_if(b, NULL);
   }
   sn_ssa(b->shader);
   nir_shader *new = nir_shader_clone(NULL, b->shader);
   bool same = agx_win32_shared_narrow(new);
   struct sn_run *r = malloc(2 * sizeof(*r));
   for (unsigned fill = 1; fill < 50; ++fill) {
      uint8_t memory[SN_BYTES], old[SN_BYTES] = {0};
      for (unsigned i = 0; i < SN_BYTES; ++i)
         memory[i] = (fill * (i + 3) * 2654435761u) >> 23;
      for (unsigned w = 0; w < 16; ++w)
         memcpy(&old[4 * w], &memory[w / 2 * 8 + w % 2 * 2], 2);
      sn_start(&r[0], b->shader, old);
      sn_start(&r[1], new, memory);
      same &= !r[0].failed && !r[1].failed && r[0].undefined && !memcmp(r[0].trace, r[1].trace, sizeof(r[0].trace));
   }
   free(r);
   ralloc_free(new);
   ralloc_free(b->shader);
   return same;
}

/* first: stop at the first wrong shader */
static int
selftest_shared_narrow(bool first)
{
   for (unsigned c = 0; c < SNC_CASES; ++c) {
      nir_shader *old = sn_case(c), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "shared-narrow case");
      const bool moved = agx_win32_shared_narrow(new);
      nir_validate_shader(new, "shared-narrow case after");
      bool compared, same = moved == (sn_narrow_accesses(new) > sn_narrow_accesses(old));
      for (unsigned fill = 0; fill < 3; ++fill)
         same &= sn_same(old, new, fill, &compared) || (fill && !compared);
      printf("NARROWCASE %s %s %s\n", sn_names[c], moved ? "narrowed" : "kept", same ? "same" : "WRONG");
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("UNDEFINED %s\n", sn_undefined_is_one_value() ? "one-value" : "WRONG");
   unsigned narrowed = 0, wrong = 0, random = 0, broken = 0, refused = 0, seeds = 6000;
   for (unsigned seed = 0; seed < seeds && !(first && wrong); ++seed) {
      nir_shader *old = sn_shader(seed), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "shared-narrow random");
      const bool moved = agx_win32_shared_narrow(new);
      nir_validate_shader(new, "shared-narrow random after");
      narrowed += moved;
      refused += !moved && seed % 3 == 0;
      bool same = true, compared;
      for (unsigned step = 0; step < 2; ++step) {
         for (unsigned fill = 0; fill < 3; ++fill) {
            const bool ok = sn_same(old, new, fill, &compared);
            if (compared)
               same &= ok;
            broken += !fill && !compared && !step; /* the generated shader itself leaves its memory */
            random += moved && fill && compared && !step;
         }
         if (!moved)
            break;
         eb_algebraic(new); /* what the compiler runs next */
      }
      if (!same && !wrong++)
         printf("SHAREDNARROW first wrong seed %u\n", seed);
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("SHAREDNARROW seeds %u narrowed %u wrong %u compared-random %u broken %u faulty-kept %u\n", seeds, narrowed, wrong,
          random, broken, refused);
   return 0;
}
