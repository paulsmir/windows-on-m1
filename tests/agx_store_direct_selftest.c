/* STORE-DIRECT (tests/test_store_direct.py): programs in hardware registers, written by hand and at random, go through the
 * pass and everything the compiler does behind it (waits, jumps, last-use marks, packing). The test runs the bytes.
 * dxil_agx_cost_fixture --selftest-store-direct OUT FIRST COUNT [marks-first|no-waits]
 * OUT gets {length, code} per program, the cases first. Prints "SDCASE <name> <moves removed>" and "SDSEED <n> <moves removed>".
 * marks-first, no-waits: the wrong orders, which the runner must see.
 * r1 lane, r2 word to store to, r3 a condition, r4..r27 values, r28.. loops. */
#include <stdio.h>
#include <string.h>

#include "agx_builder.h"
#include "agx_compiler.h"

__attribute__((weak)) unsigned
agx_win32_store_direct(agx_context *ctx)
{
   return 0;
}

/* truth tables of bitop */
enum { SD_AND = 8, SD_XOR = 6, SD_OR = 14 };

struct sd {
   agx_context *ctx;
   agx_builder b;
   agx_block *cur, *after;
   uint32_t rng;
   unsigned nesting, loops, stores;
};

static uint32_t
sd_rand(struct sd *g, uint32_t n)
{
   g->rng = g->rng * 1664525u + 1013904223u;
   return (g->rng >> 12) % n;
}

static agx_index
R(unsigned r)
{
   return agx_register(2 * r, AGX_SIZE_32);
}

static agx_index
sd_vec(unsigned r, unsigned n)
{
   agx_index i = R(r);
   i.channels_m1 = n - 1;
   return i;
}

static agx_block *
sd_new_block(struct sd *g)
{
   agx_block *block = rzalloc(g->ctx, agx_block);
   block->divergent = g->nesting > 0;
   util_dynarray_init(&block->predecessors, block);
   list_inithead(&block->instructions);
   return block;
}

/* the block is laid out here; the code that follows goes into it */
static void
sd_enter(struct sd *g, agx_block *block)
{
   block->index = g->ctx->num_blocks++;
   list_addtail(&block->link, &g->ctx->blocks);
   g->cur = block;
   g->b = agx_init_builder(g->ctx, agx_after_block(block));
}

static agx_index
sd_base(unsigned uniform)
{
   return agx_uniform(2 * uniform, AGX_SIZE_64);
}

static void
sd_store(struct sd *g, unsigned r, unsigned n)
{
   ++g->stores;
   agx_device_store(&g->b, sd_vec(r, n), sd_base(6), agx_abs(R(2)), AGX_FORMAT_I32, BITFIELD_MASK(n), 0, false);
}

/* the next free words of this lane */
static void
sd_next(struct sd *g)
{
   agx_iadd_to(&g->b, R(2), R(2), agx_immediate(4), 0);
}

static void
sd_out(struct sd *g, unsigned r)
{
   sd_next(g);
   sd_store(g, r, 1);
}

static void
sd_copy(struct sd *g, unsigned to, unsigned from, unsigned n)
{
   for (unsigned c = 0; c < n; ++c)
      agx_mov_to(&g->b, R(to + c), R(from + c));
}

static void
sd_load(struct sd *g, unsigned r, unsigned n)
{
   agx_device_load_to(&g->b, sd_vec(r, n), sd_base(8), agx_abs(R(1)), AGX_FORMAT_I32, BITFIELD_MASK(n), 0, false);
}

static void
sd_add(struct sd *g, unsigned to, unsigned a, unsigned k)
{
   agx_iadd_to(&g->b, R(to), R(a), agx_immediate(k), 0);
}

struct sd_if {
   agx_block *first, *els, *end_then;
   agx_instr *test;
};

static struct sd_if
sd_if(struct sd *g, unsigned r, unsigned mask)
{
   struct sd_if f = {g->cur};
   agx_bitop_to(&g->b, R(3), R(r), agx_immediate(mask), SD_AND);
   f.test = agx_if_icmp(&g->b, R(3), agx_zero(), 1, AGX_ICOND_UEQ, true, NULL);
   ++g->nesting;
   agx_block *then = sd_new_block(g);
   agx_block_add_successor(f.first, then);
   sd_enter(g, then);
   return f;
}

