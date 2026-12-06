/* tests/test_expand_before_gate.py: cases of the B-E hoist gate (agx_win32_expand_before_gate.h). Prints one line per case
 * "CASE <name> got <refusal> want <refusal> PASS|FAIL" and "EB_GATE_FIXTURE PASS|FAIL". With -DPLANT_FALSE a deliberately wrong
 * expectation is added, which must make the fixture FAIL (the harness proves the checks are live, also under -DNDEBUG). */
#include <stdio.h>
#include "agx_win32_expand_before_gate.h"

#define A(bo, lo, hi) {(bo), (lo), (hi), 1u}
#define W(bo) {(bo), 0u, 0u, 0u}
#define N(x) (unsigned)(sizeof(x) / sizeof((x)[0]))

static int fails;

static void
check(const char *name, unsigned got, unsigned want)
{
   printf("CASE %s got %u want %u %s\n", name, got, want, got == want ? "PASS" : "FAIL");
   if (got != want)
      ++fails;
}

int
main(void)
{
   /* E: reads args (BO 10 [0,64)), count (BO 11 [0,4)), index buffer (BO 12 whole), params copy (BO 20 [0,256));
    *    writes stream (BO 30 whole), pipelines (BO 31 whole), feedback (BO 40 [8,16)) */
   const struct agx_win32_eb_access er[] = {A(10, 0, 64), A(11, 0, 4), W(12), A(20, 0, 256)};
   const struct agx_win32_eb_access ew[] = {W(30), W(31), A(40, 8, 16)};
   /* Wb (C4): reads a texture (BO 50) and constants (BO 20 [512,768)), writes one image (BO 60) */
   const struct agx_win32_eb_access wr_ok[] = {W(50), A(20, 512, 768)};
   const struct agx_win32_eb_access ww_ok[] = {W(60)};
   check("independent", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_ok, N(ww_ok), 1), 0);
   /* planted: Wb writes an input of E (the count) -> fold */
   const struct agx_win32_eb_access ww_in[] = {W(60), A(11, 0, 4)};
   check("wb_writes_count", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_in, N(ww_in), 1), 1);
   /* planted: Wb writes a constant buffer E's params copy reads, by sub-range overlap -> fold */
   const struct agx_win32_eb_access ww_cb[] = {A(20, 192, 320)};
   check("wb_writes_params_subrange", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_cb, N(ww_cb), 1), 1);
   /* the same BO, disjoint proven sub-ranges -> hoist */
   const struct agx_win32_eb_access ww_cb_disjoint[] = {A(20, 256, 320)};
   check("wb_writes_params_disjoint", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_cb_disjoint,
                                                                      N(ww_cb_disjoint), 1), 0);
   /* aliasing with an unknown range on one side -> fold */
   const struct agx_win32_eb_access ww_alias[] = {W(10)};
   check("wb_writes_args_bo_unknown_range", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_alias,
                                                                            N(ww_alias), 1), 1);
   /* planted: Wb reads an output of E (the feedback words) -> fold */
   const struct agx_win32_eb_access wr_out[] = {W(50), A(40, 12, 20)};
   check("wb_reads_feedback", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_out, N(wr_out), ww_ok, N(ww_ok), 1), 2);
   /* both write the stream BO -> fold */
   const struct agx_win32_eb_access ww_out[] = {W(30)};
   check("both_write_stream", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_out, N(ww_out), 1), 3);
   /* Wb's sets not completely known -> fold */
   check("wb_sets_unknown", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_ok, N(ww_ok), 0), 4);
   /* no Wb accesses at all, sets known -> hoist */
   check("wb_empty", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, 0, ww_ok, 0, 1), 0);
#ifdef PLANT_FALSE
   check("planted_false_expectation", agx_win32_expand_before_refusal(er, N(er), ew, N(ew), wr_ok, N(wr_ok), ww_in, N(ww_in), 1), 0);
#endif
   printf("EB_GATE_FIXTURE %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
