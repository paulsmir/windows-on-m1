/* SHARED-INDEX (tests/test_shared_index.py): the random shaders of agx_shared_narrow_selftest.h and hand-written
 * addresses, run by its interpreter before and after the pass. The interpreter adds register part and index without a
 * wrap, so a constant taken out of an address that wraps is an access outside threadgroup memory: WRONG.
 * Prints "INDEXCASE <name> <index in bytes> same|WRONG" and "SHAREDINDEX seeds <n> changed <n> wrong <n> broken <n>". */

__attribute__((weak)) bool
agx_win32_shared_index(nir_shader *nir)
{
   return false;
}

static const char *const si_names[] = {"field", "two-sums", "half-words", "bound-by-if", "constant", "no-bound", "wraps",
                                       "minus", "not-an-element", "part-an-element", "sum-in-16-bits", "16-bit-wraps"};

static nir_shader *
si_case(unsigned c)
{
   struct sn_gen gen = {0}, *g = &gen;
   g->b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &agx_nir_options, "shared-index");
   nir_builder *b = &g->b;
   b->shader->info.workgroup_size[0] = SN_LANES;
   b->shader->info.workgroup_size[1] = b->shader->info.workgroup_size[2] = 1;
   b->shader->info.shared_size = SN_BYTES;
   nir_def *x = nir_channel(b, nir_load_local_invocation_id(b), 0), *wild = sn_unknown(b, 0x3000); /* 0..39, not known */
   nir_def *x4 = nir_imul_imm(b, x, 4), *at;
   unsigned bits = 32;
   bool open = false;
   switch (c) {
   case 0: at = nir_u2u16(b, nir_iadd_imm(b, x4, 64)); break;
   case 1: at = nir_u2u16(b, nir_iadd_imm(b, nir_iadd_imm(b, x4, 60), 40)); break;
   case 2: at = nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, x, 2), 6)); bits = 16; break;
   case 3:
      nir_push_if(b, nir_ult_imm(b, wild, 40));
      open = true;
      at = nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, wild, 4), 32));
      break;
   case 4: at = nir_imm_intN_t(b, 8, 16); break;
   case 5: at = nir_u2u16(b, nir_iadd_imm(b, nir_imul_imm(b, wild, 4), 32)); break;
   case 6: at = nir_u2u16(b, nir_iadd_imm(b, nir_iadd_imm(b, x4, 0xffffffe0), 64)); break; /* x4 - 32 + 64, sum kept apart */
   case 7: at = nir_u2u16(b, nir_iadd_imm(b, nir_iadd_imm(b, x4, 64), -8)); break;
   case 8: at = nir_u2u16(b, nir_iadd_imm(b, nir_ior_imm(b, x4, 2), 62)); break; /* 2 + 62: a word, 62 is not */
   case 9: at = nir_u2u16(b, nir_iadd_imm(b, nir_iadd_imm(b, nir_ior_imm(b, x4, 2), 62), 8)); break; /* only the 8 */
   case 10: at = nir_iadd_imm(b, nir_u2u16(b, x4), 48); break;
   default: at = nir_iadd_imm(b, nir_iadd_imm(b, nir_u2u16(b, x4), 65535 - 31), 64); break; /* x4 + 32 modulo 2^16 */
   }
   sn_store(b, nir_u2uN(b, nir_iadd_imm(b, x, 7), bits), at);
   nir_def *back = nir_u2u32(b, sn_load(b, at, 1, bits));
   nir_store_global(b, back, nir_imm_int64(b, 0x1000), .write_mask = 1, .align_mul = 4);
   if (open)
      nir_pop_if(b, NULL);
   nir_barrier(b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_shared);
   for (unsigned w = 0; w < SN_BYTES; w += 64) /* all of threadgroup memory, 64 bytes a time */
      for (unsigned e = 0; e < 16; e += 4)
         nir_store_global(b, sn_load(b, nir_imm_intN_t(b, w + 4 * e, 16), 4, 32), nir_imm_int64(b, 0x1000),
                          .write_mask = 0xf, .align_mul = 4);
   sn_ssa(b->shader);
   return b->shader;
}

static unsigned
si_index(nir_shader *nir)
{
   unsigned most = 0;
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic == nir_intrinsic_load_shared || intr->intrinsic == nir_intrinsic_store_shared)
            most = MAX2(most, nir_intrinsic_base(intr));
      }
   }
   return most;
}

/* first: stop at the first wrong shader */
static int
selftest_shared_index(bool first)
{
   for (unsigned c = 0; c < ARRAY_SIZE(si_names); ++c) {
      nir_shader *old = si_case(c), *new = nir_shader_clone(NULL, old);
      nir_validate_shader(old, "shared-index case");
      agx_win32_shared_index(new);
      nir_validate_shader(new, "shared-index case after");
      bool compared, same = true;
      for (unsigned fill = 0; fill < 3; ++fill) {
         const bool ok = sn_same(old, new, fill, &compared);
         same &= compared ? ok : fill != 0;
      }
      printf("INDEXCASE %s %u %s\n", si_names[c], si_index(new), same ? "same" : "WRONG");
      ralloc_free(old);
      ralloc_free(new);
   }
   unsigned changed = 0, wrong = 0, broken = 0, seeds = 6000;
   for (unsigned seed = 0; seed < seeds && !(first && wrong); ++seed) {
      nir_shader *old = sn_shader(seed), *new = nir_shader_clone(NULL, old);
      const bool moved = agx_win32_shared_index(new);
      nir_validate_shader(new, "shared-index random after");
      changed += moved;
      bool same = moved == (si_index(new) != 0), compared;
      for (unsigned step = 0; step < 2; ++step) {
         for (unsigned fill = 0; fill < 3; ++fill) {
            const bool ok = sn_same(old, new, fill, &compared);
            if (compared)
               same &= ok;
            broken += !fill && !compared && !step;
         }
         eb_algebraic(new); /* what the compiler runs next */
      }
      if (!same && !wrong++)
         printf("SHAREDINDEX first wrong seed %u\n", seed);
      ralloc_free(old);
      ralloc_free(new);
   }
   printf("SHAREDINDEX seeds %u changed %u wrong %u broken %u\n", seeds, changed, wrong, broken);
   return 0;
}