static void
sd_else(struct sd *g, struct sd_if *f)
{
   f->end_then = g->cur;
   f->els = sd_new_block(g);
   f->test->target = f->els;
   agx_block_add_successor(f->first, f->els);
   sd_enter(g, f->els);
}

static void
sd_endif(struct sd *g, struct sd_if *f)
{
   agx_block *end_else = g->cur;
   agx_builder b = agx_init_builder(g->ctx, agx_before_block(f->els));
   agx_else_fcmp(&b, agx_zero(), agx_zero(), 1, AGX_FCOND_EQ, false, end_else);
   agx_block *after = sd_new_block(g);
   agx_block_add_successor(f->end_then, after);
   agx_block_add_successor(end_else, after);
   b = agx_init_builder(g->ctx, agx_after_block(end_else));
   agx_pop_exec(&b, 1);
   --g->nesting;
   sd_enter(g, after);
}

/* every lane runs the body 1 to 4 times */
static agx_block *
sd_loop(struct sd *g)
{
   const unsigned n = g->loops++;
   agx_mov_imm_to(&g->b, R(28 + n), 0);
   agx_bitop_to(&g->b, R(30 + n), R(1), agx_immediate(3), SD_AND);
   agx_push_exec(&g->b, 1);
   ++g->nesting;
   agx_block *head = sd_new_block(g);
   head->loop_header = true;
   agx_block_add_successor(g->cur, head);
   sd_enter(g, head);
   return head;
}

static void
sd_endloop(struct sd *g, agx_block *head)
{
   const unsigned n = --g->loops;
   agx_iadd_to(&g->b, R(28 + n), R(28 + n), agx_immediate(1), 0);
   agx_while_icmp(&g->b, R(30 + n), R(28 + n), 1, AGX_ICOND_ULT, true, NULL);
   agx_jmp_exec_any(&g->b, head);
   agx_pop_exec(&g->b, 1);
   agx_block_add_successor(g->cur, head);
   agx_block *after = sd_new_block(g);
   agx_block_add_successor(g->cur, after);
   --g->nesting;
   sd_enter(g, after);
}

/* a vector is put together and stored, with something wrong now and then */
static void
sd_random_store(struct sd *g)
{
   static const uint8_t widths[] = {4, 4, 4, 3, 2};
   const unsigned n = widths[sd_rand(g, 5)], step = n == 2 ? 2 : 4;
   unsigned from = 4 + step * sd_rand(g, 24 / step), to = 4 + step * sd_rand(g, 24 / step), order[4] = {0, 1, 2, 3};
   if (sd_rand(g, 10) == 0 && from + n < 28)
      ++from;
   if (sd_rand(g, 3) == 0)
      sd_load(g, from & ~1u, 2);
   for (unsigned i = n; i-- > 1;)
      SWAP(order[i], order[sd_rand(g, i + 1)]);
   const bool address_first = sd_rand(g, 4) != 0;
   if (address_first)
      sd_next(g);
   for (unsigned i = 0; i < n; ++i) {
      const unsigned c = order[i], kind = sd_rand(g, 24), any = 4 + sd_rand(g, 24);
      if (kind == 0)
         agx_mov_imm_to(&g->b, R(to + c), 77 + any);
      else if (kind == 1)
         agx_mov_to(&g->b, R(to + c), R(any));
      else if (kind == 2)
         for (unsigned h = 0; h < 2; ++h)
            agx_mov_to(&g->b, agx_register(2 * (to + c) + h, AGX_SIZE_16), agx_register(2 * (from + c) + h, AGX_SIZE_16));
      else
         agx_mov_to(&g->b, R(to + c), R(from + c));
      switch (sd_rand(g, 40)) {
      case 0: sd_add(g, from + sd_rand(g, n), any, 3); break;
      case 1: sd_add(g, any, to + sd_rand(g, n), 5); break;
      case 2: sd_load(g, any & ~1u, 2); break;
      case 3:
      case 4: {
         const unsigned x = from + sd_rand(g, n);
         if (x != any)
            agx_swap(&g->b, R(x), R(any));
         break;
      }
      case 5:
      case 6: sd_add(g, any, from + sd_rand(g, n), 9); break;
      }
   }
   if (!address_first)
      sd_next(g);
   sd_store(g, to, n);
   switch (sd_rand(g, 6)) {
   case 0: sd_add(g, 4 + sd_rand(g, 24), to + sd_rand(g, n), 11); break;
   case 1: sd_add(g, from + sd_rand(g, n), 4 + sd_rand(g, 24), 13); break;
   case 2: agx_mov_imm_to(&g->b, R(to + sd_rand(g, n)), 1234); break;
   }
   if (sd_rand(g, 2)) { /* the copies are needed no more */
      for (unsigned c = 0; c < n; ++c)
         agx_mov_imm_to(&g->b, R(to + c), 4321 + c);
   }
}

