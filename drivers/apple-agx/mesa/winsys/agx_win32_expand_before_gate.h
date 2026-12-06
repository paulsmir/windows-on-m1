/* SPDX-License-Identifier: MIT
 * B-E (option B, shader/AB line 2026-12-06; APPLE_AGX_D3D12_EXPAND_BEFORE=1, default off): may the GPU stream expansion E of a
 * counted draw run in its own compute batch submitted BEFORE the open compute batch Wb that PF1 would fold it into?
 *
 * D3D12 contract: the expansion is driver work for the draw, recorded after Wb's dispatches. Running E before Wb changes execution
 * order against submission order, which is permitted only when no difference is observable: E reads nothing Wb writes (E sees
 * the values it would see after Wb), Wb reads nothing E writes, and nothing both write (no write-after-write order to keep).
 * Sets are given per BO with byte ranges; a range marked unknown covers the whole BO. A Wb whose read or write set is not
 * completely known (an unplaceable access, driver work with unknown targets) refuses: nothing not proven independent is hoisted.
 *
 * Pure decision, no Mesa types (host test tests/test_expand_before_gate.py with tests/expand_before_gate_fixture.c). The UMD
 * fills the sets from E's launch (arguments, count, index buffer, params / USC-template copy, query addresses, feedback words,
 * stream outputs) and from Wb's recorded accesses. */
#ifndef AGX_WIN32_EXPAND_BEFORE_GATE_H
#define AGX_WIN32_EXPAND_BEFORE_GATE_H

#include <stdint.h>

struct agx_win32_eb_access {
   uint64_t bo;      /* buffer object identity (handle or GPU base) */
   uint64_t lo, hi;  /* byte range [lo, hi) inside the BO */
   unsigned known;   /* 0: the range is unknown - the whole BO */
};

enum agx_win32_eb_refusal {
   AGX_WIN32_EB_HOIST = 0,             /* independent: E may run before Wb */
   AGX_WIN32_EB_WB_WRITES_INPUT = 1,   /* Wb writes something E reads */
   AGX_WIN32_EB_WB_READS_OUTPUT = 2,   /* Wb reads something E writes */
   AGX_WIN32_EB_BOTH_WRITE = 3,        /* both write the same bytes (or BO, ranges unknown) */
   AGX_WIN32_EB_UNPROVEN = 4,          /* Wb's sets are not completely known */
   AGX_WIN32_EB_REASONS = 5,
};

static inline int
agx_win32_eb_overlap(const struct agx_win32_eb_access *a, const struct agx_win32_eb_access *b)
{
   if (a->bo != b->bo)
      return 0;
   if (!a->known || !b->known)
      return 1;
   return a->lo < b->hi && b->lo < a->hi;
}

static inline int
agx_win32_eb_any(const struct agx_win32_eb_access *x, unsigned nx, const struct agx_win32_eb_access *y, unsigned ny)
{
   for (unsigned i = 0; i < nx; ++i)
      for (unsigned j = 0; j < ny; ++j)
         if (agx_win32_eb_overlap(&x[i], &y[j]))
            return 1;
   return 0;
}

/* The refusal (AGX_WIN32_EB_*), 0 = hoist. Checked in a fixed order so a receipt names the first cause. */
static inline unsigned
agx_win32_expand_before_refusal(const struct agx_win32_eb_access *e_reads, unsigned n_er,
                                const struct agx_win32_eb_access *e_writes, unsigned n_ew,
                                const struct agx_win32_eb_access *wb_reads, unsigned n_wr,
                                const struct agx_win32_eb_access *wb_writes, unsigned n_ww,
                                unsigned wb_sets_complete)
{
   if (!wb_sets_complete)
      return AGX_WIN32_EB_UNPROVEN;
   if (agx_win32_eb_any(e_reads, n_er, wb_writes, n_ww))
      return AGX_WIN32_EB_WB_WRITES_INPUT;
   if (agx_win32_eb_any(e_writes, n_ew, wb_reads, n_wr))
      return AGX_WIN32_EB_WB_READS_OUTPUT;
   if (agx_win32_eb_any(e_writes, n_ew, wb_writes, n_ww))
      return AGX_WIN32_EB_BOTH_WRITE;
   return AGX_WIN32_EB_HOIST;
}

#endif
