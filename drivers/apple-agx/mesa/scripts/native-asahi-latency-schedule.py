#!/usr/bin/env python3
"""RC96: latency-aware choice in Asahi's bottom-up pressure scheduler.

agx_pressure_schedule.c (pinned 9aa1215f) chooses, among the ready
instructions of a block, the one with the best liveness delta. A memory load
frees its destination, so it is chosen as soon as its first use is placed:
every load lands right before its use and agx_insert_waits stalls on it after
one or two instructions (bdb1944a, GravityMark's deferred-lighting kernel:
51 of 83 waits within two instructions of their load).  The latency then has
to be hidden by the other resident threads alone (occupancy 512 there).

agx_pressure_schedule.c: after the pinned pass, a second pass reschedules
each block over the same dependency graph (create_dag: SSA read-after-write,
loads, stores, atomics, barriers and coverage serialized as before) and
changes only which ready node is chosen: a long-latency node (device_load,
texture_sample, texture_load, image_load) that became ready fewer than
`target` placements ago is passed over while another ready node exists whose
choice keeps the live size within the shader's allocator demand.  Every
order it emits is a topological order of the pinned graph.  A block keeps
the new order only if its allocator demand (agx_calc_register_demand,
recomputed for the order) stays within the shader's.

agx_compile.c: the allocator's result, not the demand, sets occupancy (the
same demand can allocate to a different register count), so each non-preamble
function is compiled with the pinned scheduler first and then with targets
16, 8 and 4; the first variant that keeps the pinned result's thread count,
spills, fills and scratch and adds at most 1/32 more instructions is kept,
otherwise the pinned binary and info are restored. A variant whose second
pass reordered nothing is the pinned result itself.

agx_compiler.h: agx_context gains the target and the reordered-block count
(appended, so the layout of the existing fields does not change).

APPLE_AGX_LATENCY_SCHED=0 restores the pinned compiler; =N (1..64) makes N
the first target (default 16). Read once per process.

I1: APPLE_AGX_SHARED_FORWARD=1 forwards a lane-0 section's workgroup-memory
store to a later load of the same bytes when no barrier and no other
invocation's write can intervene (agx_win32_shared_forward). Default off
pending hardware timing.

L1: APPLE_AGX_SHARED_LOAD_CSE=1 lets a compute load_shared take the value of
an earlier load_shared of the same bytes when the earlier dominates it and no
barrier and no workgroup-memory write that may overlap can intervene
(agx_win32_shared_load_cse). Default off pending hardware timing. r2: "1" adds a
keep rule (the L1 result is used only if it holds the thread count and adds no
raw wait against the same kernel compiled without L1, SPEC1 nested inside), "2"
keeps any L1 result (measurement only); APPLE_AGX_SHARED_LOAD_CSE_TAGS limits L1
to the named kernels (agx_win32_l1_begin tags each compute compile).

C-WAR: APPLE_AGX_RA_ASYNC_SRC=1 keeps a register that an asynchronous instruction
(one with a scoreboard slot) reads for the last time out of the allocator's
default pick until the first read of that instruction's result, a barrier or
the block end, choosing another free range inside the registers already in
use (no footprint growth; else the unchanged first fit). APPLE_AGX_RA_ASYNC_SRC_TAGS
limits it to the named kernels (the L1 tag). Default off pending hardware timing
(K48-MT-COMPILER-DESIGN.md: H-WAR).

C-ORDER (on since EXP3244; APPLE_AGX_SCHED_ORDER=0, exactly "0", is the kill
switch; APPLE_AGX_SCHED_ORDER_TAGS limits it to the named kernels, the L1 tag, for
measurements only) compiles a compute function once more
with a second-pass choice that removes serial memory rounds: when the pinned
choice is a long-latency node and a consumer of another, not yet placed
long-latency node of the block is ready, the consumer is placed first
(bottom-up), so independent loads are issued before the wait instead of after
it; that variant also splits the memory chains (MC1), so a device load can
pass a threadgroup store. Kept only if it changed the code, holds the thread
count, adds no register, spill, fill or scratch, at most 1/32 more instructions
and no raw wait; receipt measure-d3d12-order-keep
(K48-MT-COMPILER-DESIGN.md section L).

C-NARROW (on for compute since EXP3244; APPLE_AGX_NARROW_TEX=0, exactly "0", is
the kill switch, exactly "1" = every stage) gives a masked texture or image result only the registers it
writes. The pinned compiler reserves 4 channels for every such result, although
the hardware writes the selected channels contiguously and leaves the others
alone (exact output on two kernels, EXP3238, and on a third, EXP3239). Sparse
and gather results keep their full width.

C-DEMAND (on for compute since EXP3244; APPLE_AGX_RA_DEMAND=0, exactly "0", is
the kill switch, exactly "1" = every stage) bounds the allocator by the register demand itself, not by the largest
count of the same thread occupancy. Below 104 half registers every step of 8
costs time although the thread count stays the same (EXP3229: 72 for 80 on
7aa43c6c, -0.134 ms). Helper programs and forced spilling keep the full file.

C-TIGHT (on since EXP3244, compute only; APPLE_AGX_SCHED_TIGHT=0, exactly "0", is
the kill switch) compiles the kept
full-distance schedule once more within the pinned register demand. Kept only
if it needs fewer registers, has no more raw waits and passes
agx_win32_latency_keeps against the wide variant (fc968f7a 72 for 80 at the same
waits: -0.077 ms, EXP3237; c5af950a 32 for 48 with 9 waits for 4: slower,
EXP3236). It needs C-DEMAND to see the difference.

C-ROW (promoted after EXP3084 KIT-CROW: on for every compute function;
APPLE_AGX_SCHED_ROW=0, exactly "0", is the production kill switch; no tag list)
adds a second-pass choice to the same extra compile (alone or with C-ORDER): on
the second pass's order, the short pure ALU fill (at most AGX_WIN32_ROW_GAP
instructions) between consecutive independent long-latency nodes moves above
the first of them, so an independent load group is issued back to back with
its address arithmetic above it (SM's segment-M form, EXP3079 / EXP3082)
instead of iadd / load interleaved; the loads stay where RC96 placed them.
Same receipt as C-ORDER; C-ROW alone is kept only with no instruction growth
(C-ORDER's 1/32 allowance does not apply). The ladder variants count, without
applying it, the blocks the row pass would rewrite (AGX_WIN32_SCHED_ROW_PROBE);
when the chosen variant has none, the C-ROW compile would be byte-identical and
is skipped (receipt[0] = 2).

K1: APPLE_AGX_LOCAL_LOAD_SCHED=1 also spaces shared-memory loads from their
consumers. Default off pending hardware timing: local_load has no scoreboard
but still has a dependent-use latency. This changes only ready-node selection
within the existing dependency graph and retains every post-RA keep guard.

PARTIAL-UNROLL (default on, APPLE_AGX_PARTIAL_UNROLL=0 off): four (or three, two)
steps per trip of a counted loop whose texture reads do not depend on each
other. NEG-PRODUCT (default on, APPLE_AGX_NEG_PRODUCT=0 off): the sign of a
product goes into a factor when a reader cannot take it.

LOOP-ORDER (default on, APPLE_AGX_LOOP_ORDER=0 off, every stage): C-ORDER in the
blocks inside loops only, where the whole-function form was not kept.
"""

ANCHOR_NODE = '''   /* Instruction this node represents */
   agx_instr *instr;
};'''
NODE = '''   /* Instruction this node represents */
   agx_instr *instr;

   /* RC96: placements done (bottom-up) when this node became ready */
   unsigned windows_ready_at;
   bool windows_ready;
};'''
ANCHOR_CHOOSE = '''static void
pressure_schedule_block(agx_context *ctx, agx_block *block, struct sched_ctx *s)
{'''
ANCHOR_MAIN = '''void
agx_pressure_schedule(agx_context *ctx)
{
   agx_compute_liveness(ctx);
   void *memctx = ralloc_context(ctx);

   agx_foreach_block(ctx, block) {
      struct sched_ctx sctx = {.dag = create_dag(ctx, block, memctx)};
      u_sparse_bitset_init(&sctx.live, ctx->alloc, memctx);

      pressure_schedule_block(ctx, block, &sctx);
   }
'''

LATENCY = r'''#include "c11/threads.h"
/* RC96 (native-asahi-latency-schedule.py): latency-aware second pass.
 * ctx->windows_latency_target: the distance, plus AGX_WIN32_LATENCY_TIGHT to
 * bound the live size by the first pass's demand itself instead of its
 * occupancy step. */
/* K1: opt in shared-load latency scheduling. No change to memory ordering,
 * barriers, or wait insertion. Exact value 1 only, read once per process. */
static bool
agx_win32_local_load_latency(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_LOCAL_LOAD_SCHED");
      enabled = env && env[0] == '1' && !env[1];
   }
   return enabled != 0;
}

static bool
agx_win32_long_latency(const agx_instr *I)
{
   switch (I->op) {
   case AGX_OPCODE_LOCAL_LOAD:
      return agx_win32_local_load_latency();
   case AGX_OPCODE_DEVICE_LOAD:
   case AGX_OPCODE_TEXTURE_SAMPLE:
   case AGX_OPCODE_TEXTURE_LOAD:
   case AGX_OPCODE_IMAGE_LOAD:
      return true;
   default:
      return false;
   }
}

/* The register allocator's width of every SSA value: its definition's
 * 16-bit size rounded up to a power of two, 0 for memory-class values
 * (agx_register_allocate.c agx_calc_register_demand without remat). */
static uint8_t *
agx_win32_value_widths(agx_context *ctx, void *memctx)
{
   uint8_t *width = rzalloc_array(memctx, uint8_t, ctx->alloc);
   agx_foreach_instr_global(ctx, I) {
      agx_foreach_ssa_dest(I, d) {
         if (ra_class_for_index(I->dest[d]) == RA_GPR)
            width[I->dest[d].value] = util_next_power_of_two(agx_index_size_16(I->dest[d]));
      }
   }
   return width;
}

static unsigned
agx_win32_reserved_size(agx_context *ctx)
{
   return ctx->has_spill_pcopy_reserved ? 8 : ctx->any_quad_divergent_shuffle ? 2 : ctx->any_cf ? 1 : 0;
}

/* agx_calc_register_demand restricted to one block in the given order
 * (order[0] first; the instructions after the logical end follow it
 * unchanged). Kills are recomputed for the order from live_out, exactly as
 * agx_compute_liveness would. */
static unsigned
agx_win32_block_demand(agx_context *ctx, agx_block *block, agx_instr **order, unsigned n,
                       const uint8_t *width, struct u_sparse_bitset *live, void *memctx)
{
   unsigned tail = 0;
   agx_foreach_instr_in_block(block, I)
      tail += instr_after_logical_end(I);
   const unsigned total = n + tail;
   agx_instr **all = ralloc_array(memctx, agx_instr *, total);
   memcpy(all, order, n * sizeof(*all));
   unsigned t = n;
   agx_foreach_instr_in_block(block, I) {
      if (instr_after_logical_end(I))
         all[t++] = I;
   }

   /* kill bits per (position, source), walking up from live_out */
   uint32_t *kill = rzalloc_array(memctx, uint32_t, total);
   u_sparse_bitset_dup(live, &block->live_out);
   for (unsigned i = total; i-- > 0;) {
      agx_instr *I = all[i];
      agx_foreach_ssa_dest(I, d)
         u_sparse_bitset_clear(live, I->dest[d].value);
      agx_foreach_ssa_src(I, s) {
         if (s < 32 && !u_sparse_bitset_test(live, I->src[s].value))
            kill[i] |= 1u << s;
         u_sparse_bitset_set(live, I->src[s].value);
      }
   }

   signed demand = agx_win32_reserved_size(ctx);
   U_SPARSE_BITSET_FOREACH_SET(&block->live_in, v)
      demand += width[v];
   signed max_demand = demand, late = 0;
   for (unsigned i = 0; i < total; ++i) {
      agx_instr *I = all[i];
      if (I->op == AGX_OPCODE_PHI)
         continue;
      if (I->op == AGX_OPCODE_PRELOAD)
         max_demand = MAX2(max_demand, (signed)(I->src[0].value + agx_size_align_16(I->src[0].size)));
      else if (I->op == AGX_OPCODE_EXPORT)
         max_demand = MAX2(max_demand, (signed)(I->imm + agx_size_align_16(I->src[0].size)));
      demand -= late;
      late = 0;
      agx_foreach_src(I, s) {
         if (s >= 32 || !(kill[i] & (1u << s)) || I->src[s].type != AGX_INDEX_NORMAL ||
             ra_class_for_index(I->src[s]) != RA_GPR)
            continue;
         bool skip = false;
         for (unsigned b = 0; b < s; ++b)
            skip |= agx_is_equiv(I->src[b], I->src[s]);
         if (!skip)
            late += width[I->src[s].value];
      }
      agx_foreach_ssa_dest(I, d) {
         if (ra_class_for_index(I->dest[d]) != RA_GPR)
            continue;
         const signed real = agx_index_size_16(I->dest[d]);
         const signed pot = util_next_power_of_two(real);
         demand += pot;
         late += pot - real;
      }
      max_demand = MAX2(max_demand, demand);
   }
   return max_demand > 0 ? (unsigned)max_demand : 0u;
}

static unsigned
agx_win32_block_order(agx_block *block, agx_instr **order)
{
   unsigned n = 0;
   agx_foreach_instr_in_block(block, I) {
      if (instr_after_logical_end(I))
         break;
      order[n++] = I;
   }
   return n;
}

/* Bottom-up choice: the pinned heuristic, except that a long-latency node
 * that became ready fewer than `target` placements ago is passed over while
 * another ready node keeps the live size (allocator widths) within budget. */
/* Live size above I if I is placed now (bottom-up): its destinations die,
 * its sources become live. */
static signed
agx_win32_size_above(struct sched_ctx *s, const agx_instr *I, const uint8_t *width, signed live_size)
{
   signed size = live_size;
   agx_foreach_ssa_dest(I, d) {
      if (u_sparse_bitset_test(&s->live, I->dest[d].value))
         size -= width[I->dest[d].value];
   }
   agx_foreach_ssa_src(I, src) {
      bool dupe = false;
      for (unsigned i = 0; i < src; ++i)
         dupe |= agx_is_equiv(I->src[i], I->src[src]);
      if (!dupe && !u_sparse_bitset_test(&s->live, I->src[src].value))
         size += width[I->src[src].value];
   }
   return size;
}

/* C-ORDER: a ready node that reads the result of a long-latency node of this
 * block not placed yet (bottom-up: that load sits above it in program order,
 * so agx_insert_waits puts a wait right before this node). */
static bool
agx_win32_reads_pending(const agx_instr *I, struct u_sparse_bitset *pending)
{
   agx_foreach_ssa_src(I, src) {
      if (u_sparse_bitset_test(pending, I->src[src].value))
         return true;
   }
   return false;
}

/* C-ORDER (bottom-up): when the pinned choice is a long-latency node L2 and a
 * consumer C of another, still unplaced long-latency node L1 is ready, place C
 * first, so that L2 lands above C in program order: L2 is issued before the
 * wait C needs instead of after it (one serial memory round less). Among such
 * consumers the smallest live size wins; the budget is RC96's. Every choice
 * is a DAG head, so the order stays a topological order of the graph. */
static struct sched_node *
agx_win32_choose_order(struct sched_ctx *s, struct sched_node *fallback, const uint8_t *width,
                       signed live_size, signed budget, struct u_sparse_bitset *pending, unsigned consumers_left)
{
   struct sched_node *best = NULL, *delay = NULL;
   signed best_size = INT32_MAX, delay_size = INT32_MAX;
   list_for_each_entry(struct sched_node, n, &s->dag->heads, dag.link) {
      agx_instr *I = n->instr;
      if (I->op == AGX_OPCODE_SAMPLE_MASK || I->op == AGX_OPCODE_ZS_EMIT || agx_win32_long_latency(I))
         continue;
      const signed size = agx_win32_size_above(s, I, width, live_size);
      if (size > budget)
         continue;
      if (agx_win32_reads_pending(I, pending)) {
         if (size < best_size) {
            best = n;
            best_size = size;
         }
      } else if (size < delay_size) {
         delay = n;
         delay_size = size;
      }
   }
   if (best)
      return best;
   /* v2: a consumer of another pending load is not ready yet (bottom-up its
    * own successors are still unplaced): delay L2 with any other ready
    * non-long-latency node within budget while such consumers remain, so L2
    * still ends above them in program order */
   return consumers_left && delay ? delay : fallback;
}

static struct sched_node *
agx_win32_choose_latency(struct sched_ctx *s, unsigned placed, unsigned target, const uint8_t *width,
                         signed live_size, signed budget, struct u_sparse_bitset *pending,
                         unsigned consumers_left)
{
   struct sched_node *fallback = choose_instr(s);
   if (pending && agx_win32_long_latency(fallback->instr)) {
      struct sched_node *c = agx_win32_choose_order(s, fallback, width, live_size, budget, pending, consumers_left);
      if (c != fallback)
         return c;
   }
   if (!agx_win32_long_latency(fallback->instr) || placed - fallback->windows_ready_at >= target)
      return fallback;

   struct sched_node *best = NULL;
   signed best_size = INT32_MAX;
   list_for_each_entry(struct sched_node, n, &s->dag->heads, dag.link) {
      agx_instr *I = n->instr;
      if (I->op == AGX_OPCODE_SAMPLE_MASK || I->op == AGX_OPCODE_ZS_EMIT)
         continue;
      if (agx_win32_long_latency(I) && placed - n->windows_ready_at < target)
         continue;
      const signed size = agx_win32_size_above(s, I, width, live_size);
      if (size > budget)
         continue;
      if (size < best_size) {
         best = n;
         best_size = size;
      }
   }
   return best ? best : fallback;
}

static signed
agx_win32_live_size(struct u_sparse_bitset *live, const uint8_t *width)
{
   signed size = 0;
   U_SPARSE_BITSET_FOREACH_SET(live, v)
      size += width[v];
   return size;
}

struct agx_win32_budget {
   const uint8_t *width;
   unsigned max_raw; /* live-size budget: the first pass's demand, rounded up to its occupancy step */
   struct u_sparse_bitset scratch;
};

/* C-ROW (on the second pass's program order): a run of long-latency nodes
 * L1 .. Lk in which consecutive nodes are separated by at most
 * AGX_WIN32_ROW_GAP pure ALU instructions (schedule class NONE) that read no
 * result of the run, and in which no node reads a result of an earlier one,
 * is rewritten as those ALU instructions (in order) followed by L1 .. Lk back
 * to back: the address arithmetic of an independent load group goes above
 * its first load (SM's segment-M form, EXP3079 / EXP3082) instead of
 * iadd / load interleaved. The long-latency nodes keep their order and stay
 * where RC96 placed them relative to everything else; only the short ALU
 * fill moves up, so every dependence of the block is kept. Register demand is
 * checked with the rest of the order (agx_win32_block_demand). */
#define AGX_WIN32_ROW_GAP 2u
static bool
agx_win32_row_movable(const agx_instr *I)
{
   return agx_opcodes_info[I->op].schedule_class == AGX_SCHEDULE_CLASS_NONE && I->op != AGX_OPCODE_SAMPLE_MASK &&
          I->op != AGX_OPCODE_ZS_EMIT && !agx_win32_long_latency(I);
}

static bool
agx_win32_reads_any(const agx_instr *I, agx_instr **loads, unsigned nl)
{
   agx_foreach_ssa_src(I, s) {
      for (unsigned l = 0; l < nl; ++l) {
         agx_foreach_ssa_dest(loads[l], d) {
            if (loads[l]->dest[d].value == I->src[s].value)
               return true;
         }
      }
   }
   return false;
}

static unsigned
agx_win32_row_order(agx_instr **o, unsigned n, void *memctx)
{
   agx_instr **hoist = ralloc_array(memctx, agx_instr *, n);
   agx_instr **loads = ralloc_array(memctx, agx_instr *, n);
   unsigned rows = 0;
   for (unsigned i = 0; i < n;) {
      if (!agx_win32_long_latency(o[i])) {
         i++;
         continue;
      }
      unsigned nl = 0, nh = 0, end = i + 1, k = i + 1;
      loads[nl++] = o[i];
      for (;;) {
         unsigned m = k;
         while (m < n && m - k < AGX_WIN32_ROW_GAP && !agx_win32_long_latency(o[m]) && agx_win32_row_movable(o[m]) &&
                !agx_win32_reads_any(o[m], loads, nl))
            m++;
         if (m >= n || !agx_win32_long_latency(o[m]) || agx_win32_reads_any(o[m], loads, nl))
            break;
         for (unsigned x = k; x < m; ++x)
            hoist[nh++] = o[x];
         loads[nl++] = o[m];
         end = k = m + 1;
      }
      if (nl >= 2 && nh) {
         unsigned w = i;
         for (unsigned x = 0; x < nh; ++x)
            o[w++] = hoist[x];
         for (unsigned x = 0; x < nl; ++x)
            o[w++] = loads[x];
         rows++;
      }
      i = end;
   }
   return rows;
}

/* LOOP-ORDER: the waits an order of a block needs, one wait completing every
 * load issued before it (`pending` is scratch). */
static unsigned
agx_win32_order_waits(agx_instr **order, unsigned n, struct u_sparse_bitset *pending)
{
   unsigned waits = 0;
   bool any = false;
   u_sparse_bitset_clear_all(pending);
   for (unsigned i = 0; i < n; ++i) {
      if (any && agx_win32_reads_pending(order[i], pending)) {
         waits++;
         any = false;
         u_sparse_bitset_clear_all(pending);
      }
      if (agx_win32_long_latency(order[i])) {
         any = true;
         agx_foreach_ssa_dest(order[i], d)
            u_sparse_bitset_set(pending, order[i]->dest[d].value);
      }
   }
   return waits;
}

#ifdef AGX_WIN32_COMPILE_TEST
/* Test build: may `b`, behind `a` in the block, move above it? Written from
 * the rules, not from create_dag: no read of a's result, no two accesses of
 * one address space unless both only read, nothing across a barrier, the
 * coverage and preload instructions in their order, no store behind a discard. */
static bool
agx_win32_may_swap(const agx_instr *a, const agx_instr *b)
{
   agx_foreach_ssa_dest(a, d) {
      agx_foreach_ssa_src(b, s) {
         if (a->dest[d].value == b->src[s].value)
            return false;
      }
   }
   const enum agx_schedule_class ca = agx_opcodes_info[a->op].schedule_class;
   const enum agx_schedule_class cb = agx_opcodes_info[b->op].schedule_class;
#define MEM(c) ((c) == AGX_SCHEDULE_CLASS_LOAD || (c) == AGX_SCHEDULE_CLASS_STORE || (c) == AGX_SCHEDULE_CLASS_ATOMIC)
#define FIXED(c) (MEM(c) || (c) == AGX_SCHEDULE_CLASS_COVERAGE || (c) == AGX_SCHEDULE_CLASS_BARRIER)
   if (ca == AGX_SCHEDULE_CLASS_PRELOAD)
      return false;
   if ((ca == AGX_SCHEDULE_CLASS_BARRIER && FIXED(cb)) || (cb == AGX_SCHEDULE_CLASS_BARRIER && FIXED(ca)))
      return false;
   if (ca == AGX_SCHEDULE_CLASS_COVERAGE && cb == AGX_SCHEDULE_CLASS_COVERAGE)
      return false;
   if ((b->op == AGX_OPCODE_SAMPLE_MASK || b->op == AGX_OPCODE_ZS_EMIT) &&
       (ca == AGX_SCHEDULE_CLASS_STORE || ca == AGX_SCHEDULE_CLASS_ATOMIC))
      return false;
   if (MEM(ca) && MEM(cb) && (ca != AGX_SCHEDULE_CLASS_LOAD || cb != AGX_SCHEDULE_CLASS_LOAD)) {
      const int x = agx_win32_mem_space(a->op), y = agx_win32_mem_space(b->op);
      return x >= 0 && y >= 0 && x != y;
   }
   return true;
#undef MEM
#undef FIXED
}

/* AGX_WIN32_ORDER_PLANT=1 swaps the first neighbours that must not swap, so
 * the check is proven to fail. */
static void
agx_win32_order_verify(agx_instr **before, agx_instr **after, unsigned n, void *memctx)
{
   const char *plant = getenv("AGX_WIN32_ORDER_PLANT");
   for (unsigned i = 0; plant && plant[0] == '1' && i + 1 < n; ++i) {
      if (!agx_win32_may_swap(after[i], after[i + 1])) {
         agx_instr *t = after[i];
         after[i] = after[i + 1];
         after[i + 1] = t;
         break;
      }
   }
   unsigned *at = ralloc_array(memctx, unsigned, n); /* the new place of before[i] */
   for (unsigned i = 0; i < n; ++i) {
      at[i] = ~0u;
      for (unsigned k = 0; k < n; ++k)
         at[i] = after[k] == before[i] ? k : at[i];
   }
   for (unsigned i = 0; i < n; ++i) {
      for (unsigned k = i + 1; k < n; ++k) {
         if (at[i] == ~0u || at[k] == ~0u || (at[k] < at[i] && !agx_win32_may_swap(before[i], before[k]))) {
            fprintf(stderr, "AGX_WIN32_ORDER_MISMATCH\n");
            abort();
         }
      }
   }
}
#endif

/* Schedule one block for latency; the order is kept only if the block's
 * allocator demand stays within the budget. Whether the result is kept at all is decided by
 * agx_compile.c after register allocation (agx_win32_compile_function). */
static void
agx_win32_latency_schedule_block(agx_context *ctx, agx_block *block, void *memctx,
                                 struct agx_win32_budget *b, unsigned target)
{
   unsigned nr_ins = 0;
   agx_foreach_instr_in_block(block, I) {
      if (instr_after_logical_end(I))
         break;
      nr_ins++;
   }
   if (nr_ins < 2)
      return;

   struct sched_ctx sctx = {.dag = create_dag(ctx, block, memctx)};
   u_sparse_bitset_init(&sctx.live, ctx->alloc, memctx);
   u_sparse_bitset_dup(&sctx.live, &block->live_out);

   agx_instr **order = ralloc_array(memctx, agx_instr *, nr_ins);
   signed live_size = agx_win32_live_size(&sctx.live, b->width);
   unsigned placed = 0;

   /* C-ORDER: the results of this block's long-latency nodes not placed yet */
   struct u_sparse_bitset pending_set, *pending = NULL;
   unsigned consumers_left = 0; /* unplaced non-long-latency readers of a pending result */
   if ((ctx->windows_latency_target & AGX_WIN32_SCHED_ORDER) || ctx->windows_order_block) {
      u_sparse_bitset_init(&pending_set, ctx->alloc, memctx);
      pending = &pending_set;
      agx_foreach_instr_in_block(block, I) {
         if (instr_after_logical_end(I))
            break;
         if (agx_win32_long_latency(I)) {
            agx_foreach_ssa_dest(I, d)
               u_sparse_bitset_set(pending, I->dest[d].value);
         }
      }
      agx_foreach_instr_in_block(block, I) {
         if (instr_after_logical_end(I))
            break;
         consumers_left += !agx_win32_long_latency(I) && agx_win32_reads_pending(I, pending);
      }
   }
   while (!list_is_empty(&sctx.dag->heads)) {
      list_for_each_entry(struct sched_node, n, &sctx.dag->heads, dag.link) {
         if (!n->windows_ready) {
            n->windows_ready = true;
            n->windows_ready_at = placed;
         }
      }
      struct sched_node *node =
         agx_win32_choose_latency(&sctx, placed, target, b->width, live_size, (signed)b->max_raw, pending,
                                  consumers_left);
      dag_prune_head(sctx.dag, &node->dag);
      if (pending && !agx_win32_long_latency(node->instr) && agx_win32_reads_pending(node->instr, pending))
         consumers_left--;
      if (pending) {
         agx_foreach_ssa_dest(node->instr, d)
            u_sparse_bitset_clear(pending, node->instr->dest[d].value);
      }
      agx_liveness_ins_update(&sctx.live, node->instr);
      live_size = agx_win32_live_size(&sctx.live, b->width);
      if (placed == nr_ins)
         return; /* the graph holds more nodes than the block: leave it */
      order[nr_ins - 1 - placed++] = node->instr;
   }
   if (placed != nr_ins)
      return;
   if (ctx->windows_latency_target & AGX_WIN32_SCHED_ROW) {
      agx_win32_row_order(order, nr_ins, memctx);
   } else if (ctx->windows_latency_target & AGX_WIN32_SCHED_ROW_PROBE) {
      /* the same pass on a copy: whether the C-ROW compile of this variant can
       * differ from it at all (agx_win32_compile_function skips it when no
       * block can) */
      agx_instr **probe = ralloc_array(memctx, agx_instr *, nr_ins);
      memcpy(probe, order, nr_ins * sizeof(*order));
      ctx->windows_row_candidates += agx_win32_row_order(probe, nr_ins, memctx) != 0;
   }

   agx_instr **current = ralloc_array(memctx, agx_instr *, nr_ins);
   agx_win32_block_order(block, current);
   if (!memcmp(current, order, nr_ins * sizeof(*order)))
      return;

   /* LOOP-ORDER moves nothing in a block it gives no wait back */
   if (ctx->windows_order_block &&
       agx_win32_order_waits(order, nr_ins, pending) >= agx_win32_order_waits(current, nr_ins, pending))
      return;
   if (agx_win32_block_demand(ctx, block, order, nr_ins, b->width, &b->scratch, memctx) > b->max_raw)
      return;
   ctx->windows_latency_blocks++;
#ifdef AGX_WIN32_COMPILE_TEST
   agx_win32_order_verify(current, order, nr_ins, memctx);
   if (ctx->windows_order_block)
      fprintf(stderr, "AGX_WIN32_LOOP_ORDERED\n");
#endif

   /* apply: reverse program order, each at the block's head */
   for (unsigned i = nr_ins; i-- > 0;) {
      agx_remove_instruction(order[i]);
      list_add(&order[i]->link, &block->instructions);
   }
}

static void
agx_win32_latency_schedule(agx_context *ctx, void *memctx)
{
   const unsigned target = ctx->windows_latency_target & AGX_WIN32_LATENCY_DISTANCE;
   if (!target || ctx->is_preamble)
      return;

   struct agx_win32_budget b = {.width = agx_win32_value_widths(ctx, memctx)};
   u_sparse_bitset_init(&b.scratch, ctx->alloc, memctx);
   agx_foreach_block(ctx, block) {
      unsigned n = 0;
      agx_foreach_instr_in_block(block, I)
         n += !instr_after_logical_end(I);
      agx_instr **order = ralloc_array(memctx, agx_instr *, MAX2(n, 1));
      agx_win32_block_order(block, order);
      b.max_raw = MAX2(b.max_raw, agx_win32_block_demand(ctx, block, order, n, b.width, &b.scratch, memctx));
   }
   const unsigned widest = b.max_raw;
   /* registers up to the occupancy step of that demand cost no threads
    * (agx_ra rounds the demand up to it); whether the allocation really keeps
    * the occupancy is checked after agx_ra (agx_win32_compile_function) */
   if (!(ctx->windows_latency_target & AGX_WIN32_LATENCY_TIGHT))
      b.max_raw = MAX2(b.max_raw, agx_round_registers(MIN2(b.max_raw, 256u)));

   unsigned depth = 0; /* loops around the block (as agx_win32_fn_loop_instrs counts them) */
   agx_foreach_block(ctx, block) {
      depth += block->loop_header;
      ctx->windows_order_block = depth && (ctx->windows_latency_target & AGX_WIN32_LOOP_ORDER);
      if (ctx->windows_order_block) {
         /* the widest block decides the register count, and the allocator
          * fragments near it: a loop block changes only while it stays
          * AGX_WIN32_LOOP_ORDER_ROOM below that block */
         struct agx_win32_budget lb = b;
         lb.max_raw = widest > AGX_WIN32_LOOP_ORDER_ROOM ? widest - AGX_WIN32_LOOP_ORDER_ROOM : 0u;
         agx_win32_latency_schedule_block(ctx, block, memctx, &lb, target);
      } else if (!(ctx->windows_latency_target & AGX_WIN32_LOOP_ORDER_ALONE)) {
         agx_win32_latency_schedule_block(ctx, block, memctx, &b, target);
      }
      agx_foreach_instr_in_block(block, I) {
         if (I->op == AGX_OPCODE_JMP_EXEC_ANY && depth)
            depth--;
      }
   }
   ctx->windows_order_block = false;
}

'''

MAIN_AFTER = '''      pressure_schedule_block(ctx, block, &sctx);
   }

   /* RC96: the kill bits of the first pass are cleared below; the second
    * pass reads live_out and the deltas only. */
   agx_win32_latency_schedule(ctx, memctx);
'''


def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('Ambiguous latency schedule anchor: ' + old[:80])
    return text.replace(old, new, 1)


# MC1 (investigation/analysis/SPLIT-MEMORY-CHAINS.md): create_dag keeps ONE
# chain for every load and store of any address space, so a device_load can
# never move above an earlier local_store (threadgroup memory) although the two
# cannot alias. GravityMark's traversal stores each loaded value to threadgroup
# memory before issuing the next independent device load, so its lane-0 section
# pays one exposed latency per load where Apple's compiler pays one per batch.
# APPLE_AGX_SPLIT_MEM_CHAINS=1 keeps one chain per address space (device /
# threadgroup-local / stack); barriers and every unclassified memory op still
# join all chains. Default off pending a hardware D test. Read once per process.
# APPLE_AGX_SPLIT_MEM_CHAINS_TAGS limits it to the named kernels (C-ORDER
# attribution arm "MC1 alone"; unset = every kernel, as before).
SPLIT_CHAINS_ANCHOR = """static struct dag *
create_dag(agx_context *ctx, agx_block *block, void *memctx)
{"""
SPLIT_CHAINS = r"""/* MC1 (native-asahi-latency-schedule.py, APPLE_AGX_SPLIT_MEM_CHAINS=1) */
#define AGX_WIN32_MEM_SPACES 3
enum { AGX_WIN32_MEM_DEVICE = 0, AGX_WIN32_MEM_LOCAL = 1, AGX_WIN32_MEM_STACK = 2 };

/* C-ORDER attribution arm: APPLE_AGX_SPLIT_MEM_CHAINS_TAGS (8-hex list, the L1
 * kernel tag) limits MC1 to the named kernels, so a hardware kit can run "MC1
 * alone" with the same TAGS as the C-ORDER arms; unset = every kernel (as
 * before); set but unparsable, or an untagged compile under a list = none. */
uint32_t agx_win32_cs_tag(int *tagged);

static bool agx_win32_split_mem_enabled;
static unsigned agx_win32_split_mem_count;
static uint32_t agx_win32_split_mem_tags[16];
static void
agx_win32_split_mem_chains_read(void)
{
   const char *env = getenv("APPLE_AGX_SPLIT_MEM_CHAINS");
   agx_win32_split_mem_enabled = env && env[0] == '1' && !env[1];
   const char *t = getenv("APPLE_AGX_SPLIT_MEM_CHAINS_TAGS");
   agx_win32_split_mem_count = 0;
   if (t && *t) {
      const char *c = t;
      while (*c && agx_win32_split_mem_count < 16) {
         char *end = NULL;
         const unsigned long v = strtoul(c, &end, 16);
         if (end == c)
            break;
         agx_win32_split_mem_tags[agx_win32_split_mem_count++] = (uint32_t)v;
         c = *end == ',' ? end + 1 : end;
      }
      if (!agx_win32_split_mem_count)
         agx_win32_split_mem_count = ~0u;
   }
}

static bool
agx_win32_split_mem_chains(void)
{
   if (agx_win32_mix() == 2)
      return true;
   static once_flag once = ONCE_FLAG_INIT; /* several threads compile */
   call_once(&once, agx_win32_split_mem_chains_read);
   if (!agx_win32_split_mem_enabled)
      return false;
   if (!agx_win32_split_mem_count)
      return true;
   int tagged = 0;
   const uint32_t tag = agx_win32_cs_tag(&tagged);
   if (agx_win32_split_mem_count == ~0u || !tagged)
      return false;
   for (unsigned i = 0; i < agx_win32_split_mem_count; ++i)
      if (agx_win32_split_mem_tags[i] == tag)
         return true;
   return false;
}

/* The address space of a load / store / atomic; -1 = unknown (joins every
 * chain). Device memory (buffers and images, through the UAT), threadgroup
 * memory (local_*) and the stack (stack_*, scratch) are disjoint storage. */
static int
agx_win32_mem_space(enum agx_opcode op)
{
   switch (op) {
   case AGX_OPCODE_DEVICE_LOAD:
   case AGX_OPCODE_DEVICE_STORE:
   case AGX_OPCODE_ATOMIC:
   case AGX_OPCODE_IMAGE_LOAD:
   case AGX_OPCODE_IMAGE_WRITE:
   case AGX_OPCODE_BLOCK_IMAGE_STORE:
      return AGX_WIN32_MEM_DEVICE;
   case AGX_OPCODE_LOCAL_LOAD:
   case AGX_OPCODE_LOCAL_STORE:
   case AGX_OPCODE_LOCAL_ATOMIC:
      return AGX_WIN32_MEM_LOCAL;
   case AGX_OPCODE_STACK_LOAD:
   case AGX_OPCODE_STACK_STORE:
   case AGX_OPCODE_STACK_ADJUST:
      return AGX_WIN32_MEM_STACK;
   default:
      return -1;
   }
}

"""
SPLIT_DECL_ANCHOR = """   /* Last memory store, to serialize loads and stores against */
   struct sched_node *memory_store = NULL;
"""
SPLIT_DECL = SPLIT_DECL_ANCHOR + """   /* MC1: one chain per address space when enabled */
   /* C-ORDER: a C-ORDER variant always splits (its traversal rounds are
    * device loads behind threadgroup stores of the previous load) */
   const bool split = agx_win32_split_mem_chains() || (ctx->windows_latency_target & AGX_WIN32_SCHED_ORDER) ||
                      ctx->windows_order_block;
   struct sched_node *space_load[AGX_WIN32_MEM_SPACES] = {NULL};
   struct sched_node *space_store[AGX_WIN32_MEM_SPACES] = {NULL};
"""
SPLIT_LOGIC_ANCHOR = """      if (dep == AGX_SCHEDULE_CLASS_STORE)
         add_dep(node, memory_load);
      else if (dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier)
         serialize(node, &memory_load);

      if (dep == AGX_SCHEDULE_CLASS_LOAD || dep == AGX_SCHEDULE_CLASS_STORE ||
          dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier)
         serialize(node, &memory_store);
"""
SPLIT_LOGIC = """      if (!split) {
         if (dep == AGX_SCHEDULE_CLASS_STORE)
            add_dep(node, memory_load);
         else if (dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier)
            serialize(node, &memory_load);

         if (dep == AGX_SCHEDULE_CLASS_LOAD || dep == AGX_SCHEDULE_CLASS_STORE ||
             dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier)
            serialize(node, &memory_store);
      } else if (dep == AGX_SCHEDULE_CLASS_LOAD || dep == AGX_SCHEDULE_CLASS_STORE ||
                 dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier) {
         /* MC1: the same rules per chain; a barrier or an unclassified memory
          * op joins (and so orders against) every chain */
         const int sp = barrier ? -1 : agx_win32_mem_space(I->op);
         const unsigned lo = sp < 0 ? 0 : (unsigned)sp;
         const unsigned hi = sp < 0 ? AGX_WIN32_MEM_SPACES : (unsigned)sp + 1;
         for (unsigned s = lo; s < hi; ++s) {
            if (dep == AGX_SCHEDULE_CLASS_STORE)
               add_dep(node, space_load[s]);
            else if (dep == AGX_SCHEDULE_CLASS_ATOMIC || barrier)
               serialize(node, &space_load[s]);
            serialize(node, &space_store[s]);
         }
      }
"""
SPLIT_DISCARD_ANCHOR = """      if (discards)
         add_dep(node, memory_store);
"""
SPLIT_DISCARD = """      if (discards) {
         add_dep(node, memory_store);
         for (unsigned s = 0; split && s < AGX_WIN32_MEM_SPACES; ++s)
            add_dep(node, space_store[s]);
      }
"""


def project_schedule(text):
    """agx_pressure_schedule.c source -> RC96 projection (the anchors must
    occur exactly once; projecting twice is an error)."""
    if 'agx_win32_latency_schedule' in text:
        raise RuntimeError('agx_pressure_schedule.c already projected')
    text = once(text, ANCHOR_NODE, NODE)
    text = once(text, SPLIT_CHAINS_ANCHOR, SPLIT_CHAINS + SPLIT_CHAINS_ANCHOR)
    text = once(text, SPLIT_DECL_ANCHOR, SPLIT_DECL)
    text = once(text, SPLIT_LOGIC_ANCHOR, SPLIT_LOGIC)
    text = once(text, SPLIT_DISCARD_ANCHOR, SPLIT_DISCARD)
    text = once(text, ANCHOR_CHOOSE, LATENCY + ANCHOR_CHOOSE)
    text = once(text, ANCHOR_MAIN, ANCHOR_MAIN.replace(
        '      pressure_schedule_block(ctx, block, &sctx);\n   }\n', MAIN_AFTER))
    return text


CONTEXT_ANCHOR = '''   /* Promoted constants. These will be appended to the binary at the end. */
   uint16_t rodata[512];
} agx_context;'''
CONTEXT = '''   /* Promoted constants. These will be appended to the binary at the end. */
   uint16_t rodata[512];

   /* RC96 (native-asahi-latency-schedule.py): target distance of the
    * latency-aware second scheduling pass (0: pinned scheduler only) and the
    * blocks it reordered. Appended: existing field offsets are unchanged. */
   unsigned windows_latency_target;
   unsigned windows_latency_blocks;

   /* N6 (class D diagnostic, APPLE_AGX_DIAG_CUT): emit-time marks of the
    * prefix-cut points. Recorded always, read only when the cut is requested;
    * no instruction is added or changed. */
   agx_instr *windows_diag_barrier[2]; /* first top-level threadgroup barriers */
   unsigned windows_diag_barriers;
   agx_block *windows_diag_loop; /* header of the first loop, when top-level */
   bool windows_diag_loop_seen;
   unsigned windows_diag_start; /* binary size at function entry */
   unsigned windows_diag_pending; /* located cut offset from the code start; ~0u: none */
   unsigned windows_diag_offset;  /* code start in the binary */
   unsigned windows_diag_cut;     /* applied cut offset; ~0u: none */
   unsigned windows_diag_code;  /* packed code bytes */

   /* C-ROW skip (AGX_WIN32_SCHED_ROW_PROBE): blocks of this compile in which
    * the row pass would rewrite the order (counted, never applied) */
   unsigned windows_row_candidates;

   /* LOOP-ORDER: the second pass is at a block inside a loop */
   bool windows_order_block;

   /* LAYER-LICM loop bookkeeping (ported from VECLICM v2 62b97fa68 without
    * its store hoist): the agx blocks before the loops being emitted
    * (innermost last) */
   agx_block *windows_loop_pre[8];
   unsigned windows_loop_depth;

   /* LAYER-LICM: the array-layer chains of the function (found once per
    * compile from the NIR, the same in every variant). group = the first
    * chain in NIR order with the same coordinate and the same head (the
    * leading members whose other operands are constants: round, max with
    * zero, convert). With AGX_WIN32_LAYER_HOIST the leader's head is built
    * once at the end of the block that defines the coordinate and the
    * followers' heads become copies of it; the tails (the clamp against a
    * per-texture layer count and the 16-bit split) stay where they are. A
    * chain that is alone on its coordinate moves there whole. */
   struct {
      const void *coord, *member[8], *extra[4];
      uint64_t sig[8];
      uint8_t members, extras, group, head, followers, extra_of[4];
      bool relocate;
   } windows_layer_chain[64];
   unsigned windows_layer_chains;
   bool windows_layer_scanned;
   unsigned windows_layer_candidates;
} agx_context;

#define AGX_WIN32_LATENCY_DISTANCE 0xffu
#define AGX_WIN32_LATENCY_TIGHT    0x100u
/* RC122: allocate narrow values packed (agx_register_allocate.c) */
#define AGX_WIN32_RA_PACK          0x200u
/* RC123: reserve pending phi-web registers (agx_register_allocate.c) */
#define AGX_WIN32_RA_WEB           0x400u
/* O1: bound a compute function to one more resident workgroup */
#define AGX_WIN32_RA_GROUPS        0x800u
/* C-ORDER: issue independent loads before waits (agx_pressure_schedule.c) */
#define AGX_WIN32_SCHED_ORDER      0x1000u
/* MIX (agx_compile.c, APPLE_AGX_SHARED_MIX): the state of the running compile */
unsigned agx_win32_mix(void);
/* C-ROW: issue an independent load group back to back (agx_pressure_schedule.c) */
#define AGX_WIN32_SCHED_ROW        0x2000u
/* C-ROW skip: count the blocks the row pass would rewrite, change nothing */
#define AGX_WIN32_SCHED_ROW_PROBE  0x4000u
/* 0x8000u: VECLICM's store hoist on its own line (rejected, EXP3099), not ported */
/* LAYER-LICM: emit loop-invariant array-layer chains before their loop */
#define AGX_WIN32_LAYER_HOIST      0x10000u
/* LAYER-LICM, second form: every chain whole before its innermost loop */
#define AGX_WIN32_LAYER_LOOP       0x20000u
/* LOOP-ORDER: C-ORDER in the blocks inside loops only; every other block is
 * scheduled as without it, and with _ALONE not touched by the second pass */
#define AGX_WIN32_LOOP_ORDER       0x40000u
#define AGX_WIN32_LOOP_ORDER_ALONE 0x80000u
#define AGX_WIN32_LOOP_ORDER_ROOM  16u'''


def project_compiler_h(text):
    if 'windows_latency_target' in text:
        raise RuntimeError('agx_compiler.h already projected')
    return once(text, CONTEXT_ANCHOR, CONTEXT)


# N6 (class D diagnostic): prefix-cut section profiler. Opt-in
# APPLE_AGX_DIAG_CUT=<hash8>:<E|B1|B2|L|@offset> ends one compute kernel at a chosen
# point so that the difference of two cut arms is the GPU time of the section
# between the points. hash8 = low 32 bits of the D3D shader hash (the split
# tag), given to the compiler by the D3D12 owner around create_compute_state
# (agx_win32_diag_cut_begin/end); "any" instead of the hash cuts every compute
# main function (offline fixture only). Points: E = first instruction of the
# main function; B<n> = first instruction after the n-th threadgroup barrier
# emitted at nesting 0; L = header block of the first loop when that loop is
# top-level; @<offset> (N6b, decimal bytes from the start of the main function's
# code) = the block that begins at exactly that pack offset, refused when no
# block with an instruction begins there, so a cut can never land inside an
# instruction or on the trailing padding. A block inside an `if` or a loop is
# accepted: what a `stop` does to a SIMD group with a partial execution mask is
# hardware behaviour the ladder's first nested arm has to show.
# No instruction is inserted: the compile, its statistics and the
# variant selection are those of the uncut build; after agx_pack_binary the two
# bytes at the cut (an instruction boundary: the pack offset of a block) are
# overwritten with `stop`. A point that does not exist leaves the binary
# unchanged and reports offset ~0u. Absent variable: nothing happens.
DIAG_CUT = r'''#include "c11/threads.h"
#ifdef _MSC_VER
#define AGX_WIN32_DIAG_TLS __declspec(thread)
#else
#define AGX_WIN32_DIAG_TLS _Thread_local
#endif

struct agx_win32_diag_cut_entry {
   uint32_t fnv, bytes, cut, code;
};

static AGX_WIN32_DIAG_TLS uint32_t agx_win32_diag_cut_tag;
static AGX_WIN32_DIAG_TLS int agx_win32_diag_cut_tagged;
static AGX_WIN32_DIAG_TLS struct agx_win32_diag_cut_entry agx_win32_diag_cut_entries[16];
static AGX_WIN32_DIAG_TLS unsigned agx_win32_diag_cut_count;
static AGX_WIN32_DIAG_TLS int agx_win32_diag_cut_selected;
/* The byte offset named by point 4 (@<offset>); written with the parse. */
static unsigned agx_win32_diag_cut_at;

static int agx_win32_diag_cut_point_read = -1, agx_win32_diag_cut_any;
static uint32_t agx_win32_diag_cut_hash;

static void
agx_win32_diag_cut_read(void)
{
   const char *env = getenv("APPLE_AGX_DIAG_CUT");
   const char *colon = env ? strchr(env, ':') : NULL;
   int p = -1, a = 0;
   uint32_t h = 0;
   unsigned at = 0;
   if (colon) {
      const char *name = colon + 1;
      if (!strcmp(name, "E"))
         p = 0;
      else if (!strcmp(name, "B1"))
         p = 1;
      else if (!strcmp(name, "B2"))
         p = 2;
      else if (!strcmp(name, "L"))
         p = 3;
      else if (name[0] == '@') {
         /* one to seven decimal digits and nothing else */
         const char *c = name + 1;
         unsigned digits = 0;
         while (*c >= '0' && *c <= '9' && digits < 7) {
            at = at * 10u + (unsigned)(*c - '0');
            ++c;
            ++digits;
         }
         if (digits && !*c)
            p = 4;
      }
      if (colon - env == 3 && !strncmp(env, "any", 3)) {
         a = 1;
      } else if (colon - env == 8) {
         for (unsigned i = 0; i < 8 && p >= 0; ++i) {
            const char c = env[i];
            const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (digit < 0)
               p = -1;
            else
               h = (h << 4) | (uint32_t)digit;
         }
      } else {
         p = -1;
      }
   }
   agx_win32_diag_cut_hash = h;
   agx_win32_diag_cut_any = a;
   agx_win32_diag_cut_at = at;
   agx_win32_diag_cut_point_read = p;
}

/* The requested point for the function being compiled on this thread:
 * 0 E, 1 B1, 2 B2, 3 L, 4 @<offset>; -1 none. The variable is read once per
 * process, by one of the threads that compile. */
static int
agx_win32_diag_cut_point(void)
{
   static once_flag once = ONCE_FLAG_INIT;
   call_once(&once, agx_win32_diag_cut_read);
   const int point = agx_win32_diag_cut_point_read;
   if (point < 0)
      return -1;
   if (!agx_win32_diag_cut_any &&
       (!agx_win32_diag_cut_tagged || agx_win32_diag_cut_tag != agx_win32_diag_cut_hash))
      return -1;
   return point;
}

static bool
agx_win32_diag_cut_applies(const agx_context *ctx)
{
   return ctx->stage == MESA_SHADER_COMPUTE && !ctx->is_preamble && agx_win32_diag_cut_point() >= 0;
}

/* The cut offset from the start of the packed code, ~0u when the point does
 * not exist. Offsets are block offsets of a trial pack into a scratch buffer;
 * a cut inside a block splits the block for that trial only. @<offset> names
 * no block in advance: it is accepted when a block that holds an instruction
 * begins at that offset of the trial pack. */
static unsigned
agx_win32_diag_cut_locate(agx_context *ctx)
{
   const int point = agx_win32_diag_cut_point();
   agx_block *cut = NULL, *split_from = NULL, *tail = NULL;
   if (point == 0) {
      return 0;
   } else if (point == 4) {
      /* resolved against the trial pack below */
   } else if (point == 3) {
      agx_foreach_block(ctx, block) {
         if (block == ctx->windows_diag_loop)
            cut = block;
      }
   } else {
      const unsigned n = (unsigned)point - 1u;
      const agx_instr *mark = n < ctx->windows_diag_barriers ? ctx->windows_diag_barrier[n] : NULL;
      agx_foreach_block(ctx, block) {
         agx_foreach_instr_in_block(block, I) {
            if (mark && I == mark && !cut && !split_from) {
               if (I->link.next != &block->instructions)
                  split_from = block;
               else if (block->link.next != &ctx->blocks)
                  cut = agx_next_block(block);
            }
         }
      }
      if (split_from) {
         tail = rzalloc(ctx, agx_block);
         list_inithead(&tail->instructions);
         util_dynarray_init(&tail->predecessors, tail);
         struct list_head *item = ((agx_instr *)mark)->link.next;
         while (item != &split_from->instructions) {
            struct list_head *next = item->next;
            list_del(item);
            list_addtail(item, &tail->instructions);
            item = next;
         }
         list_add(&tail->link, &split_from->link);
         cut = tail;
      }
   }
   if (!cut && point != 4)
      return ~0u;
   struct util_dynarray trial;
   util_dynarray_init(&trial, ctx);
   agx_pack_binary(ctx, &trial);
   if (point == 4) {
      agx_foreach_block(ctx, block) {
         if (!cut && (unsigned)block->offset == agx_win32_diag_cut_at && !list_is_empty(&block->instructions))
            cut = block;
      }
   }
   const unsigned offset = cut ? (unsigned)cut->offset : ~0u;
   util_dynarray_fini(&trial);
   if (tail) {
      struct list_head *item = tail->instructions.next;
      while (item != &tail->instructions) {
         struct list_head *next = item->next;
         list_del(item);
         list_addtail(item, &split_from->instructions);
         item = next;
      }
      list_del(&tail->link);
   }
   return offset;
}

/* After the function's own checks of the packed code (statistics, the debug
 * build's disassembly of every instruction): the bytes after a cut inside a
 * longer instruction are no longer an instruction stream. */
static void
agx_win32_diag_cut_apply(agx_context *ctx, struct util_dynarray *binary)
{
   const uint16_t stop = (uint16_t)agx_opcodes_info[AGX_OPCODE_STOP].encoding.exact;
   const unsigned cut = ctx->windows_diag_pending;
   if (cut == ~0u || cut + sizeof(stop) > ctx->windows_diag_code)
      return;
   memcpy((uint8_t *)binary->data + ctx->windows_diag_offset + cut, &stop, sizeof(stop));
   ctx->windows_diag_cut = cut;
}

static uint32_t
agx_win32_diag_cut_fnv(const uint8_t *data, unsigned bytes)
{
   uint32_t fnv = 2166136261u;
   for (unsigned i = 0; i < bytes; ++i)
      fnv = (fnv ^ data[i]) * 16777619u;
   return fnv;
}

/* One entry per compiled candidate of the function; the last one is the
 * result unless agx_win32_compile_function restores an earlier candidate. */
static void
agx_win32_diag_cut_record(agx_context *ctx, struct util_dynarray *binary)
{
   if (!agx_win32_diag_cut_applies(ctx))
      return;
   agx_win32_diag_cut_apply(ctx, binary);
   if (agx_win32_diag_cut_count == ARRAY_SIZE(agx_win32_diag_cut_entries)) {
      agx_win32_diag_cut_selected = -1;
      return;
   }
   struct agx_win32_diag_cut_entry *entry = &agx_win32_diag_cut_entries[agx_win32_diag_cut_count];
   entry->bytes = binary->size - ctx->windows_diag_start;
   entry->fnv = agx_win32_diag_cut_fnv((const uint8_t *)binary->data + ctx->windows_diag_start, entry->bytes);
   entry->cut = ctx->windows_diag_cut;
   entry->code = ctx->windows_diag_code;
   agx_win32_diag_cut_selected = (int)agx_win32_diag_cut_count++;
}

static void
agx_win32_diag_cut_select(const uint8_t *data, unsigned bytes)
{
   if (!agx_win32_diag_cut_count)
      return;
   const uint32_t fnv = agx_win32_diag_cut_fnv(data, bytes);
   agx_win32_diag_cut_selected = -1;
   for (unsigned i = agx_win32_diag_cut_count; i-- > 0;) {
      if (agx_win32_diag_cut_entries[i].bytes == bytes && agx_win32_diag_cut_entries[i].fnv == fnv) {
         agx_win32_diag_cut_selected = (int)i;
         break;
      }
   }
}

/* D3D12 owner interface (agx_d3d12_windows.cpp), around create_compute_state. */
void agx_win32_diag_cut_begin(uint32_t tag);
int agx_win32_diag_cut_end(uint32_t out[4]);

void
agx_win32_diag_cut_begin(uint32_t tag)
{
   agx_win32_diag_cut_tag = tag;
   agx_win32_diag_cut_tagged = 1;
   agx_win32_diag_cut_count = 0;
   agx_win32_diag_cut_selected = -1;
}

/* 0: no cut requested for this kernel (nothing to report). Otherwise out =
 * {point, cut offset from the code start or ~0u, code bytes, applications}:
 * applications is 1 when the kept binary carries the cut. */
int
agx_win32_diag_cut_end(uint32_t out[4])
{
   const int point = agx_win32_diag_cut_point();
   const int selected = agx_win32_diag_cut_selected;
   const unsigned count = agx_win32_diag_cut_count;
   agx_win32_diag_cut_tagged = 0;
   agx_win32_diag_cut_count = 0;
   agx_win32_diag_cut_selected = -1;
   if (point < 0)
      return 0;
   out[0] = (uint32_t)point;
   out[1] = ~0u;
   out[2] = 0;
   out[3] = 0;
   if (selected >= 0 && (unsigned)selected < count) {
      out[1] = agx_win32_diag_cut_entries[selected].cut;
      out[2] = agx_win32_diag_cut_entries[selected].code;
      out[3] = out[1] != ~0u;
   }
   return 1;
}

'''
DIAG_CUT_MARKS = (
    ('''         agx_threadgroup_barrier(b);
''', '''         agx_instr *windows_diag_barrier = agx_threadgroup_barrier(b);
         /* N6: top-level barriers are prefix-cut points */
         if (b->shader->total_nesting == 0 && !b->shader->is_preamble && b->shader->windows_diag_barriers < 2)
            b->shader->windows_diag_barrier[b->shader->windows_diag_barriers++] = windows_diag_barrier;
'''),
    ('''   loop_header->loop_header = true;
''', '''   loop_header->loop_header = true;
   /* N6: the first loop, when top-level, is a prefix-cut point */
   if (!ctx->windows_diag_loop_seen) {
      ctx->windows_diag_loop_seen = true;
      if (ctx->total_nesting == 1)
         ctx->windows_diag_loop = loop_header;
   }
'''),
    ('''   agx_pack_binary(ctx, binary);
''', '''   const unsigned windows_diag_cut = agx_win32_diag_cut_applies(ctx) ? agx_win32_diag_cut_locate(ctx) : ~0u;
   agx_pack_binary(ctx, binary);
   ctx->windows_diag_pending = windows_diag_cut;
   ctx->windows_diag_offset = offset;
   ctx->windows_diag_code = binary->size - offset;
'''),
)


FUNCTION_ANCHOR = '''static unsigned
agx_compile_function_nir(nir_shader *nir, nir_function_impl *impl,
                         struct agx_shader_key *key,
                         struct util_dynarray *binary,
                         struct agx_shader_info *out)
{'''
ORDER_DECL = r'''#include "c11/threads.h"
/* C-ORDER (native-asahi-latency-schedule.py, APPLE_AGX_SCHED_ORDER): the raw
 * wait count of the function compiled last (every wait instruction after
 * agx_insert_waits), and the kernel's keep receipt {considered, kept, raw
 * waits off, raw waits C-ORDER, threads off, threads C-ORDER, instrs off,
 * instrs C-ORDER}; reset by agx_win32_l1_begin, read by agx_win32_order_end.
 * Both are declared with the L1 receipt (agx_win32_l1_begin precedes this). */
int agx_win32_order_end(uint32_t out[8]);

/* On unless exactly "0"; <name>_TAGS (8-hex list, the L1 kernel tag) limits it
 * to the named kernels; a set but unparsable list or an untagged compile
 * selects nothing. Read once per process (per switch). */
struct agx_win32_tagged_switch {
   const char *name, *tags_name;
   bool enabled;
   unsigned count;
   uint32_t tags[16];
};

static void
agx_win32_tagged_switch_read(struct agx_win32_tagged_switch *sw)
{
   const char *env = getenv(sw->name);
   sw->enabled = !(env && env[0] == '0' && !env[1]);
   const char *t = getenv(sw->tags_name);
   sw->count = 0;
   if (t && *t) {
      const char *c = t;
      while (*c && sw->count < 16) {
         char *end = NULL;
         const unsigned long v = strtoul(c, &end, 16);
         if (end == c)
            break;
         sw->tags[sw->count++] = (uint32_t)v;
         c = *end == ',' ? end + 1 : end;
      }
      if (!sw->count)
         sw->count = ~0u;
   }
}

static bool
agx_win32_tagged_switch_selected(const struct agx_win32_tagged_switch *sw)
{
   if (!sw->enabled)
      return false;
   if (!sw->count)
      return true;
   int tagged = 0;
   const uint32_t tag = agx_win32_cs_tag(&tagged);
   if (sw->count == ~0u || !tagged)
      return false;
   for (unsigned i = 0; i < sw->count; ++i)
      if (sw->tags[i] == tag)
         return true;
   return false;
}

static struct agx_win32_tagged_switch agx_win32_sched_order_switch = {
   "APPLE_AGX_SCHED_ORDER", "APPLE_AGX_SCHED_ORDER_TAGS"};
static void
agx_win32_sched_order_read(void)
{
   agx_win32_tagged_switch_read(&agx_win32_sched_order_switch);
}

/* call_once, not util_call_once_data: the latter tests its flag with a relaxed
 * read, which does not order the reads of the switch behind it on ARM64. */
static bool
agx_win32_sched_order_selected(void)
{
   static once_flag once = ONCE_FLAG_INIT;
   call_once(&once, agx_win32_sched_order_read);
   return agx_win32_mix() == 2 || agx_win32_tagged_switch_selected(&agx_win32_sched_order_switch);
}

/* C-TIGHT, C-ORDER and C-ROW act on compute functions. APPLE_AGX_SCHED_PIXEL
 * (read once, default off: not timed on hardware yet) lets the same steps act
 * on fragment functions too: "1" with the same keep rules, "2" also keeps a
 * C-ORDER result with fewer threads when it has at least 1/8 fewer raw waits
 * (planet shader 428487da: 150 -> 123 waits, 448 -> 384 threads). */
static int
agx_win32_sched_pixel(void)
{
   static int pixel = -1;
   if (pixel < 0) {
      const char *env = getenv("APPLE_AGX_SCHED_PIXEL");
      pixel = env && (env[0] == '1' || env[0] == '2') && !env[1] ? env[0] - '0' : 0;
   }
   return pixel;
}

static bool
agx_win32_sched_stage(mesa_shader_stage stage)
{
   return stage == MESA_SHADER_COMPUTE || (agx_win32_sched_pixel() && stage == MESA_SHADER_FRAGMENT);
}

/* mode 2 above: no instruction, spill, fill or scratch more, and 1/8 fewer waits */
static bool
agx_win32_sched_pixel_waits(mesa_shader_stage stage, const struct agx_shader_info *out,
                            const struct agx_shader_info *chosen, unsigned waits, unsigned chosen_waits)
{
   return agx_win32_sched_pixel() == 2 && stage == MESA_SHADER_FRAGMENT && waits + chosen_waits / 8 <= chosen_waits &&
          waits < chosen_waits && out->stats.instrs <= chosen->stats.instrs &&
          out->stats.spills <= chosen->stats.spills && out->stats.fills <= chosen->stats.fills &&
          out->stats.scratch <= chosen->stats.scratch && out->scratch_size <= chosen->scratch_size &&
          out->preamble_scratch_size <= chosen->preamble_scratch_size;
}

/* C-TIGHT, on by default (EXP3244): APPLE_AGX_SCHED_TIGHT=0 (exactly "0", read once) is the kill switch. */
static bool
agx_win32_sched_tight_selected(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_SCHED_TIGHT");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* C-ROW, promoted (EXP3084 KIT-CROW KEEP): on for every compute function, kept by
 * the runtime keep rule; APPLE_AGX_SCHED_ROW=0 (exactly "0", read once) is the
 * production kill switch. No tag list. */
static bool
agx_win32_sched_row_selected(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_SCHED_ROW");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* 0: C-ORDER not considered for the kernel compiled since agx_win32_l1_begin */
int
agx_win32_order_end(uint32_t out[8])
{
   memcpy(out, agx_win32_order_receipt, sizeof(agx_win32_order_receipt));
   const int considered = agx_win32_order_receipt[0] != 0;
   memset(agx_win32_order_receipt, 0, sizeof(agx_win32_order_receipt));
   return considered;
}

'''
# LAYER-LICM (gap review 2026-12-04; default ON since EXP3137 KIT-COMBO3 KEEP,
# APPLE_AGX_LAYER_LICM=0 exactly disables it; under the keep rule in agx_win32_compile_function). GravityMark's
# lighting kernel and planet shader sample an array texture in their innermost
# shadow loops; the texture lowering emits round-to-even, clamp at zero,
# convert, clamp at the layer count and the 16-bit split beside every sample,
# on a layer coordinate that does not change inside the loop (4.9 and 6.1
# loop-invariant instructions per iteration; Apple's code has 1 to 2). With
# AGX_WIN32_LAYER_HOIST the chain is emitted once at the end of the block
# before the innermost loop. The clamp is moved, not dropped. NIR is not
# changed, so a compile without the bit is the standing compile.
LAYER_DECL = r'''/* LAYER-LICM: of the function compiled last, the ALU instructions of
 * loop-invariant array-layer chains (counted in every compile) and the
 * instructions inside loops after the whole back end */
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_layer_candidates;
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_loop_instrs;
/* LOOP-ORDER: the raw waits inside loops, weighted the same way */
static AGX_WIN32_DIAG_TLS unsigned agx_win32_fn_loop_waits;

/* LOOP-ORDER: on by default since EXP3260 (with PARTIAL-UNROLL and NEG-PRODUCT
 * -0.18 ms per frame); APPLE_AGX_LOOP_ORDER=0, exactly "0", turns it off. Read once. C-ORDER over a whole pixel shader
 * raises the register demand of its widest block, which costs threads; the
 * waits that run most often are the ones inside loops, whose blocks are
 * rarely the widest. */
static bool
agx_win32_loop_order_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_LOOP_ORDER");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* Default on since EXP3137 (KIT-COMBO3 KEEP); exactly "0" disables. Read once. */
static bool
agx_win32_layer_licm_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_LAYER_LICM");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

'''
# Compile reuse, test build only (AGX_WIN32_COMPILE_TEST, never defined by the
# driver build): every backend compile of one function is counted with its
# target word; a target compiled twice for the same function is a duplicate.
# The CALL site prints and resets the counts per function.
COMPILE_TEST = r'''#ifdef AGX_WIN32_COMPILE_TEST
static unsigned agx_win32_compile_count, agx_win32_compile_dups, agx_win32_compile_reuses;
static unsigned agx_win32_compile_targets[64];
static int agx_win32_compile_quiet;
#endif
'''
FUNCTION = DIAG_CUT + ORDER_DECL + LAYER_DECL + COMPILE_TEST + '''static unsigned
agx_compile_function_nir(nir_shader *nir, nir_function_impl *impl,
                         struct agx_shader_key *key,
                         struct util_dynarray *binary,
                         struct agx_shader_info *out,
                         unsigned windows_latency_target,
                         unsigned *windows_latency_blocks)
{
#ifdef AGX_WIN32_COMPILE_TEST
   if (!agx_win32_compile_quiet) {
      for (unsigned i = 0; i < MIN2(agx_win32_compile_count, 64u); ++i)
         agx_win32_compile_dups += agx_win32_compile_targets[i] == windows_latency_target;
      if (agx_win32_compile_count < 64u)
         agx_win32_compile_targets[agx_win32_compile_count] = windows_latency_target;
      ++agx_win32_compile_count;
   }
#endif'''
CTX_ANCHOR = '''   ctx->allocated_vec = _mesa_hash_table_u64_create(ctx);
'''
CTX = '''   ctx->allocated_vec = _mesa_hash_table_u64_create(ctx);
   ctx->windows_latency_target = windows_latency_target;
   ctx->windows_diag_start = binary->size;
   ctx->windows_diag_cut = ~0u;
   ctx->windows_diag_pending = ~0u;
'''
RETURN_ANCHOR = '''   ralloc_free(ctx);
   return offset;
}
'''
RETURN = '''   if (windows_latency_blocks)
      *windows_latency_blocks = ctx->windows_latency_blocks;
   /* C-ORDER keep rule: raw waits of this compile */
   agx_win32_fn_waits = 0;
   agx_foreach_instr_global(ctx, I)
      agx_win32_fn_waits += I->op == AGX_OPCODE_WAIT;
   agx_win32_fn_row_candidates = ctx->windows_row_candidates;
   agx_win32_fn_layer_candidates = ctx->windows_layer_candidates;
   /* LAYER-LICM keep rule: instructions inside loops, each counted once per
    * loop that encloses it (a loop runs from its header block to the block
    * that holds the back jump), so moving an instruction out of an inner
    * loop into the enclosing loop's body lowers the count */
   {
      unsigned depth = 0, in_loops = 0, loop_waits = 0;
      agx_foreach_block(ctx, block) {
         bool back = false;
         unsigned n = 0;
         depth += block->loop_header;
         agx_foreach_instr_in_block(block, I) {
            n++;
            loop_waits += I->op == AGX_OPCODE_WAIT ? depth : 0;
            back |= I->op == AGX_OPCODE_JMP_EXEC_ANY;
         }
         in_loops += n * depth;
         if (back && depth)
            depth--;
      }
      agx_win32_fn_loop_instrs = in_loops;
      agx_win32_fn_loop_waits = loop_waits;
   }
   agx_win32_sd_record((const uint8_t *)binary->data + offset, binary->size - offset, store_direct);
   agx_win32_diag_cut_record(ctx, binary);
   ralloc_free(ctx);
   return offset;
}

/* RC96 (native-asahi-latency-schedule.py) */
static unsigned
agx_win32_latency_first_target(void)
{
   static int target = -1;
   if (target < 0) {
      const char *env = getenv("APPLE_AGX_LATENCY_SCHED");
      int value = 16;
      if (env && env[0]) {
         value = atoi(env);
         if (value < 0)
            value = 0;
         if (value > 64)
            value = 64;
      }
      target = value;
   }
   return (unsigned)target;
}

/* RC122 (native-asahi-latency-schedule.py): APPLE_AGX_RA_PACK=0 never tries
 * the packed allocation; otherwise each function also compiles with it and
 * keeps it only when agx_win32_pack_keeps accepts it. */
static bool
agx_win32_ra_pack_enabled(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_RA_PACK");
      enabled = !(env && env[0] == '0' && !env[1]);
   }
   return enabled != 0;
}

/* O1: APPLE_AGX_RA_GROUPS=1 tries the one-more-workgroup bound for compute
 * functions and keeps it at most 1/16 more instructions; =2 keeps it at any
 * instruction cost (measurement). Default off pending hardware. Read once. */
static unsigned
agx_win32_ra_groups_mode(void)
{
   static int mode = -1;
   if (mode < 0) {
      const char *env = getenv("APPLE_AGX_RA_GROUPS");
      mode = env && (env[0] == '1' || env[0] == '2') && !env[1] ? env[0] - '0' : 0;
   }
   return (unsigned)mode;
}

/* RC123: APPLE_AGX_RA_WEB=0 disables phi-web reservation. Read once. */
static unsigned
agx_win32_ra_web_bit(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_RA_WEB");
      enabled = !(env && env[0] == '0' && !env[1]);
   }
   return enabled ? AGX_WIN32_RA_WEB : 0u;
}

static bool
agx_win32_latency_keeps(const struct agx_shader_info *variant, const struct agx_shader_info *pinned)
{
   const struct agx2_stats *v = &variant->stats, *p = &pinned->stats;
   return v->threads >= p->threads && v->spills <= p->spills && v->fills <= p->fills &&
          v->scratch <= p->scratch && variant->scratch_size <= pinned->scratch_size &&
          variant->preamble_scratch_size <= pinned->preamble_scratch_size &&
          v->instrs <= p->instrs + p->instrs / 32;
}

/* The pinned function first; then the latency ladder, keeping the first
 * variant that agx_win32_latency_keeps accepts (a variant whose second pass
 * reordered no block is the pinned compile itself). The
 * function's output is its binary bytes and *out, so restoring both restores
 * the pinned compile. */
/* RC122: whether the packed allocation of the same variant is kept: fewer
 * instructions, and no occupancy, spill, fill or scratch cost. */
static bool
agx_win32_pack_keeps(const struct agx_shader_info *packed, const struct agx_shader_info *chosen)
{
   const struct agx2_stats *v = &packed->stats, *c = &chosen->stats;
   return v->threads >= c->threads && v->spills <= c->spills && v->fills <= c->fills &&
          v->scratch <= c->scratch && packed->scratch_size <= chosen->scratch_size &&
          packed->preamble_scratch_size <= chosen->preamble_scratch_size &&
          v->instrs < c->instrs;
}

/* Compile reuse: the C-ROW pack comparison compiles the plain and the C-ROW
 * variant packed; RC122 below compiles the chosen one of them packed again.
 * Each packed result is kept here by its full target word and given back
 * when RC122 asks for the same target (same nir, key, *out on entry and start
 * offset within one agx_win32_compile_function call, so the same compile);
 * any other target compiles fresh. LAYER-LICM's packed plain and layer
 * compiles go through the same cache (at most C-ROW plain / row, O1, and two
 * layer forms: 5 targets per function; a full cache overwrites its last slot,
 * which can only cost a fresh compile, never a stale result). */
#define AGX_WIN32_PACK_CACHE_SLOTS 6u
struct agx_win32_pack_cache {
   unsigned target, offset, bytes;
   unsigned loop; /* agx_win32_fn_loop_instrs after this compile (LAYER-LICM reads it) */
   void *code; /* NULL: empty */
   struct agx_shader_info info;
};

static void
agx_win32_pack_cache_save(struct agx_win32_pack_cache *c, unsigned target, unsigned offset,
                          const struct util_dynarray *binary, unsigned start, const struct agx_shader_info *info)
{
   if (!c)
      return; /* no cache (allocation failed) */
   free(c->code);
   c->bytes = binary->size - start;
   c->code = malloc(c->bytes ? c->bytes : 1);
   if (!c->code)
      return;
   memcpy(c->code, (const uint8_t *)binary->data + start, c->bytes);
   c->target = target;
   c->offset = offset;
   c->info = *info;
   c->loop = agx_win32_fn_loop_instrs; /* every save directly follows its compile */
}

static struct agx_win32_pack_cache *
agx_win32_pack_cache_find(struct agx_win32_pack_cache *cache, unsigned target)
{
   if (!cache)
      return NULL;
   for (unsigned i = 0; i < AGX_WIN32_PACK_CACHE_SLOTS; ++i) {
      if (cache[i].code && cache[i].target == target)
         return &cache[i];
   }
   return NULL;
}

/* the slot already holding this target, else the first empty one, else the last */
static struct agx_win32_pack_cache *
agx_win32_pack_cache_slot(struct agx_win32_pack_cache *cache, unsigned target)
{
   if (!cache)
      return NULL;
   struct agx_win32_pack_cache *hit = agx_win32_pack_cache_find(cache, target);
   if (hit)
      return hit;
   for (unsigned i = 0; i < AGX_WIN32_PACK_CACHE_SLOTS; ++i) {
      if (!cache[i].code)
         return &cache[i];
   }
   return &cache[AGX_WIN32_PACK_CACHE_SLOTS - 1u];
}

#ifdef AGX_WIN32_COMPILE_TEST
/* Test build: the fresh compile of the cached target must equal the cache
 * (offset, bytes, statistics and the layout fields); AGX_WIN32_REUSE_PLANT=1
 * flips one cached byte first, so the check itself is proven to fail. */
static void
agx_win32_pack_cache_verify(struct agx_win32_pack_cache *c, nir_shader *nir, nir_function_impl *impl,
                            struct agx_shader_key *key, struct util_dynarray *binary, struct agx_shader_info *out,
                            const struct agx_shader_info *before, unsigned start)
{
   const char *plant = getenv("AGX_WIN32_REUSE_PLANT");
   if (plant && plant[0] == '1' && c->bytes)
      ((uint8_t *)c->code)[c->bytes / 2] ^= 0x01;
   binary->size = start;
   *out = *before;
   ++agx_win32_compile_quiet;
   const unsigned offset = agx_compile_function_nir(nir, impl, key, binary, out, c->target, NULL);
   --agx_win32_compile_quiet;
   const unsigned bytes = binary->size - start;
   const struct agx_shader_info *i = &c->info;
   if (offset != c->offset || bytes != c->bytes || memcmp((const uint8_t *)binary->data + start, c->code, bytes) ||
       memcmp(&out->stats, &i->stats, sizeof(i->stats)) || out->scratch_size != i->scratch_size ||
       out->preamble_scratch_size != i->preamble_scratch_size || out->nr_gprs != i->nr_gprs ||
       out->nr_preamble_gprs != i->nr_preamble_gprs || out->binary_size != i->binary_size ||
       out->main_size != i->main_size || out->main_offset != i->main_offset ||
       out->preamble_offset != i->preamble_offset || out->has_preamble != i->has_preamble ||
       agx_win32_fn_loop_instrs != c->loop) {
      fprintf(stderr, "AGX_WIN32_REUSE_MISMATCH target %#x\\n", c->target);
      abort();
   }
}

/* Test build: LAYER-LICM's plain side taken from `chosen` must equal a fresh
 * compile of chosen_target (statistics and loop count); AGX_WIN32_REUSE_PLANT=loop
 * moves the kept count by one first, so the check itself is proven to fail. */
static void
agx_win32_chosen_verify(nir_shader *nir, nir_function_impl *impl, struct agx_shader_key *key,
                        struct util_dynarray *binary, struct agx_shader_info *out,
                        const struct agx_shader_info *before, unsigned start, unsigned target,
                        const struct agx_shader_info *chosen, unsigned loop)
{
   const char *plant = getenv("AGX_WIN32_REUSE_PLANT");
   if (plant && !strcmp(plant, "loop"))
      ++loop;
   binary->size = start;
   *out = *before;
   ++agx_win32_compile_quiet;
   agx_compile_function_nir(nir, impl, key, binary, out, target, NULL);
   --agx_win32_compile_quiet;
   if (memcmp(&out->stats, &chosen->stats, sizeof(chosen->stats)) || agx_win32_fn_loop_instrs != loop) {
      fprintf(stderr, "AGX_WIN32_REUSE_MISMATCH chosen %#x\\n", target);
      abort();
   }
   ++agx_win32_compile_reuses;
}
#endif

static unsigned
agx_win32_compile_function_body(nir_shader *nir, nir_function_impl *impl, struct agx_shader_key *key,
                                struct util_dynarray *binary, struct agx_shader_info *out,
                                struct agx_win32_pack_cache *cache);

static unsigned
agx_win32_compile_function(nir_shader *nir, nir_function_impl *impl, struct agx_shader_key *key,
                           struct util_dynarray *binary, struct agx_shader_info *out)
{
   /* on the heap: each slot holds a whole agx_shader_info, and six of them on
    * the stack pushed this frame past the 16 KiB STACK_FRAMES gate on ARM64
    * (32896 B, 3067 build 2026-12-08); NULL = no cache, every target compiles
    * fresh (the same bytes, only slower) */
   struct agx_win32_pack_cache *cache = calloc(AGX_WIN32_PACK_CACHE_SLOTS, sizeof(*cache));
   const unsigned offset = agx_win32_compile_function_body(nir, impl, key, binary, out, cache);
   if (cache) {
      for (unsigned i = 0; i < AGX_WIN32_PACK_CACHE_SLOTS; ++i)
         free(cache[i].code);
      free(cache);
   }
   return offset;
}

static unsigned
agx_win32_compile_function_body(nir_shader *nir, nir_function_impl *impl, struct agx_shader_key *key,
                                struct util_dynarray *binary, struct agx_shader_info *out,
                                struct agx_win32_pack_cache *cache)
{
   const unsigned first = agx_win32_latency_first_target();
   if (!first || impl->function->is_preamble)
      return agx_compile_function_nir(nir, impl, key, binary, out, 0, NULL);

   const struct agx_shader_info before = *out;
   const unsigned start = binary->size;
   unsigned offset = agx_compile_function_nir(nir, impl, key, binary, out, 0, NULL);
   struct agx_shader_info pinned = *out;
   unsigned chosen_waits = agx_win32_fn_waits; /* C-ORDER: raw waits of the kept compile */
   /* compile reuse: the kept compile's loop count, so LAYER-LICM's plain side needs no recompile */
   unsigned chosen_loop = agx_win32_fn_loop_instrs;
   unsigned chosen_loop_waits = agx_win32_fn_loop_waits; /* LOOP-ORDER's baseline */
   /* LAYER-LICM: counted at emit time from the NIR, the same in every variant */
   const unsigned layer_candidates = agx_win32_fn_layer_candidates;
   unsigned bytes = binary->size - start;
   void *code = malloc(bytes ? bytes : 1);
   if (!code)
      return offset;
   memcpy(code, (uint8_t *)binary->data + start, bytes);

   /* RC123: the pinned schedule with phi-web reservation (same spills and
    * fills: RA only). Kept as the baseline when strictly smaller. */
   /* RC123 (EXP2074): only a function whose pinned allocation fills the
    * register file reserves; below that, phi copies are rare and the
    * reservation only widened small kernels (97ae4b02/e5ffd902 79 -> 87
    * halfregs, C4 +0.25 ms). */
   const unsigned web = pinned.stats.gprs >= 255u ? agx_win32_ra_web_bit() : 0u;
   unsigned base_target = 0;
   if (web) {
      binary->size = start;
      *out = before;
      const unsigned webbed = agx_compile_function_nir(nir, impl, key, binary, out, web, NULL);
      if (agx_win32_pack_keeps(out, &pinned)) {
         const unsigned webbed_bytes = binary->size - start;
         void *kept = realloc(code, webbed_bytes ? webbed_bytes : 1);
         if (kept) {
            code = kept;
            bytes = webbed_bytes;
            memcpy(code, (uint8_t *)binary->data + start, bytes);
            pinned = *out;
            offset = webbed;
            base_target = web;
            chosen_waits = agx_win32_fn_waits;
            chosen_loop = agx_win32_fn_loop_instrs;
            chosen_loop_waits = agx_win32_fn_loop_waits;
         }
      }
   }

   /* the full distance within the occupancy step of the pinned demand, then
    * shorter distances within the pinned demand itself */
   const unsigned ladder[] = {first, MAX2(first / 2, 1u) | AGX_WIN32_LATENCY_TIGHT,
                              MAX2(first / 4, 1u) | AGX_WIN32_LATENCY_TIGHT};
   unsigned chosen_target = base_target;
   struct agx_shader_info chosen = pinned;
   bool kept_variant = false;
   /* C-ROW skip: the ladder variants count the blocks the row pass would
    * rewrite (AGX_WIN32_SCHED_ROW_PROBE changes nothing else); ~0u = unknown */
   const unsigned row_probe =
      agx_win32_sched_stage(nir->info.stage) && agx_win32_sched_row_selected() ? AGX_WIN32_SCHED_ROW_PROBE : 0u;
   unsigned chosen_row_candidates = ~0u;
   for (unsigned i = 0; i < ARRAY_SIZE(ladder) && !kept_variant; ++i) {
      /* RC123: each step with phi-web reservation first; when that variant
       * is rejected (reservation can widen the footprint and cost
       * occupancy), the same step without it (EXP2073 lighting kernel) */
      for (unsigned w = 0; w < (web ? 2u : 1u) && !kept_variant; ++w) {
         binary->size = start;
         *out = before;
         unsigned blocks = 0;
         const unsigned target = ladder[i] | (w ? 0u : web) | row_probe;
         const unsigned variant = agx_compile_function_nir(nir, impl, key, binary, out, target, &blocks);
         if (!blocks)
            break; /* the pinned compile itself */
         if (agx_win32_latency_keeps(out, &pinned)) {
            /* keep this variant as the one to beat */
            kept_variant = true;
            chosen_target = target;
            chosen = *out;
            chosen_waits = agx_win32_fn_waits;
            chosen_loop = agx_win32_fn_loop_instrs;
            chosen_loop_waits = agx_win32_fn_loop_waits;
            chosen_row_candidates = row_probe ? agx_win32_fn_row_candidates : ~0u;
            offset = variant;
            bytes = binary->size - start;
            void *kept = realloc(code, bytes ? bytes : 1);
            if (!kept)
               break;
            code = kept;
            memcpy(code, (uint8_t *)binary->data + start, bytes);
         }
      }
   }

   /* C-TIGHT (default on, APPLE_AGX_SCHED_TIGHT=0 kills it, compute only): the kept full
    * distance within the pinned demand itself; fewer registers and no more raw
    * waits, else the wide variant stays */
   if (kept_variant && agx_win32_sched_stage(nir->info.stage) && !(chosen_target & AGX_WIN32_LATENCY_TIGHT) &&
       agx_win32_sched_tight_selected()) {
      const unsigned target = chosen_target | AGX_WIN32_LATENCY_TIGHT;
      binary->size = start;
      *out = before;
      unsigned blocks = 0;
      const unsigned tight = agx_compile_function_nir(nir, impl, key, binary, out, target, &blocks);
      const unsigned tight_bytes = binary->size - start;
      if (blocks && out->stats.gprs < chosen.stats.gprs && agx_win32_fn_waits <= chosen_waits &&
          agx_win32_latency_keeps(out, &chosen)) {
         void *kept = realloc(code, tight_bytes ? tight_bytes : 1);
         if (kept) {
            code = kept;
            bytes = tight_bytes;
            memcpy(code, (uint8_t *)binary->data + start, bytes);
            chosen_target = target;
            chosen = *out;
            chosen_waits = agx_win32_fn_waits;
            chosen_loop = agx_win32_fn_loop_instrs;
            chosen_loop_waits = agx_win32_fn_loop_waits;
            chosen_row_candidates = row_probe ? agx_win32_fn_row_candidates : ~0u;
            offset = tight;
         }
      }
   }

   /* C-ORDER (default on, APPLE_AGX_SCHED_ORDER=0 kills it, + _TAGS, compute only): the
    * chosen variant again with the C-ORDER choice in the second pass (and
    * split memory chains); kept only when it changed the code, holds the
    * thread count, adds no spill, fill or scratch, at most 1/32 more
    * instructions (agx_win32_latency_keeps against the chosen result), no
    * raw wait and no register (the architect's invariant: GPRs not up even
    * inside the occupancy step). The chosen variant's distance, else the first distance
    * bounded to the pinned demand. */
   /* C-ROW (default on, APPLE_AGX_SCHED_ROW=0 kills it) rides the same extra compile, alone or with C-ORDER; one
    * keep rule and one receipt for the variant */
   const unsigned order_sel =
      agx_win32_sched_stage(nir->info.stage) && agx_win32_sched_order_selected() ? AGX_WIN32_SCHED_ORDER : 0u;
   const unsigned row_sel =
      agx_win32_sched_stage(nir->info.stage) && agx_win32_sched_row_selected() ? AGX_WIN32_SCHED_ROW : 0u;
   /* When the keep rule refuses C-ORDER with C-ROW, C-ROW alone is tried as
    * if C-ORDER were off (its skip and its receipt included): a refused
    * C-ORDER must not cost the kernel its C-ROW result. */
   const unsigned order_tries[2] = {order_sel | row_sel, order_sel ? row_sel : 0u};
   bool order_done = false;
   for (unsigned attempt = 0; attempt < 2 && order_tries[attempt] && !order_done; ++attempt) {
      const unsigned order_bits = order_tries[attempt];
      /* C-ROW alone on a ladder variant whose order no block's row pass would
       * rewrite: the C-ROW compile is that variant byte for byte, so it is not
       * compiled; the receipt is the one that compile would give (not kept,
       * same waits / threads / instrs), marked skipped (receipt[0] = 2). */
      const bool row_skip = order_bits == AGX_WIN32_SCHED_ROW && (chosen_target & AGX_WIN32_LATENCY_DISTANCE) &&
                            chosen_row_candidates == 0;
      if (row_skip) {
         uint32_t *r = agx_win32_order_receipt;
         r[0] = 2;
         r[1] = 0;
         r[2] = r[3] = chosen_waits;
         r[4] = r[5] = chosen.stats.threads;
         r[6] = r[7] = chosen.stats.instrs;
      }
      if (order_bits && !row_skip) {
         const unsigned order_target =
            ((chosen_target & AGX_WIN32_LATENCY_DISTANCE) ? chosen_target : (chosen_target | first | AGX_WIN32_LATENCY_TIGHT)) |
            order_bits;
         binary->size = start;
         *out = before;
         unsigned blocks = 0;
         const unsigned ordered = agx_compile_function_nir(nir, impl, key, binary, out, order_target, &blocks);
         const unsigned order_waits = agx_win32_fn_waits;
         const unsigned order_loop = agx_win32_fn_loop_instrs; /* before the pack comparison overwrites it */
         const unsigned order_bytes = binary->size - start;
         const bool changed = order_bytes != bytes || memcmp((const uint8_t *)binary->data + start, code, bytes);
         /* promoted C-ROW alone: no instruction growth at all (not the 1/32 of
          * agx_win32_latency_keeps); C-ORDER keeps its opt-in rule */
         bool keep = blocks && changed && agx_win32_latency_keeps(out, &chosen) && order_waits <= chosen_waits &&
                     out->stats.gprs <= chosen.stats.gprs &&
                     (order_bits != AGX_WIN32_SCHED_ROW || out->stats.instrs <= chosen.stats.instrs);
         if (blocks && changed && (order_bits & AGX_WIN32_SCHED_ORDER) &&
             agx_win32_sched_pixel_waits(nir->info.stage, out, &chosen, order_waits, chosen_waits))
            keep = true;
         /* promoted C-ROW alone: RC122 packs the kept variant below, so compare
          * what each side becomes after it (2308298b: the plain variant packs
          * 2329 -> 2327 instructions, the C-ROW one stays 2329). Kept only if
          * the packed-or-not C-ROW result holds threads, adds no spill, fill or
          * scratch and no instruction against the packed-or-not plain result. */
         if (keep && order_bits == AGX_WIN32_SCHED_ROW && agx_win32_ra_pack_enabled()) {
            const struct agx_shader_info row = *out;
            void *row_code = malloc(order_bytes ? order_bytes : 1);
            if (!row_code) {
               keep = false;
            } else {
               memcpy(row_code, (uint8_t *)binary->data + start, order_bytes);
               struct agx2_stats plain_final = chosen.stats, row_final = row.stats;
               unsigned pb = 0;
               binary->size = start;
               *out = before;
               const unsigned plain_packed =
                  agx_compile_function_nir(nir, impl, key, binary, out, chosen_target | AGX_WIN32_RA_PACK, &pb);
               agx_win32_pack_cache_save(agx_win32_pack_cache_slot(cache, chosen_target | AGX_WIN32_RA_PACK),
                                         chosen_target | AGX_WIN32_RA_PACK, plain_packed, binary, start, out);
               if (agx_win32_pack_keeps(out, &chosen))
                  plain_final = out->stats;
               binary->size = start;
               *out = before;
               const unsigned row_packed =
                  agx_compile_function_nir(nir, impl, key, binary, out, order_target | AGX_WIN32_RA_PACK, &pb);
               agx_win32_pack_cache_save(agx_win32_pack_cache_slot(cache, order_target | AGX_WIN32_RA_PACK),
                                         order_target | AGX_WIN32_RA_PACK, row_packed, binary, start, out);
               if (agx_win32_pack_keeps(out, &row))
                  row_final = out->stats;
               keep = row_final.threads >= plain_final.threads && row_final.spills <= plain_final.spills &&
                      row_final.fills <= plain_final.fills && row_final.scratch <= plain_final.scratch &&
                      row_final.instrs <= plain_final.instrs;
               /* the C-ROW compile's bytes and statistics again (the keep branch copies them) */
               binary->size = start;
               memcpy(util_dynarray_grow_bytes(binary, 1, order_bytes), row_code, order_bytes);
               *out = row;
               free(row_code);
            }
         }
         uint32_t *r = agx_win32_order_receipt;
         r[0] = 1;
         r[1] = keep;
         r[2] = chosen_waits;
         r[3] = order_waits;
         r[4] = chosen.stats.threads;
         r[5] = out->stats.threads;
         r[6] = chosen.stats.instrs;
         r[7] = out->stats.instrs;
         if (keep) {
            void *kept = realloc(code, order_bytes ? order_bytes : 1);
            if (kept) {
               code = kept;
               bytes = order_bytes;
               memcpy(code, (uint8_t *)binary->data + start, bytes);
               chosen_target = order_target;
               chosen = *out;
               chosen_waits = order_waits;
               chosen_loop = order_loop;
               offset = ordered;
               order_done = true;
            } else {
               r[1] = 0;
            }
         }
      }
   }

   /* LOOP-ORDER (APPLE_AGX_LOOP_ORDER=0 turns it off, every stage): when C-ORDER did
    * not act on the whole function, the chosen variant again with C-ORDER in
    * the blocks inside loops. Kept only with fewer waits inside loops (each
    * counted once per enclosing loop), no more waits, registers or
    * instructions in all, and no cost in threads, spills, fills or scratch. */
   if (chosen_loop_waits > 1 && !order_done && agx_win32_loop_order_enabled()) {
      const unsigned loop_target =
         ((chosen_target & AGX_WIN32_LATENCY_DISTANCE)
             ? chosen_target
             : (chosen_target | first | AGX_WIN32_LATENCY_TIGHT | AGX_WIN32_LOOP_ORDER_ALONE)) |
         AGX_WIN32_LOOP_ORDER;
      binary->size = start;
      *out = before;
      unsigned blocks = 0;
      const unsigned looped = agx_compile_function_nir(nir, impl, key, binary, out, loop_target, &blocks);
      const unsigned loop_bytes = binary->size - start;
      if (blocks && agx_win32_fn_loop_waits < chosen_loop_waits && agx_win32_fn_waits <= chosen_waits &&
          out->stats.gprs <= chosen.stats.gprs && out->stats.instrs <= chosen.stats.instrs &&
          agx_win32_latency_keeps(out, &chosen)) {
         void *kept = realloc(code, loop_bytes ? loop_bytes : 1);
         if (kept) {
            code = kept;
            bytes = loop_bytes;
            memcpy(code, (uint8_t *)binary->data + start, bytes);
            chosen_target = loop_target;
            chosen = *out;
            chosen_waits = agx_win32_fn_waits;
            chosen_loop = agx_win32_fn_loop_instrs;
            offset = looped;
         }
      }
   }

   /* O1 (opt-in APPLE_AGX_RA_GROUPS=1): the chosen variant bounded to the
    * register count of one more resident workgroup (agx_ra spills to it);
    * kept only when it really runs more threads (and, at =1, costs at
    * most 1/16 more instructions). */
   const unsigned groups_mode = agx_win32_ra_groups_mode();
   if (groups_mode && nir->info.stage == MESA_SHADER_COMPUTE) {
      binary->size = start;
      *out = before;
      unsigned blocks = 0;
      const unsigned grouped = agx_compile_function_nir(nir, impl, key, binary, out,
                                                        chosen_target | AGX_WIN32_RA_GROUPS, &blocks);
      if (out->stats.threads > chosen.stats.threads &&
          (groups_mode == 2 || out->stats.instrs <= chosen.stats.instrs + chosen.stats.instrs / 16)) {
         chosen_target |= AGX_WIN32_RA_GROUPS;
         chosen = *out;
         chosen_loop = agx_win32_fn_loop_instrs;
         chosen_loop_waits = agx_win32_fn_loop_waits;
         offset = grouped;
         bytes = binary->size - start;
         void *kept = realloc(code, bytes ? bytes : 1);
         if (kept) {
            code = kept;
            memcpy(code, (uint8_t *)binary->data + start, bytes);
         } else {
            /* the copy of the chosen code is still the old one: keep both
             * consistent by restoring the pinned result below */
            free(code);
            binary->size = start;
            *out = before;
            return agx_compile_function_nir(nir, impl, key, binary, out, 0, NULL);
         }
      }
   }

   /* LAYER-LICM (default off, APPLE_AGX_LAYER_LICM=1; functions with at
    * least one loop-invariant array-layer chain only): the variant chosen so
    * far (after the ladder, C-ORDER / C-ROW and O1) again with the chains
    * emitted before their loops. Both sides are compared as RC122 leaves
    * them (for each of the two forms below, in a fixed order). Kept only
    * with a lower depth-weighted count of instructions inside loops and no
    * cost in threads, registers, spills, fills or scratch. Order: C-ROW fixes
    * the schedule, this the place of the layer chains, RC122 packs the
    * result; each step reads only the previous step's result. (Ported onto
    * the C-ROW-per-block line without VECLICM v2, architect 2026-12-05.) */
   /* two forms, the first that is kept wins: the shared head (one round /
    * max / convert per coordinate at the coordinate's block), then every
    * chain whole before its innermost loop */
   for (unsigned form = 0, layer_kept = 0; form < 2 && !layer_kept && layer_candidates && agx_win32_layer_licm_enabled();
        ++form) {
      const unsigned layer_target = chosen_target | (form ? AGX_WIN32_LAYER_LOOP : AGX_WIN32_LAYER_HOIST);
      const bool pack = agx_win32_ra_pack_enabled();
      unsigned lb = 0;
      /* compile reuse: the plain side is the chosen compile itself (same
       * target, nir, key, before and start), and its packed form comes from
       * the cache when C-ROW or the previous form already compiled it */
#ifdef AGX_WIN32_COMPILE_TEST
      agx_win32_chosen_verify(nir, impl, key, binary, out, &before, start, chosen_target, &chosen, chosen_loop);
#endif
      struct agx2_stats plain_final = chosen.stats;
      unsigned plain_loop = chosen_loop;
      if (pack) {
         const unsigned plain_pack = chosen_target | AGX_WIN32_RA_PACK;
         struct agx_win32_pack_cache *hit = agx_win32_pack_cache_find(cache, plain_pack);
         const struct agx_shader_info *packed_info;
         unsigned packed_loop;
         if (hit) {
#ifdef AGX_WIN32_COMPILE_TEST
            ++agx_win32_compile_reuses;
            agx_win32_pack_cache_verify(hit, nir, impl, key, binary, out, &before, start);
#endif
            packed_info = &hit->info;
            packed_loop = hit->loop;
         } else {
            binary->size = start;
            *out = before;
            const unsigned plain_packed = agx_compile_function_nir(nir, impl, key, binary, out, plain_pack, &lb);
            packed_info = out;
            packed_loop = agx_win32_fn_loop_instrs;
            agx_win32_pack_cache_save(agx_win32_pack_cache_slot(cache, plain_pack), plain_pack, plain_packed, binary,
                                      start, out);
         }
         if (agx_win32_pack_keeps(packed_info, &chosen)) {
            plain_final = packed_info->stats;
            plain_loop = packed_loop;
         }
      }
      binary->size = start;
      *out = before;
      const unsigned layer_offset = agx_compile_function_nir(nir, impl, key, binary, out, layer_target, &lb);
      const struct agx_shader_info layer = *out;
      const unsigned layer_waits = agx_win32_fn_waits;
      unsigned layer_loop = agx_win32_fn_loop_instrs;
      const unsigned layer_loop_raw = layer_loop; /* the unpacked layer compile's own count */
      const unsigned layer_bytes = binary->size - start;
      void *layer_code = malloc(layer_bytes ? layer_bytes : 1);
      if (layer_code) {
         memcpy(layer_code, (uint8_t *)binary->data + start, layer_bytes);
         struct agx2_stats layer_final = layer.stats;
         if (pack) {
            binary->size = start;
            *out = before;
            const unsigned layer_packed =
               agx_compile_function_nir(nir, impl, key, binary, out, layer_target | AGX_WIN32_RA_PACK, &lb);
            agx_win32_pack_cache_save(agx_win32_pack_cache_slot(cache, layer_target | AGX_WIN32_RA_PACK),
                                      layer_target | AGX_WIN32_RA_PACK, layer_packed, binary, start, out);
            if (agx_win32_pack_keeps(out, &layer)) {
               layer_final = out->stats;
               layer_loop = agx_win32_fn_loop_instrs;
            }
         }
         if (layer_loop < plain_loop &&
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
            chosen_loop = layer_loop_raw;
            offset = layer_offset;
            layer_kept = 1;
         } else {
            free(layer_code);
         }
      }
   }

   /* RC122: the same variant with packed narrow allocations */
   if (agx_win32_ra_pack_enabled()) {
      const unsigned pack_target = chosen_target | AGX_WIN32_RA_PACK;
      struct agx_win32_pack_cache *hit = agx_win32_pack_cache_find(cache, pack_target);
      if (hit) {
         /* the packed compile of this target is already done: its verdict
          * and, when kept, its bytes and statistics */
#ifdef AGX_WIN32_COMPILE_TEST
         ++agx_win32_compile_reuses;
         agx_win32_pack_cache_verify(hit, nir, impl, key, binary, out, &before, start);
#endif
         if (agx_win32_pack_keeps(&hit->info, &chosen)) {
            binary->size = start;
            memcpy(util_dynarray_grow_bytes(binary, 1, hit->bytes), hit->code, hit->bytes);
            agx_win32_diag_cut_select((const uint8_t *)binary->data + start, hit->bytes);
            *out = hit->info;
            free(code);
            return hit->offset;
         }
      } else {
         binary->size = start;
         *out = before;
         unsigned blocks = 0;
         const unsigned packed = agx_compile_function_nir(nir, impl, key, binary, out, pack_target, &blocks);
         if (agx_win32_pack_keeps(out, &chosen)) {
            free(code);
            return packed;
         }
      }
   }

   binary->size = start;
   memcpy(util_dynarray_grow_bytes(binary, 1, bytes), code, bytes);
   agx_win32_diag_cut_select((const uint8_t *)binary->data + start, bytes);
   *out = chosen;
   free(code);
   return offset;
}
'''
CALL_ANCHOR = '''      unsigned offset =
         agx_compile_function_nir(nir, impl, key, &binary, &out->info);'''
CALL = '''      unsigned offset =
         agx_win32_compile_function(nir, impl, key, &binary, &out->info);
#ifdef AGX_WIN32_COMPILE_TEST
      fprintf(stderr, "AGX_WIN32_COMPILES %u dups %u reuses %u\\n", agx_win32_compile_count,
              agx_win32_compile_dups, agx_win32_compile_reuses);
      agx_win32_compile_count = agx_win32_compile_dups = agx_win32_compile_reuses = 0;
#endif'''


# K2: the pinned vectorizer already handles shared aliasing and barriers, and
# the AGX emitter supports dense local-load masks. K3 separately opts in dense
# 32-bit stores: the emitter does not handle arbitrary write masks. Independent of
# K1's scheduling experiment (EXP2080 found no timing gain from load spacing).
SHARED_VECTORIZE = r'''static bool agx_win32_shared_narrow_enabled(void);

/* K2/K3: independent compute shared-load/store options.
 * No holes, barrier changes or shader-specific admission. Read once per process. */
static bool
agx_win32_shared_load_vectorize(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      /* Default on since EXP2110/2112 (+3% GravityMark, suite 119/0);
       * exactly "0" restores scalar shared loads. */
      const char *env = getenv("APPLE_AGX_SHARED_LOAD_VECTORIZE");
      enabled = !(env && env[0] == '0' && !env[1]);
   }
   return enabled != 0;
}

static bool
agx_win32_shared_store_vectorize(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_STORE_VECTORIZE");
      enabled = env && env[0] == '1' && !env[1];
   }
   return enabled != 0 || agx_win32_mix() >= 1;
}

static bool
agx_win32_mem_vectorize_cb(unsigned align_mul, unsigned align_offset,
                          unsigned bit_size, unsigned num_components,
                          int64_t hole_size, nir_intrinsic_instr *low,
                          nir_intrinsic_instr *high, void *data)
{
   if (low->intrinsic == nir_intrinsic_store_shared ||
       high->intrinsic == nir_intrinsic_store_shared) {
      /* Full masks and no gap imply a dense union, including overlaps. NIR
       * preserves the last writer and checks intervening reads/atomics and
       * barriers. Keep the emitter's dense-mask assumption valid without
       * introducing bit-size reinterpretation or sparse writes here. */
      if (!agx_win32_shared_store_vectorize() ||
          low->intrinsic != nir_intrinsic_store_shared ||
          high->intrinsic != nir_intrinsic_store_shared ||
          (bit_size != 32 && !(bit_size == 16 && agx_win32_shared_narrow_enabled())) ||
          nir_src_bit_size(low->src[0]) != bit_size ||
          nir_src_bit_size(high->src[0]) != bit_size ||
          nir_intrinsic_write_mask(low) != BITFIELD_MASK(low->num_components) ||
          nir_intrinsic_write_mask(high) != BITFIELD_MASK(high->num_components))
         return false;
   }
   if ((low->intrinsic == nir_intrinsic_load_shared ||
        high->intrinsic == nir_intrinsic_load_shared) &&
       !agx_win32_shared_load_vectorize())
      return false;
   return agx_mem_vectorize_cb(align_mul, align_offset, bit_size,
                               num_components, hole_size, low, high, data);
}

'''


# SHARED-NARROW: threadgroup words that only ever hold 0..65535 are stored and
# loaded as 16 bits. A shader keeps flags as whole words (D3D has no smaller
# threadgroup type below shader model 6.2), and a triple of them is a 12-byte
# load. Hand-made 16-bit variants of GravityMark's traversal (7aa43c6c) saved
# 0.030 ms per frame, 8 bits no more than that (EXP3258), so there is one width.
# The words of one vector load must stay neighbours, or it falls apart: field c
# of such a group moves from byte 4 c to byte 2 c. All other words, the distance
# between array elements and the size of threadgroup memory stay.
# On by default; APPLE_AGX_SHARED_NARROW=0 (exactly "0", read once) turns it off.
SHARED_NARROW = r"""/* SHARED-NARROW (native-asahi-latency-schedule.py). Read once.
 *
 * What is proven before anything changes:
 *  - of every threadgroup access of the shader the set of bytes it can touch,
 *    inside the declared size. One that is not known, or a use of threadgroup
 *    memory that is not a load, a store or an atomic, refuses the shader:
 *    it could reach a word that moved;
 *  - words that one access can reach form a class, and a class moves as a whole.
 *    It is left alone when any access to it is not one aligned 32-bit component
 *    (a vector, an atomic, another width), or when a stored value is not proven
 *    to be 0..65535.
 * A narrowed word lies inside the four bytes of a narrowed word, and no two
 * share a byte (agx_win32_sn_chain), so no other word is ever touched.
 *
 * A word that is read before it is written holds an undefined value in D3D. It
 * then reads as some value in 0..65535, the same for every reader until it is
 * written: one of the values it could have held before, so whatever a defined
 * program does with it stays correct. Nothing here derives a range from a load. */
static bool
agx_win32_shared_narrow_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_NARROW");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* Accesses made 16 bits wide in the last compile of this thread; receipt
 * measure-d3d12-narrow. Instruction and register counts do not show the pass. */
static thread_local uint32_t agx_win32_narrow_count;
/* FNV-1a (32 bits) of all bytes of the binary such a compile kept */
static thread_local uint32_t agx_win32_narrow_code;
uint32_t agx_win32_narrow_end(uint32_t *code);
uint32_t
agx_win32_narrow_end(uint32_t *code)
{
   const uint32_t count = agx_win32_narrow_count;
   *code = agx_win32_narrow_code;
   agx_win32_narrow_count = 0;
   agx_win32_narrow_code = 0;
   return count;
}

static void
agx_win32_narrow_kept(const struct agx_shader_part *out)
{
   if (!agx_win32_narrow_count)
      return;
   uint32_t hash = 2166136261u;
   for (size_t i = 0; i < out->info.binary_size; ++i)
      hash = (hash ^ ((const uint8_t *)out->binary)[i]) * 16777619u;
   agx_win32_narrow_code = hash;
}

#define AGX_WIN32_SN_TERMS 4
#define AGX_WIN32_SN_MAX_BYTES 32768u

struct agx_win32_sn_access {
   nir_intrinsic_instr *intr;
   nir_block *block;
   bool store, whole; /* whole: one 32-bit component */
   /* byte address = base + sum of scale * index, modulo 2^16 */
   uint16_t base;
   unsigned nr_terms;
   struct {
      nir_scalar index;
      uint16_t scale;
   } term[AGX_WIN32_SN_TERMS];
   unsigned first, last; /* bytes, inclusive */
};

struct agx_win32_sn {
   nir_shader *nir;
   struct hash_table *range_ht;
   unsigned budget;
   bool shifts; /* SHARED-INDEX: bounds of shifts, too */
   unsigned words;
   uint16_t *parent; /* union-find over words: the classes */
   bool *bad, *stored, *loaded;
   /* per class (at its root) */
   uint16_t *count, *next, *chain, *place;
   uint32_t *run;
};

static bool
agx_win32_sn_same(nir_scalar a, nir_scalar b)
{
   return a.def == b.def && a.comp == b.comp;
}

/* Upper bound of s (unsigned) that follows from cond being truth */
static uint32_t
agx_win32_sn_condition(struct agx_win32_sn *sn, nir_scalar cond, bool truth, nir_scalar s, unsigned depth)
{
   cond = nir_scalar_chase_movs(cond);
   if (!depth || !nir_scalar_is_alu(cond))
      return UINT32_MAX;
   const nir_op op = nir_scalar_alu_op(cond);
   if (op == nir_op_inot && cond.def->bit_size == 1)
      return agx_win32_sn_condition(sn, nir_scalar_chase_alu_src(cond, 0), !truth, s, depth - 1);
   if ((op == nir_op_iand && truth && cond.def->bit_size == 1) || (op == nir_op_ior && !truth && cond.def->bit_size == 1))
      return MIN2(agx_win32_sn_condition(sn, nir_scalar_chase_alu_src(cond, 0), truth, s, depth - 1),
                  agx_win32_sn_condition(sn, nir_scalar_chase_alu_src(cond, 1), truth, s, depth - 1));
   if (op != nir_op_ult && op != nir_op_uge && op != nir_op_ieq && op != nir_op_ine)
      return UINT32_MAX;

   const nir_scalar a = nir_scalar_chase_movs(nir_scalar_chase_alu_src(cond, 0));
   const nir_scalar b = nir_scalar_chase_movs(nir_scalar_chase_alu_src(cond, 1));
   const bool is_a = agx_win32_sn_same(a, s), is_b = agx_win32_sn_same(b, s);
   if (is_a == is_b || s.def->bit_size > 32)
      return UINT32_MAX;
   const uint32_t other = nir_unsigned_upper_bound(sn->nir, sn->range_ht, is_a ? b : a);
   if (op == nir_op_ieq || op == nir_op_ine)
      return truth == (op == nir_op_ieq) ? other : UINT32_MAX;
   const bool less = truth == (op == nir_op_ult); /* a < b, else a >= b */
   if (less)
      return is_a ? (other ? other - 1 : 0) : UINT32_MAX;
   return is_b ? other : UINT32_MAX;
}

/* Upper bound of s from the ifs around block, and from those in front of it
 * that left the loop with one side */
static uint32_t
agx_win32_sn_flow(struct agx_win32_sn *sn, nir_scalar s, nir_block *block)
{
   uint32_t bound = UINT32_MAX;
   for (nir_cf_node *node = &block->cf_node; node; node = node->parent) {
      nir_cf_node *first = node;
      if (node->type == nir_cf_node_function)
         break;
      for (nir_cf_node *prev = nir_cf_node_prev(node); prev; prev = nir_cf_node_prev(prev)) {
         first = prev;
         if (prev->type != nir_cf_node_if)
            continue;
         nir_if *nif = nir_cf_node_as_if(prev);
         const bool then_leaves = nir_block_ends_in_jump(nir_if_last_then_block(nif));
         const bool else_leaves = nir_block_ends_in_jump(nir_if_last_else_block(nif));
         if (then_leaves != else_leaves)
            bound = MIN2(bound, agx_win32_sn_condition(sn, nir_get_scalar(nif->condition.ssa, 0), else_leaves, s, 8));
      }
      if (node->parent && node->parent->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node->parent);
         const bool in_then = first == &nir_if_first_then_block(nif)->cf_node;
         bound = MIN2(bound, agx_win32_sn_condition(sn, nir_get_scalar(nif->condition.ssa, 0), in_then, s, 8));
      }
   }
   return bound;
}

/* Upper bound (unsigned) of s as seen in block; UINT32_MAX: none */
static uint32_t
agx_win32_sn_range(struct agx_win32_sn *sn, nir_scalar s, nir_block *block, unsigned depth)
{
   s = nir_scalar_chase_movs(s);
   if (s.def->bit_size > 32)
      return UINT32_MAX;
   uint32_t bound = nir_unsigned_upper_bound(sn->nir, sn->range_ht, s);
   if (nir_scalar_is_const(s) || !depth || !sn->budget)
      return bound;
   --sn->budget;
   bound = MIN2(bound, agx_win32_sn_flow(sn, s, block));

   const uint32_t mask = u_uintN_max(s.def->bit_size);
   if (nir_def_instr_type(s.def) == nir_instr_type_phi) {
      uint32_t all = 0;
      nir_foreach_phi_src(src, nir_def_as_phi(s.def))
         all = MAX2(all, agx_win32_sn_range(sn, nir_get_scalar(src->src.ssa, s.comp), src->pred, depth - 1));
      return MIN2(bound, all);
   }
   if (!nir_scalar_is_alu(s))
      return bound;

   const nir_op op = nir_scalar_alu_op(s);
   uint64_t a, b;
   switch (op) {
   case nir_op_bcsel: {
      const nir_scalar cond = nir_scalar_chase_alu_src(s, 0);
      const nir_scalar yes = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 1));
      const nir_scalar no = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 2));
      a = MIN2(agx_win32_sn_range(sn, yes, block, depth - 1), agx_win32_sn_condition(sn, cond, true, yes, 8));
      b = MIN2(agx_win32_sn_range(sn, no, block, depth - 1), agx_win32_sn_condition(sn, cond, false, no, 8));
      return MIN2(bound, MAX2(a, b));
   }
   case nir_op_u2u16:
   case nir_op_u2u32:
      a = agx_win32_sn_range(sn, nir_scalar_chase_alu_src(s, 0), block, depth - 1);
      return a <= mask ? MIN2(bound, a) : bound;
   case nir_op_ishl:
      if (!sn->shifts || !nir_scalar_is_const(nir_scalar_chase_alu_src(s, 1)))
         return bound;
      a = agx_win32_sn_range(sn, nir_scalar_chase_alu_src(s, 0), block, depth - 1);
      a <<= nir_scalar_as_uint(nir_scalar_chase_alu_src(s, 1)) & (s.def->bit_size - 1);
      return a <= mask ? MIN2(bound, a) : bound;
   case nir_op_umin:
   case nir_op_umax:
   case nir_op_iand:
   case nir_op_ior:
   case nir_op_ixor:
   case nir_op_iadd:
   case nir_op_imul:
      a = agx_win32_sn_range(sn, nir_scalar_chase_alu_src(s, 0), block, depth - 1);
      b = agx_win32_sn_range(sn, nir_scalar_chase_alu_src(s, 1), block, depth - 1);
      if (op == nir_op_umin || op == nir_op_iand)
         a = MIN2(a, b);
      else if (op == nir_op_umax)
         a = MAX2(a, b);
      else if (op == nir_op_ior || op == nir_op_ixor)
         a = u_uintN_max(util_last_bit64(MAX2(a, b)));
      else
         a = op == nir_op_iadd ? a + b : a * b;
      return a <= mask ? MIN2(bound, a) : bound;
   default:
      return bound;
   }
}

/* Adds scale * s to the address. Every step holds modulo 2^16, whatever wraps. */
static bool
agx_win32_sn_linear(struct agx_win32_sn *sn, struct agx_win32_sn_access *a, nir_scalar s, uint16_t scale, unsigned depth)
{
   s = nir_scalar_chase_movs(s);
   if (nir_scalar_is_const(s)) {
      a->base += (uint32_t)scale * (uint16_t)nir_scalar_as_uint(s);
      return true;
   }
   /* arithmetic of 8 bits is not arithmetic modulo 2^16, and a sum that an if
    * bounds is an index of its own */
   if (nir_scalar_is_alu(s) && s.def->bit_size >= 16 && depth &&
       agx_win32_sn_flow(sn, s, a->block) == UINT32_MAX) {
      const nir_op op = nir_scalar_alu_op(s);
      const nir_scalar x = nir_scalar_chase_alu_src(s, 0);
      const nir_scalar y = nir_op_infos[op].num_inputs > 1 ? nir_scalar_chase_alu_src(s, 1) : x;
      switch (op) {
      case nir_op_iadd:
         return agx_win32_sn_linear(sn, a, x, scale, depth - 1) && agx_win32_sn_linear(sn, a, y, scale, depth - 1);
      case nir_op_isub:
         return agx_win32_sn_linear(sn, a, x, scale, depth - 1) && agx_win32_sn_linear(sn, a, y, -scale, depth - 1);
      case nir_op_ineg:
         return agx_win32_sn_linear(sn, a, x, -scale, depth - 1);
      case nir_op_u2u16:
      case nir_op_u2u32:
         return agx_win32_sn_linear(sn, a, x, scale, depth - 1);
      case nir_op_imul:
      case nir_op_amul:
         if (nir_scalar_is_const(y))
            return agx_win32_sn_linear(sn, a, x, (uint32_t)scale * (uint16_t)nir_scalar_as_uint(y), depth - 1);
         if (nir_scalar_is_const(x))
            return agx_win32_sn_linear(sn, a, y, (uint32_t)scale * (uint16_t)nir_scalar_as_uint(x), depth - 1);
         break;
      case nir_op_ishl:
         if (nir_scalar_is_const(y))
            return agx_win32_sn_linear(
               sn, a, x, (uint64_t)scale << (nir_scalar_as_uint(y) & (s.def->bit_size - 1)), depth - 1);
         break;
      default:
         break;
      }
   }
   for (unsigned i = 0; i < a->nr_terms; ++i) {
      if (agx_win32_sn_same(a->term[i].index, s)) {
         a->term[i].scale += scale;
         return true;
      }
   }
   if (a->nr_terms == AGX_WIN32_SN_TERMS)
      return false;
   a->term[a->nr_terms].index = s;
   a->term[a->nr_terms++].scale = scale;
   return true;
}

static unsigned
agx_win32_sn_find(struct agx_win32_sn *sn, unsigned word)
{
   while (sn->parent[word] != word)
      word = sn->parent[word] = sn->parent[sn->parent[word]];
   return word;
}

/* Finds the bytes the access can touch, joins their words to one class. False:
 * not known, or not inside threadgroup memory. */
static bool
agx_win32_sn_reach(struct agx_win32_sn *sn, struct agx_win32_sn_access *a, nir_def *address, unsigned bytes)
{
   if (address->bit_size != 16 || address->num_components != 1)
      return false;
   a->base = nir_intrinsic_has_base(a->intr) ? nir_intrinsic_base(a->intr) : 0;
   if (!agx_win32_sn_linear(sn, a, nir_get_scalar(address, 0), 1, 16))
      return false;

   /* lowest address and distance to the highest, as integers. What is computed
    * modulo 2^16 is the integer itself when all of it fits below 2^16. */
   uint16_t low = a->base;
   uint64_t span = 0;
   uint32_t bound[AGX_WIN32_SN_TERMS];
   bool aligned = true;
   for (unsigned i = 0; i < a->nr_terms; ++i) {
      const int scale = (int16_t)a->term[i].scale;
      sn->budget = 256;
      bound[i] = scale ? agx_win32_sn_range(sn, a->term[i].index, a->block, 8) : 0;
      if (scale < 0)
         low += (uint32_t)a->term[i].scale * (uint16_t)bound[i];
      span += (uint64_t)abs(scale) * bound[i];
      aligned &= !(scale & 3);
   }
   if (span + low + bytes > sn->nir->info.shared_size)
      return false;
   a->first = low;
   a->last = low + span + bytes - 1;

   const unsigned root = agx_win32_sn_find(sn, a->first / 4);
   if (a->whole && aligned && !(low & 3)) {
      /* exactly the words the indices can name; run: how many more steps of
       * this index a word can still be the start of */
      const unsigned n = a->last / 4 - a->first / 4 + 1;
      uint32_t *run = sn->run;
      memset(run, 0, n * sizeof(*run));
      run[0] = 1;
      for (unsigned i = 0; i < a->nr_terms; ++i) {
         const unsigned step = abs((int16_t)a->term[i].scale) / 4;
         if (!step || !bound[i])
            continue;
         for (unsigned w = 0; w < n; ++w)
            run[w] = run[w] ? bound[i] + 1 : w >= step && run[w - step] ? run[w - step] - 1 : 0;
      }
      for (unsigned w = 0; w < n; ++w) {
         if (run[w])
            sn->parent[agx_win32_sn_find(sn, a->first / 4 + w)] = root;
      }
   } else {
      for (unsigned w = a->first / 4; w <= a->last / 4; ++w)
         sn->bad[w] = true;
   }
   return true;
}

/* An instruction that takes a 16-bit value for a 32-bit one as it is */
static bool
agx_win32_sn_extends(nir_def *def)
{
   nir_foreach_use_including_if(use, def) {
      if (nir_src_is_if(use) || nir_src_use_instr(use)->type != nir_instr_type_alu)
         return false;
      switch (nir_instr_as_alu(nir_src_use_instr(use))->op) {
      case nir_op_ieq:
      case nir_op_ine:
      case nir_op_ult:
      case nir_op_uge:
      case nir_op_iadd:
      case nir_op_imul:
      case nir_op_amul:
      case nir_op_iand:
      case nir_op_u2f32:
      case nir_op_u2u16:
         break;
      default:
         return false;
      }
   }
   return true;
}

/* Chains of good classes, each one word behind the one before in all its words.
 * Class c of a chain moves down by 2 c bytes. Its words then lie in those of
 * class c / 2 of the chain, in the lower half for even c, in the upper for odd:
 * no two narrowed words share a byte, and only narrowed ones made room. */
static void
agx_win32_sn_chain(struct agx_win32_sn *sn)
{
   const uint16_t none = UINT16_MAX;
   for (unsigned w = 0; w < sn->words; ++w) {
      sn->next[w] = none;
      sn->chain[w] = none;
   }
   for (unsigned w = 0; w < sn->words; ++w) {
      const unsigned root = agx_win32_sn_find(sn, w);
      if (w + 1 < sn->words && sn->next[root] == none)
         sn->next[root] = agx_win32_sn_find(sn, w + 1);
   }
   for (unsigned w = 0; w < sn->words; ++w) {
      const unsigned root = agx_win32_sn_find(sn, w), next = sn->next[root];
      if (next != none && (w + 1 == sn->words || agx_win32_sn_find(sn, w + 1) != next || next == root ||
                           sn->count[root] != sn->count[next] || sn->bad[root] || sn->bad[next]))
         sn->next[root] = root; /* no chain */
   }
   /* a class is met first at its lowest word, and the class before it earlier */
   for (unsigned w = 0; w < sn->words; ++w) {
      unsigned root = agx_win32_sn_find(sn, w);
      if (sn->bad[root] || sn->chain[root] != none)
         continue;
      for (unsigned c = 0, head = root;; ++c) {
         sn->chain[root] = head;
         sn->place[root] = c;
         if (sn->next[root] == none || sn->next[root] == root)
            break;
         root = sn->next[root];
      }
   }
}

/* b reads or writes the word behind that of a, for all values of the indices */
static bool
agx_win32_sn_behind(const struct agx_win32_sn_access *a, const struct agx_win32_sn_access *b)
{
   if (a->block != b->block || a->store != b->store || a->nr_terms != b->nr_terms ||
       (uint16_t)(b->base - a->base) != 4)
      return false;
   for (unsigned i = 0; i < a->nr_terms; ++i) {
      bool found = false;
      for (unsigned j = 0; j < b->nr_terms; ++j)
         found |= agx_win32_sn_same(a->term[i].index, b->term[j].index) && a->term[i].scale == b->term[j].scale;
      if (!found)
         return false;
   }
   return true;
}

/* offset - delta, with the constant in the place of the old one */
static nir_def *
agx_win32_sn_address(nir_builder *b, nir_def *offset, unsigned delta)
{
   nir_scalar s = nir_scalar_chase_movs(nir_get_scalar(offset, 0));
   if (nir_scalar_is_const(s))
      return nir_imm_intN_t(b, nir_scalar_as_uint(s) - delta, 16);
   if (nir_scalar_is_alu(s) && nir_scalar_alu_op(s) == nir_op_u2u16) {
      const nir_scalar sum = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 0));
      if (nir_scalar_is_alu(sum) && nir_scalar_alu_op(sum) == nir_op_iadd && sum.def->bit_size == 32) {
         for (unsigned i = 0; i < 2; ++i) {
            const nir_scalar c = nir_scalar_chase_alu_src(sum, i), x = nir_scalar_chase_alu_src(sum, !i);
            if (nir_scalar_is_const(c))
               return nir_u2u16(b, nir_iadd(b, nir_imm_int(b, nir_scalar_as_uint(c) - delta), nir_mov_scalar(b, x)));
         }
      }
   }
   return nir_iadd_imm(b, offset, -(int64_t)delta);
}

static bool
agx_win32_sn_impl(struct agx_win32_sn *sn, nir_function_impl *impl, struct util_dynarray *list)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call ||
             (instr->type == nir_instr_type_deref && nir_deref_mode_may_be(nir_instr_as_deref(instr), nir_var_mem_shared)))
            return false;
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         struct agx_win32_sn_access a = {.intr = intr, .block = block};
         unsigned bits, comps = 1, address = 0;
         switch (intr->intrinsic) {
         case nir_intrinsic_load_shared:
            bits = intr->def.bit_size;
            comps = intr->def.num_components;
            a.whole = bits == 32 && comps == 1;
            break;
         case nir_intrinsic_store_shared:
            bits = nir_src_bit_size(intr->src[0]);
            comps = nir_src_num_components(intr->src[0]);
            address = 1;
            a.store = true;
            a.whole = bits == 32 && comps == 1 && nir_intrinsic_write_mask(intr) == 1;
            break;
         case nir_intrinsic_shared_atomic:
         case nir_intrinsic_shared_atomic_swap:
            bits = intr->def.bit_size;
            break;
         default:
            if (strstr(nir_intrinsic_infos[intr->intrinsic].name, "shared"))
               return false;
            continue;
         }
         if (!agx_win32_sn_reach(sn, &a, intr->src[address].ssa, bits / 8 * comps))
            return false;
         if (a.whole && a.store) {
            sn->budget = 256;
            if (agx_win32_sn_range(sn, nir_get_scalar(intr->src[0].ssa, 0), block, 8) > UINT16_MAX)
               sn->bad[a.first / 4] = true;
         }
         if (a.whole && !a.store && !agx_win32_sn_extends(&intr->def))
            sn->bad[a.first / 4] = true;
         (a.store ? sn->stored : sn->loaded)[a.first / 4] = true;
         util_dynarray_append(list, a);
      }
   }

   /* what holds for a word holds for its class */
   for (unsigned w = 0; w < sn->words; ++w) {
      const unsigned root = agx_win32_sn_find(sn, w);
      sn->count[root]++;
      sn->bad[root] |= sn->bad[w];
      sn->stored[root] |= sn->stored[w];
      sn->loaded[root] |= sn->loaded[w];
   }
   for (unsigned w = 0; w < sn->words; ++w)
      sn->bad[w] |= !sn->stored[w] || !sn->loaded[w];

   /* Worth it only for words that a vector load takes together, and no vector
    * may fall apart because a part of it stays wide. */
   const unsigned n = util_dynarray_num_elements(list, struct agx_win32_sn_access);
   struct agx_win32_sn_access *all = util_dynarray_begin(list);
   bool *wanted = calloc(sn->words, sizeof(bool));
   bool again = wanted != NULL, progress = false;
   while (again) {
      again = false;
      agx_win32_sn_chain(sn);
      memset(wanted, 0, sn->words);
      for (unsigned i = 0; i < n; ++i) {
         if (!all[i].whole || (all[i].store && !agx_win32_shared_store_vectorize()))
            continue;
         const unsigned x = agx_win32_sn_find(sn, all[i].first / 4);
         for (unsigned back = 0; back < 2; ++back) {
            for (unsigned j = i + 1; j < n && all[j].block == all[i].block; ++j) {
               const struct agx_win32_sn_access *lo = &all[back ? j : i], *hi = &all[back ? i : j];
               if (!all[j].whole || !agx_win32_sn_behind(lo, hi))
                  continue;
               const unsigned y = agx_win32_sn_find(sn, all[j].first / 4);
               if (sn->bad[x] && sn->bad[y])
                  continue;
               if (!sn->bad[x] && !sn->bad[y] && sn->chain[x] == sn->chain[y] &&
                   sn->place[back ? x : y] == sn->place[back ? y : x] + 1) {
                  wanted[sn->chain[x]] |= !all[i].store;
                  continue;
               }
               again |= !sn->bad[x] || !sn->bad[y];
               sn->bad[x] = sn->bad[y] = true;
            }
         }
      }
   }

   for (unsigned i = 0; wanted && i < n; ++i) {
      const unsigned root = agx_win32_sn_find(sn, all[i].first / 4);
      if (sn->bad[root] || !wanted[sn->chain[root]])
         continue;
      nir_intrinsic_instr *intr = all[i].intr;
      nir_src *address = &intr->src[all[i].store];
      const unsigned delta = 2 * sn->place[root];
      nir_builder b = nir_builder_at(nir_before_instr(&intr->instr));
      if (delta) {
         nir_src_rewrite(address, agx_win32_sn_address(&b, address->ssa, delta));
         const unsigned mul = nir_intrinsic_align_mul(intr);
         nir_intrinsic_set_align_offset(intr, (nir_intrinsic_align_offset(intr) - delta) & (mul - 1));
      }
      if (all[i].store) {
         nir_src_rewrite(&intr->src[0], nir_u2u16(&b, intr->src[0].ssa));
      } else {
         intr->def.bit_size = 16;
         b.cursor = nir_after_instr(&intr->instr);
         nir_def *wide = nir_u2u32(&b, &intr->def);
         nir_def_rewrite_uses_after(&intr->def, wide);
      }
      ++agx_win32_narrow_count;
      progress = true;
   }
   free(wanted);
   return progress;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-shared-narrow calls it. */
bool agx_win32_shared_narrow(nir_shader *nir);
bool
agx_win32_shared_narrow(nir_shader *nir)
{
   const unsigned bytes = nir->info.shared_size;
   agx_win32_narrow_count = 0;
   if (!agx_win32_shared_narrow_enabled() || nir->info.stage != MESA_SHADER_COMPUTE || !bytes ||
       bytes > AGX_WIN32_SN_MAX_BYTES || nir->info.cs.has_variable_shared_mem)
      return false;
   nir_function_impl *impl = NULL;
   nir_foreach_function_impl(each, nir) {
      if (impl)
         return false;
      impl = each;
   }
   if (!impl)
      return false;

   const unsigned words = DIV_ROUND_UP(bytes, 4);
   void *mem = ralloc_context(NULL);
   struct agx_win32_sn sn = {
      .nir = nir,
      .range_ht = _mesa_pointer_hash_table_create(mem),
      .words = words,
      .parent = rzalloc_array(mem, uint16_t, words),
      .bad = rzalloc_array(mem, bool, words),
      .stored = rzalloc_array(mem, bool, words),
      .loaded = rzalloc_array(mem, bool, words),
      .count = rzalloc_array(mem, uint16_t, words),
      .next = rzalloc_array(mem, uint16_t, words),
      .chain = rzalloc_array(mem, uint16_t, words),
      .place = rzalloc_array(mem, uint16_t, words),
      .run = rzalloc_array(mem, uint32_t, words),
   };
   for (unsigned w = 0; w < words; ++w)
      sn.parent[w] = w;
   struct util_dynarray list;
   util_dynarray_init(&list, mem);
   const bool progress = agx_win32_sn_impl(&sn, impl, &list);
   ralloc_free(mem);
   return nir_progress(progress, impl, nir_metadata_control_flow);
}

"""


# SHARED-INDEX: Mesa emits every threadgroup load and store with the index 0
# ("TODO: optimize address arithmetic"), so each constant field of an array
# element costs an iadd of its own. The instruction adds a signed 16-bit index
# in units of its format times 1, 2 or 4 (applegpu docs: "in terms of
# elements"; in 202 kernels of Apple's G13 compiler nearly every access uses
# it; bit 40 is the step of one element).
# APPLE_AGX_SHARED_INDEX=1 (exactly) moves the constant there; default off.
SHARED_INDEX = r'''/* SHARED-INDEX (native-asahi-latency-schedule.py, APPLE_AGX_SHARED_INDEX=1):
 * the constant part of a threadgroup address goes into the instruction.
 * The register part is 16 bits and how the sum of both wraps is not known, so
 * a constant k leaves an addition x + k only when x + k is proven to stay
 * below 2^16: then neither the old nor the new form wraps. */
static bool
agx_win32_shared_index_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_INDEX");
      on = !env || env[0] != '0' || env[1]; /* on unless exactly "0" */
   }
   return on;
}

/* accesses changed in the last compile of this thread; receipt
 * measure-d3d12-shared-index */
static thread_local uint32_t agx_win32_index_count;
uint32_t agx_win32_index_end(void);
uint32_t
agx_win32_index_end(void)
{
   const uint32_t count = agx_win32_index_count;
   agx_win32_index_count = 0;
   return count;
}

static bool
agx_win32_shared_index_instr(struct agx_win32_sn *sn, nir_builder *b, nir_intrinsic_instr *intr)
{
   const bool store = intr->intrinsic == nir_intrinsic_store_shared;
   if (!store && intr->intrinsic != nir_intrinsic_load_shared)
      return false;
   nir_src *address = &intr->src[store];
   if (address->ssa->bit_size != 16 || address->ssa->num_components != 1 || nir_intrinsic_base(intr))
      return false;
   const unsigned bytes = (store ? nir_src_bit_size(intr->src[0]) : intr->def.bit_size) / 8;

   nir_scalar s = nir_scalar_chase_movs(nir_get_scalar(address->ssa, 0));
   if (nir_scalar_is_const(s))
      return false; /* no arithmetic to save */
   nir_scalar best = s;
   unsigned sum = 0, index = 0;
   sn->budget = 256;
   for (unsigned depth = 0; depth < 8 && nir_scalar_is_alu(s); ++depth) {
      const nir_op op = nir_scalar_alu_op(s);
      if (op == nir_op_u2u16) {
         /* the low half: x itself once x + k < 2^16 is proven */
         s = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 0));
         if (s.def->bit_size != 32)
            break;
         continue;
      }
      if (op != nir_op_iadd || s.def->bit_size < 16)
         break;
      const nir_scalar x = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 0));
      const nir_scalar y = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 1));
      const bool second = nir_scalar_is_const(y);
      if (!second && !nir_scalar_is_const(x))
         break;
      const uint64_t k = nir_scalar_as_uint(second ? y : x);
      s = second ? x : y;
      if (k + sum > INT16_MAX ||
          (uint64_t)agx_win32_sn_range(sn, s, intr->instr.block, 8) + k > UINT16_MAX)
         break;
      sum += k;
      if (!(sum % bytes)) {
         best = s;
         index = sum;
      }
   }
   if (!index)
      return false;
   b->cursor = nir_before_instr(&intr->instr);
   nir_def *x = nir_mov_scalar(b, best);
   nir_src_rewrite(address, x->bit_size == 16 ? x : nir_u2u16(b, x));
   nir_intrinsic_set_base(intr, index);
   ++agx_win32_index_count;
   return true;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-shared-index calls it. */
bool agx_win32_shared_index(nir_shader *nir);
bool
agx_win32_shared_index(nir_shader *nir)
{
   agx_win32_index_count = 0;
   if (!agx_win32_shared_index_enabled() || nir->info.stage != MESA_SHADER_COMPUTE)
      return false;
   void *mem = ralloc_context(NULL);
   struct agx_win32_sn sn = {.nir = nir, .shifts = true, .range_ht = _mesa_pointer_hash_table_create(mem)};
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_builder b = nir_builder_create(impl);
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type == nir_instr_type_intrinsic)
               changed |= agx_win32_shared_index_instr(&sn, &b, nir_instr_as_intrinsic(instr));
         }
      }
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   ralloc_free(mem);
   return progress;
}

'''


# I1 (investigation/analysis/SHARED-STORE-LOAD-FORWARD.md): compute shaders that
# publish workgroup data from one invocation (GravityMark's traversal 7aa43c6c:
# `if (lid.x == 0) { ... }` before its first barrier) re-read the slots that
# invocation just stored: 19 load_shared of the traversal read a value stored
# earlier in the same lane-0 section (offline: 70 -> 59 local loads). Nothing in NIR forwards them once
# shared memory is explicit (offsets, not derefs). APPLE_AGX_SHARED_FORWARD=1
# replaces such a load with the stored value under the legality rule below;
# default off pending a hardware D test (I-class). Read once per process.
SHARED_FORWARD = r'''/* I1 (native-asahi-latency-schedule.py, APPLE_AGX_SHARED_FORWARD=1):
 * workgroup-memory store-to-load forwarding in compute shaders. A load_shared
 * L takes the value of a store_shared S only when
 *  1 S dominates L; both addresses are constant; L reads whole components of
 *    S's value (same bit size, inside S's write mask); neither is volatile;
 *  2 no instruction that can run after S and before L in this invocation is
 *    a barrier of any kind or a workgroup-memory write that may overlap L's
 *    bytes (an unknown address overlaps everything);
 *  3 every loop containing L also contains S;
 *  4 no other invocation can write L's bytes meanwhile: S is in the then-branch
 *    of an if admitting exactly one invocation (local_invocation_index == 0,
 *    or local_invocation_id.x == 0 with a fixed workgroup of y = z = 1), and
 *    every write that may overlap L's bytes in the same barrier segment is in
 *    such a branch too. Segments are split by workgroup execution barriers
 *    with acquire-release semantics on shared memory; the shader is refused
 *    unless every execution barrier is such a barrier in the function's
 *    top-level control flow (all invocations cross the same barriers in the
 *    same order), and refused on calls or deref access to workgroup memory.
 * Then invocation 0 is the only writer of those bytes in the segment and S is
 * its latest write on every path to L, so L can only read S's value. */
static bool
agx_win32_shared_forward_enabled(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_FORWARD");
      enabled = env && env[0] == '1' && !env[1];
   }
   return enabled != 0 || agx_win32_mix() == 2;
}

#define AGX_WIN32_SF_MAX_SEGMENTS 250

/* 0: not a write; 1: writes [*lo, *hi); 2: may write any byte */
static unsigned
agx_win32_sf_write_range(nir_intrinsic_instr *intr, int64_t *lo, int64_t *hi)
{
   if (intr->intrinsic == nir_intrinsic_store_shared) {
      if (!nir_src_is_const(intr->src[1]))
         return 2;
      unsigned bytes = nir_src_bit_size(intr->src[0]) / 8;
      *lo = (int64_t)nir_intrinsic_base(intr) + (int64_t)nir_src_as_uint(intr->src[1]);
      *hi = *lo + (int64_t)bytes * intr->num_components;
      return 1;
   }
   const char *name = nir_intrinsic_infos[intr->intrinsic].name;
   if (strstr(name, "shared") && strncmp(name, "load_shared", 11) != 0)
      return 2; /* shared atomics and any other workgroup-memory write */
   return 0;
}

static bool
agx_win32_sf_is_barrier(nir_instr *instr)
{
   return instr->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_barrier;
}

static bool
agx_win32_sf_segment_barrier(nir_intrinsic_instr *intr)
{
   return nir_intrinsic_execution_scope(intr) >= SCOPE_WORKGROUP &&
          (nir_intrinsic_memory_modes(intr) & nir_var_mem_shared) &&
          (nir_intrinsic_memory_semantics(intr) & NIR_MEMORY_ACQ_REL) == NIR_MEMORY_ACQ_REL &&
          nir_intrinsic_memory_scope(intr) >= SCOPE_WORKGROUP;
}

static bool
agx_win32_sf_lane0_cond(const nir_shader *s, nir_def *cond)
{
   nir_scalar c = nir_scalar_chase_movs(nir_get_scalar(cond, 0));
   if (nir_def_instr(c.def)->type != nir_instr_type_alu || nir_scalar_alu_op(c) != nir_op_ieq)
      return false;
   for (unsigned i = 0; i < 2; ++i) {
      nir_scalar z = nir_scalar_chase_movs(nir_scalar_chase_alu_src(c, i));
      nir_scalar v = nir_scalar_chase_movs(nir_scalar_chase_alu_src(c, 1 - i));
      if (!nir_scalar_is_const(z) || nir_scalar_as_uint(z) != 0 ||
          nir_def_instr(v.def)->type != nir_instr_type_intrinsic)
         continue;
      nir_intrinsic_op op = nir_scalar_intrinsic_op(v);
      if (op == nir_intrinsic_load_local_invocation_index)
         return true;
      if (op == nir_intrinsic_load_local_invocation_id && v.comp == 0 &&
          !s->info.workgroup_size_variable &&
          s->info.workgroup_size[1] == 1 && s->info.workgroup_size[2] == 1)
         return true;
   }
   return false;
}

/* inside the then-branch of an if that admits exactly one invocation */
static bool
agx_win32_sf_lane0(const nir_shader *s, nir_block *block)
{
   for (nir_cf_node *node = &block->cf_node; node->parent; node = node->parent) {
      if (node->parent->type != nir_cf_node_if)
         continue;
      nir_if *nif = nir_cf_node_as_if(node->parent);
      bool then_branch = false;
      foreach_list_typed(nir_cf_node, n, node, &nif->then_list) {
         if (n == node) {
            then_branch = true;
            break;
         }
      }
      if (then_branch && agx_win32_sf_lane0_cond(s, nif->condition.ssa))
         return true;
   }
   return false;
}

static bool
agx_win32_sf_inside(nir_block *block, nir_cf_node *outer)
{
   for (nir_cf_node *node = &block->cf_node; node; node = node->parent) {
      if (node == outer)
         return true;
   }
   return false;
}

/* rule 3: every loop containing L also contains S */
static bool
agx_win32_sf_loops_ok(nir_block *s_block, nir_block *l_block)
{
   for (nir_cf_node *node = l_block->cf_node.parent; node; node = node->parent) {
      if (node->type == nir_cf_node_loop && !agx_win32_sf_inside(s_block, node))
         return false;
   }
   return true;
}

/* pass_flags = barrier segment of every instruction; false refuses the shader */
static bool
agx_win32_sf_segments(nir_function_impl *impl)
{
   unsigned seg = 0;
   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      if (node->type == nir_cf_node_block) {
         nir_foreach_instr(instr, nir_cf_node_as_block(node)) {
            instr->pass_flags = seg;
            if (agx_win32_sf_is_barrier(instr)) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (nir_intrinsic_execution_scope(intr) >= SCOPE_WORKGROUP) {
                  if (!agx_win32_sf_segment_barrier(intr) || ++seg >= AGX_WIN32_SF_MAX_SEGMENTS)
                     return false;
               }
            }
         }
         continue;
      }
      nir_foreach_block_in_cf_node(block, node) {
         nir_foreach_instr(instr, block) {
            instr->pass_flags = seg;
            if (agx_win32_sf_is_barrier(instr) &&
                nir_intrinsic_execution_scope(nir_instr_as_intrinsic(instr)) >= SCOPE_WORKGROUP)
               return false; /* an execution barrier in nested control flow */
         }
      }
   }
   return true;
}

/* rule 2 for one instruction */
static bool
agx_win32_sf_kills(nir_instr *instr, int64_t lo, int64_t hi)
{
   if (agx_win32_sf_is_barrier(instr))
      return true;
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   int64_t wlo = 0, whi = 0;
   unsigned w = agx_win32_sf_write_range(nir_instr_as_intrinsic(instr), &wlo, &whi);
   return w == 2 || (w == 1 && wlo < hi && lo < whi);
}

static bool
agx_win32_sf_region_clean(nir_function_impl *impl, nir_instr *s, nir_instr *l,
                          int64_t lo, int64_t hi)
{
   if (s->block == l->block) {
      for (nir_instr *i = nir_instr_next(s); i != l; i = nir_instr_next(i)) {
         if (agx_win32_sf_kills(i, lo, hi))
            return false;
      }
      return true;
   }
   for (nir_instr *i = nir_instr_next(s); i; i = nir_instr_next(i)) {
      if (agx_win32_sf_kills(i, lo, hi))
         return false;
   }
   nir_foreach_instr(i, l->block) {
      if (i == l)
         break;
      if (agx_win32_sf_kills(i, lo, hi))
         return false;
   }
   /* every other block on a path from S to L: a block from which L's block
    * is reachable without passing S's block (backward from L, stopping at S).
    * S dominates L, so each such block is also reachable from S. */
   BITSET_WORD *seen = calloc(BITSET_WORDS(impl->num_blocks), sizeof(BITSET_WORD));
   nir_block **stack = malloc(sizeof(nir_block *) * (impl->num_blocks + 1));
   if (!seen || !stack) {
      free(seen);
      free(stack);
      return false;
   }
   unsigned top = 0;
   bool clean = true;
   BITSET_SET(seen, s->block->index);
   BITSET_SET(seen, l->block->index);
   nir_foreach_pred(p, l->block) {
      if (!BITSET_TEST(seen, p->index)) {
         BITSET_SET(seen, p->index);
         stack[top++] = p;
      }
   }
   while (top && clean) {
      nir_block *b = stack[--top];
      nir_foreach_instr(i, b) {
         if (agx_win32_sf_kills(i, lo, hi)) {
            clean = false;
            break;
         }
      }
      nir_foreach_pred(p, b) {
         if (!BITSET_TEST(seen, p->index)) {
            BITSET_SET(seen, p->index);
            stack[top++] = p;
         }
      }
   }
   free(seen);
   free(stack);
   return clean;
}

struct agx_win32_sf_writer {
   nir_intrinsic_instr *intr;
   int64_t lo, hi;
   bool any;
};

/* rule 4: every write that may overlap [lo, hi) in the segment runs only in invocation 0 */
static bool
agx_win32_sf_lane0_only(const nir_shader *s, const struct agx_win32_sf_writer *w, unsigned n,
                        unsigned seg, int64_t lo, int64_t hi)
{
   for (unsigned k = 0; k < n; ++k) {
      if (w[k].intr->instr.pass_flags != seg || (!w[k].any && (w[k].hi <= lo || hi <= w[k].lo)))
         continue;
      if (!agx_win32_sf_lane0(s, w[k].intr->instr.block))
         return false;
   }
   return true;
}

static bool
agx_win32_sf_impl(nir_shader *s, nir_function_impl *impl)
{
   nir_metadata_require(impl, nir_metadata_dominance | nir_metadata_block_index | nir_metadata_instr_index);
   if (!agx_win32_sf_segments(impl))
      return false;
   unsigned nw = 0, cap = 0, nl = 0, lcap = 0;
   struct agx_win32_sf_writer *w = NULL;
   nir_intrinsic_instr **loads = NULL;
   bool refuse = false;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call) {
            refuse = true;
            continue;
         }
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (nir_intrinsic_infos[intr->intrinsic].num_srcs > 0 && intr->src[0].ssa &&
             (intr->intrinsic == nir_intrinsic_load_deref || intr->intrinsic == nir_intrinsic_store_deref ||
              intr->intrinsic == nir_intrinsic_copy_deref || intr->intrinsic == nir_intrinsic_deref_atomic ||
              intr->intrinsic == nir_intrinsic_deref_atomic_swap)) {
            nir_deref_instr *d = nir_src_as_deref(intr->src[0]);
            if (!d || nir_deref_mode_may_be(d, nir_var_mem_shared))
               refuse = true;
            if (intr->intrinsic == nir_intrinsic_copy_deref) {
               nir_deref_instr *e = nir_src_as_deref(intr->src[1]);
               if (!e || nir_deref_mode_may_be(e, nir_var_mem_shared))
                  refuse = true;
            }
            continue;
         }
         int64_t lo = 0, hi = 0;
         unsigned kind = agx_win32_sf_write_range(intr, &lo, &hi);
         if (kind) {
            if (nw == cap) {
               cap = cap ? cap * 2 : 32;
               struct agx_win32_sf_writer *grown = realloc(w, cap * sizeof(*w));
               if (!grown) {
                  free(w);
                  free(loads);
                  return false;
               }
               w = grown;
            }
            w[nw++] = (struct agx_win32_sf_writer){intr, lo, hi, kind == 2};
         } else if (intr->intrinsic == nir_intrinsic_load_shared && nir_src_is_const(intr->src[0]) &&
                    !(nir_intrinsic_access(intr) & (ACCESS_VOLATILE | ACCESS_ATOMIC))) {
            if (nl == lcap) {
               lcap = lcap ? lcap * 2 : 32;
               nir_intrinsic_instr **grown = realloc(loads, lcap * sizeof(*loads));
               if (!grown) {
                  free(w);
                  free(loads);
                  return false;
               }
               loads = grown;
            }
            loads[nl++] = intr;
         }
      }
   }
   bool progress = false;
   for (unsigned k = 0; k < nl && !refuse; ++k) {
      nir_intrinsic_instr *l = loads[k];
      unsigned size = l->def.bit_size / 8;
      int64_t lo = (int64_t)nir_intrinsic_base(l) + (int64_t)nir_src_as_uint(l->src[0]);
      int64_t hi = lo + (int64_t)size * l->def.num_components;
      for (unsigned j = 0; j < nw; ++j) {
         nir_intrinsic_instr *st = w[j].intr;
         if (w[j].any || st->intrinsic != nir_intrinsic_store_shared || w[j].lo > lo || hi > w[j].hi ||
             nir_src_bit_size(st->src[0]) != l->def.bit_size || (lo - w[j].lo) % size ||
             (nir_intrinsic_access(st) & (ACCESS_VOLATILE | ACCESS_ATOMIC)))
            continue;
         unsigned first = (unsigned)((lo - w[j].lo) / size);
         unsigned mask = BITFIELD_RANGE(first, l->def.num_components);
         if ((nir_intrinsic_write_mask(st) & mask) != mask)
            continue;
         nir_instr *si = &st->instr, *li = &l->instr;
         if (si->block == li->block ? si->index >= li->index : !nir_block_dominates(si->block, li->block))
            continue;
         if (si->pass_flags != li->pass_flags || !agx_win32_sf_lane0(s, si->block) ||
             !agx_win32_sf_loops_ok(si->block, li->block) ||
             !agx_win32_sf_lane0_only(s, w, nw, li->pass_flags, lo, hi) ||
             !agx_win32_sf_region_clean(impl, si, li, lo, hi))
            continue;
         nir_builder b = nir_builder_at(nir_before_instr(li));
         nir_def *v = nir_channels(&b, st->src[0].ssa, mask);
         nir_def_rewrite_uses(&l->def, v);
         nir_instr_remove(li);
         progress = true;
         break;
      }
   }
   free(w);
   free(loads);
   if (refuse)
      return false;
   return progress;
}

static bool
agx_win32_shared_forward(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_COMPUTE || !agx_win32_shared_forward_enabled())
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      bool p = agx_win32_sf_impl(nir, impl);
      progress |= nir_progress(p, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''


# L1 (side note SHARED-LOAD-CSE-L1.md): GravityMark's k48, traversal and k49
# re-read uniform workgroup slots after their publishing barrier at every use
# (uniform threadgroup re-reads 7 / 6 / 8 vs Apple's 0 / 2 / 1). nir_opt_cse
# never merges load_shared (CAN_ELIMINATE, not CAN_REORDER) and I1 only
# forwards a store inside its own barrier segment. APPLE_AGX_SHARED_LOAD_CSE=1
# replaces such a re-read with the earlier load's value under I1's region rule;
# default off pending a hardware D test (I-class). Read once per process.
SHARED_LOAD_CSE = r'''#include "c11/threads.h"
/* L1 (native-asahi-latency-schedule.py, APPLE_AGX_SHARED_LOAD_CSE=1):
 * workgroup-memory load CSE in compute shaders. A load_shared L2 takes the
 * value of an earlier load_shared L1 only when
 *  1 both read the same bytes: equal base and either equal constant offsets or
 *    the same SSA offset; equal bit size; L2's components are a prefix of
 *    L1's; neither is volatile or atomic;
 *  2 L1 dominates L2;
 *  3 no instruction that can run after L1 and before L2 in this invocation
 *    (agx_win32_sf_region_clean, plus the whole body of every loop that
 *    contains L2 but not L1: through its back edge any of it can run between
 *    them, also the part of L2's own block after L2) is a barrier of any kind or a
 *    workgroup-memory write that may overlap L2's bytes (an unknown address,
 *    or an L2 with a non-constant offset, overlaps everything);
 *  4 the shader has no call and no deref access to workgroup memory.
 * Without a barrier between L1 and L2 no other invocation's write is ordered
 * before L2, so L2 may observe the same value as L1; every barrier kills. */
/* L1 r2 (SHARED-LOAD-CSE-L1-R2.md): APPLE_AGX_SHARED_LOAD_CSE = exactly "1" (keep
 * rule: the L1 result is kept only when it replaced a load, holds the thread
 * count and does not add a raw wait against the same kernel compiled without
 * L1 under the same other switches) or exactly "2" (measurement only: any L1
 * result is kept); anything else is off. APPLE_AGX_SHARED_LOAD_CSE_TAGS =
 * hex[,hex...] (up to 16 low-half shader hashes, the cs_tag of
 * measure-d3d12-dispatch) limits L1 to those kernels; a compile without a tag
 * (agx_win32_l1_begin not called) then gets no L1 (fail closed). Read once per
 * process. */
static int
agx_win32_shared_load_cse_level(void)
{
   static int level = -1;
   if (level < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_LOAD_CSE");
      level = env && (env[0] == '1' || env[0] == '2') && !env[1] ? env[0] - '0' : 0;
   }
   return level;
}

static thread_local bool agx_win32_l1_active;   /* set only by the keep-rule wrapper */
static thread_local unsigned agx_win32_l1_replaced;
static thread_local uint32_t agx_win32_l1_tag;
static thread_local int agx_win32_l1_tagged;
/* {considered, level, replaced, kept, threads off, threads L1, raw waits off, raw waits L1, nest}; nest 1 = L1 outer of
 * SPEC1 (both compiles under this process's SPEC1 state) */
static thread_local uint32_t agx_win32_l1_receipt[9];
/* C-ORDER (see agx_win32_order_end): raw waits of the last function compile and the kernel's keep receipt */
static thread_local unsigned agx_win32_fn_waits;
/* C-ROW skip: blocks of the last function compile the row pass would rewrite (AGX_WIN32_SCHED_ROW_PROBE) */
static thread_local unsigned agx_win32_fn_row_candidates;
static thread_local uint32_t agx_win32_order_receipt[8];

static unsigned agx_win32_l1_only_count;
static uint32_t agx_win32_l1_only_tags[16];
static void
agx_win32_l1_tag_selected_read(void)
{
   const char *env = getenv("APPLE_AGX_SHARED_LOAD_CSE_TAGS");
   agx_win32_l1_only_count = 0;
   if (env && *env) {
      const char *c = env;
      while (*c && agx_win32_l1_only_count < 16) {
         char *end = NULL;
         const unsigned long v = strtoul(c, &end, 16);
         if (end == c)
            break;
         agx_win32_l1_only_tags[agx_win32_l1_only_count++] = (uint32_t)v;
         c = *end == ',' ? end + 1 : end;
      }
      if (!agx_win32_l1_only_count)
         agx_win32_l1_only_count = ~0u; /* set but unparsable: select nothing */
   }
}

static bool
agx_win32_l1_tag_selected(void)
{
   static once_flag once = ONCE_FLAG_INIT; /* several threads compile */
   call_once(&once, agx_win32_l1_tag_selected_read);
   if (!agx_win32_l1_only_count)
      return true;
   if (agx_win32_l1_only_count == ~0u || !agx_win32_l1_tagged)
      return false;
   for (unsigned i = 0; i < agx_win32_l1_only_count; ++i)
      if (agx_win32_l1_only_tags[i] == agx_win32_l1_tag)
         return true;
   return false;
}

void agx_win32_l1_begin(uint32_t tag);
int agx_win32_l1_end(uint32_t out[9]);

void
agx_win32_l1_begin(uint32_t tag)
{
   agx_win32_l1_tag = tag;
   agx_win32_l1_tagged = 1;
   memset(agx_win32_l1_receipt, 0, sizeof(agx_win32_l1_receipt));
   memset(agx_win32_order_receipt, 0, sizeof(agx_win32_order_receipt));
}

/* C-WAR: the kernel tag of the compile in progress (the L1 tag; agx_register_allocate.c) */
uint32_t
agx_win32_cs_tag(int *tagged)
{
   *tagged = agx_win32_l1_tagged;
   return agx_win32_l1_tag;
}

/* 0: L1 not considered for the kernel compiled since agx_win32_l1_begin */
int
agx_win32_l1_end(uint32_t out[9])
{
   agx_win32_l1_tagged = 0;
   memcpy(out, agx_win32_l1_receipt, sizeof(agx_win32_l1_receipt));
   return agx_win32_l1_receipt[0] != 0;
}

/* rule 1; [*lo, *hi) = L2's bytes, the whole range when its offset is not constant */
static bool
agx_win32_lc_same_bytes(nir_intrinsic_instr *a, nir_intrinsic_instr *b, int64_t *lo, int64_t *hi)
{
   if (a->def.bit_size != b->def.bit_size || b->def.num_components > a->def.num_components ||
       nir_intrinsic_base(a) != nir_intrinsic_base(b) ||
       ((nir_intrinsic_access(a) | nir_intrinsic_access(b)) & (ACCESS_VOLATILE | ACCESS_ATOMIC)))
      return false;
   if (nir_src_is_const(a->src[0]) && nir_src_is_const(b->src[0])) {
      if (nir_src_as_uint(a->src[0]) != nir_src_as_uint(b->src[0]))
         return false;
      *lo = (int64_t)nir_intrinsic_base(b) + (int64_t)nir_src_as_uint(b->src[0]);
      *hi = *lo + (int64_t)(b->def.bit_size / 8) * b->def.num_components;
      return true;
   }
   if (a->src[0].ssa != b->src[0].ssa)
      return false;
   *lo = INT64_MIN / 2;
   *hi = INT64_MAX / 2;
   return true;
}

/* rule 3, back edges: every loop that contains L2 but not L1 runs whole between them */
static bool
agx_win32_lc_loops_clean(nir_instr *i1, nir_instr *i2, int64_t lo, int64_t hi)
{
   for (nir_cf_node *node = i2->block->cf_node.parent; node; node = node->parent) {
      if (node->type != nir_cf_node_loop || agx_win32_sf_inside(i1->block, node))
         continue;
      nir_foreach_block_in_cf_node(block, node) {
         nir_foreach_instr(i, block) {
            if (agx_win32_sf_kills(i, lo, hi))
               return false;
         }
      }
   }
   return true;
}

static bool
agx_win32_lc_impl(nir_function_impl *impl)
{
   nir_metadata_require(impl, nir_metadata_dominance | nir_metadata_block_index | nir_metadata_instr_index);
   unsigned nl = 0, cap = 0;
   nir_intrinsic_instr **loads = NULL;
   bool refuse = false;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call) {
            refuse = true;
            continue;
         }
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (nir_intrinsic_infos[intr->intrinsic].num_srcs > 0 && intr->src[0].ssa &&
             (intr->intrinsic == nir_intrinsic_load_deref || intr->intrinsic == nir_intrinsic_store_deref ||
              intr->intrinsic == nir_intrinsic_copy_deref || intr->intrinsic == nir_intrinsic_deref_atomic ||
              intr->intrinsic == nir_intrinsic_deref_atomic_swap)) {
            nir_deref_instr *d = nir_src_as_deref(intr->src[0]);
            if (!d || nir_deref_mode_may_be(d, nir_var_mem_shared))
               refuse = true;
            if (intr->intrinsic == nir_intrinsic_copy_deref) {
               nir_deref_instr *e = nir_src_as_deref(intr->src[1]);
               if (!e || nir_deref_mode_may_be(e, nir_var_mem_shared))
                  refuse = true;
            }
            continue;
         }
         if (intr->intrinsic != nir_intrinsic_load_shared)
            continue;
         if (nl == cap) {
            cap = cap ? cap * 2 : 32;
            nir_intrinsic_instr **grown = realloc(loads, cap * sizeof(*loads));
            if (!grown) {
               free(loads);
               return false;
            }
            loads = grown;
         }
         loads[nl++] = intr;
      }
   }
   /* loads[] is in program order; a candidate L1 is any earlier load still present */
   bool progress = false;
   for (unsigned k = 1; k < nl && !refuse; ++k) {
      nir_intrinsic_instr *l2 = loads[k];
      for (unsigned j = 0; j < k; ++j) {
         nir_intrinsic_instr *l1 = loads[j];
         int64_t lo = 0, hi = 0;
         if (!l1 || !agx_win32_lc_same_bytes(l1, l2, &lo, &hi))
            continue;
         nir_instr *i1 = &l1->instr, *i2 = &l2->instr;
         if (i1->block == i2->block ? i1->index >= i2->index : !nir_block_dominates(i1->block, i2->block))
            continue;
         if (!agx_win32_lc_loops_clean(i1, i2, lo, hi) || !agx_win32_sf_region_clean(impl, i1, i2, lo, hi))
            continue;
         nir_builder b = nir_builder_at(nir_before_instr(i2));
         nir_def *v = nir_channels(&b, &l1->def, BITFIELD_MASK(l2->def.num_components));
         nir_def_rewrite_uses(&l2->def, v);
         nir_instr_remove(i2);
         loads[k] = NULL;
         progress = true;
         ++agx_win32_l1_replaced;
         break;
      }
   }
   free(loads);
   return !refuse && progress;
}

static bool
agx_win32_shared_load_cse(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_COMPUTE || !agx_win32_l1_active)
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      bool p = agx_win32_lc_impl(impl);
      progress |= nir_progress(p, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''


# SPEC1 (investigation/analysis/SPECULATE-GUARDED-LOADS.md): GravityMark's k49
# (6cf11e8ab1db88bf) evaluates short-circuit conditions on fields of one
# record: load field 193 -> test -> if -> load field 195 inside the arm. Apple's
# m207 loads the record once before the branch. Under soft faults (the
# feature that set ACCESS_CAN_SPECULATE) the arm's load may run on the untaken
# path, but nir_opt_peephole_select only flattens small arms and nothing else
# hoists it. APPLE_AGX_SPEC_GUARDED=1 moves such loads, with their pure ALU
# address chain, into the block before the if. Default off pending a hardware D
# test. Read once per process.
SPEC_KEEP = r'''/* SPEC1 keep rule (RC96 kind): with APPLE_AGX_SPEC_GUARDED=1 a compute shader is
 * compiled twice, as is and with the hoisting pass, and the hoisted result is
 * kept only if the pass moved a load, the thread count holds and the main
 * part's raw wait count (every wait instruction) does not rise; otherwise the
 * unchanged result is used. Raw waits, not batch-waits: EXP3059 (K48SW SERIAL)
 * measured a wait on an already-issued batch at about a full latency, so the
 * batch-wait metric (which counted only waits with a load issued since the
 * previous group) was the wrong one. */
static thread_local int agx_win32_spec_depth;

static unsigned
agx_win32_raw_waits(const struct agx_shader_part *p)
{
   static FILE *sink;
   if (!sink) {
#ifdef _WIN32
      sink = fopen("NUL", "w");
#else
      sink = fopen("/dev/null", "w");
#endif
   }
   if (!sink || !p->binary)
      return UINT32_MAX;
   uint8_t *code = (uint8_t *)p->binary + p->info.main_offset;
   unsigned i = 0, waits = 0;
   while (i + 1 < p->info.main_size) {
      if (code[i] == 0x08 && code[i + 1] == 0x00)
         break;
      signed len = agx2_disassemble_instr((BITSET_WORD *)(code + i), sink, i, false);
      if (len == 0)
         return UINT32_MAX;
      const unsigned l = (unsigned)abs(len);
      if ((code[i] & 0x7f) == 0x38 && l == 2) /* wait */
         ++waits;
      i += l;
   }
   return waits;
}

static void agx_win32_compile_shader_nir_inner(nir_shader *nir, struct agx_shader_key *key,
                                               struct agx_shader_part *out);
static void agx_win32_compile_spec(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out);

/* L1 r2 keep rule (SHARED-LOAD-CSE-L1-R2.md; nesting: L1 outer, SPEC1 inner, so
 * both L1 compiles run under the same SPEC1 state and each is SPEC1's own kept
 * result). The L1 compile runs first; when L1 replaced no load its NIR is the
 * unchanged one and that compile is the off compile (one compile). Otherwise
 * the clone is compiled without L1 and the L1 result is kept only if it holds
 * the thread count and does not add a raw wait (level 1), or always (level 2,
 * measurement only). */
static thread_local int agx_win32_l1_depth;
static void agx_win32_compile_l1(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out);

/* MIX (EXP3222), APPLE_AGX_SHARED_MIX: 1 = vectorized workgroup stores; 2 = the
 * same with store forwarding, C-ORDER and split memory chains, which gain
 * together (each of the last two alone loses on 7aa43c6c). 0 = off; unset = 1,
 * the default since EXP3244.
 * Only for compute shaders with two or more workgroup stores. The guard compiles
 * the whole shader, because the vectorizer runs before the functions are
 * compiled: as is, then state 2 (if asked for), then 1; the first state that
 * holds the thread count and adds no spill, fill or scratch is kept, else the
 * unchanged result. */
static thread_local unsigned agx_win32_mix_state;

unsigned
agx_win32_mix(void)
{
   return agx_win32_mix_state;
}

static unsigned
agx_win32_mix_level(void)
{
   static int level = -1;
   if (level < 0) {
      const char *env = getenv("APPLE_AGX_SHARED_MIX");
      level = env && (env[0] == '0' || env[0] == '2') && !env[1] ? env[0] - '0' : 1;
   }
   return (unsigned)level;
}

static bool
agx_win32_mix_applies(nir_shader *nir)
{
   unsigned stores = 0;
   if (nir->info.stage != MESA_SHADER_COMPUTE || !agx_win32_mix_level() || agx_win32_mix_state)
      return false;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            stores += instr->type == nir_instr_type_intrinsic &&
                      nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_shared;
      }
   }
   return stores >= 2;
}

static bool
agx_win32_mix_keeps(const struct agx_shader_info *mixed, const struct agx_shader_info *plain)
{
   const struct agx2_stats *v = &mixed->stats, *p = &plain->stats;
   return v->threads >= p->threads && v->spills <= p->spills && v->fills <= p->fills &&
          v->scratch <= p->scratch && mixed->scratch_size <= plain->scratch_size &&
          mixed->preamble_scratch_size <= plain->preamble_scratch_size;
}

static void
agx_win32_compile_mix(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out)
{
   if (!agx_win32_mix_applies(nir)) {
      agx_win32_compile_l1(nir, key, out);
      return;
   }
   nir_shader *original = nir_shader_clone(NULL, nir);
   agx_win32_compile_l1(nir, key, out);
   /* the keep receipts belong to the compile that is kept */
   uint32_t order[8], l1[9];
   memcpy(order, agx_win32_order_receipt, sizeof(order));
   memcpy(l1, agx_win32_l1_receipt, sizeof(l1));
   for (unsigned state = agx_win32_mix_level(); state; --state) {
      nir_shader *clone = nir_shader_clone(NULL, original);
      struct agx_shader_part mixed;
      agx_win32_mix_state = state;
      agx_win32_compile_l1(clone, key, &mixed);
      agx_win32_mix_state = 0;
      ralloc_free(clone);
      if (agx_win32_mix_keeps(&mixed.info, &out->info)) {
         free(out->binary);
         *out = mixed;
         break;
      }
      free(mixed.binary);
      memcpy(agx_win32_order_receipt, order, sizeof(order));
      memcpy(agx_win32_l1_receipt, l1, sizeof(l1));
   }
   ralloc_free(original);
}

/* PARTIAL-UNROLL may find something: a texture read in a loop */
static bool
agx_win32_unroll_applies(nir_shader *nir)
{
   if (!agx_win32_partial_unroll_enabled())
      return false;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         bool in_loop = false;
         for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent)
            in_loop |= n->type == nir_cf_node_loop;
         nir_foreach_instr(instr, block) {
            if (in_loop && instr->type == nir_instr_type_tex)
               return true;
         }
      }
   }
   return false;
}

/* With up to four steps per trip, else with up to two, else as is. A compile in
 * which the pass finds no loop is the one as is. */
static void
agx_win32_compile_unroll(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out)
{
   if (!agx_win32_unroll_applies(nir)) {
      agx_win32_compile_mix(nir, key, out);
      return;
   }
   nir_shader *original = nir_shader_clone(NULL, nir);
   uint32_t order[8], l1[9];
   bool plain = false;
   for (unsigned copies = 4; copies; copies -= 2) {
      nir_shader *clone = nir_shader_clone(NULL, original);
      struct agx_shader_part unrolled;
      agx_win32_unroll_copies = copies;
      agx_win32_unrolled = 0;
      agx_win32_compile_mix(clone, key, &unrolled);
      agx_win32_unroll_copies = 0;
      ralloc_free(clone);
      if (!agx_win32_unrolled) {
         if (plain)
            free(out->binary);
         *out = unrolled;
         break;
      }
      /* the keep receipts belong to the compile that is kept */
      uint32_t order_unrolled[8], l1_unrolled[9];
      memcpy(order_unrolled, agx_win32_order_receipt, sizeof(order));
      memcpy(l1_unrolled, agx_win32_l1_receipt, sizeof(l1));
      if (!plain) {
         agx_win32_compile_mix(nir, key, out);
         memcpy(order, agx_win32_order_receipt, sizeof(order));
         memcpy(l1, agx_win32_l1_receipt, sizeof(l1));
         plain = true;
      }
      const bool keep = agx_win32_mix_keeps(&unrolled.info, &out->info) &&
                        unrolled.info.stats.gprs <= out->info.stats.gprs;
      memcpy(agx_win32_order_receipt, keep ? order_unrolled : order, sizeof(order));
      memcpy(agx_win32_l1_receipt, keep ? l1_unrolled : l1, sizeof(l1));
      free(keep ? out->binary : unrolled.binary);
      if (keep) {
         *out = unrolled;
         break;
      }
   }
   ralloc_free(original);
}

void
agx_compile_shader_nir(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out)
{
   agx_win32_compile_unroll(nir, key, out);
   agx_win32_narrow_kept(out);
   agx_win32_sd_keep(out);
}

static void
agx_win32_compile_l1(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out)
{
   const int level = agx_win32_shared_load_cse_level();
   if (agx_win32_l1_depth || nir->info.stage != MESA_SHADER_COMPUTE || !level || !agx_win32_l1_tag_selected()) {
      agx_win32_compile_spec(nir, key, out);
      return;
   }
   nir_shader *clone = nir_shader_clone(NULL, nir);
   ++agx_win32_l1_depth;
   agx_win32_l1_active = true;
   agx_win32_l1_replaced = 0;
   agx_win32_compile_spec(nir, key, out);
   agx_win32_l1_active = false;
   /* the C-ORDER / C-ROW keep receipt belongs to the compile that is kept: save
    * each part's, restore the kept one (every inner compile overwrites it) */
   uint32_t order_l1[8];
   memcpy(order_l1, agx_win32_order_receipt, sizeof(order_l1));
   const unsigned replaced = agx_win32_l1_replaced;
   const unsigned w1 = agx_win32_raw_waits(out);
   uint32_t *r = agx_win32_l1_receipt;
   r[0] = 1;
   r[1] = (uint32_t)level;
   r[2] = replaced;
   r[5] = out->info.stats.threads;
   r[7] = w1;
   r[8] = 1;
   if (!replaced) {
      /* nothing replaced: the result is the off compile */
      r[3] = 0;
      r[4] = r[5];
      r[6] = r[7];
      --agx_win32_l1_depth;
      ralloc_free(clone);
      return;
   }
   struct agx_shader_part off;
   agx_win32_compile_spec(clone, key, &off);
   --agx_win32_l1_depth;
   uint32_t order_off[8];
   memcpy(order_off, agx_win32_order_receipt, sizeof(order_off));
   const unsigned w0 = agx_win32_raw_waits(&off);
   const bool keep = level == 2 || (out->info.stats.threads >= off.info.stats.threads && w1 != UINT32_MAX &&
                                    w0 != UINT32_MAX && w1 <= w0);
   r[3] = keep;
   r[4] = off.info.stats.threads;
   r[6] = w0;
   memcpy(agx_win32_order_receipt, keep ? order_l1 : order_off, sizeof(order_l1));
   if (keep) {
      free(off.binary);
   } else {
      free(out->binary);
      *out = off;
   }
   ralloc_free(clone);
}

static void
agx_win32_compile_spec(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out)
{
   if (agx_win32_spec_depth || nir->info.stage != MESA_SHADER_COMPUTE || !agx_win32_spec_guarded_enabled()) {
      agx_win32_compile_shader_nir_inner(nir, key, out);
      return;
   }
   nir_shader *clone = nir_shader_clone(NULL, nir);
   struct agx_shader_part spec;
   ++agx_win32_spec_depth;
   agx_win32_spec_active = false;
   agx_win32_compile_shader_nir_inner(nir, key, out);
   uint32_t order_asis[8];   /* the keep receipt of the kept part (see agx_compile_shader_nir) */
   memcpy(order_asis, agx_win32_order_receipt, sizeof(order_asis));
   agx_win32_spec_active = true;
   agx_win32_spec_moved = 0;
   agx_win32_compile_shader_nir_inner(clone, key, &spec);
   agx_win32_spec_active = false;
   --agx_win32_spec_depth;
   const unsigned bw0 = agx_win32_raw_waits(out), bw1 = agx_win32_raw_waits(&spec);
   const bool keep = agx_win32_spec_moved > 0 &&
                     (agx_win32_spec_guarded_level() == 2 ||
                      (spec.info.stats.threads >= out->info.stats.threads && bw1 != UINT32_MAX && bw1 <= bw0));
   agx_win32_spec_hoisted = keep ? agx_win32_spec_moved : 0;
   if (keep) {
      free(out->binary);
      *out = spec;
   } else {
      free(spec.binary);
      memcpy(agx_win32_order_receipt, order_asis, sizeof(order_asis));
   }
   ralloc_free(clone);
}

static void
agx_win32_compile_shader_nir_inner(nir_shader *nir, struct agx_shader_key *key,
                                   struct agx_shader_part *out)
{
'''
SPEC_KEEP_ANCHOR = '''void
agx_compile_shader_nir(nir_shader *nir, struct agx_shader_key *key,
                       struct agx_shader_part *out)
{'''
SPEC_GUARDED = r'''/* SPEC1 (native-asahi-latency-schedule.py, APPLE_AGX_SPEC_GUARDED=1): hoist
 * guarded buffer loads above their if. In the first block of an if's then- or
 * else-arm, a load L moves to the end of the block before the if when
 *  1 L is a buffer load (load_global, load_global_constant, load_ssbo) with
 *    ACCESS_CAN_SPECULATE and without VOLATILE / COHERENT / ATOMIC. The UMD sets
 *    CAN_SPECULATE only when the KMD reports soft faults (RegionC fault_control
 *    0xb read back; EXP2013: an unmapped compute read returns 0, no fault), so
 *    running L on the untaken path cannot fault, and its value is then unused;
 *  2 every source of L is defined outside the arm, or by ALU / load_const
 *    instructions earlier in the same block whose sources satisfy the same
 *    rule (at most AGX_WIN32_SPEC_CHAIN of them, moved with L in order);
 *  3 nothing before L in that block is a store, atomic, barrier, call or any
 *    other intrinsic with a side effect (it would otherwise order L);
 *  4 at most AGX_WIN32_SPEC_PER_ARM loads leave one arm per round, so the added
 *    work and live ranges stay bounded.
 * The block before the if ends at the if, so L only crosses the branch and the
 * computation of its condition. That computation is a read of registers, and
 * this invocation writes no memory there. Repeated rounds let a load climb
 * nested ifs. A loop is never left: an if inside a loop has its preceding
 * block in the same loop. */
#include "c11/threads.h"

#define AGX_WIN32_SPEC_PER_ARM 2
#define AGX_WIN32_SPEC_CHAIN 8
#define AGX_WIN32_SPEC_ROUNDS 4

/* loads moved onto paths that did not run them in the kept result (read by
 * the offline fixture; nothing in the driver reads it) */
unsigned agx_win32_spec_hoisted;
/* set only by the keep-rule wrapper around agx_compile_shader_nir */
static thread_local bool agx_win32_spec_active;
static thread_local unsigned agx_win32_spec_moved;

/* 0 off; 1 on with the keep rule; 2 measurement only (keep any hoisted result,
 * even at a lower thread count): exactly "1" or "2" */
static int
agx_win32_spec_guarded_level(void)
{
   static int level = -1;
   if (level < 0) {
      const char *env = getenv("APPLE_AGX_SPEC_GUARDED");
      level = env && (env[0] == '1' || env[0] == '2') && !env[1] ? env[0] - '0' : 0;
   }
   return level;
}

static bool
agx_win32_spec_guarded_enabled(void)
{
   return agx_win32_spec_guarded_level() != 0;
}

static bool
agx_win32_spec_candidate(nir_instr *instr)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_load_global && intr->intrinsic != nir_intrinsic_load_global_constant &&
       intr->intrinsic != nir_intrinsic_load_ssbo)
      return false;
   const enum gl_access_qualifier a = nir_intrinsic_access(intr);
   return (a & ACCESS_CAN_SPECULATE) && !(a & (ACCESS_VOLATILE | ACCESS_COHERENT | ACCESS_ATOMIC));
}

static bool
agx_win32_spec_side_effect(nir_instr *instr)
{
   if (instr->type == nir_instr_type_call || instr->type == nir_instr_type_jump)
      return true;
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   return !(nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].flags & NIR_INTRINSIC_CAN_ELIMINATE);
}

struct agx_win32_spec_chain {
   nir_instr *ins[AGX_WIN32_SPEC_CHAIN];
   unsigned n;
};

/* rule 2: add the in-block definitions L needs (depth first, definitions
 * before uses); false if one is not movable or the chain is too long */
static bool
agx_win32_spec_collect(nir_block *block, nir_def *def, struct agx_win32_spec_chain *c)
{
   nir_instr *d = nir_def_instr(def);
   if (d->block != block)
      return true;
   for (unsigned k = 0; k < c->n; ++k) {
      if (c->ins[k] == d)
         return true;
   }
   if (d->type != nir_instr_type_alu && d->type != nir_instr_type_load_const)
      return false;
   if (d->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(d);
      for (unsigned s = 0; s < nir_op_infos[alu->op].num_inputs; ++s) {
         if (!agx_win32_spec_collect(block, alu->src[s].src.ssa, c))
            return false;
      }
   }
   if (c->n == AGX_WIN32_SPEC_CHAIN)
      return false;
   c->ins[c->n++] = d;
   return true;
}

static bool
agx_win32_spec_arm(nir_block *pred, nir_block *head)
{
   unsigned moved = 0;
   bool progress = false;
   nir_foreach_instr_safe(instr, head) {
      if (moved == AGX_WIN32_SPEC_PER_ARM)
         break;
      if (agx_win32_spec_candidate(instr)) {
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         struct agx_win32_spec_chain c = {.n = 0};
         bool ok = true;
         for (unsigned s = 0; s < nir_intrinsic_infos[intr->intrinsic].num_srcs && ok; ++s)
            ok = agx_win32_spec_collect(head, intr->src[s].ssa, &c);
         if (!ok)
            continue;
         for (unsigned k = 0; k < c.n; ++k)
            nir_instr_move(nir_after_block(pred), c.ins[k]);
         nir_instr_move(nir_after_block(pred), instr);
         ++moved;
         ++agx_win32_spec_moved;
         progress = true;
         continue;
      }
      if (agx_win32_spec_side_effect(instr))
         break; /* rule 3 */
   }
   return progress;
}

static bool
agx_win32_spec_cf_list(struct exec_list *list)
{
   bool progress = false;
   foreach_list_typed(nir_cf_node, node, node, list) {
      switch (node->type) {
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);
         nir_block *pred = nir_cf_node_as_block(nir_cf_node_prev(node));
         progress |= agx_win32_spec_arm(pred, nir_if_first_then_block(nif));
         progress |= agx_win32_spec_arm(pred, nir_if_first_else_block(nif));
         progress |= agx_win32_spec_cf_list(&nif->then_list);
         progress |= agx_win32_spec_cf_list(&nif->else_list);
         break;
      }
      case nir_cf_node_loop:
         progress |= agx_win32_spec_cf_list(&nir_cf_node_as_loop(node)->body);
         break;
      default:
         break;
      }
   }
   return progress;
}

static bool
agx_win32_spec_guarded(nir_shader *nir)
{
   if (!agx_win32_spec_active)
      return false;
   bool any = false;
   for (unsigned round = 0; round < AGX_WIN32_SPEC_ROUNDS; ++round) {
      bool progress = false;
      nir_foreach_function_impl(impl, nir)
         progress |= nir_progress(agx_win32_spec_cf_list(&impl->body), impl, nir_metadata_control_flow);
      if (!progress)
         break;
      any = true;
   }
   return any;
}

'''


# RC124 (EXP2140): GravityMark's full-screen PS 428487da needs 296 halfregs
# against 256 and spills 152 values. At the peak about 27 of ~190 live 32-bit
# values are interpolated inputs loaded at the top (nir_opt_sink places a load
# at the dominator of all uses) and used again thousands of instructions later.
# An interpolated input is a pure function of its barycentric and the
# varying coefficients, so it can be issued again where it is used: for a use
# in another block more than AGX_WIN32_REMAT_DISTANCE instructions after the
# def, clone the barycentric and the load at that block's start, or, for a use
# inside a loop that does not contain the def, at the end of the block before
# the outermost such loop (the input is loop invariant). Offline (EXP2139
# capture): 296 -> 258 halfregs demand, 152 -> 29 spills, 7335 -> 6597
# instructions; the other 240 GravityMark shaders are unchanged. Runs after
# the last CSE so the clones stay. APPLE_AGX_REMAT_INPUTS=2 also re-issues
# global loads (load_agx/load_constant_agx after agx_nir_lower_address) whose
# whole address tree is pure (constants, ALU, preamble uniforms, varying
# coefficients), only in shaders without stores, atomics or barriers: no write
# in the draw can change the value. Offline: 296 -> 246 halfregs, spills 0,
# 7335 -> 6421 instructions; the other 30 captured pixel shaders unchanged.
# Default level 2 (EXP2142: +0.9 % HD, suite 119/0); APPLE_AGX_REMAT_INPUTS=0
# restores the pre-RC124 compiler, =1 inputs only.
REMAT = r'''/* RC124: fragment interpolated-input rematerialization (opt-in). */
#define AGX_WIN32_REMAT_DISTANCE 256
#define AGX_WIN32_REMAT_BUDGET 16

/* 1: interpolated inputs; 2 (default since EXP2142): also loads of
 * read-only global memory; exactly "0" disables, "1" keeps inputs only. */
static unsigned
agx_win32_remat_level(void)
{
   static int level = -1;
   if (level < 0) {
      const char *env = getenv("APPLE_AGX_REMAT_INPUTS");
      const int asked = env && env[0] >= '0' && env[0] <= '2' && !env[1] ? env[0] - '0' : 2;
      /* One store: another thread that compiles may read it at once.
       * APPLE_AGX_LATENCY_SCHED=0 stays the pinned compiler */
      const char *pinned = getenv("APPLE_AGX_LATENCY_SCHED");
      level = pinned && pinned[0] == '0' && !pinned[1] ? 0 : asked;
   }
   return (unsigned)level;
}

/* The block a clone for a use in `at` goes to: `at` itself, or the block
 * before the outermost loop around `at` that does not contain `def_block`
 * (every rematerialized value is loop invariant, and the def dominates it). */
static nir_block *
agx_win32_remat_target(nir_block *def_block, nir_block *at)
{
   nir_cf_node *outer = NULL;
   for (nir_cf_node *node = at->cf_node.parent; node; node = node->parent) {
      if (node->type != nir_cf_node_loop)
         continue;
      bool contains_def = false;
      for (nir_cf_node *d = def_block->cf_node.parent; d; d = d->parent)
         contains_def |= d == node;
      if (contains_def)
         break;
      outer = node;
   }
   return outer ? nir_cf_node_as_block(nir_cf_node_prev(outer)) : at;
}

/* A value is pure when it and everything it is computed from can be
 * evaluated again anywhere it dominates with the same result: constants,
 * ALU, preamble uniforms, barycentrics, varying coefficients and pixel
 * interpolation, and (level 2, shaders without memory writes) global loads.
 * At most `budget` non-constant instructions. */
static bool
agx_win32_remat_pure(nir_def *def, bool loads, unsigned *budget)
{
   nir_instr *instr = nir_def_instr(def);
   if (instr->type == nir_instr_type_load_const)
      return true;
   if (!*budget)
      return false;
   --*budget;
   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i) {
         if (!agx_win32_remat_pure(alu->src[i].src.ssa, loads, budget))
            return false;
      }
      return true;
   }
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   switch (intr->intrinsic) {
   case nir_intrinsic_load_preamble:
   case nir_intrinsic_load_barycentric_pixel:
   case nir_intrinsic_load_coefficients_agx:
   case nir_intrinsic_load_interpolated_input:
      break;
   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_constant:
   case nir_intrinsic_load_agx:
   case nir_intrinsic_load_constant_agx:
      if (!loads)
         return false;
      break;
   default:
      return false;
   }
   for (unsigned i = 0; i < nir_intrinsic_infos[intr->intrinsic].num_srcs; ++i) {
      if (!agx_win32_remat_pure(intr->src[i].ssa, loads, budget))
         return false;
   }
   return true;
}

struct agx_win32_remat_block {
   struct hash_table *clones; /* original def -> clone in this block */
   nir_instr *last;           /* clones go after the previous clone */
};

static nir_def *
agx_win32_remat_clone(nir_shader *nir, struct agx_win32_remat_block *state,
                      nir_cursor first, nir_def *def)
{
   struct hash_entry *entry = _mesa_hash_table_search(state->clones, def);
   if (entry)
      return entry->data;
   nir_instr *instr = nir_def_instr(def);
   nir_def *srcs[NIR_MAX_VEC_COMPONENTS * 4];
   unsigned count = 0;
   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i)
         srcs[count++] = agx_win32_remat_clone(nir, state, first, alu->src[i].src.ssa);
   } else if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      for (unsigned i = 0; i < nir_intrinsic_infos[intr->intrinsic].num_srcs; ++i)
         srcs[count++] = agx_win32_remat_clone(nir, state, first, intr->src[i].ssa);
   }
   nir_instr *copy = nir_instr_clone(nir, instr);
   nir_instr_insert(state->last ? nir_after_instr(state->last) : first, copy);
   state->last = copy;
   if (copy->type == nir_instr_type_alu) {
      for (unsigned i = 0; i < count; ++i)
         nir_src_rewrite(&nir_instr_as_alu(copy)->src[i].src, srcs[i]);
   } else if (copy->type == nir_instr_type_intrinsic) {
      for (unsigned i = 0; i < count; ++i)
         nir_src_rewrite(&nir_instr_as_intrinsic(copy)->src[i], srcs[i]);
   }
   nir_def *result = nir_instr_def(copy);
   _mesa_hash_table_insert(state->clones, def, result);
   return result;
}

static bool
agx_win32_remat_inputs(nir_shader *nir)
{
   const unsigned level = agx_win32_remat_level();
   if (nir->info.stage != MESA_SHADER_FRAGMENT || !level)
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      bool read_only = level >= 2;
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            /* conservative: any store, atomic or barrier (agx_nir_lower_address
             * has already turned global stores into store_agx) */
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const char *name = nir_intrinsic_infos[intr->intrinsic].name;
            if (nir_intrinsic_writes_external_memory(intr) || !strncmp(name, "store_", 6) ||
                strstr(name, "atomic") || strstr(name, "barrier"))
               read_only = false;
         }
      }
      void *mem = ralloc_context(NULL);
      /* keyed by block, | 1 for clones at a loop predecessor's end */
      struct hash_table *blocks = _mesa_pointer_hash_table_create(mem);
      nir_index_instrs(impl);
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic || !instr->index)
               continue;
            nir_intrinsic_instr *root = nir_instr_as_intrinsic(instr);
            if (root->intrinsic != nir_intrinsic_load_interpolated_input &&
                root->intrinsic != nir_intrinsic_load_global &&
                root->intrinsic != nir_intrinsic_load_global_constant &&
                root->intrinsic != nir_intrinsic_load_agx &&
                root->intrinsic != nir_intrinsic_load_constant_agx)
               continue;
            unsigned budget = AGX_WIN32_REMAT_BUDGET;
            if (!agx_win32_remat_pure(&root->def, read_only, &budget))
               continue;
            nir_foreach_use_safe(src, &root->def) {
               if (nir_src_is_if(src))
                  continue;
               nir_instr *user = nir_src_use_instr(src);
               if (user->type == nir_instr_type_phi || !user->index ||
                   user->index < instr->index + AGX_WIN32_REMAT_DISTANCE)
                  continue;
               nir_block *at = agx_win32_remat_target(block, user->block);
               if (at == block)
                  continue;
               /* a use block gets its clones at its start, a loop's
                * predecessor block at its end */
               const bool start = at == user->block;
               void *key = (void *)((uintptr_t)at | (start ? 0 : 1));
               struct hash_entry *entry = _mesa_hash_table_search(blocks, key);
               struct agx_win32_remat_block *state;
               if (entry) {
                  state = entry->data;
               } else {
                  state = rzalloc(mem, struct agx_win32_remat_block);
                  state->clones = _mesa_pointer_hash_table_create(mem);
                  _mesa_hash_table_insert(blocks, key, state);
               }
               nir_def *clone = agx_win32_remat_clone(nir, state,
                  start ? nir_after_phis(at) : nir_after_block(at), &root->def);
               nir_src_rewrite(src, clone);
               progress = true;
            }
         }
      }
      ralloc_free(mem);
      nir_progress(progress, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''
LAYER_HELPERS = r'''/* LAYER-LICM (native-asahi-latency-schedule.py; the loop helpers of VECLICM v2 62b97fa68,
 * ported without its store hoist): the innermost NIR loop of a block */
static nir_loop *
agx_win32_block_loop(nir_block *block)
{
   for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent) {
      if (n->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(n);
   }
   return NULL;
}

static bool
agx_win32_block_in_loop(nir_block *block, nir_loop *loop)
{
   for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent) {
      if (n == &loop->cf_node)
         return true;
   }
   return false;
}

'''
LAYER_SCAN = r'''/* LAYER-LICM v2 (native-asahi-latency-schedule.py). An array-layer chain
 * starts at an fround_even (the texture lowering's first step for an array
 * layer) and goes on, inside the same block, through fmax / fmin / f2u32 /
 * umin / the 16-bit split / u2u32 while every other operand is a constant or
 * a load_preamble (a value fixed for the shader). Two chains with the same
 * coordinate and the same other operands compute the same values. */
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
agx_win32_layer_scan(agx_context *ctx, nir_function_impl *impl)
{
   ctx->windows_layer_scanned = true;
   ctx->windows_layer_chains = 0;
   if (ctx->is_preamble)
      return;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(seed, block) {
         if (seed->type != nir_instr_type_alu || nir_instr_as_alu(seed)->op != nir_op_fround_even ||
             ctx->windows_layer_chains == ARRAY_SIZE(ctx->windows_layer_chain))
            continue;
         __typeof__(ctx->windows_layer_chain[0]) c = {0};
         nir_alu_instr *first = nir_instr_as_alu(seed);
         c.coord = first->src[0].src.ssa;
         c.head = 1;
         c.member[c.members] = seed;
         c.sig[c.members++] = ((uint64_t)first->op << 48) | first->src[0].swizzle[0];
         for (nir_instr *next = nir_instr_next(seed); next && c.members < ARRAY_SIZE(c.member);
              next = nir_instr_next(next)) {
            if (next->type != nir_instr_type_alu || !agx_win32_layer_chain_op(nir_instr_as_alu(next)->op))
               continue;
            nir_alu_instr *a = nir_instr_as_alu(next);
            uint64_t sig = (uint64_t)a->op << 48;
            const nir_instr *extra[2];
            unsigned extras = 0;
            bool chained = false, ok = true, fixed_only = true;
            for (unsigned i = 0; ok && i < nir_op_infos[a->op].num_inputs; ++i) {
               nir_instr *src = nir_def_instr(a->src[i].src.ssa);
               bool member = false;
               for (unsigned m = 0; m < c.members; ++m)
                  member |= c.member[m] == src;
               if (member) {
                  chained = true;
                  sig ^= (uint64_t)(i + 1) << 44;
               } else if (src->type == nir_instr_type_load_const) {
                  sig ^= nir_src_comp_as_uint(a->src[i].src, a->src[i].swizzle[0]) * 0x9e3779b97f4a7c15ull;
                  if (extras < ARRAY_SIZE(extra))
                     extra[extras++] = src;
               } else if (src->type == nir_instr_type_intrinsic &&
                          nir_instr_as_intrinsic(src)->intrinsic == nir_intrinsic_load_preamble) {
                  sig ^= ((uint64_t)nir_intrinsic_base(nir_instr_as_intrinsic(src)) + 1) * 0xc2b2ae3d27d4eb4full +
                         a->src[i].swizzle[0];
                  fixed_only = false;
                  if (extras < ARRAY_SIZE(extra))
                     extra[extras++] = src;
               } else {
                  ok = false;
               }
            }
            if (!ok || !chained)
               continue;
            for (unsigned i = 0; i < extras && c.extras < ARRAY_SIZE(c.extra); ++i) {
               c.extra_of[c.extras] = c.members;
               c.extra[c.extras++] = extra[i];
            }
            /* the head ends at the first member with a per-texture operand */
            if (fixed_only && c.head == c.members)
               c.head = c.members + 1;
            c.member[c.members] = next;
            c.sig[c.members++] = sig;
         }
         /* a lone fround_even is not a layer chain */
         if (c.members < 2)
            continue;
         c.group = ctx->windows_layer_chains;
         for (unsigned g = 0; g < ctx->windows_layer_chains; ++g) {
            if (ctx->windows_layer_chain[g].group == g && ctx->windows_layer_chain[g].coord == c.coord &&
                ctx->windows_layer_chain[g].head == c.head &&
                !memcmp(ctx->windows_layer_chain[g].sig, c.sig, c.head * sizeof(c.sig[0]))) {
               c.group = g;
               break;
            }
         }
         ctx->windows_layer_chain[ctx->windows_layer_chains++] = c;
      }
   }
   /* the leader's head (or a lone chain, whole) is built at the end of the
    * coordinate's block unless it already sits in that block; candidates =
    * the chain instructions the variant replaces by copies or moves */
   for (unsigned g = 0; g < ctx->windows_layer_chains; ++g) {
      __typeof__(ctx->windows_layer_chain[0]) *lead = &ctx->windows_layer_chain[g];
      if (lead->group != g)
         continue;
      for (unsigned f = g + 1; f < ctx->windows_layer_chains; ++f)
         lead->followers += ctx->windows_layer_chain[f].group == g;
      const nir_instr *seed = lead->member[0];
      lead->relocate = seed->block != nir_def_instr((nir_def *)lead->coord)->block;
      ctx->windows_layer_candidates += lead->followers * lead->head +
                                       (lead->relocate ? (lead->followers ? lead->head : lead->members) : 0);
   }
}

/* What to do with `instr` in a compile with AGX_WIN32_LAYER_HOIST: 0 emit in
 * place; 1 emit at the end of the block that defines *coord (the head of a
 * leader that has followers, or one of its constants); 2 a head member of a
 * follower: emit a copy of the leader's member *leader; 3 a chain that is
 * alone on its coordinate (or one of its constants / preamble loads): emit
 * before the innermost loop when the coordinate is defined outside it. */
static unsigned
agx_win32_layer_role(const agx_context *ctx, const nir_instr *instr, const nir_instr **leader,
                     const nir_def **coord)
{
   /* AGX_WIN32_LAYER_LOOP: no sharing; every chain and its operands whole */
   const bool per_loop = ctx->windows_latency_target & AGX_WIN32_LAYER_LOOP;
   for (unsigned c = 0; per_loop && c < ctx->windows_layer_chains; ++c) {
      const __typeof__(ctx->windows_layer_chain[0]) *chain = &ctx->windows_layer_chain[c];
      bool mine = false;
      for (unsigned m = 0; m < chain->members; ++m)
         mine |= chain->member[m] == instr;
      for (unsigned e = 0; e < chain->extras; ++e)
         mine |= chain->extra[e] == instr && instr->block == ((const nir_instr *)chain->member[0])->block;
      if (mine) {
         *coord = chain->coord;
         return 3;
      }
   }
   for (unsigned c = 0; !per_loop && c < ctx->windows_layer_chains; ++c) {
      const __typeof__(ctx->windows_layer_chain[0]) *chain = &ctx->windows_layer_chain[c];
      const __typeof__(ctx->windows_layer_chain[0]) *lead = &ctx->windows_layer_chain[chain->group];
      /* how many leading members of a leader move: its head when it has
       * followers, all of it when it is alone */
      const unsigned moved = chain->group == c && chain->relocate ?
                             (chain->followers ? chain->head : chain->members) : 0;
      for (unsigned m = 0; m < chain->members; ++m) {
         if (chain->member[m] != instr)
            continue;
         if (chain->group != c) {
            if (m >= chain->head)
               return 0;
            *leader = lead->member[m];
            return 2;
         }
         *coord = chain->coord;
         return m < moved ? (chain->followers ? 1 : 3) : 0;
      }
      for (unsigned e = 0; e < chain->extras; ++e) {
         if (chain->extra[e] == instr && chain->extra_of[e] < moved &&
             instr->block == ((const nir_instr *)chain->member[0])->block) {
            *coord = chain->coord;
            return chain->followers ? 1 : 3;
         }
      }
   }
   return 0;
}

'''
LOOP_PRE_ANCHOR = '''   agx_block *popped_break = ctx->break_block;
'''
LOOP_PRE = '''   agx_block *popped_break = ctx->break_block;
   /* LAYER-LICM: the block before this loop */
   if (ctx->windows_loop_depth < ARRAY_SIZE(ctx->windows_loop_pre))
      ctx->windows_loop_pre[ctx->windows_loop_depth] = ctx->current_block;
   ctx->windows_loop_depth++;
'''
LOOP_PRE_END_ANCHOR = '''   /* Pop off */
   ctx->after_block = ctx->break_block;
'''
LOOP_PRE_END = '''   /* Pop off */
   ctx->after_block = ctx->break_block;
   ctx->windows_loop_depth--;
'''
LAYER_BLOCK_ANCHOR = '''   nir_foreach_instr(instr, block) {
      agx_emit_instr(&_b, instr);
   }
'''
LAYER_BLOCK = '''   if (!ctx->windows_layer_scanned)
      agx_win32_layer_scan(ctx, nir_cf_node_get_function(&block->cf_node));
   nir_foreach_instr(instr, block) {
      /* LAYER-LICM v2: one chain per coordinate and set of operands */
      if ((ctx->windows_latency_target & (AGX_WIN32_LAYER_HOIST | AGX_WIN32_LAYER_LOOP)) &&
          ctx->windows_layer_chains) {
         const nir_instr *leader = NULL;
         const nir_def *coord = NULL;
         const unsigned role = agx_win32_layer_role(ctx, instr, &leader, &coord);
         if (role == 1) {
            agx_builder early = agx_init_builder(
               ctx, agx_after_block_logical(ctx->indexed_nir_blocks[nir_def_instr((nir_def *)coord)->block->index]));
            agx_emit_instr(&early, instr);
            continue;
         }
         if (role == 3) {
            /* as late as possible: the value then lives across one loop only */
            nir_loop *inner = agx_win32_block_loop(instr->block);
            if (inner && ctx->windows_loop_depth && ctx->windows_loop_depth <= ARRAY_SIZE(ctx->windows_loop_pre) &&
                !agx_win32_block_in_loop(nir_def_instr((nir_def *)coord)->block, inner)) {
               agx_builder before = agx_init_builder(
                  ctx, agx_after_block_logical(ctx->windows_loop_pre[ctx->windows_loop_depth - 1]));
               agx_emit_instr(&before, instr);
               continue;
            }
         }
         if (role == 2) {
            agx_mov_to(&_b, agx_def_index(&nir_instr_as_alu(instr)->def),
                       agx_def_index((nir_def *)&nir_instr_as_alu((nir_instr *)leader)->def));
            continue;
         }
      }
      agx_emit_instr(&_b, instr);
   }
'''
LAYER_LOOP_ANCHOR = '''   ctx->windows_loop_depth++;
'''
LAYER_LOOP = '''   ctx->windows_loop_depth++;
'''
REMAT_PASS_ANCHOR = '''   NIR_PASS(_, nir, nir_opt_move, move_all);
   NIR_PASS(progress, nir, nir_lower_all_phis_to_scalar);'''
REMAT_PASS = '''   NIR_PASS(_, nir, nir_opt_move, move_all);
   /* RC124 (native-asahi-latency-schedule.py): after the last CSE */
   NIR_PASS(_, nir, agx_win32_remat_inputs);
   NIR_PASS(progress, nir, nir_lower_all_phis_to_scalar);'''


# KNOWN-SELECT: a select whose outcome an earlier branch already settled.
# GravityMark's culling kernels (97efffb3, b1db88bf) build the node matrix M as
# `flag == 0 ? parent * local : local`, keep both M and local alive across ten
# plane and occlusion tests, then read the same flag again and take
# `flag != 0 ? local : M`. When the flag is set M already is local, so the
# select is M in every case. Removing it frees 24 half registers across the
# tests, one load with its wait and twelve selects. NIR has no pass for it: the
# two loads do not dominate each other, so CSE cannot join them, and the select
# needs the condition of the earlier if. The proof is on values only (no shader
# is named); a memory write, barrier or call between the loads refuses it.
# On by default; APPLE_AGX_KNOWN_SELECT=0 exactly disables it.
KNOWN_SELECT = r'''/* KNOWN-SELECT (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_known_select_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_KNOWN_SELECT");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* Structurally the same pure value (address chains are not CSEd across
 * blocks that do not dominate each other). */
static bool
agx_win32_same_value(nir_scalar a, nir_scalar b, unsigned depth)
{
   a = nir_scalar_chase_movs(a);
   b = nir_scalar_chase_movs(b);
   if (nir_scalar_equal(a, b))
      return true;
   if (a.def->bit_size != b.def->bit_size || !depth)
      return false;
   if (nir_scalar_is_const(a) && nir_scalar_is_const(b))
      return nir_scalar_as_uint(a) == nir_scalar_as_uint(b);
   if (!nir_scalar_is_alu(a) || !nir_scalar_is_alu(b) ||
       nir_scalar_alu_op(a) != nir_scalar_alu_op(b))
      return false;
   const nir_op_info *info = &nir_op_infos[nir_scalar_alu_op(a)];
   if (info->output_size)
      return false;
   for (unsigned i = 0; i < info->num_inputs; ++i) {
      if (info->input_sizes[i] ||
          !agx_win32_same_value(nir_scalar_chase_alu_src(a, i),
                                nir_scalar_chase_alu_src(b, i), depth - 1))
         return false;
   }
   return true;
}

/* cond is true exactly when *value is nonzero (*nonzero) or zero */
static bool
agx_win32_zero_test(nir_scalar cond, nir_scalar *value, bool *nonzero)
{
   cond = nir_scalar_chase_movs(cond);
   bool invert = false;
   while (nir_scalar_is_alu(cond) && nir_scalar_alu_op(cond) == nir_op_inot) {
      cond = nir_scalar_chase_movs(nir_scalar_chase_alu_src(cond, 0));
      invert = !invert;
   }
   if (!nir_scalar_is_alu(cond))
      return false;
   const nir_op op = nir_scalar_alu_op(cond);
   if (op != nir_op_ieq && op != nir_op_ine)
      return false;
   for (unsigned i = 0; i < 2; ++i) {
      nir_scalar zero = nir_scalar_chase_movs(nir_scalar_chase_alu_src(cond, i));
      if (nir_scalar_is_const(zero) && nir_scalar_as_uint(zero) == 0) {
         *value = nir_scalar_chase_movs(nir_scalar_chase_alu_src(cond, 1 - i));
         *nonzero = (op == nir_op_ine) != invert;
         return true;
      }
   }
   return false;
}

static nir_phi_instr *
agx_win32_if_phi(nir_scalar s, nir_if **nif)
{
   nir_instr *instr = nir_def_instr(s.def);
   if (instr->type != nir_instr_type_phi)
      return NULL;
   nir_cf_node *prev = nir_cf_node_prev(&instr->block->cf_node);
   if (!prev || prev->type != nir_cf_node_if)
      return NULL;
   *nif = nir_cf_node_as_if(prev);
   return nir_instr_as_phi(instr);
}

static nir_scalar
agx_win32_if_phi_src(nir_phi_instr *phi, nir_if *nif, unsigned comp, bool then_side)
{
   nir_block *pred = then_side ? nir_if_last_then_block(nif) : nir_if_last_else_block(nif);
   nir_foreach_phi_src(src, phi) {
      if (src->pred == pred)
         return nir_scalar_chase_movs(nir_get_scalar(src->src.ssa, comp));
   }
   return (nir_scalar){0};
}

static nir_loop *
agx_win32_parent_loop(nir_cf_node *node)
{
   for (node = node->parent; node; node = node->parent) {
      if (node->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(node);
   }
   return NULL;
}

static nir_intrinsic_instr *
agx_win32_plain_load(nir_scalar s)
{
   nir_instr *instr = nir_def_instr(s.def);
   if (instr->type != nir_instr_type_intrinsic)
      return NULL;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_load_global &&
       intr->intrinsic != nir_intrinsic_load_global_constant)
      return NULL;
   return (nir_intrinsic_access(intr) & (ACCESS_VOLATILE | ACCESS_COHERENT)) ? NULL : intr;
}

/* No instruction from block first to block last (source order) can change
 * memory or order it. Both are in the same innermost loop and the first load's
 * phi dominates the second load, so no other block runs between them. */
static bool
agx_win32_memory_quiet(nir_function_impl *impl, unsigned first, unsigned last)
{
   nir_foreach_block(block, impl) {
      if (block->index < first || block->index > last)
         continue;
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_call)
            return false;
         if (instr->type == nir_instr_type_intrinsic &&
             !(nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].flags &
               NIR_INTRINSIC_CAN_ELIMINATE))
            return false;
      }
   }
   return true;
}

/* At v's definition v equals merged = phi(if (C) load, else anything): v is
 * the same load, read again on the side of a later if (C). */
static bool
agx_win32_reread(nir_function_impl *impl, nir_scalar v, nir_scalar merged)
{
   if (nir_scalar_equal(v, merged))
      return true;
   nir_if *first;
   nir_phi_instr *phi = agx_win32_if_phi(merged, &first);
   nir_intrinsic_instr *again = agx_win32_plain_load(v);
   if (!phi || !again)
      return false;
   nir_block *block = again->instr.block;
   if (agx_win32_parent_loop(&block->cf_node) != agx_win32_parent_loop(&first->cf_node))
      return false;
   for (nir_cf_node *node = &block->cf_node; node->parent; node = node->parent) {
      if (node->parent->type != nir_cf_node_if)
         continue;
      nir_if *guard = nir_cf_node_as_if(node->parent);
      if (guard->condition.ssa != first->condition.ssa)
         continue;
      bool in_then = false;
      foreach_list_typed(nir_cf_node, n, node, &guard->then_list)
         in_then |= n == node;
      nir_scalar once = agx_win32_if_phi_src(phi, first, merged.comp, in_then);
      nir_intrinsic_instr *load = once.def ? agx_win32_plain_load(once) : NULL;
      return load && load->intrinsic == again->intrinsic && once.comp == v.comp &&
             load->def.num_components == again->def.num_components &&
             load->def.bit_size == again->def.bit_size &&
             agx_win32_same_value(nir_get_scalar(load->src[0].ssa, 0),
                                  nir_get_scalar(again->src[0].ssa, 0), 12) &&
             agx_win32_memory_quiet(impl, load->instr.block->index, block->index);
   }
   return false;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-known-select calls it. */
bool agx_win32_known_select(nir_shader *nir);
bool
agx_win32_known_select(nir_shader *nir)
{
   bool progress = false;
   if (!agx_win32_known_select_enabled())
      return false;
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_metadata_require(impl, nir_metadata_block_index);
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;
            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op != nir_op_bcsel || alu->def.num_components != 1)
               continue;
            nir_scalar sel = nir_get_scalar(&alu->def, 0), v, merged;
            bool nonzero, taken;
            if (!agx_win32_zero_test(nir_scalar_chase_alu_src(sel, 0), &v, &nonzero))
               continue;
            for (unsigned arm = 1; arm <= 2; ++arm) {
               /* src[arm] is the phi, chosen when the condition is arm == 1 */
               nir_scalar kept = nir_scalar_chase_movs(nir_scalar_chase_alu_src(sel, arm));
               nir_scalar other = nir_scalar_chase_movs(nir_scalar_chase_alu_src(sel, 3 - arm));
               nir_if *nif;
               nir_phi_instr *phi = agx_win32_if_phi(kept, &nif);
               if (!phi || !agx_win32_zero_test(nir_get_scalar(nif->condition.ssa, 0), &merged, &taken) ||
                   agx_win32_parent_loop(&nif->cf_node) != agx_win32_parent_loop(&block->cf_node) ||
                   !agx_win32_reread(impl, v, merged))
                  continue;
               /* other is chosen when v is nonzero (other_nonzero) or zero;
                * the earlier if then took this side */
               const bool other_nonzero = nonzero == (arm == 2);
               nir_scalar was = agx_win32_if_phi_src(phi, nif, kept.comp, taken == other_nonzero);
               if (!was.def || !nir_scalar_equal(was, other))
                  continue;
               nir_builder b = nir_builder_at(nir_before_instr(instr));
               nir_def_rewrite_uses(&alu->def, nir_mov_scalar(&b, kept));
               nir_instr_remove(instr);
               changed = true;
               break;
            }
         }
      }
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''


# EARLY-BREAK: leave a loop at the test that decides it. A chain of early-out
# tests inlined into a loop (`if (!inside(p0)) return false; if (!inside(p1)) ...`)
# reaches NIR as nested ifs that build one bool, `false` in every else, and one
# `if (!bool) break` behind them. The backend then runs an else, a constant and
# a pop per test, and every invocation that failed a test waits for the end of
# the nest. When the empty side of an if makes the break behind it certain, this
# pass breaks right there and puts the other side in line; the next test of the
# nest then stands in front of the same break, so one walk unrolls the chain.
# The hot loop of GravityMark's traversal (7aa43c6c) has ten such ifs.
# Which invocations run which instruction does not change, only arithmetic
# behind the nest is no longer run by the ones that leave. On by default since
# EXP3257 (-0.081 ms per frame); APPLE_AGX_EARLY_BREAK=0 (exactly "0", read once)
# turns it off.
EARLY_BREAK = r"""/* EARLY-BREAK (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_early_break_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_EARLY_BREAK");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* The value of s in block merge when it was entered from pred, if constant */
static bool
agx_win32_const_from(nir_scalar s, nir_block *merge, nir_block *pred, unsigned depth, uint64_t *value)
{
   s = nir_scalar_chase_movs(s);
   if (nir_scalar_is_const(s)) {
      *value = nir_scalar_as_uint(s);
      return true;
   }
   nir_instr *instr = nir_def_instr(s.def);
   if (instr->block != merge || !depth)
      return false;
   if (instr->type == nir_instr_type_phi) {
      nir_foreach_phi_src(src, nir_instr_as_phi(instr)) {
         nir_scalar from = nir_scalar_chase_movs(nir_get_scalar(src->src.ssa, s.comp));
         if (src->pred == pred && nir_scalar_is_const(from)) {
            *value = nir_scalar_as_uint(from);
            return true;
         }
      }
      return false;
   }
   if (!nir_scalar_is_alu(s))
      return false;
   uint64_t a, b;
   const nir_op op = nir_scalar_alu_op(s);
   if (op == nir_op_inot && s.def->bit_size == 1) {
      if (!agx_win32_const_from(nir_scalar_chase_alu_src(s, 0), merge, pred, depth - 1, &a))
         return false;
      *value = !a;
      return true;
   }
   if ((op == nir_op_ieq || op == nir_op_ine) &&
       agx_win32_const_from(nir_scalar_chase_alu_src(s, 0), merge, pred, depth - 1, &a) &&
       agx_win32_const_from(nir_scalar_chase_alu_src(s, 1), merge, pred, depth - 1, &b)) {
      *value = (a == b) == (op == nir_op_ieq);
      return true;
   }
   return false;
}

/* The block of `if (c) { break; } else { }`, or NULL */
static nir_block *
agx_win32_only_break(nir_if *nif)
{
   nir_block *then_block = nir_if_first_then_block(nif), *else_block = nir_if_first_else_block(nif);
   if (then_block != nir_if_last_then_block(nif) || else_block != nir_if_last_else_block(nif) ||
       !exec_list_is_empty(&else_block->instr_list))
      return NULL;
   nir_instr *last = nir_block_last_instr(then_block);
   return last && last == nir_block_first_instr(then_block) && last->type == nir_instr_type_jump &&
                nir_instr_as_jump(last)->type == nir_jump_break
             ? then_block : NULL;
}

/* The new break asks the opposite question; a NaN must keep its answer, so the
 * comparisons may not be turned into their complement */
static void
agx_win32_keep_nan(nir_scalar s, unsigned depth)
{
   s = nir_scalar_chase_movs(s);
   if (!nir_scalar_is_alu(s) || !depth)
      return;
   nir_alu_instr *alu = nir_def_as_alu(s.def);
   if (alu->op == nir_op_flt || alu->op == nir_op_fge) {
      alu->fp_math_ctrl |= nir_fp_preserve_nan;
   } else if (alu->op == nir_op_inot || alu->op == nir_op_iand || alu->op == nir_op_ior ||
              alu->op == nir_op_ixor) {
      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i)
         agx_win32_keep_nan(nir_scalar_chase_alu_src(s, i), depth - 1);
   }
}

/* Nothing in the block but constants */
static bool
agx_win32_only_constants(nir_block *block)
{
   nir_foreach_instr(instr, block) {
      if (instr->type != nir_instr_type_load_const && instr->type != nir_instr_type_undef)
         return false;
   }
   return true;
}

static bool
agx_win32_early_break_if(nir_if *nif)
{
   nir_block *merge = nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node));
   nir_cf_node *next = nir_cf_node_next(&merge->cf_node);
   if (!next || next->type != nir_cf_node_if)
      return false;
   nir_if *leave = nir_cf_node_as_if(next);
   nir_block *old_break = agx_win32_only_break(leave);
   if (!old_break)
      return false;
   nir_block *exit = old_break->successors[0];

   /* The invocations that leave no longer run merge: only arithmetic there,
    * none of it read outside the loop except a phi by the exit's phis */
   nir_foreach_instr(instr, merge) {
      if (instr->type != nir_instr_type_phi && instr->type != nir_instr_type_alu &&
          instr->type != nir_instr_type_load_const && instr->type != nir_instr_type_undef)
         return false;
   }

   for (unsigned side = 0; side < 2; ++side) {
      /* side 0: the else does nothing and leaves; 1: the then */
      nir_block *empty = side ? nir_if_first_then_block(nif) : nir_if_first_else_block(nif);
      nir_block *empty_last = side ? nir_if_last_then_block(nif) : nir_if_last_else_block(nif);
      nir_block *body_last = side ? nir_if_last_else_block(nif) : nir_if_last_then_block(nif);
      struct exec_list *body = side ? &nif->else_list : &nif->then_list;
      uint64_t leaves;
      if (empty != empty_last || !agx_win32_only_constants(empty) || nir_block_ends_in_jump(body_last) ||
          !agx_win32_const_from(nir_get_scalar(leave->condition.ssa, 0), merge, empty, 8, &leaves) || !leaves)
         continue;

      nir_loop *loop = agx_win32_parent_loop(&nif->cf_node);
      nir_foreach_instr(instr, merge) {
         nir_def *def = nir_instr_def(instr);
         nir_foreach_use_including_if(use, def) {
            nir_cf_node *node = nir_src_is_if(use) ? &nir_src_use_if(use)->cf_node
                                                   : &nir_src_use_instr(use)->block->cf_node;
            bool inside = false;
            for (nir_cf_node *n = node->parent; n; n = n->parent)
               inside |= n == &loop->cf_node;
            /* the exit's phi for the old break may read a phi of merge */
            if (!inside && !(instr->type == nir_instr_type_phi && !nir_src_is_if(use) &&
                             nir_src_use_instr(use)->type == nir_instr_type_phi &&
                             nir_src_use_instr(use)->block == exit &&
                             list_entry(use, nir_phi_src, src)->pred == old_break))
               return false;
         }
      }

      nir_foreach_instr_safe(instr, empty)
         nir_instr_move(nir_before_cf_node(&nif->cf_node), instr);
      nir_builder b = nir_builder_at(nir_before_cf_node(&nif->cf_node));
      agx_win32_keep_nan(nir_get_scalar(nif->condition.ssa, 0), 8);
      nir_def *cond = side ? nif->condition.ssa : nir_inot(&b, nif->condition.ssa);
      nir_if *early = nir_push_if(&b, cond);
      nir_block *new_break = nir_if_first_then_block(early);
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, early);

      /* what the exit read from the old break, as the empty side had it */
      nir_foreach_phi(phi, exit) {
         nir_def *value = NULL;
         nir_foreach_phi_src(src, phi) {
            if (src->pred == old_break)
               value = src->src.ssa;
         }
         if (nir_def_block(value) == merge) {
            nir_phi_instr *merged = nir_instr_as_phi(nir_def_instr(value));
            value = NULL;
            nir_foreach_phi_src(src, merged) {
               if (src->pred == empty)
                  value = src->src.ssa;
            }
         }
         nir_phi_src *src = nir_phi_instr_add_src(phi, new_break, value);
         list_addtail(&src->src.use_link, &value->uses); /* phi is already inserted */
      }
      nir_foreach_phi_safe(phi, merge) {
         nir_def *value = NULL;
         nir_foreach_phi_src(src, phi) {
            if (src->pred == body_last)
               value = src->src.ssa;
         }
         nir_def_rewrite_uses(&phi->def, value);
         nir_instr_remove(&phi->instr);
      }

      agx_win32_keep_nan(nir_get_scalar(leave->condition.ssa, 0), 8);

      nir_cf_list in_line;
      nir_cf_extract(&in_line, nir_before_cf_list(body), nir_after_cf_list(body));
      nir_cf_reinsert(&in_line, nir_before_cf_node(&nif->cf_node));
      nir_cf_node_remove(&nif->cf_node);
      return true;
   }
   return false;
}

static bool
agx_win32_early_break_list(struct exec_list *list)
{
   bool progress = false, again;
   do {
      again = false;
      foreach_list_typed(nir_cf_node, node, node, list) {
         if (node->type == nir_cf_node_loop) {
            progress |= agx_win32_early_break_list(&nir_cf_node_as_loop(node)->body);
         } else if (node->type == nir_cf_node_if) {
            nir_if *nif = nir_cf_node_as_if(node);
            if (agx_win32_parent_loop(node) && agx_win32_early_break_if(nif)) {
               progress = again = true;
               break; /* the list changed */
            }
            progress |= agx_win32_early_break_list(&nif->then_list);
            progress |= agx_win32_early_break_list(&nif->else_list);
         }
      }
   } while (again);
   return progress;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-early-break calls it. */
bool agx_win32_early_break(nir_shader *nir);
bool
agx_win32_early_break(nir_shader *nir)
{
   if (!agx_win32_early_break_enabled())
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      const bool changed = agx_win32_early_break_list(&impl->body);
      progress |= nir_progress(changed, impl, nir_metadata_none);
   }
   return progress;
}

"""


# NEST-IF: `if (a) { T; p = x; } else { p = false; } if (p) { R }`, the form a
# chain of early-out tests has after inlining, runs an else, a constant and a
# pop per test and then asks p again. When the empty side settles the second if,
# R goes to the end of T: `if (a) { T; if (x) { R } }`, as Apple's compiler has
# it (14 plane tests in GravityMark's 97efffb3 and b1db88bf). The second if then
# stands behind the next test of the chain, so the walk nests all of them. The
# same invocations run R together, before and after. Compute only.
# APPLE_AGX_NEST_IF=1 (exactly, read once) turns it on; default off.
NEST_IF = r"""
/* NEST-IF (native-asahi-latency-schedule.py) */
static bool
agx_win32_nest_if_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_NEST_IF");
      on = !env || env[0] != '0' || env[1]; /* on unless exactly "0" */
   }
   return on;
}

/* ifs moved in the last compile of this thread; receipt measure-d3d12-nest-if */
static thread_local uint32_t agx_win32_nest_count;
uint32_t agx_win32_nest_end(void);
uint32_t
agx_win32_nest_end(void)
{
   const uint32_t count = agx_win32_nest_count;
   agx_win32_nest_count = 0;
   return count;
}

static bool
agx_win32_node_inside(nir_cf_node *node, nir_cf_node *parent)
{
   for (; node; node = node->parent) {
      if (node == parent)
         return true;
   }
   return false;
}

/* def as it was when merge was entered from pred */
static nir_def *
agx_win32_value_from(nir_def *def, nir_block *merge, nir_block *pred)
{
   if (nir_def_block(def) != merge || nir_def_instr_type(def) != nir_instr_type_phi)
      return def;
   nir_foreach_phi_src(src, nir_def_as_phi(def)) {
      if (src->pred == pred)
         return src->src.ssa;
   }
   UNREACHABLE("phi without its predecessor");
}

static bool
agx_win32_nest_one(nir_function_impl *impl, nir_if *nif)
{
   nir_block *merge = nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node));
   nir_cf_node *node = nir_cf_node_next(&merge->cf_node);
   if (!node || node->type != nir_cf_node_if)
      return false;
   nir_if *second = nir_cf_node_as_if(node);
   nir_block *behind = nir_cf_node_as_block(nir_cf_node_next(node));

   for (unsigned side = 0; side < 2; ++side) {
      /* side 0: the else is empty; 1: the then */
      nir_block *empty = side ? nir_if_first_then_block(nif) : nir_if_first_else_block(nif);
      nir_block *empty_last = side ? nir_if_last_then_block(nif) : nir_if_last_else_block(nif);
      nir_block *body_last = side ? nir_if_last_else_block(nif) : nir_if_last_then_block(nif);
      struct exec_list *body = side ? &nif->else_list : &nif->then_list;
      uint64_t taken;
      if (empty != empty_last || !agx_win32_only_constants(empty) || nir_block_ends_in_jump(body_last) ||
          !agx_win32_const_from(nir_get_scalar(second->condition.ssa, 0), merge, empty, 8, &taken))
         continue;
      /* where the empty side goes there must be nothing to do */
      nir_block *idle = taken ? nir_if_first_then_block(second) : nir_if_first_else_block(second);
      if (idle != (taken ? nir_if_last_then_block(second) : nir_if_last_else_block(second)) ||
          !agx_win32_only_constants(idle))
         continue;
      nir_foreach_block_in_cf_node(block, node) {
         nir_instr *last = nir_block_last_instr(block);
         if (last && last->type == nir_instr_type_jump) {
            nir_cf_node *loop = &block->cf_node;
            while (loop && loop->type != nir_cf_node_loop)
               loop = loop->parent;
            if (!loop || !agx_win32_node_inside(loop, node) || nir_instr_as_jump(last)->type > nir_jump_continue ||
                nir_instr_as_jump(last)->type < nir_jump_break)
               return false; /* leaves the second if */
         }
      }
      /* merge moves with the second if: arithmetic only, for its use only */
      nir_foreach_instr(instr, merge) {
         if (instr->type == nir_instr_type_phi)
            continue;
         if (instr->type != nir_instr_type_alu && instr->type != nir_instr_type_load_const &&
             instr->type != nir_instr_type_undef)
            return false;
         nir_foreach_use_including_if(use, nir_instr_def(instr)) {
            nir_cf_node *at = nir_src_is_if(use) ? &nir_src_use_if(use)->cf_node
                                                 : &nir_src_use_instr(use)->block->cf_node;
            if (!agx_win32_node_inside(at, node) &&
                (nir_src_is_if(use) || nir_src_use_instr(use)->block != merge ||
                 nir_src_use_instr(use)->type == nir_instr_type_phi))
               return false;
         }
      }

      /* what is read behind the second if: {value in its then, in its else,
       * on the empty side} */
      nir_builder b = nir_builder_at(nir_before_impl(impl));
      struct { nir_def *hold, *sides[2], *none; } out[32];
      unsigned count = 0;
      if (exec_list_length(&behind->instr_list) > 0) {
         nir_foreach_phi(phi, behind)
            ++count;
      }
      if (count > ARRAY_SIZE(out))
         return false;
      count = 0;
      nir_foreach_phi_safe(phi, behind) {
         nir_foreach_phi_src(src, phi) {
            const bool other = src->pred == nir_if_last_else_block(second);
            out[count].sides[other] = agx_win32_value_from(src->src.ssa, merge, body_last);
            if (src->pred == idle)
               out[count].none = agx_win32_value_from(src->src.ssa, merge, empty);
         }
         out[count].hold = nir_undef(&b, phi->def.num_components, phi->def.bit_size);
         nir_def_rewrite_uses(&phi->def, out[count++].hold);
         nir_instr_remove(&phi->instr);
      }
      /* constants of the idle side are read from both sides now */
      nir_foreach_instr_safe(instr, idle)
         nir_instr_move(nir_before_cf_node(&nif->cf_node), instr);

      nir_foreach_phi(phi, merge) {
         nir_def *value = agx_win32_value_from(&phi->def, merge, body_last);
         nir_foreach_use_including_if_safe(use, &phi->def) {
            nir_cf_node *at = nir_src_is_if(use) ? &nir_src_use_if(use)->cf_node
                                                 : &nir_src_use_instr(use)->block->cf_node;
            if (agx_win32_node_inside(at, node) ||
                (!nir_src_is_if(use) && nir_src_use_instr(use)->block == merge &&
                 nir_src_use_instr(use)->type != nir_instr_type_phi))
               nir_src_rewrite(use, value);
         }
      }
      nir_foreach_instr_safe(instr, merge) {
         if (instr->type != nir_instr_type_phi)
            nir_instr_move(nir_after_cf_list(body), instr);
      }
      /* a NaN must keep its answer when the condition is folded into the test */
      agx_win32_keep_nan(nir_get_scalar(second->condition.ssa, 0), 8);

      nir_cf_list moved;
      nir_cf_extract(&moved, nir_before_cf_node(node), nir_after_cf_node(node));
      nir_cf_reinsert(&moved, nir_after_cf_list(body));
      for (unsigned i = 0; i < count; ++i) {
         b.cursor = nir_after_cf_list(body);
         nir_def *inner = nir_if_phi(&b, out[i].sides[0], out[i].sides[1]);
         b.cursor = nir_after_phis(nir_cf_node_as_block(nir_cf_node_next(&nif->cf_node)));
         nir_def *outer = side ? nir_if_phi(&b, out[i].none, inner) : nir_if_phi(&b, inner, out[i].none);
         nir_def_rewrite_uses(out[i].hold, outer);
         nir_instr_remove(nir_def_instr(out[i].hold));
      }
      ++agx_win32_nest_count;
      return true;
   }
   return false;
}

static bool
agx_win32_nest_list(nir_function_impl *impl, struct exec_list *list)
{
   bool progress = false, again;
   do {
      again = false;
      foreach_list_typed(nir_cf_node, node, node, list) {
         if (node->type == nir_cf_node_loop) {
            progress |= agx_win32_nest_list(impl, &nir_cf_node_as_loop(node)->body);
         } else if (node->type == nir_cf_node_if) {
            nir_if *nif = nir_cf_node_as_if(node);
            if (agx_win32_nest_one(impl, nif)) {
               progress = again = true;
               break; /* the list changed */
            }
            progress |= agx_win32_nest_list(impl, &nif->then_list);
            progress |= agx_win32_nest_list(impl, &nif->else_list);
         }
      }
   } while (again);
   return progress;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-nest-if calls it. */
bool agx_win32_nest_if(nir_shader *nir);
bool
agx_win32_nest_if(nir_shader *nir)
{
   agx_win32_nest_count = 0;
   if (!agx_win32_nest_if_enabled() || nir->info.stage != MESA_SHADER_COMPUTE)
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      const bool changed = agx_win32_nest_list(impl, &impl->body);
      progress |= nir_progress(changed, impl, nir_metadata_none);
   }
   return progress;
}
"""


# STORE-DIRECT: the allocator builds the vector of a device store in fresh
# registers with one mov per component, also when the values already stand side
# by side: r4..r7 are copied to r16..r19 and r16..r19 are stored (8 of the 9
# four-word stores of GravityMark's 97efffb3). The store names r4..r7 instead
# and the copies go. After register allocation and before the waits, the jumps
# and the last-use marks are made, so all three are derived from the new code.
# Compute only. APPLE_AGX_STORE_DIRECT=1 (exactly, read once) turns it on;
# default off.
STORE_DIRECT = r"""
/* STORE-DIRECT (native-asahi-latency-schedule.py) */
static bool
agx_win32_store_direct_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_STORE_DIRECT");
      on = !env || env[0] != '0' || env[1]; /* on unless exactly "0" */
   }
   return on;
}

/* One kernel is compiled several times and one result is kept: the moves
 * removed, by the code they were removed from. Receipt
 * measure-d3d12-store-direct */
static thread_local struct {
   uint32_t fnv, bytes, moves;
} agx_win32_sd_compiles[128];
static thread_local unsigned agx_win32_sd_count;
static thread_local uint32_t agx_win32_sd_kept;

uint32_t agx_win32_store_direct_end(void);
uint32_t
agx_win32_store_direct_end(void)
{
   const uint32_t moves = agx_win32_sd_kept;
   agx_win32_sd_kept = 0;
   return moves;
}

static uint32_t
agx_win32_sd_fnv(const uint8_t *data, size_t bytes)
{
   uint32_t fnv = 2166136261u;
   for (size_t i = 0; i < bytes; ++i)
      fnv = (fnv ^ data[i]) * 16777619u;
   return fnv;
}

static void
agx_win32_sd_record(const uint8_t *code, size_t bytes, unsigned moves)
{
   if (!moves)
      return;
   const unsigned i = agx_win32_sd_count++ % ARRAY_SIZE(agx_win32_sd_compiles);
   agx_win32_sd_compiles[i].fnv = agx_win32_sd_fnv(code, bytes);
   agx_win32_sd_compiles[i].bytes = (uint32_t)bytes;
   agx_win32_sd_compiles[i].moves = moves;
}

/* out is the result that is kept */
static void
agx_win32_sd_keep(const struct agx_shader_part *out)
{
   const unsigned n = MIN2(agx_win32_sd_count, ARRAY_SIZE(agx_win32_sd_compiles));
   agx_win32_sd_kept = 0;
   agx_win32_sd_count = 0;
   if (!n || !out->binary)
      return;
   const uint32_t fnv =
      agx_win32_sd_fnv((const uint8_t *)out->binary + out->info.main_offset, out->info.main_size);
   for (unsigned i = 0; i < n; ++i) {
      if (agx_win32_sd_compiles[i].fnv == fnv && agx_win32_sd_compiles[i].bytes == out->info.main_size)
         agx_win32_sd_kept = agx_win32_sd_compiles[i].moves;
   }
}

static bool
agx_win32_sd_gpr(agx_index i)
{
   return i.type == AGX_INDEX_REGISTER && !i.memory;
}

static bool
agx_win32_sd_overlap(agx_index i, unsigned first, unsigned n)
{
   return agx_win32_sd_gpr(i) && i.value < first + n && first < i.value + agx_index_size_16(i);
}

/* live: before I, from after I. A swap reads both of its registers. */
static void
agx_win32_sd_step(BITSET_WORD *live, const agx_instr *I)
{
   agx_foreach_dest(I, d) {
      if (agx_win32_sd_gpr(I->dest[d]))
         BITSET_CLEAR_COUNT(live, I->dest[d].value, agx_index_size_16(I->dest[d]));
   }
   agx_foreach_src(I, s) {
      if (agx_win32_sd_gpr(I->src[s]))
         BITSET_SET_COUNT(live, I->src[s].value, agx_index_size_16(I->src[s]));
   }
}

/* Registers that may be read later, over every edge: the successors, and the
 * block laid out next, into which the lanes that are off run (the else behind
 * a then has no edge from it). */
static void
agx_win32_sd_liveness(agx_context *ctx)
{
   bool changed;
   agx_foreach_block(ctx, block) {
      BITSET_ZERO(block->reg_live_in);
      BITSET_ZERO(block->reg_live_out);
   }
   do {
      changed = false;
      agx_block *next = NULL;
      agx_foreach_block_rev(ctx, block) {
         BITSET_DECLARE(live, AGX_NUM_REGS) = {0};
         agx_foreach_successor(block, succ)
            BITSET_OR(live, live, succ->reg_live_in);
         if (next)
            BITSET_OR(live, live, next->reg_live_in);
         next = block;
         memcpy(block->reg_live_out, live, sizeof(live));
         agx_foreach_instr_in_block_rev(block, I)
            agx_win32_sd_step(live, I);
         if (memcmp(block->reg_live_in, live, sizeof(live))) {
            memcpy(block->reg_live_in, live, sizeof(live));
            changed = true;
         }
      }
   } while (changed);
}

/* The moves removed for one store, 0 when it stays as it is */
static unsigned
agx_win32_sd_one(agx_block *block, agx_instr *store)
{
   const agx_index value = store->src[0];
   const unsigned n = agx_index_size_16(value), first = value.value;
   if (!agx_win32_sd_gpr(value) || value.size != AGX_SIZE_32 || agx_channels(value) < 2 || n > 8 || first < 2)
      return 0;
   for (unsigned s = 1; s < store->nr_srcs; ++s) {
      if (agx_win32_sd_overlap(store->src[s], first, n))
         return 0;
   }

   /* Upwards in the block: where every half register comes from. written: what
    * changes between the instruction and the store. */
   BITSET_DECLARE(written, AGX_NUM_REGS) = {0};
   int from[8];
   agx_instr *moves[8];
   unsigned nr_moves = 0, left = n;
   memset(from, -1, sizeof(from));
   for (struct list_head *at = store->link.prev; left; at = at->prev) {
      if (at == &block->instructions)
         return 0;
      agx_instr *I = list_entry(at, agx_instr, link);
      /* the same lanes must run the moves and the store */
      if (agx_opcodes_info[I->op].immediates & (AGX_IMMEDIATE_NEST | AGX_IMMEDIATE_TARGET))
         return 0;
      /* somebody else reads a copy */
      agx_foreach_src(I, s) {
         for (unsigned k = 0; k < n; ++k) {
            if (from[k] < 0 && agx_win32_sd_overlap(I->src[s], first + k, 1))
               return 0;
         }
      }
      if (I->op == AGX_OPCODE_SWAP) {
         agx_foreach_src(I, s) {
            if (agx_win32_sd_overlap(I->src[s], first, n))
               return 0;
            if (agx_win32_sd_gpr(I->src[s]))
               BITSET_SET_COUNT(written, I->src[s].value, agx_index_size_16(I->src[s]));
         }
         continue;
      }
      bool into = false;
      agx_foreach_dest(I, d)
         into |= agx_win32_sd_overlap(I->dest[d], first, n);
      if (into) {
         const agx_index to = I->dest[0], source = I->src[0];
         const unsigned width = agx_index_size_16(to);
         if (I->op != AGX_OPCODE_MOV || to.value < first || to.value + width > first + n ||
             !agx_win32_sd_gpr(source) || source.abs || source.neg || source.value < 2 ||
             agx_index_size_16(source) != width || BITSET_TEST_COUNT(written, source.value, width))
            return 0;
         for (unsigned k = 0; k < width; ++k) {
            if (from[to.value - first + k] >= 0)
               return 0;
            from[to.value - first + k] = source.value + k;
         }
         moves[nr_moves++] = I;
         left -= width;
      }
      agx_foreach_dest(I, d) {
         if (agx_win32_sd_gpr(I->dest[d]))
            BITSET_SET_COUNT(written, I->dest[d].value, agx_index_size_16(I->dest[d]));
      }
   }

   /* side by side, and aligned the way the allocator aligns such a vector */
   for (unsigned k = 0; k < n; ++k) {
      if (from[k] != from[0] + (int)k)
         return 0;
   }
   if (from[0] % (n <= 4 ? 4 : 8))
      return 0;

   /* nobody reads the copies behind the store */
   BITSET_DECLARE(live, AGX_NUM_REGS);
   memcpy(live, block->reg_live_out, sizeof(live));
   agx_foreach_instr_in_block_rev(block, I) {
      if (I == store)
         break;
      agx_win32_sd_step(live, I);
   }
   if (BITSET_TEST_COUNT(live, first, n))
      return 0;

   store->src[0].value = from[0];
   for (unsigned i = 0; i < nr_moves; ++i)
      agx_remove_instruction(moves[i]);
   return nr_moves;
}

/* Not static: tests/agx_store_direct_selftest.c calls it. */
unsigned agx_win32_store_direct(agx_context *ctx);
unsigned
agx_win32_store_direct(agx_context *ctx)
{
   if (!agx_win32_store_direct_enabled() || ctx->stage != MESA_SHADER_COMPUTE || ctx->is_preamble)
      return 0;
   unsigned moves = 0;
   agx_win32_sd_liveness(ctx);
   agx_foreach_block(ctx, block) {
      agx_foreach_instr_in_block(block, I) {
         const unsigned removed = I->op == AGX_OPCODE_DEVICE_STORE ? agx_win32_sd_one(block, I) : 0;
         /* the originals live longer now */
         if (removed)
            agx_win32_sd_liveness(ctx);
         moves += removed;
      }
   }
   return moves;
}
"""


# PARTIAL-UNROLL: the atmosphere of GravityMark's planet shader is a loop of 24
# equal steps, each with one texture read that does not depend on the step
# before. Every pixel waits 24 times for one texel, and pays the loop control 24
# times. nir_opt_loop_unroll only unrolls a loop completely, and this one is too
# long for that. This pass puts up to four steps into one trip when the number
# of trips is a known multiple: the steps run in the same order with the same
# operations, only exit tests that are known to be false go. Their texture reads
# can then be in flight together. The shader is compiled with and without it;
# the result is kept only if it needs no more registers, spills or scratch and
# keeps the threads. On by default since EXP3260;
# APPLE_AGX_PARTIAL_UNROLL=0 (exactly "0", read once) turns it off.
PARTIAL_UNROLL = r"""#include "compiler/nir/nir_constant_expressions.h"

/* PARTIAL-UNROLL (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_partial_unroll_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_PARTIAL_UNROLL");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

#define AGX_WIN32_UNROLL_TRIPS  1024
#define AGX_WIN32_UNROLL_INSTRS 384

/* steps per trip for the running compile (0: the pass does nothing), and the
 * loops it changed */
static thread_local unsigned agx_win32_unroll_copies, agx_win32_unrolled;

/* loop { head; if (cond) break; tail; } without other control flow */
struct agx_win32_counted {
   nir_loop *loop;
   nir_if *leave;
   nir_block *entry, *head, *tail;

   /* the phis that decide cond, and their values in the trip looked at */
   nir_scalar counter[4];
   nir_const_value value[4];
   unsigned nr_counters;
   bool first;

   /* everything cond is computed from */
   nir_def *part[16];
   unsigned nr_parts;
};

static nir_def *
agx_win32_phi_from(nir_phi_instr *phi, nir_block *pred)
{
   nir_foreach_phi_src(src, phi) {
      if (src->pred == pred)
         return src->src.ssa;
   }
   return NULL;
}

/* s in the current trip, if constants decide it. Only operations that the
 * compiler and the GPU compute alike. */
static bool
agx_win32_trip_value(struct agx_win32_counted *l, nir_scalar s, unsigned depth, nir_const_value *out)
{
   if (nir_scalar_is_const(s)) {
      *out = nir_scalar_as_const_value(s);
      return true;
   }
   nir_instr *instr = nir_def_instr(s.def);
   if (!depth || (instr->block != l->head && instr->block != l->tail))
      return false;

   bool known = false;
   for (unsigned i = 0; i < l->nr_parts; ++i)
      known |= l->part[i] == s.def;
   if (!known) {
      if (l->nr_parts == ARRAY_SIZE(l->part))
         return false;
      l->part[l->nr_parts++] = s.def;
   }

   if (instr->type == nir_instr_type_phi) {
      for (unsigned i = 0; i < l->nr_counters; ++i) {
         if (nir_scalar_equal(l->counter[i], s)) {
            *out = l->value[i];
            return true;
         }
      }
      nir_def *start = agx_win32_phi_from(nir_instr_as_phi(instr), l->entry);
      nir_scalar from = start ? nir_scalar_chase_movs(nir_get_scalar(start, s.comp)) : s;
      if (!l->first || l->nr_counters == ARRAY_SIZE(l->counter) || !nir_scalar_is_const(from))
         return false;
      l->counter[l->nr_counters] = s;
      *out = l->value[l->nr_counters++] = nir_scalar_as_const_value(from);
      return true;
   }

   if (instr->type != nir_instr_type_alu || s.def->num_components != 1)
      return false;
   nir_alu_instr *alu = nir_instr_as_alu(instr);
   switch (alu->op) {
   case nir_op_mov:
   case nir_op_iadd:
   case nir_op_isub:
   case nir_op_inot:
   case nir_op_iand:
   case nir_op_ior:
   case nir_op_ieq:
   case nir_op_ine:
   case nir_op_ilt:
   case nir_op_ige:
   case nir_op_ult:
   case nir_op_uge:
      break;
   case nir_op_fadd:
   case nir_op_feq:
   case nir_op_fneu:
   case nir_op_flt:
   case nir_op_fge:
      if (nir_src_bit_size(alu->src[0].src) != 32)
         return false;
      break;
   default:
      return false;
   }
   nir_const_value src[2], *srcs[2] = {&src[0], &src[1]};
   for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i) {
      if (!agx_win32_trip_value(l, nir_get_scalar(alu->src[i].src.ssa, alu->src[i].swizzle[0]), depth - 1, &src[i]))
         return false;
      /* flushed or not: the GPU and nir_eval_const_opcode may differ */
      if (nir_alu_type_get_base_type(nir_op_infos[alu->op].input_types[i]) == nir_type_float &&
          src[i].f32 != 0.0f && !isnormal(src[i].f32))
         return false;
   }
   nir_component_mask_t poison = 0;
   nir_eval_const_opcode(alu->op, out, &poison, 1, nir_src_bit_size(alu->src[0].src), srcs, 0);
   return !poison;
}

/* How often head runs, or 0 if that is not known */
static unsigned
agx_win32_count_trips(struct agx_win32_counted *l)
{
   nir_const_value stop, next[ARRAY_SIZE(l->value)];
   l->first = true;
   for (unsigned trip = 1; trip <= AGX_WIN32_UNROLL_TRIPS; ++trip) {
      if (!agx_win32_trip_value(l, nir_get_scalar(l->leave->condition.ssa, 0), 8, &stop))
         return 0;
      if (stop.b)
         return trip;
      /* nr_counters may grow while the first trip is looked at */
      for (unsigned i = 0; i < l->nr_counters; ++i) {
         nir_def *back = agx_win32_phi_from(nir_def_as_phi(l->counter[i].def), l->tail);
         if (!back || !agx_win32_trip_value(l, nir_get_scalar(back, l->counter[i].comp), 8, &next[i]))
            return 0;
      }
      memcpy(l->value, next, l->nr_counters * sizeof(next[0]));
      l->first = false;
   }
   return 0;
}

static bool
agx_win32_counted_shape(struct agx_win32_counted *l, nir_loop *loop)
{
   if (nir_loop_has_continue_construct(loop))
      return false;
   nir_cf_node *first = &nir_loop_first_block(loop)->cf_node, *second = nir_cf_node_next(first);
   if (!second || second->type != nir_cf_node_if)
      return false;
   l->loop = loop;
   l->leave = nir_cf_node_as_if(second);
   l->entry = nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   l->head = nir_cf_node_as_block(first);
   l->tail = nir_cf_node_as_block(nir_cf_node_next(second));
   nir_instr *last = nir_block_last_instr(l->head);
   return last && last->type != nir_instr_type_phi && l->tail == nir_loop_last_block(loop) && !nir_block_ends_in_jump(l->tail) &&
          nir_block_num_preds(l->head) == 2 && agx_win32_only_break(l->leave);
}

struct agx_win32_step_scan {
   BITSET_WORD *slow; /* defs that wait for memory of this step or an earlier one */
   bool any, changed;
};

static bool
agx_win32_reads_slow(nir_src *src, void *data)
{
   struct agx_win32_step_scan *scan = data;
   scan->any |= BITSET_TEST(scan->slow, src->ssa->index);
   return true;
}

/* A step reads a texture at a place that no earlier read decides, and does
 * nothing but arithmetic and reads. Counts the instructions of a step. */
static bool
agx_win32_steps_independent(nir_function_impl *impl, struct agx_win32_counted *l, unsigned *instrs)
{
   nir_block *blocks[2] = {l->head, l->tail};
   nir_index_ssa_defs(impl);
   struct agx_win32_step_scan scan = {.slow = rzalloc_array(NULL, BITSET_WORD, BITSET_WORDS(impl->ssa_alloc))};
   bool ok = true, independent = false;
   *instrs = 0;
   for (unsigned b = 0; b < 2; ++b) {
      nir_foreach_instr(instr, blocks[b]) {
         switch (instr->type) {
         case nir_instr_type_alu:
         case nir_instr_type_tex:
            ++*instrs;
            break;
         case nir_instr_type_phi:
         case nir_instr_type_load_const:
         case nir_instr_type_undef:
            break;
         case nir_instr_type_intrinsic:
            ++*instrs;
            ok &= nir_intrinsic_can_reorder(nir_instr_as_intrinsic(instr));
            break;
         default:
            ok = false;
         }
      }
   }
   do {
      scan.changed = independent = false;
      for (unsigned b = 0; b < 2; ++b) {
         nir_foreach_instr(instr, blocks[b]) {
            nir_def *def = nir_instr_def(instr);
            scan.any = false;
            nir_foreach_src(instr, agx_win32_reads_slow, &scan);
            if (instr->type == nir_instr_type_tex) {
               independent |= !scan.any;
               scan.any = true;
            }
            if (def && scan.any && !BITSET_TEST(scan.slow, def->index)) {
               BITSET_SET(scan.slow, def->index);
               scan.changed = true;
            }
         }
      }
   } while (scan.changed);
   ralloc_free(scan.slow);
   return ok && independent;
}

/* Only the exit test needs the counter */
static bool
agx_win32_counter_is_private(struct agx_win32_counted *l)
{
   for (unsigned i = 0; i < l->nr_parts; ++i) {
      nir_foreach_use_including_if(use, l->part[i]) {
         if (nir_src_is_if(use)) {
            if (nir_src_use_if(use) != l->leave)
               return false;
            continue;
         }
         nir_def *reader = nir_instr_def(nir_src_use_instr(use));
         bool ours = false;
         for (unsigned p = 0; p < l->nr_parts; ++p)
            ours |= l->part[p] == reader;
         if (!ours)
            return false;
      }
   }
   return true;
}

/* Count the trips of the new loop in an integer; the old counter and its steps
 * then are dead code */
static void
agx_win32_new_counter(struct agx_win32_counted *l, unsigned trips)
{
   nir_builder b = nir_builder_at(nir_after_block(l->entry));
   nir_def *zero = nir_imm_int(&b, 0);
   nir_phi_instr *phi = nir_phi_instr_create(b.shader);
   nir_def_init(&phi->instr, &phi->def, 1, 32);
   b.cursor = nir_after_block(l->head);
   nir_def *next = nir_iadd_imm(&b, &phi->def, 1);
   nir_phi_instr_add_src(phi, l->entry, zero);
   nir_phi_instr_add_src(phi, l->tail, next);
   nir_instr_insert(nir_before_block(l->head), &phi->instr);
   nir_src_rewrite(&l->leave->condition, nir_ieq_imm(&b, next, trips));
}

static nir_def *
agx_win32_copy_of(struct hash_table *copies, nir_def *def)
{
   struct hash_entry *entry = _mesa_hash_table_search(copies, def);
   return entry ? entry->data : def;
}

/* The instructions of the loop become the last step of a trip; the steps
 * before it are copies in front of them. */
static void
agx_win32_unroll_steps(nir_function_impl *impl, struct agx_win32_counted *l, unsigned copies)
{
   void *mem = ralloc_context(NULL);
   struct util_dynarray step, phis, uses;
   util_dynarray_init(&step, mem);
   util_dynarray_init(&phis, mem);
   util_dynarray_init(&uses, mem);
   nir_block *blocks[2] = {l->head, l->tail};
   for (unsigned b = 0; b < 2; ++b) {
      nir_foreach_instr(instr, blocks[b]) {
         if (instr->type == nir_instr_type_phi)
            util_dynarray_append(&phis, nir_instr_as_phi(instr));
         else
            util_dynarray_append(&step, instr);
      }
   }
   /* what reads a phi now belongs to the last step or stands behind the loop */
   util_dynarray_foreach(&phis, nir_phi_instr *, phi) {
      nir_foreach_use_including_if(use, &(*phi)->def)
         util_dynarray_append(&uses, use);
   }

   nir_instr *first = *(nir_instr **)util_dynarray_begin(&step);
   struct hash_table *now = _mesa_pointer_hash_table_create(mem);
   for (unsigned copy = 0; copy < copies; ++copy) {
      struct hash_table *before = now;
      if (copy) {
         now = _mesa_pointer_hash_table_create(mem);
         util_dynarray_foreach(&phis, nir_phi_instr *, phi) {
            nir_def *back = agx_win32_phi_from(*phi, l->tail);
            _mesa_hash_table_insert(now, &(*phi)->def, agx_win32_copy_of(before, back));
         }
      }
      if (copy + 1 < copies) {
         util_dynarray_foreach(&step, nir_instr *, instr)
            nir_instr_insert_before(first, nir_instr_clone_deep(impl->function->shader, *instr, now));
      }
   }
   util_dynarray_foreach(&uses, nir_src *, use)
      nir_src_rewrite(*use, agx_win32_copy_of(now, (*use)->ssa));
   ralloc_free(mem);
}

static bool
agx_win32_partial_unroll_list(nir_function_impl *impl, struct exec_list *list)
{
   bool progress = false;
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_if) {
         progress |= agx_win32_partial_unroll_list(impl, &nir_cf_node_as_if(node)->then_list);
         progress |= agx_win32_partial_unroll_list(impl, &nir_cf_node_as_if(node)->else_list);
      } else if (node->type == nir_cf_node_loop) {
         nir_loop *loop = nir_cf_node_as_loop(node);
         struct agx_win32_counted l = {0};
         unsigned instrs;
         if (!agx_win32_counted_shape(&l, loop)) {
            progress |= agx_win32_partial_unroll_list(impl, &loop->body);
            continue;
         }
         const unsigned trips = agx_win32_count_trips(&l);
         if (!trips || !agx_win32_steps_independent(impl, &l, &instrs))
            continue;
         for (unsigned copies = agx_win32_unroll_copies; copies >= 2; --copies) {
            if (trips % copies || trips == copies || copies * instrs > AGX_WIN32_UNROLL_INSTRS)
               continue;
            const bool private_counter = agx_win32_counter_is_private(&l);
            agx_win32_unroll_steps(impl, &l, copies);
            if (private_counter)
               agx_win32_new_counter(&l, trips / copies);
            ++agx_win32_unrolled;
            progress = true;
            break;
         }
      }
   }
   return progress;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-partial-unroll calls it. */
bool agx_win32_partial_unroll(nir_shader *nir, unsigned copies);
bool
agx_win32_partial_unroll(nir_shader *nir, unsigned copies)
{
   if (!agx_win32_partial_unroll_enabled() || !copies)
      return false;
   bool progress = false;
   agx_win32_unroll_copies = copies;
   nir_foreach_function_impl(impl, nir) {
      const bool changed = agx_win32_partial_unroll_list(impl, &impl->body);
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

"""


# NEG-PRODUCT: nir_opt_algebraic moves a negation out of a multiply. A select,
# a minimum, a phi or a texture coordinate cannot take a negated source on this
# GPU, so the negation then costs a move; the multiply takes it for nothing.
# GravityMark's planet shader pays two such moves in each of its 24 atmosphere
# steps. -(a * b) and (-a) * b are the same number, sign of zero included. This
# pass runs after the last algebraic pass. On by default since
# EXP3260; APPLE_AGX_NEG_PRODUCT=0 (exactly "0", read once) turns it off.
NEG_PRODUCT = r"""/* NEG-PRODUCT (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_neg_product_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_NEG_PRODUCT");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* A reader of def that has no negated form of this source */
static bool
agx_win32_needs_plain(nir_def *def)
{
   nir_foreach_use_including_if(use, def) {
      if (nir_src_is_if(use) || nir_src_use_instr(use)->type != nir_instr_type_alu)
         return true;
      nir_alu_instr *alu = nir_instr_as_alu(nir_src_use_instr(use));
      const unsigned i = container_of(use, nir_alu_src, src) - alu->src;
      if (alu->op == nir_op_fmin_agx || alu->op == nir_op_fmax_agx ||
          nir_alu_type_get_base_type(nir_op_infos[alu->op].input_types[i]) != nir_type_float)
         return true;
   }
   return false;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-neg-product calls it. */
bool agx_win32_neg_product(nir_shader *nir);
bool
agx_win32_neg_product(nir_shader *nir)
{
   if (!agx_win32_neg_product_enabled())
      return false;
   bool progress = false;
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;
            nir_alu_instr *neg = nir_instr_as_alu(instr);
            if (neg->op != nir_op_fneg || neg->def.bit_size != 32 || neg->def.num_components != 1)
               continue;
            nir_scalar product = nir_scalar_chase_alu_src(nir_get_scalar(&neg->def, 0), 0);
            if (!nir_scalar_is_alu(product) || nir_scalar_alu_op(product) != nir_op_fmul ||
                product.def->num_components != 1 || !list_is_singular(&product.def->uses) ||
                !agx_win32_needs_plain(&neg->def))
               continue;
            nir_alu_instr *mul = nir_def_as_alu(product.def);
            const unsigned i = nir_src_is_const(mul->src[0].src) ? 1 : 0;
            nir_builder b = nir_builder_at(nir_before_instr(&mul->instr));
            nir_def *factor = nir_fneg(&b, nir_mov_scalar(&b, nir_scalar_chase_alu_src(product, i)));
            nir_alu_src_rewrite_scalar(&mul->src[i], nir_get_scalar(factor, 0));
            nir_def_rewrite_uses(&neg->def, &mul->def);
            nir_instr_remove(&neg->instr);
            changed = true;
         }
      }
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

"""


# REPEAT-BARRIER: of two identical barriers of one block with only address
# arithmetic between them the second orders nothing new. nir_opt_combine_barriers
# joins them only when no instruction at all stands between; GravityMark's sort
# kernel (ba44473b) has such a pair in its innermost loop. On by default;
# APPLE_AGX_REPEAT_BARRIER=0 exactly disables it.
REPEAT_BARRIER = r'''/* REPEAT-BARRIER (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_repeat_barrier_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_REPEAT_BARRIER");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-repeat-barrier calls it. */
bool agx_win32_repeat_barrier(nir_shader *nir);
bool
agx_win32_repeat_barrier(nir_shader *nir)
{
   bool progress = false;
   if (!agx_win32_repeat_barrier_enabled())
      return false;
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_foreach_block(block, impl) {
         nir_intrinsic_instr *prev = NULL;
         nir_foreach_instr_safe(instr, block) {
            if (instr->type == nir_instr_type_alu || instr->type == nir_instr_type_load_const ||
                instr->type == nir_instr_type_undef)
               continue;
            nir_intrinsic_instr *intr =
               instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
            if (!intr || intr->intrinsic != nir_intrinsic_barrier) {
               prev = NULL;
            } else if (prev &&
                       nir_intrinsic_execution_scope(prev) == nir_intrinsic_execution_scope(intr) &&
                       nir_intrinsic_memory_scope(prev) == nir_intrinsic_memory_scope(intr) &&
                       nir_intrinsic_memory_semantics(prev) == nir_intrinsic_memory_semantics(intr) &&
                       nir_intrinsic_memory_modes(prev) == nir_intrinsic_memory_modes(intr)) {
               nir_instr_remove(instr);
               changed = true;
            } else {
               prev = intr;
            }
         }
      }
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''


# FLUSH-ONCE: agx_nir_lower_fminmax follows every fmin/fmax that may return a
# denormal with fadd(x, -0.0), because the compare-select behind them does not
# flush. In a chain of min/max only the last flush can be seen, and none when
# the value goes only into fadd, fmul or ffma, which flush their inputs (as for
# any loaded value). GravityMark's depth reduction (c5af950a) has 16 such
# instructions of 157, its lighting kernel 54. On by default;
# APPLE_AGX_FLUSH_ONCE=0 exactly disables it.
FLUSH_ONCE = r'''/* FLUSH-ONCE (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_flush_once_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_FLUSH_ONCE");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

/* No use of def can tell a denormal from the zero it flushes to. */
static bool
agx_win32_flush_unseen(nir_def *def, unsigned depth)
{
   if (!depth)
      return false;
   nir_foreach_use_including_if(src, def) {
      if (nir_src_is_if(src) || nir_src_use_instr(src)->type != nir_instr_type_alu)
         return false;
      nir_alu_instr *use = nir_instr_as_alu(nir_src_use_instr(src));
      switch (use->op) {
      case nir_op_fadd:
      case nir_op_fmul:
      case nir_op_ffma:
         if (use->def.bit_size != 32)
            return false;
         break;
      case nir_op_fmin_agx:
      case nir_op_fmax_agx:
      case nir_op_fneg:
      case nir_op_fabs:
      case nir_op_mov:
         if (use->def.bit_size != 32 || !agx_win32_flush_unseen(&use->def, depth - 1))
            return false;
         break;
      default:
         return false;
      }
   }
   return true;
}

/* Not static: tests/dxil_agx_cost_fixture.c --selftest-flush-once calls it. */
bool agx_win32_flush_once(nir_shader *nir);
bool
agx_win32_flush_once(nir_shader *nir)
{
   bool progress = false;
   if (!agx_win32_flush_once_enabled())
      return false;
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;
            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op != nir_op_fadd || alu->def.bit_size != 32 || alu->def.num_components != 1)
               continue;
            nir_scalar sum = nir_get_scalar(&alu->def, 0);
            for (unsigned i = 0; i < 2; ++i) {
               nir_scalar zero = nir_scalar_chase_alu_src(sum, i);
               nir_scalar value = nir_scalar_chase_alu_src(sum, 1 - i);
               if (!nir_scalar_is_const(zero) || nir_scalar_as_uint(zero) != 0x80000000u ||
                   !nir_scalar_is_alu(value) || value.def->num_components != 1 ||
                   (nir_scalar_alu_op(value) != nir_op_fmin_agx &&
                    nir_scalar_alu_op(value) != nir_op_fmax_agx) ||
                   !agx_win32_flush_unseen(&alu->def, 12))
                  continue;
               nir_def_replace(&alu->def, value.def);
               changed = true;
               break;
            }
         }
      }
      progress |= nir_progress(changed, impl, nir_metadata_control_flow);
   }
   return progress;
}

'''


# ABS-MINMAX: the compare of fcmpsel takes |x| for free, its two values do not,
# so max(|a|, |b|) cost two extra instructions that only build |a| and |b|.
# Select between a and b instead and take the absolute value of the result,
# which nearly always folds into the reader as a source modifier. GravityMark's
# lighting and planet shaders do this about 25 times each, mostly in loops. The
# result is bit exact: the sign goes in either case, and only float results,
# which hold no denormals, are taken unflushed. On by default;
# APPLE_AGX_ABS_MINMAX=0 exactly disables it.
ABS_MINMAX = r'''/* ABS-MINMAX (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_abs_minmax_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_ABS_MINMAX");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

#define AGX_WIN32_MAGNITUDE_DEPTH 5

static bool
agx_win32_signed_magnitude(nir_scalar s, unsigned depth)
{
   s = nir_scalar_chase_movs(s);
   if (s.def->bit_size != 32 || !depth || !nir_scalar_is_alu(s))
      return false;
   const nir_op op = nir_scalar_alu_op(s);
   if (op == nir_op_fabs) {
      nir_scalar raw = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 0));
      if (!nir_scalar_is_alu(raw))
         return false;
      switch (nir_scalar_alu_op(raw)) {
      case nir_op_fadd:
      case nir_op_fmul:
      case nir_op_ffma:
         return raw.def->bit_size == 32;
      default:
         return false;
      }
   }
   /* An inner min/max that something else reads too would be built twice */
   return (op == nir_op_fmin_agx || op == nir_op_fmax_agx) &&
          (depth == AGX_WIN32_MAGNITUDE_DEPTH || list_is_singular(&s.def->uses)) &&
          agx_win32_signed_magnitude(nir_scalar_chase_alu_src(s, 0), depth - 1) &&
          agx_win32_signed_magnitude(nir_scalar_chase_alu_src(s, 1), depth - 1);
}

/* A value whose magnitude is s (a repeated select is left to agx_opt_cse) */
static agx_index
agx_win32_emit_signed(agx_builder *b, nir_scalar s)
{
   s = nir_scalar_chase_movs(s);
   if (nir_scalar_alu_op(s) == nir_op_fabs) {
      nir_scalar raw = nir_scalar_chase_movs(nir_scalar_chase_alu_src(s, 0));
      return agx_extract_nir_src(b, nir_src_for_ssa(raw.def), raw.comp);
   }
   agx_index x = agx_win32_emit_signed(b, nir_scalar_chase_alu_src(s, 0));
   agx_index y = agx_win32_emit_signed(b, nir_scalar_chase_alu_src(s, 1));
   agx_index pick = agx_temp(b->shader, AGX_SIZE_32);
   agx_fcmpsel_to(b, pick, agx_abs(x), agx_abs(y), x, y,
                  nir_scalar_alu_op(s) == nir_op_fmax_agx ? AGX_FCOND_GTN : AGX_FCOND_LTN);
   return pick;
}

'''


# LOOP-PRODUCT: multiply loop constants together before the loop. The shadow
# filters of GravityMark's planet and lighting shaders scale every sample by a
# radius computed once, 2 * r * rsq(d). nir_opt_reassociate pulls that product
# into the sample loop, because its rank only knows constant, uniform and other
# (its own TODO names loop-invariant code motion), so each sample pays three
# multiplies instead of one. This pass runs right after it: the factors of a
# product in a loop that do not change there are multiplied once in the block
# before the loop, if that frees a register for the product. The same NIR rule as nir_opt_reassociate decides which
# multiplies may be reordered; precise ones never are. On by default;
# APPLE_AGX_LOOP_PRODUCT=0 exactly disables it.
LOOP_PRODUCT = r'''/* LOOP-PRODUCT (native-asahi-latency-schedule.py). Read once. */
static bool
agx_win32_loop_product_enabled(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("APPLE_AGX_LOOP_PRODUCT");
      on = !(env && env[0] == '0' && !env[1]);
   }
   return on;
}

static nir_loop *
agx_win32_loop_of(nir_block *block)
{
   for (nir_cf_node *n = block->cf_node.parent; n; n = n->parent) {
      if (n->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(n);
   }
   return NULL;
}

static bool
agx_win32_in_loop(nir_def *def, nir_loop *loop)
{
   for (nir_cf_node *n = nir_def_block(def)->cf_node.parent; n; n = n->parent) {
      if (n == &loop->cf_node)
         return true;
   }
   return false;
}

struct agx_win32_product {
   nir_loop *loop;
   nir_scalar same[16], changing[16];
   unsigned nr_same, nr_changing, fp_math_ctrl;
   nir_instr *inner[16];
   unsigned nr_inner;
};

static bool
agx_win32_product_node(nir_alu_instr *alu)
{
   return alu->op == nir_op_fmul && alu->def.num_components == 1 &&
          !nir_alu_instr_no_reassoc(alu);
}

/* The factors of alu, looking through single-use multiplies of the same loop */
static bool
agx_win32_collect_product(struct agx_win32_product *p, nir_alu_instr *alu)
{
   p->fp_math_ctrl |= alu->fp_math_ctrl;
   for (unsigned i = 0; i < 2; ++i) {
      nir_scalar s = nir_scalar_chase_alu_src(nir_get_scalar(&alu->def, 0), i);
      if (p->nr_same + p->nr_changing + p->nr_inner >= 14)
         return false;
      if (nir_scalar_is_const(s) || !agx_win32_in_loop(s.def, p->loop)) {
         p->same[p->nr_same++] = s;
         continue;
      }
      nir_alu_instr *in = nir_scalar_is_alu(s) ? nir_def_as_alu(s.def) : NULL;
      if (in && agx_win32_product_node(in) && list_is_singular(&s.def->uses) &&
          agx_win32_loop_of(in->instr.block) == p->loop) {
         p->inner[p->nr_inner++] = &in->instr;
         if (!agx_win32_collect_product(p, in))
            return false;
      } else {
         p->changing[p->nr_changing++] = s;
      }
   }
   return true;
}

/* Nothing but this product reads s in the loop or after it, so its register
 * is free once the product exists */
static bool
agx_win32_freed_by_product(nir_scalar s, struct agx_win32_product *p, nir_instr *root)
{
   const unsigned first = nir_loop_first_block(p->loop)->index;
   nir_foreach_use_including_if(use, s.def) {
      if (nir_src_is_if(use)) {
         if (nir_cf_node_as_block(nir_cf_node_prev(&nir_src_use_if(use)->cf_node))->index >= first)
            return false;
         continue;
      }
      nir_instr *reader = nir_src_use_instr(use);
      bool ours = reader == root || reader->block->index < first;
      for (unsigned i = 0; i < p->nr_inner && !ours; ++i)
         ours = reader == p->inner[i];
      if (!ours)
         return false;
   }
   return true;
}

static bool
agx_win32_loop_product(nir_shader *nir)
{
   if (!agx_win32_loop_product_enabled())
      return false;

   bool progress = false;
   nir_shader_clear_pass_flags(nir);
   nir_foreach_function_impl(impl, nir) {
      bool changed = false;
      nir_metadata_require(impl, nir_metadata_block_index | nir_metadata_divergence);
      nir_foreach_block_reverse(block, impl) {
         nir_loop *loop = agx_win32_loop_of(block);
         if (!loop)
            continue;
         nir_foreach_instr_reverse(instr, block) {
            if (instr->type != nir_instr_type_alu || instr->pass_flags)
               continue;
            nir_alu_instr *root = nir_instr_as_alu(instr);
            struct agx_win32_product p = {.loop = loop};
            if (!agx_win32_product_node(root) ||
                !agx_win32_collect_product(&p, root))
               continue;
            /* Two factors that stay the same, or nothing is saved */
            if (p.nr_same < 2 || !p.nr_changing)
               continue;

            /* The product lives through the loop: take it when a factor's
             * register is freed for it, or when it is no register at all */
            unsigned held = 0, freed = 0;
            for (unsigned i = 0; i < p.nr_same; ++i) {
               if (nir_scalar_is_const(p.same[i]) || !p.same[i].def->divergent)
                  continue;
               held++;
               freed += agx_win32_freed_by_product(p.same[i], &p, instr);
            }
            if (held && !freed)
               continue;

            nir_block *before = nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
            nir_builder b = nir_builder_at(nir_after_block(before));
            b.fp_math_ctrl = p.fp_math_ctrl;
            nir_def *once = NULL;
            for (unsigned i = 0; i < p.nr_same; ++i) {
               nir_scalar s = p.same[i];
               nir_def *v = nir_scalar_is_const(s)
                  ? nir_imm_intN_t(&b, nir_scalar_as_uint(s), s.def->bit_size)
                  : nir_mov_scalar(&b, s);
               once = once ? nir_build_alu2(&b, nir_op_fmul, once, v) : v;
            }
            b.cursor = nir_before_instr(instr);
            nir_def *each = nir_mov_scalar(&b, p.changing[0]);
            for (unsigned i = 1; i < p.nr_changing; ++i)
               each = nir_build_alu2(&b, nir_op_fmul, each, nir_mov_scalar(&b, p.changing[i]));
            nir_alu_src_rewrite_scalar(&root->src[0], nir_get_scalar(each, 0));
            nir_alu_src_rewrite_scalar(&root->src[1], nir_get_scalar(once, 0));
            root->fp_math_ctrl = p.fp_math_ctrl;
            for (unsigned i = 0; i < p.nr_inner; ++i)
               p.inner[i]->pass_flags = 1;
            changed = true;
         }
      }
      nir_progress(changed, impl, nir_metadata_control_flow);
      progress |= changed;
   }
   return progress;
}

'''


# TRI-MERGE: why does a pixel shader need disable_tri_merging? The pinned rule
# is one OR; the mark names the shaders whose only reason is automatic LOD (tex,
# txb), for APPLE_AGX_D3D12_TRI_MERGE (winsys/agx_win32_tri_merge.h, same value).
# It changes neither the code nor the bit. The final NIR decides: the info flags
# date from before agx_preprocess_nir, and quad_ballot_agx has no NIR semantic.
TRI_MERGE = r'''/* TRI-MERGE (native-asahi-latency-schedule.py) */
#define AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY 0x4c4fu

static bool
agx_win32_tri_merge_auto_lod_only(nir_shader *nir)
{
   if (!nir->info.fs.needs_coarse_quad_helper_invocations ||
       nir->info.uses_wide_subgroup_intrinsics || nir->info.writes_memory ||
       nir->info.fs.uses_sample_shading || nir->info.fs.require_full_quads ||
       nir->info.fs.quad_derivatives)
      return false;

   bool automatic = false;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_tex) {
               nir_tex_instr *tex = nir_instr_as_tex(instr);
               if (!nir_tex_instr_has_implicit_derivative(tex))
                  continue;
               /* a LOD query hands the derivative to the shader */
               if (tex->op != nir_texop_tex && tex->op != nir_texop_txb)
                  return false;
               automatic = true;
            } else if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (nir_intrinsic_has_semantic(intr, NIR_INTRINSIC_SUBGROUP) ||
                   nir_intrinsic_has_semantic(intr, NIR_INTRINSIC_QUADGROUP) ||
                   intr->intrinsic == nir_intrinsic_quad_ballot_agx)
                  return false;
            }
         }
      }
   }
   return automatic;
}

'''

TRI_MERGE_ANCHOR = '''      info->disable_tri_merging =
         nir->info.uses_wide_subgroup_intrinsics ||
         nir->info.fs.needs_coarse_quad_helper_invocations ||
         nir->info.writes_memory;
'''
TRI_MERGE_MARK = TRI_MERGE_ANCHOR + '''
      /* TRI-MERGE: a field only compute shaders use */
      info->workgroup_size[0] =
         agx_win32_tri_merge_auto_lod_only(nir) ? AGX_WIN32_TRI_MERGE_AUTO_LOD_ONLY : 0;
'''


def project_compile(text):
    if 'agx_win32_compile_function' in text:
        raise RuntimeError('agx_compile.c already projected')
    text = once(text, FUNCTION_ANCHOR, FUNCTION)
    text = once(text, CTX_ANCHOR, CTX)
    text = once(text, RETURN_ANCHOR, RETURN)
    text = once(text, CALL_ANCHOR, CALL)
    for anchor, new in DIAG_CUT_MARKS:
        text = once(text, anchor, new)
    text = once(text, 'static void\nagx_optimize_nir(',
                SHARED_VECTORIZE + SHARED_FORWARD + SHARED_LOAD_CSE + SPEC_GUARDED + REMAT + KNOWN_SELECT + EARLY_BREAK + NEST_IF + PARTIAL_UNROLL + NEG_PRODUCT + REPEAT_BARRIER + FLUSH_ONCE + LOOP_PRODUCT + TRI_MERGE +
                'static void\nagx_optimize_nir(')
    text = once(text, '''   /* This runs only once up front since other optimizations don't affect it */
   NIR_PASS(_, nir, nir_opt_shrink_stores, true);
''', '''   /* KNOWN-SELECT (native-asahi-latency-schedule.py) */
   NIR_PASS(_, nir, agx_win32_known_select);
   /* REPEAT-BARRIER (native-asahi-latency-schedule.py) */
   NIR_PASS(_, nir, agx_win32_repeat_barrier);

   /* This runs only once up front since other optimizations don't affect it */
   NIR_PASS(_, nir, nir_opt_shrink_stores, true);
''')
    text = once(text, '''      nir, nir_reassociate_scalar_math | nir_reassociate_cse_heuristic);
''', '''      nir, nir_reassociate_scalar_math | nir_reassociate_cse_heuristic);
   /* LOOP-PRODUCT (native-asahi-latency-schedule.py) */
   bool loop_product = false;
   NIR_PASS(loop_product, nir, agx_win32_loop_product);
   if (loop_product) {
      NIR_PASS(_, nir, nir_opt_constant_folding);
      NIR_PASS(_, nir, nir_opt_cse);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_divergence_analysis(nir);
   }
   /* SHARED-INDEX (native-asahi-latency-schedule.py): before the preamble
    * takes the constants */
   bool shared_index = false;
   NIR_PASS(shared_index, nir, agx_win32_shared_index);
   if (shared_index) {
      NIR_PASS(_, nir, nir_opt_copy_prop);
      NIR_PASS(_, nir, nir_opt_cse);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_divergence_analysis(nir);
   }
''')
    for size, base in (('instr->def.bit_size', '''   agx_local_load_to(b, dst, base, index, format, mask);
'''),
                       ('nir_src_bit_size(instr->src[0])', '''   agx_local_store(b, value, base, index, format, mask);
''')):
        text = once(text, base, '''   /* SHARED-INDEX: in units of the format */
   if (nir_intrinsic_base(instr))
      index = agx_immediate(nir_intrinsic_base(instr) / (%s / 8));
''' % size + base)
    text = once(text, '''         UNREACHABLE("Disassembly error hit.");
''', '''         /* SHARED-INDEX: Mesa's disassembler does not know the step bits of a
          * threadgroup index (tests/test_shared_index.py decodes them) */
         if (!agx_win32_index_count)
            UNREACHABLE("Disassembly error hit.");
''')
    text = once(text, '''   /* Fuse add/sub/multiplies/shifts after running opt_algebraic_late to fuse
    * isub but before shifts are lowered.
''', '''   /* FLUSH-ONCE (native-asahi-latency-schedule.py) */
   NIR_PASS(_, nir, agx_win32_flush_once);

   /* Fuse add/sub/multiplies/shifts after running opt_algebraic_late to fuse
    * isub but before shifts are lowered.
''')
    text = once(text, '''   NIR_PASS(_, nir, agx_nir_fuse_selects);
''', '''   NIR_PASS(_, nir, agx_nir_fuse_selects);
   /* NEG-PRODUCT (native-asahi-latency-schedule.py) */
   NIR_PASS(_, nir, agx_win32_neg_product);
''')
    text = once(text, '''static agx_instr *
agx_fminmax_to(''', ABS_MINMAX + '''static agx_instr *
agx_fminmax_to(''')
    text = once(text, '''   enum agx_fcond fcond = fmax ? AGX_FCOND_GTN : AGX_FCOND_LTN;
''', '''   enum agx_fcond fcond = fmax ? AGX_FCOND_GTN : AGX_FCOND_LTN;

   /* ABS-MINMAX (native-asahi-latency-schedule.py) */
   nir_scalar whole = nir_get_scalar(&alu->def, 0);
   if (alu->def.bit_size == 32 && agx_win32_abs_minmax_enabled() &&
       agx_win32_signed_magnitude(whole, AGX_WIN32_MAGNITUDE_DEPTH))
      return agx_fmov_to(b, dst, agx_abs(agx_win32_emit_signed(b, whole)));
''')
    text = once(text, 'static void\nagx_optimize_nir(', SHARED_NARROW + SHARED_INDEX + STORE_DIRECT + 'static void\nagx_optimize_nir(')
    text = once(text, REMAT_PASS_ANCHOR, REMAT_PASS)
    text = once(text, '''   agx_lower_64bit_postra(ctx);
''', '''   agx_lower_64bit_postra(ctx);
   /* STORE-DIRECT (native-asahi-latency-schedule.py) */
   const unsigned store_direct = agx_win32_store_direct(ctx);
''')
    text = once(text, TRI_MERGE_ANCHOR, TRI_MERGE_MARK)
    text = once(text, 'static void\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)',
                LAYER_HELPERS + LAYER_SCAN + 'static void\nagx_emit_store(agx_builder *b, nir_intrinsic_instr *instr)')
    text = once(text, LOOP_PRE_ANCHOR, LOOP_PRE)
    text = once(text, LOOP_PRE_END_ANCHOR, LOOP_PRE_END)
    text = once(text, LAYER_BLOCK_ANCHOR, LAYER_BLOCK)
    text = once(text, LAYER_LOOP_ANCHOR, LAYER_LOOP)
    text = once(text, SPEC_KEEP_ANCHOR, SPEC_KEEP)
    text = once(text, '''   NIR_PASS(_, nir, nir_opt_peephole_select, &peephole_select_options);

   NIR_PASS(_, nir, nir_opt_load_store_vectorize,
''', '''   NIR_PASS(_, nir, nir_opt_peephole_select, &peephole_select_options);

   /* EARLY-BREAK (native-asahi-latency-schedule.py): ifs small enough for a
    * select are gone */
   NIR_PASS(_, nir, agx_win32_early_break);
   /* PARTIAL-UNROLL (native-asahi-latency-schedule.py) */
   bool partial_unroll = false;
   NIR_PASS(partial_unroll, nir, agx_win32_partial_unroll, agx_win32_unroll_copies);
   if (partial_unroll) {
      NIR_PASS(_, nir, nir_opt_dce);
      NIR_PASS(_, nir, nir_opt_constant_folding);
      NIR_PASS(_, nir, nir_opt_cse);
   }

   NIR_PASS(_, nir, nir_opt_load_store_vectorize,
''')
    text = once(text, '''   NIR_PASS(_, nir, nir_opt_load_store_vectorize,
            &(const nir_load_store_vectorize_options){
               .modes = nir_var_mem_global | nir_var_mem_constant |''',
                '''   /* I1 (native-asahi-latency-schedule.py): before the vectorizer */
   NIR_PASS(_, nir, agx_win32_shared_forward);
   /* L1 after I1 (a forwarded load is no longer a CSE candidate) */
   NIR_PASS(_, nir, agx_win32_shared_load_cse);
   NIR_PASS(_, nir, agx_win32_spec_guarded);
   /* SHARED-NARROW (native-asahi-latency-schedule.py): the last before the
    * vectorizer, which joins what this pass leaves side by side */
   NIR_PASS(_, nir, agx_win32_shared_narrow);
   NIR_PASS(_, nir, nir_opt_load_store_vectorize,
            &(const nir_load_store_vectorize_options){
               .modes = nir_var_mem_global | nir_var_mem_constant |''')
    text = once(text, '''               .modes = nir_var_mem_global | nir_var_mem_constant |
                        nir_var_shader_temp,
               .callback = agx_mem_vectorize_cb,''',
                '''               .modes = nir_var_mem_global | nir_var_mem_constant |
                        nir_var_shader_temp |
                        ((nir->info.stage == MESA_SHADER_COMPUTE &&
                          (agx_win32_shared_load_vectorize() ||
                           agx_win32_shared_store_vectorize())) ? nir_var_mem_shared : 0),
               .callback = agx_win32_mem_vectorize_cb,''')
    # after the last pass that turns ifs into selects: those stay as they were
    text = once(text, '''   NIR_PASS(_, nir, nir_opt_peephole_select, &peephole_select_options);
   NIR_PASS(_, nir, nir_lower_int64);
''', '''   NIR_PASS(_, nir, nir_opt_peephole_select, &peephole_select_options);
   /* NEST-IF (native-asahi-latency-schedule.py) */
   NIR_PASS(_, nir, agx_win32_nest_if);
   NIR_PASS(_, nir, nir_lower_int64);
''')
    return text


# rc122 (EXP2067/2069): in GravityMark's full-screen PS (255 halfregs) the
# allocator spends 1914 xor (swap triples) and ~575 mov on live-range splits.
# Most runs sit right before a vector destination (device_load xyzw,
# texture_sample, iterproj): find_regs_simple is first-fit from register 0, so
# 2-halfreg scalars land in fully free aligned blocks, and a 4- or 8-halfreg
# vector then finds no aligned hole and evicts (assign_regs_by_copying).
# Apple's largest fragment shader: 220 mov/mov_imm, no swaps. For a
# destination narrower than 8 halfregs, first take a free aligned slot inside
# an 8-halfreg block that is already partly used, keeping whole blocks for
# vectors; otherwise first fit as before. Each function is compiled with and
# without packing (agx_win32_compile_function) and the packed binary is kept
# only with fewer instructions at no occupancy, spill or scratch cost.
# APPLE_AGX_RA_PACK=0 never tries it; APPLE_AGX_LATENCY_SCHED=0 is the pinned
# compiler.
RA_ANCHOR = '''static bool
find_regs_simple(struct ra_ctx *rctx, enum ra_class cls, unsigned count,
                 unsigned align, unsigned *out)
{
   for (unsigned reg = 0; reg + count <= rctx->bound[cls]; reg += align) {'''
RA = '''#include <stdlib.h>

static bool
find_regs_simple(struct ra_ctx *rctx, enum ra_class cls, unsigned count,
                 unsigned align, unsigned *out)
{
   /* RC122 (native-asahi-latency-schedule.py): pack narrow values into
    * partly used 8-halfreg blocks so aligned vector holes survive. */
   if ((rctx->shader->windows_latency_target & AGX_WIN32_RA_PACK) && cls == RA_GPR && count < 8) {
      const unsigned size = 8;
      for (unsigned block = 0; block + size <= rctx->bound[cls]; block += size) {
         if (!BITSET_TEST_COUNT(rctx->used_regs[cls], block, size))
            continue; /* a whole free block: keep it for a vector */
         for (unsigned reg = block; reg + count <= block + size; reg += align) {
            if (!BITSET_TEST_COUNT(rctx->used_regs[cls], reg, count)) {
               *out = reg;
               return true;
            }
         }
      }
   }
   for (unsigned reg = 0; reg + count <= rctx->bound[cls]; reg += align) {'''


# RC123: phi-web reservation. A phi web (a phi and its sources) takes the
# register of its first allocated member; a later member defined in another
# branch gets that register only if it is still free there. Under full
# pressure, first-fit has usually handed it to an unrelated temporary, so the
# member lands elsewhere and the phi becomes a parallel copy at the block end,
# where crossed assignments become swaps (3 xor each). EXP2072 + the rc123
# fixture: the full-screen PS's post-RA growth (7066 -> 9991 instructions) is
# 1323 phi-copy instructions, 806 swaps. Each block now first keeps ordinary
# values off the registers of assigned webs whose members are not yet
# defined, within the registers already in use (no footprint growth), falling
# back to plain first fit. Only non-pinned variants (AGX_WIN32_RA_WEB, set on
# the latency ladder) reserve, so the keep rule still guards occupancy and
# APPLE_AGX_LATENCY_SCHED=0 stays the pinned compiler. APPLE_AGX_RA_WEB=0
# disables it.
RA_WEB_FIELD_ANCHOR = '''   struct phi_web_node *phi_web;
'''
RA_WEB_FIELD = RA_WEB_FIELD_ANCHOR + '''   /* RC123: registers of assigned phi webs with undefined members */
   BITSET_WORD *win32_web_reserved;
'''
RA_WEB_BLOCK_ANCHOR = '''   reserve_live_in(rctx);
'''
RA_WEB_BLOCK = RA_WEB_BLOCK_ANCHOR + '''
   /* RC123 (native-asahi-latency-schedule.py): phi-web reservation */
   BITSET_DECLARE(win32_web_reserved, AGX_NUM_REGS) = {0};
   rctx->win32_web_reserved = NULL;
   if (rctx->shader->windows_latency_target & AGX_WIN32_RA_WEB) {
      agx_foreach_block(rctx->shader, web_block) {
         agx_foreach_phi_in_block(web_block, phi) {
            agx_foreach_ssa_src(phi, s) {
               const unsigned v = phi->src[s].value;
               if (phi->src[s].memory || BITSET_TEST(rctx->visited, v) || rctx->classes[v] != RA_GPR)
                  continue;
               const struct phi_web_node *node = &rctx->phi_web[phi_web_find(rctx->phi_web, v)];
               if (node->assigned && node->reg + rctx->ncomps[v] <= AGX_NUM_REGS)
                  BITSET_SET_COUNT(win32_web_reserved, node->reg, rctx->ncomps[v]);
            }
         }
      }
      rctx->win32_web_reserved = win32_web_reserved;
   }
'''
RA_WEB_FIND_ANCHOR = '''   if ((rctx->shader->windows_latency_target & AGX_WIN32_RA_PACK) && cls == RA_GPR && count < 8) {'''
RA_WEB_FIND = '''   /* RC123: keep registers promised to pending phi webs free if possible,
    * within the registers already used (no footprint, so no occupancy cost) */
   if (rctx->win32_web_reserved && cls == RA_GPR) {
      const unsigned limit = MIN2(rctx->bound[cls], *rctx->count[cls]);
      for (unsigned reg = 0; reg + count <= limit; reg += align) {
         if (!BITSET_TEST_COUNT(rctx->used_regs[cls], reg, count) &&
             !BITSET_TEST_COUNT(rctx->win32_web_reserved, reg, count)) {
            *out = reg;
            return true;
         }
      }
   }
''' + RA_WEB_FIND_ANCHOR


# O1 (C4 analysis 2026-11-05): a compute function's register bound is the
# occupancy of one workgroup at most; the allocator never targets the tier
# that holds one more whole workgroup. GravityMark's a826 family (256-thread
# groups, 111-127 halfregs, 1.48 ms/frame) sits in tiers 112/128 (896/832
# threads), i.e. 3 resident groups, where 104 halfregs (1024 threads) hold 4.
# With AGX_WIN32_RA_GROUPS the bound becomes the largest register count that
# keeps one more whole group resident, and agx_spill spills down to it.
RA_GROUPS_ANCHOR = '''   bool spilling = (effective_demand > max_possible_regs);
'''
RA_GROUPS = RA_GROUPS_ANCHOR + '''   /* O1 (native-asahi-latency-schedule.py): one more resident workgroup */
   if ((ctx->windows_latency_target & AGX_WIN32_RA_GROUPS) && !spilling &&
       !force_spilling && mesa_shader_stage_is_compute(ctx->stage) &&
       !ctx->nir->info.workgroup_size_variable && ctx->key->has_scratch &&
       !ctx->key->is_helper) {
      const unsigned w = ctx->nir->info.workgroup_size[0] *
                         ctx->nir->info.workgroup_size[1] *
                         ctx->nir->info.workgroup_size[2];
      const unsigned groups = w ? agx_occupancy_for_register_count(effective_demand).max_threads / w : 0;
      if (w >= 32 && groups && (groups + 1) * w <= 1024) {
         const unsigned bound = agx_max_registers_for_occupancy((groups + 1) * w);
         if (bound < effective_demand && bound >= 64) {
            max_possible_regs = bound;
            spilling = true;
         }
      }
   }
'''


# C-WAR (K48-MT-COMPILER-DESIGN.md, 2026-12-03): Asahi's late kill frees a
# source right after its instruction and first fit hands the register to the
# next value, so an address iadd overwrites the address of a device_load still
# pending one instruction earlier (k48 0x14c; 263 distance-1 cases in the 82 GM
# kernels against Apple's 12 in 2332 loads). Under the labelled hypothesis that
# such a write interlocks, the allocator keeps a last-read source of an
# asynchronous instruction out of the default pick until the first read of one
# of that instruction's results (where agx_insert_waits must wait), a barrier,
# or the block end. Only find_regs_simple's first fit changes, and only within
# the registers already in use (no footprint growth); otherwise first fit as
# before. Opt-in APPLE_AGX_RA_ASYNC_SRC=1 (+ _TAGS, the L1 tag list).
RA_WAR_FIELD_ANCHOR = '''   struct phi_web_node *phi_web;
'''
RA_WAR_FIELD = RA_WAR_FIELD_ANCHOR + '''   /* C-WAR: last-read sources of pending asynchronous instructions */
   BITSET_WORD *win32_war;
'''
RA_WAR_FIND_ANCHOR = '''   /* RC123: keep registers promised to pending phi webs free if possible,'''
RA_WAR_FIND = '''   /* C-WAR: avoid last-read sources of pending asynchronous instructions,
    * within the registers already used (no footprint growth) */
   if (rctx->win32_war && cls == RA_GPR) {
      const unsigned limit = MIN2(rctx->bound[cls], *rctx->count[cls]);
      for (unsigned reg = 0; reg + count <= limit; reg += align) {
         if (!BITSET_TEST_COUNT(rctx->used_regs[cls], reg, count) &&
             !BITSET_TEST_COUNT(rctx->win32_war, reg, count) &&
             !(rctx->win32_web_reserved && BITSET_TEST_COUNT(rctx->win32_web_reserved, reg, count))) {
            *out = reg;
            return true;
         }
      }
   }
''' + RA_WAR_FIND_ANCHOR
RA_WAR_HELPERS_ANCHOR = '''static void
kill_source(struct ra_ctx *rctx, const agx_instr *I, unsigned s)
{'''
RA_WAR_HELPERS = '''#include "c11/threads.h"
/* C-WAR (native-asahi-latency-schedule.py): opt-in, read once per process */
uint32_t agx_win32_cs_tag(int *tagged);
static bool agx_win32_ra_async_enabled;
static unsigned agx_win32_ra_async_count;
static uint32_t agx_win32_ra_async_tags[16];
static void
agx_win32_ra_async_src_read(void)
{
   const char *env = getenv("APPLE_AGX_RA_ASYNC_SRC");
   agx_win32_ra_async_enabled = env && env[0] == '1' && !env[1];
   const char *t = getenv("APPLE_AGX_RA_ASYNC_SRC_TAGS");
   agx_win32_ra_async_count = 0;
   if (t && *t) {
      const char *c = t;
      while (*c && agx_win32_ra_async_count < 16) {
         char *end = NULL;
         const unsigned long v = strtoul(c, &end, 16);
         if (end == c)
            break;
         agx_win32_ra_async_tags[agx_win32_ra_async_count++] = (uint32_t)v;
         c = *end == ',' ? end + 1 : end;
      }
      if (!agx_win32_ra_async_count)
         agx_win32_ra_async_count = ~0u; /* set but unparsable: select nothing */
   }
}

static bool
agx_win32_ra_async_src(void)
{
   static once_flag once = ONCE_FLAG_INIT; /* several threads compile */
   call_once(&once, agx_win32_ra_async_src_read);
   if (!agx_win32_ra_async_enabled)
      return false;
   if (!agx_win32_ra_async_count)
      return true;
   int tagged = 0;
   const uint32_t tag = agx_win32_cs_tag(&tagged);
   if (agx_win32_ra_async_count == ~0u || !tagged)
      return false;
   for (unsigned i = 0; i < agx_win32_ra_async_count; ++i)
      if (agx_win32_ra_async_tags[i] == tag)
         return true;
   return false;
}

#define AGX_WIN32_WAR_MAX 16
struct agx_win32_war_entry {
   unsigned reg, count, dest[4], nr_dest;
};

''' + RA_WAR_HELPERS_ANCHOR
RA_WAR_LOOP_ANCHOR = '''   agx_foreach_instr_in_block(block, I) {
      rctx->instr = I;
'''
RA_WAR_LOOP = '''   /* C-WAR (native-asahi-latency-schedule.py): per-block quarantine */
   BITSET_DECLARE(win32_war, AGX_NUM_REGS) = {0};
   struct agx_win32_war_entry win32_war_e[AGX_WIN32_WAR_MAX];
   unsigned win32_war_n = 0;
   rctx->win32_war = agx_win32_ra_async_src() ? win32_war : NULL;

''' + RA_WAR_LOOP_ANCHOR + '''      if (rctx->win32_war && win32_war_n) {
         /* release at the first read of a result (the wait point) or a barrier */
         const bool barrier = I->op == AGX_OPCODE_THREADGROUP_BARRIER || I->op == AGX_OPCODE_MEMORY_BARRIER;
         unsigned keep = 0;
         for (unsigned e = 0; e < win32_war_n; ++e) {
            bool done = barrier;
            agx_foreach_ssa_src(I, s) {
               for (unsigned d = 0; d < win32_war_e[e].nr_dest; ++d)
                  done |= I->src[s].value == win32_war_e[e].dest[d];
            }
            if (!done)
               win32_war_e[keep++] = win32_war_e[e];
         }
         win32_war_n = keep;
         BITSET_ZERO(win32_war);
         for (unsigned e = 0; e < win32_war_n; ++e)
            BITSET_SET_COUNT(win32_war, win32_war_e[e].reg, win32_war_e[e].count);
      }
'''
RA_WAR_KILL_ANCHOR = '''      /* Free late-killed sources */
      agx_foreach_ssa_src(I, s) {
         if (I->src[s].kill) {
            kill_source(rctx, I, s);
         }
      }
'''
RA_WAR_KILL = '''      /* C-WAR: quarantine the last-read register sources of an asynchronous
       * instruction until one of its results is read */
      if (rctx->win32_war && (agx_opcodes_info[I->op].immediates & AGX_IMMEDIATE_SCOREBOARD) && I->nr_dests) {
         agx_foreach_ssa_src(I, s) {
            if (!I->src[s].kill || I->src[s].memory || ra_class_for_index(I->src[s]) != RA_GPR ||
                win32_war_n == AGX_WIN32_WAR_MAX)
               continue;
            struct agx_win32_war_entry *e = &win32_war_e[win32_war_n++];
            e->reg = rctx->ssa_to_reg[I->src[s].value];
            e->count = rctx->ncomps[I->src[s].value];
            e->nr_dest = 0;
            agx_foreach_ssa_dest(I, d) {
               if (e->nr_dest < 4)
                  e->dest[e->nr_dest++] = I->dest[d].value;
            }
            BITSET_SET_COUNT(win32_war, e->reg, e->count);
         }
      }
''' + RA_WAR_KILL_ANCHOR



# C-DEMAND (module docstring)
RA_DEMAND_ANCHOR = '''   /* Or, we can bound tightly for debugging */
'''
RA_DEMAND = '''   /* C-DEMAND (native-asahi-latency-schedule.py) */
   if (agx_win32_ra_demand(ctx) && !ctx->key->is_helper && !force_spilling)
      max_regs = ALIGN_POT(MAX2(demand, 12), reg_file_alignment);

''' + RA_DEMAND_ANCHOR
RA_DEMAND_HELPER = '''static bool
agx_win32_ra_demand(const agx_context *ctx)
{
   static int mode = -1; /* 0 off, 1 every stage, 2 compute only (default) */
   if (mode < 0) {
      const char *env = getenv("APPLE_AGX_RA_DEMAND");
      mode = !env ? 2 : !strcmp(env, "0") ? 0 : !strcmp(env, "1") ? 1 : 2;
   }
   return mode == 1 || (mode == 2 && ctx->stage == MESA_SHADER_COMPUTE);
}

'''


def project_ra(text):
    if 'RC122' in text:
        raise RuntimeError('agx_register_allocate.c already projected')
    text = once(text, RA_GROUPS_ANCHOR, RA_GROUPS)
    text = once(text, RA_ANCHOR, RA)
    text = once(text, RA_WEB_FIELD_ANCHOR, RA_WEB_FIELD)
    text = once(text, RA_WEB_BLOCK_ANCHOR, RA_WEB_BLOCK)
    text = once(text, RA_WEB_FIND_ANCHOR, RA_WEB_FIND)
    text = once(text, RA_WAR_FIELD_ANCHOR, RA_WAR_FIELD)
    text = once(text, RA_WAR_FIND_ANCHOR, RA_WAR_FIND)
    text = once(text, RA_WAR_HELPERS_ANCHOR, RA_WAR_HELPERS)
    text = once(text, RA_DEMAND_ANCHOR, RA_DEMAND)
    text = once(text, 'static void\nkill_source(', RA_DEMAND_HELPER + 'static void\nkill_source(')
    text = once(text, RA_WAR_LOOP_ANCHOR, RA_WAR_LOOP)
    text = once(text, RA_WAR_KILL_ANCHOR, RA_WAR_KILL)
    return text


WAITS_ANCHOR = r'''void
agx_insert_waits(agx_context *ctx)
{
   agx_foreach_block(ctx, block) {
      if (agx_compiler_debug & AGX_DBG_WAIT)
         agx_insert_waits_trivial(ctx, block);
      else
         agx_insert_waits_local(ctx, block);
   }
}'''

# W1 (G1/EXP2122): agx_insert_waits_local drains every scoreboard slot at the
# end of each non-exit block ("This should be optimized"), so no load stays in
# flight across a branch or loop edge. The default since EXP3218 (exactly
# APPLE_AGX_WAIT_GLOBAL=0 restores the local pass) carries
# the slot state (pending registers and message count) across blocks: the
# entry state of a block is the union over its predecessors, iterated to a
# fixed point; waits are inserted only before a read or overwrite of a
# pending register, before a barrier, on slot overflow, as in the local pass.
# No fixed point within the bound -> the local pass for the whole shader.
WAITS = r'''/* W1: cross-block scoreboard state, default on since EXP3218; exactly "0"
 * (APPLE_AGX_WAIT_GLOBAL=0) restores the local pass. */
static bool
agx_win32_wait_global(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_WAIT_GLOBAL");
      enabled = !(env && env[0] == '0' && !env[1]);
   }
   return enabled != 0;
}

static void
agx_win32_wait_merge(struct slot *into, const struct slot *from)
{
   for (unsigned slot = 0; slot < 2; ++slot) {
      BITSET_OR(into[slot].writes, into[slot].writes, from[slot].writes);
      if (from[slot].nr_pending > into[slot].nr_pending)
         into[slot].nr_pending = from[slot].nr_pending;
   }
}

/* The local pass's per-instruction rules from a given entry state; inserts
 * waits only when insert is set, never drains at the block end. */
static void
agx_win32_wait_block(agx_context *ctx, agx_block *block, struct slot *slots,
                     bool insert)
{
   agx_foreach_instr_in_block_safe(block, I) {
      uint8_t wait_mask = 0;

      agx_foreach_src(I, s) {
         if (I->src[s].type != AGX_INDEX_REGISTER)
            continue;
         unsigned nr_read = agx_index_size_16(I->src[s]);
         for (unsigned slot = 0; slot < 2; ++slot) {
            if (BITSET_TEST_COUNT(slots[slot].writes, I->src[s].value, nr_read))
               wait_mask |= BITSET_BIT(slot);
         }
      }

      agx_foreach_dest(I, d) {
         if (I->dest[d].type != AGX_INDEX_REGISTER)
            continue;
         unsigned nr_writes = agx_index_size_16(I->dest[d]);
         for (unsigned slot = 0; slot < 2; ++slot) {
            if (BITSET_TEST_COUNT(slots[slot].writes, I->dest[d].value,
                                  nr_writes))
               wait_mask |= BITSET_BIT(slot);
         }
      }

      if (I->op == AGX_OPCODE_THREADGROUP_BARRIER ||
          I->op == AGX_OPCODE_MEMORY_BARRIER) {
         for (unsigned slot = 0; slot < 2; ++slot) {
            if (slots[slot].nr_pending)
               wait_mask |= BITSET_BIT(slot);
         }
      }

      if (instr_is_async(I)) {
         for (unsigned slot = 0; slot < 2; ++slot) {
            if (slots[slot].nr_pending == 0 ||
                agx_win32_wait_single_slot()) {
               I->scoreboard = slot;
               break;
            }
         }
      }

      if (instr_is_async(I) &&
          slots[I->scoreboard].nr_pending >= AGX_MAX_PENDING)
         wait_mask |= BITSET_BIT(I->scoreboard);

      u_foreach_bit(slot, wait_mask) {
         if (insert) {
            agx_builder b = agx_init_builder(ctx, agx_before_instr(I));
            agx_wait(&b, slot);
         }
         BITSET_ZERO(slots[slot].writes);
         slots[slot].nr_pending = 0;
      }

      if (instr_is_async(I)) {
         agx_foreach_dest(I, d) {
            if (agx_is_null(I->dest[d]))
               continue;
            assert(I->dest[d].type == AGX_INDEX_REGISTER);
            BITSET_SET_COUNT(slots[I->scoreboard].writes, I->dest[d].value,
                             agx_index_size_16(I->dest[d]));
         }
         slots[I->scoreboard].nr_pending++;
      }
   }
}

static bool
agx_win32_insert_waits_global(agx_context *ctx)
{
   unsigned n = ctx->num_blocks;
   struct slot (*in)[2] = calloc(n ? n : 1, sizeof(*in));
   struct slot (*out)[2] = calloc(n ? n : 1, sizeof(*out));
   bool changed = true;
   if (!in || !out) {
      free(in);
      free(out);
      return false;
   }

   for (unsigned iter = 0; changed && iter < 64; ++iter) {
      agx_block *layout_prev = NULL;
      changed = false;
      agx_foreach_block(ctx, block) {
         struct slot state[2];
         memset(state, 0, sizeof(state));
         agx_foreach_predecessor(block, pred)
            agx_win32_wait_merge(state, out[(*pred)->index]);
         /* EXP2123 (C19A-D): AGX control flow is execution-masked, so the
          * block laid out before this one also runs into it (then -> else
          * with no CFG edge); its pending writes are live here too. */
         if (layout_prev)
            agx_win32_wait_merge(state, out[layout_prev->index]);
         layout_prev = block;
         memcpy(in[block->index], state, sizeof(state));
         agx_win32_wait_block(ctx, block, state, false);
         if (memcmp(state, out[block->index], sizeof(state))) {
            memcpy(out[block->index], state, sizeof(state));
            changed = true;
         }
      }
   }

   if (!changed) {
      agx_foreach_block(ctx, block) {
         struct slot state[2];
         memcpy(state, in[block->index], sizeof(state));
         agx_win32_wait_block(ctx, block, state, true);
      }
   }
   free(in);
   free(out);
   return !changed;
}

void
agx_insert_waits(agx_context *ctx)
{
   if (!(agx_compiler_debug & AGX_DBG_WAIT) && agx_win32_wait_global() &&
       agx_win32_insert_waits_global(ctx))
      return;

   agx_foreach_block(ctx, block) {
      if (agx_compiler_debug & AGX_DBG_WAIT)
         agx_insert_waits_trivial(ctx, block);
      else
         agx_insert_waits_local(ctx, block);
   }
}'''


# SS1 (R10, night 2026-11-10): the upstream slot choice is "first slot with
# nr_pending == 0", so two loads issued back to back land in slots 0 and 1 and
# their consumers pay two waits. Apple's compiler issues several loads on
# slot 0 and one wait (metal-oracle m208: four device loads, one wait).
# The default since EXP3218 queues every asynchronous op on slot 0;
# every hazard rule (read or overwrite of a pending register, barriers, the
# AGX_MAX_PENDING overflow wait) is unchanged. Exactly
# APPLE_AGX_WAIT_SINGLE_SLOT=0 restores the upstream slot choice.
SINGLE_SLOT_ANCHOR = '#define AGX_MAX_PENDING (8)\n'
SINGLE_SLOT = r'''#define AGX_MAX_PENDING (8)

/* SS1: single scoreboard slot, default on since EXP3218; exactly "0"
 * (APPLE_AGX_WAIT_SINGLE_SLOT=0) restores the upstream slot choice. */
static bool
agx_win32_wait_single_slot(void)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *env = getenv("APPLE_AGX_WAIT_SINGLE_SLOT");
      enabled = !(env && env[0] == '0' && !env[1]);
   }
   return enabled != 0;
}
'''
LOCAL_SLOT_ANCHOR = '            if (slots[slot].nr_pending == 0) {\n'
LOCAL_SLOT = ('            if (slots[slot].nr_pending == 0 ||\n'
              '                agx_win32_wait_single_slot()) {\n')


def project_waits(text):
    if '#include <stdlib.h>' not in text:
        text = text.replace('#include "agx_builder.h"', '#include <stdlib.h>\n#include <string.h>\n#include "agx_builder.h"', 1)
    text = once(text, LOCAL_SLOT_ANCHOR, LOCAL_SLOT)
    text = once(text, SINGLE_SLOT_ANCHOR, SINGLE_SLOT)
    return once(text, WAITS_ANCHOR, WAITS)


# PO1 (ruling A, 2026-12-04): constant promotion sorts its candidates with qsort and a comparator that has ties (equal
# use-count x inverse-size priority). qsort is not stable and its tie order is the C runtime's, so the promoted set and the
# uniform layout differed between the guest (MSVC UCRT) and the offline fixture (host libc): fixture vs hardware receipts
# 2308298b 2329/16970, 9aa3f9aa 943/6882, e415b41e 884/5960, and 64 of the 82 GM compute kernels change binary with the tie
# order (tests/test_promote_constants_order.py, tests/agx_test_qsort.c). A total order removes the dependence.
PROMOTE_ORDER_ANCHOR = """static int
priority_compare(const void *A_, const void *B_)
{
   const struct constant_info *const *A = A_;
   const struct constant_info *const *B = B_;

   /* This is backwards from qsort's documentation, because we want descending
    * order and qsort returns ascending.
    */
   return constant_priority(*B) - constant_priority(*A);
}
"""
PROMOTE_ORDER = """/* PO1: APPLE_AGX_LATENCY_SCHED=0 stays the pinned compiler (ties as upstream) */
static bool
agx_win32_promote_pinned(void)
{
   static int pinned = -1;
   if (pinned < 0) {
      const char *env = getenv("APPLE_AGX_LATENCY_SCHED");
      pinned = env && env[0] == '0' && !env[1];
   }
   return pinned;
}

static int
priority_compare(const void *A_, const void *B_)
{
   const struct constant_info *const *A = A_;
   const struct constant_info *const *B = B_;

   /* This is backwards from qsort's documentation, because we want descending
    * order and qsort returns ascending.
    */
   int pa = constant_priority(*A), pb = constant_priority(*B);
   if (pa != pb || agx_win32_promote_pinned())
      return pb - pa;

   /* PO1 (native-asahi-latency-schedule.py): a total order, so the promoted set
    * and the uniform layout do not depend on the C runtime's qsort tie order
    * (MSVC UCRT on Windows vs the host libc in the offline fixture). Equal
    * priority: the wider constant first, then the smaller value. The value is
    * the key of the constants table, so it is unique and no two entries tie.
    */
   if ((*A)->align_16 != (*B)->align_16)
      return (int)(*B)->align_16 - (int)(*A)->align_16;
   if ((*A)->value != (*B)->value)
      return (*A)->value < (*B)->value ? -1 : 1;
   return 0;
}
"""


def project_promote_constants(text):
    return once(text, PROMOTE_ORDER_ANCHOR, PROMOTE_ORDER)


# L2a (K3-TRAV-CODE-LEVER-PLAN-2026-12-16, architect 2026-12-16): agx_opt_jmp_none inserts a jmp_exec_none after an
# if / else / break only when the predicated cost it skips is at least COST_JMP (19) x inverse probability (2 for
# if/else, 10 for a nest-1 break). GravityMark's traversal keeps 33/21/9-instruction ifs with loads unjumped (15 of 57
# regions jumped in 7aa43c6c's loop; Apple's m183 skips 26 of 42). APPLE_AGX_JMP_NONE_COST=<n> (decimal 0..1000) replaces
# the 19; absent or any other value is 4 since EXP3218, and exactly 19 restores the upstream compile. Read once.
JMP_NONE_ANCHOR = '#define COST_JMP (19)\n'
JMP_NONE = r'''#define AGX_WIN32_COST_JMP_DEFAULT (4) /* upstream: 19 */

/* L2a (native-asahi-latency-schedule.py): jmp_exec_none cost, APPLE_AGX_JMP_NONE_COST=<0..1000>. */
static uint32_t
agx_win32_cost_jmp(void)
{
   static int cost = -1;
   if (cost < 0) {
      const char *env = getenv("APPLE_AGX_JMP_NONE_COST");
      int value = AGX_WIN32_COST_JMP_DEFAULT;
      if (env && env[0]) {
         int parsed = 0;
         const char *p = env;
         for (; *p >= '0' && *p <= '9' && parsed <= 1000; ++p)
            parsed = parsed * 10 + (*p - '0');
         if (!*p && p - env <= 4 && parsed <= 1000)
            value = parsed;
      }
      cost = value;
   }
   return (uint32_t)cost;
}

#define COST_JMP (agx_win32_cost_jmp())
'''


def project_jmp_none(text):
    if '#include <stdlib.h>' not in text:
        text = once(text, '#include "agx_builder.h"', '#include <stdlib.h>\n#include "agx_builder.h"')
    return once(text, JMP_NONE_ANCHOR, JMP_NONE)


# TO1 (architect 2026-12-22): the three sorts PO1 left with ties. A tie is ordered by the C runtime's sort, so the same
# shader compiled to other code on the guest (UCRT) than offline (host libc): 9 of the 82 GM compute kernels depended on it
# (tests/test_promote_constants_order.py), and EXP3217 refused bdb1944a's own-compiler copy (uniforms end at 372 offline,
# 370 on the guest). Each comparison ends in a unique key. APPLE_AGX_LATENCY_SCHED=0 keeps the pinned ties, as PO1.
TIES_PINNED = """/* TO1 (native-asahi-latency-schedule.py): APPLE_AGX_LATENCY_SCHED=0 stays the pinned compiler (ties as upstream) */
static bool
agx_win32_ties_pinned(void)
{
   static int pinned = -1;
   if (pinned < 0) {
      const char *env = getenv("APPLE_AGX_LATENCY_SCHED");
      pinned = env && env[0] == '0' && !env[1];
   }
   return pinned;
}

"""

PREAMBLE_SORT_ANCHOR = """   if (value1 < value2)
      return 1;
   else if (value1 > value2)
      return -1;
   else
      return 0;
}
"""
PREAMBLE_SORT = """   if (value1 < value2)
      return 1;
   else if (value1 > value2)
      return -1;
   else if (agx_win32_ties_pinned())
      return 0;

   /* TO1: the states are one array indexed by definition, so their order is the definitions' order */
   return (state1 > state2) - (state1 < state2);
}
"""

RANK_ANCHOR = """      return a->def->index - b->def->index;
}
"""
RANK = """      return a->def->index != b->def->index || agx_win32_ties_pinned() ? a->def->index - b->def->index
                                                                       /* TO1: two components of one vector */
                                                                       : (int)a->comp - (int)b->comp;
}
"""

SPILL_ANCHOR = """      return (left->dist > right->dist) - (left->dist < right->dist);
}
"""
SPILL = """   if (left->dist != right->dist || agx_win32_ties_pinned())
      return (left->dist > right->dist) - (left->dist < right->dist);

   /* TO1: every node is a candidate once */
   return (left->node > right->node) - (left->node < right->node);
}
"""


def project_ties(text, function, anchor, replacement, include):
    """one comparator: its anchor, and the kill switch before it"""
    text = once(text, include, '#include <stdlib.h>\n' + include)
    text = once(text, 'static int\n' + function + '(', TIES_PINNED + 'static int\n' + function + '(')
    return once(text, anchor, replacement)


def project_spill(text):
    return project_ties(text, 'cmp_dist', '   else\n' + SPILL_ANCHOR, '\n' + SPILL, '#include "util/bitset.h"\n')


def project_preamble_order(text):
    return project_ties(text, 'candidate_sort', PREAMBLE_SORT_ANCHOR, PREAMBLE_SORT, '#include "util/set.h"\n')


def project_reassociate_order(text):
    return project_ties(text, 'cmp_rank', RANK_ANCHOR, RANK, '#include <stdint.h>\n')


# NIR passes: the Windows runtime and the offline fixture take these two objects ahead of libnir's own
# 12-byte texel buffers past their end. The hardware has no such format: Mesa
# loads in-bounds elements from memory and sends the others to a texel fetch
# at coordinate -1, expecting a zero texel. With the emulated channel code the
# fetch leaves other data in the destination (EXP3223 SRV2A: two words of
# thread 11 and of whole thread groups of four, another number in every
# dispatch). So this format never reaches the hardware: an index past the end
# loads element 0 and drops it for zero; a missing alpha keeps its default.
RGB32_ANCHOR = '''   nir_if *nif = nir_push_if(
      b, nir_iand(b, libagx_texture_is_rgb32(b, desc), nir_inot(b, oob)));

   nir_def *rgb32 = nir_trim_vector(
      b, libagx_texture_load_rgb32(b, desc, coord, nir_imm_bool(b, is_float)),
      nir_tex_instr_result_size(tex));
'''
RGB32 = '''   nir_if *nif = nir_push_if(b, libagx_texture_is_rgb32(b, desc));

   nir_def *zero = nir_imm_int(b, 0);
   nir_def *texel = libagx_texture_load_rgb32(
      b, desc, nir_bcsel(b, oob, zero, coord), nir_imm_bool(b, is_float));
   nir_def *rgb32 = nir_trim_vector(
      b,
      nir_vec4(b, nir_bcsel(b, oob, zero, nir_channel(b, texel, 0)),
               nir_bcsel(b, oob, zero, nir_channel(b, texel, 1)),
               nir_bcsel(b, oob, zero, nir_channel(b, texel, 2)),
               nir_channel(b, texel, 3)),
      nir_tex_instr_result_size(tex));
'''


# C-NARROW (module docstring). agx_expand_tex_to splits the whole temporary, so
# its channel count follows the allocation: 4, or 8 for sparse, when off.
NARROW_ANCHOR = '''static unsigned
agx_expand_tex_to(agx_builder *b, nir_def *def, agx_index src, bool masked)
'''
NARROW_HELPER = '''/* C-NARROW (native-asahi-latency-schedule.py): channels to allocate for a
 * non-sparse, non-gather texture or image result */
static unsigned
agx_win32_tex_channels(agx_builder *b, nir_def *def)
{
   static int mode = -1; /* 0 off, 1 every stage, 2 compute only (default) */
   if (mode < 0) {
      const char *env = getenv("APPLE_AGX_NARROW_TEX");
      mode = !env ? 2 : !strcmp(env, "0") ? 0 : !strcmp(env, "1") ? 1 : 2;
   }
   if (!mode || (mode == 2 && b->shader->stage != MESA_SHADER_COMPUTE))
      return 4;
   return MAX2(util_bitcount(nir_def_components_read(def)), 1u);
}

'''
NARROW_EDITS = (
    ('''   agx_emit_split(b, packed_channels, src,
                  ALIGN_POT(nr_channels, 4) /* XXX: why not nr_channels */);
''', '''   agx_emit_split(b, packed_channels, src, agx_channels(src));
'''),
    ('   agx_index tmp = agx_vec_temp(b->shader, dst.size, sparse ? 8 : 4);',
     '''   agx_index tmp = agx_vec_temp(
      b->shader, dst.size, sparse ? 8 : agx_win32_tex_channels(b, &intr->def));'''),
    ('   agx_index tmp = agx_vec_temp(b->shader, dst.size, instr->is_sparse ? 8 : 4);',
     '''   agx_index tmp = agx_vec_temp(
      b->shader, dst.size,
      instr->is_sparse ? 8
      : instr->op == nir_texop_tg4 ? 4
                                   : agx_win32_tex_channels(b, &instr->def));'''),
)


def project_narrow(text):
    text = once(text, NARROW_ANCHOR, NARROW_HELPER + NARROW_ANCHOR)
    for old, new in NARROW_EDITS:
        text = once(text, old, new)
    return text


# The validator accepts the full width as before, or exactly the masked width.
VALIDATE_ANCHOR = '      return (I->sparse ? 8 : 4) * size;'
VALIDATE = '''      if (!I->sparse && !I->gather &&
          agx_channels(I->dest[d]) == MAX2(util_bitcount(I->mask), 1u))
         return agx_channels(I->dest[d]) * size;
      return (I->sparse ? 8 : 4) * size;'''


def project_validate(text):
    if VALIDATE in text:
        raise RuntimeError('agx_validate.c already projected')
    # SHARED-INDEX: agx_allows_16bit_immediate would also let the optimizer
    # change these instructions, so only the check is told
    text = once(text, '''         bool ldst = agx_allows_16bit_immediate(I);
''', '''         bool ldst = agx_allows_16bit_immediate(I) || (I->op == AGX_OPCODE_LOCAL_LOAD && s == 1) ||
                     (I->op == AGX_OPCODE_LOCAL_STORE && s == 2);
''')
    return once(text, VALIDATE_ANCHOR, VALIDATE)


# A typed buffer UAV of a D3D view starts at buffer_offset_sw elements after the
# descriptor's 16-byte aligned address (build-native-asahi-state.py
# project_buffer_view_offset). lower_buffer_image adds that offset only to
# bindless images ("assume we don't need an offset (GL driver)"), so a load or
# store through a texture state register hit earlier elements (EXP3223 SRV2D).
# Like a buffer texture, a buffer image now needs its descriptor:
# agx_nir_lower_bindings then keeps it bindless.
BUFFER_IMAGE_STORE_ANCHOR = '''         return nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_MS;
'''
BUFFER_IMAGE_STORE = '''         return nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_MS ||
                nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_BUF;
'''
BUFFER_IMAGE_LOAD_ANCHOR = '''         return nir_intrinsic_image_array(intr) ||
                nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_CUBE;
'''
BUFFER_IMAGE_LOAD = '''         return nir_intrinsic_image_array(intr) ||
                nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_CUBE ||
                nir_intrinsic_image_dim(intr) == GLSL_SAMPLER_DIM_BUF;
'''


def project_texel_buffer(text):
    text = once(text, RGB32_ANCHOR, RGB32)
    text = once(text, BUFFER_IMAGE_STORE_ANCHOR, BUFFER_IMAGE_STORE)
    return once(text, BUFFER_IMAGE_LOAD_ANCHOR, BUFFER_IMAGE_LOAD)


# SHARED-INDEX: bits 40-42 of a threadgroup load or store hold the step of its
# index (1, 2 or 4 elements). Mesa leaves them clear, which only ever ran with
# the index 0; that form stays. Bit 47 is not known: Apple mostly sets it, but
# also emits an index without it, as here.
LOCAL_INDEX_ANCHOR = '''         (((uint64_t)(A >> 6)) << 58) | (((uint64_t)(R >> 6)) << 60);

      unsigned size = L ? 8 : 6;
'''
LOCAL_INDEX = '''         (((uint64_t)(A >> 6)) << 58) | (((uint64_t)(R >> 6)) << 60);

      /* SHARED-INDEX (native-asahi-latency-schedule.py) */
      if (Ot && O)
         raw |= BITFIELD64_BIT(40);

      unsigned size = L ? 8 : 6;
'''


# TEX-STATE-IMM: bit 58 of a preamble's texture or sampler state store says that the descriptor's offset is a
# constant. long is 32 bits wide on Windows, so 1ul << 58 lost the bit and the GPU read the offset from a register
# nothing had written: the preshader of the Vulkan copy (EXP3322), very likely also T5 (EXP2323). The pinned compiler
# evidence was made from the windows-overlay copy before that was corrected; evidence made since needs no change.
STATE_STORE_ANCHOR = '''         ((I->src[1].type == AGX_INDEX_IMMEDIATE) ? (1ul << 58) : 0) |
'''
STATE_STORE = '''         ((I->src[1].type == AGX_INDEX_IMMEDIATE) ? (1ull << 58) : 0) |
'''


def project_pack(text):
    if STATE_STORE not in text:
        text = once(text, STATE_STORE_ANCHOR, STATE_STORE)
    return once(text, LOCAL_INDEX_ANCHOR, LOCAL_INDEX)


NIR_FILES = {
    'src/compiler/nir/nir_opt_preamble.c': project_preamble_order,
    'src/compiler/nir/nir_opt_reassociate.c': project_reassociate_order,
}


FILES = {
    'src/asahi/compiler/agx_compiler.h': project_compiler_h,
    'src/asahi/compiler/agx_pressure_schedule.c': project_schedule,
    'src/asahi/compiler/agx_compile.c': lambda text: project_narrow(project_compile(text)),
    'src/asahi/compiler/agx_validate.c': project_validate,
    'src/asahi/compiler/agx_register_allocate.c': project_ra,
    'src/asahi/compiler/agx_insert_waits.c': project_waits,
    'src/asahi/compiler/agx_opt_promote_constants.c': project_promote_constants,
    'src/asahi/compiler/agx_opt_jmp_none.c': project_jmp_none,
    'src/asahi/compiler/agx_spill.c': project_spill,
    'src/asahi/compiler/agx_pack.c': project_pack,
    'src/asahi/compiler/agx_nir_lower_texture.c': project_texel_buffer,
}


def project_bytes(function, data):
    """Apply a projection to file bytes, keeping CRLF line endings (the
    builder's compiler evidence may carry them)."""
    text = data.decode()
    crlf = '\r\n' in text
    if crlf:
        text = text.replace('\r\n', '\n')
    text = function(text)
    if crlf:
        text = text.replace('\n', '\r\n')
    return text.encode()


def project_directory(directory):
    """Project agx_compiler.h, agx_pressure_schedule.c and agx_compile.c of
    one directory in place (build-asahi-runtime-closure.py: the
    compiler-evidence directory, where every compiler unit is compiled beside
    the one agx_compiler.h). Returns {name: (before_sha256, after_sha256)}."""
    import hashlib
    hashes = {}
    for relative, function in FILES.items():
        target = directory / relative.rsplit('/', 1)[1]
        before = target.read_bytes()
        after = project_bytes(function, before)
        target.write_bytes(after)
        hashes[target.name] = (hashlib.sha256(before).hexdigest(), hashlib.sha256(after).hexdigest())
    return hashes


def project_nir_files(mesa, directory):
    """Write the projected NIR passes into directory (created here); returns {path: (before_sha256, after_sha256)}."""
    import hashlib
    directory.mkdir()
    hashes = {}
    for relative, function in NIR_FILES.items():
        before = (mesa / relative).read_bytes()
        target = directory / relative.rsplit('/', 1)[1]
        target.write_bytes(project_bytes(function, before))
        hashes[target] = (hashlib.sha256(before).hexdigest(), hashlib.sha256(target.read_bytes()).hexdigest())
    return hashes