static void
sd_random(struct sd *g, unsigned depth, unsigned count)
{
   while (count-- && g->stores < 14) {
      const unsigned kind = sd_rand(g, 10);
      if (kind < 5) {
         sd_random_store(g);
      } else if (kind < 7 || !depth) {
         const unsigned a = 4 + sd_rand(g, 24), c = 4 + sd_rand(g, 24);
         agx_bitop_to(&g->b, R(a), R(a), R(c), SD_XOR);
      } else if (kind < 9) {
         struct sd_if f = sd_if(g, 4 + sd_rand(g, 24), 1 + sd_rand(g, 7));
         sd_random(g, depth - 1, 1 + sd_rand(g, 3));
         sd_else(g, &f);
         sd_random(g, depth - 1, sd_rand(g, 3));
         sd_endif(g, &f);
      } else if (g->loops < 2) {
         agx_block *head = sd_loop(g);
         sd_random(g, depth - 1, 1 + sd_rand(g, 3));
         sd_endloop(g, head);
      }
   }
}

static const char *const sd_cases[] = {
   "plain", "three", "two", "two-odd-pair", "halves", "loaded", "original-read-between", "original-overwritten-behind",
   "copy-overwritten-behind", "misaligned", "crossed", "one-foreign", "one-constant", "original-written", "original-swapped",
   "original-loaded", "copy-read-between", "copy-read-behind", "copy-read-in-else", "copy-read-next-round",
   "copy-in-address", "store-in-if", "old-value-in-else", "twice",
};

static void
sd_case(struct sd *g, const char *name)
{
#define IS(x) (!strcmp(name, x))
   agx_builder *b = &g->b;
   const unsigned n = IS("three") ? 3 : IS("two") || IS("two-odd-pair") ? 2 : 4;
   const unsigned from = IS("misaligned") ? 6 : IS("two-odd-pair") ? 10 : 8;
   struct sd_if f;
   agx_block *head = NULL;
   if (IS("loaded"))
      sd_load(g, from, n);
   if (IS("copy-read-next-round")) {
      head = sd_loop(g);
      sd_out(g, 17);
   }
   if (IS("old-value-in-else"))
      f = sd_if(g, 1, 1);
   sd_next(g);
   if (IS("halves")) {
      for (unsigned h = 0; h < 8; ++h)
         agx_mov_to(b, agx_register(32 + h, AGX_SIZE_16), agx_register(16 + h, AGX_SIZE_16));
   } else if (IS("crossed")) {
      sd_copy(g, 16, 9, 1);
      sd_copy(g, 17, 8, 1);
      sd_copy(g, 18, 10, 2);
   } else {
      sd_copy(g, 16, from, n);
   }
   if (IS("original-read-between"))
      sd_add(g, 24, 9, 1);
   if (IS("one-foreign"))
      sd_copy(g, 18, 20, 1);
   if (IS("one-constant"))
      agx_mov_imm_to(b, R(18), 5);
   if (IS("original-written"))
      sd_add(g, 10, 5, 7);
   if (IS("original-swapped"))
      agx_swap(b, R(10), R(24));
   if (IS("original-loaded"))
      sd_load(g, 10, 2);
   if (IS("copy-read-between"))
      sd_add(g, 24, 17, 1);
   if (IS("copy-in-address")) {
      agx_bitop_to(b, R(16), R(2), agx_zero(), SD_OR);
      agx_mov_to(b, R(8), R(16));
      agx_mov_to(b, R(16), R(8));
      agx_device_store(b, sd_vec(16, 4), sd_base(6), agx_abs(R(16)), AGX_FORMAT_I32, 15, 0, false);
   } else if (IS("store-in-if")) {
      f = sd_if(g, 1, 1);
      sd_store(g, 16, n);
      sd_else(g, &f);
      sd_endif(g, &f);
   } else {
      sd_store(g, 16, n);
   }
   if (IS("original-overwritten-behind"))
      agx_mov_imm_to(b, R(9), 99);
   if (IS("copy-overwritten-behind"))
      agx_mov_imm_to(b, R(17), 99);
   if (IS("copy-overwritten-behind") || IS("copy-read-behind"))
      sd_out(g, 17);
   if (IS("copy-read-in-else")) {
      f = sd_if(g, 1, 1);
      sd_else(g, &f);
      sd_out(g, 17);
      sd_endif(g, &f);
   }
   if (IS("old-value-in-else")) {
      sd_else(g, &f);
      sd_out(g, 17);
      sd_endif(g, &f);
   }
   if (IS("twice")) { /* the first store's originals are the second one's copies */
      sd_next(g);
      sd_copy(g, 8, 4, 4);
      sd_store(g, 8, 4);
   }
   if (head)
      sd_endloop(g, head);
   sd_out(g, 24);
   sd_out(g, 5);
#undef IS
}

int selftest_store_direct(int argc, char **argv);
int
selftest_store_direct(int argc, char **argv)
{
   if (argc < 3)
      return 2;
   FILE *f = fopen(argv[0], "wb");
   const unsigned first = atoi(argv[1]), count = atoi(argv[2]);
   const bool marks_first = argc > 3 && !strcmp(argv[3], "marks-first");
   const bool no_waits = argc > 3 && !strcmp(argv[3], "no-waits");
   if (!f)
      return 2;
   for (unsigned i = 0; i < ARRAY_SIZE(sd_cases) + count; ++i) {
      const char *name = i < ARRAY_SIZE(sd_cases) ? sd_cases[i] : NULL;
      const unsigned seed = first + i - (unsigned)ARRAY_SIZE(sd_cases);
      struct sd g = {.ctx = rzalloc(NULL, agx_context), .rng = seed * 2654435761u + 12345};
      g.ctx->stage = MESA_SHADER_COMPUTE;
      g.ctx->key = rzalloc(g.ctx, struct agx_shader_key);
      list_inithead(&g.ctx->blocks);
      sd_enter(&g, sd_new_block(&g));

      agx_get_sr_to(&g.b, R(1), AGX_SR_THREAD_POSITION_IN_GRID_X);
      agx_iadd_to(&g.b, R(2), agx_zero(), R(1), 4);
      agx_iadd_to(&g.b, R(2), agx_zero(), R(2), 4);
      for (unsigned r = 4; r < 28; ++r) {
         agx_mov_imm_to(&g.b, R(3), 0x01000193u * r);
         agx_iadd_to(&g.b, R(r), R(3), R(1), r % 5);
      }
      if (name) {
         sd_case(&g, name);
      } else {
         sd_random(&g, 3, 9);
         for (unsigned r = 4; r < 28; r += 4) { /* some of what is left */
            if (sd_rand(&g, 3))
               continue;
            sd_next(&g);
            sd_store(&g, r, 4);
         }
      }
      agx_stop(&g.b);

      if (marks_first)
         agx_opt_register_cache(g.ctx);
      const unsigned moves = agx_win32_store_direct(g.ctx);
      if (!no_waits)
         agx_insert_waits(g.ctx);
      agx_opt_empty_else(g.ctx);
      agx_opt_break_if(g.ctx);
      agx_opt_jmp_none(g.ctx);
      agx_lower_pseudo(g.ctx);
      if (!marks_first)
         agx_opt_register_cache(g.ctx);
      struct util_dynarray code;
      util_dynarray_init(&code, NULL);
      agx_pack_binary(g.ctx, &code);
      const uint32_t bytes = code.size;
      if (fwrite(&bytes, 4, 1, f) != 1 || fwrite(code.data, 1, bytes, f) != bytes)
         return 2;
      if (name)
         printf("SDCASE %s %u\n", name, moves);
      else
         printf("SDSEED %u %u\n", seed, moves);
      util_dynarray_fini(&code);
      ralloc_free(g.ctx);
   }
   fclose(f);
   return 0;
}
