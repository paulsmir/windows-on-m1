/* SPDX-License-Identifier: MIT
 * GPU-COLD-3 §9 (T): how the owner records a ResolveQueryData of a timestamp heap when the range resolve is on
 * (APPLE_AGX_D3D12_RESOLVE_RANGE=1). Today every query is one launch (get_query_result_resource) and every missing
 * query one 8-byte clear_buffer, each followed by Asahi's full CDM barrier. The plan splits the resolved range into
 * runs: consecutive present queries -> RANGE (one libagx_win32_query_timestamp_range launch for 2..max of them) or
 * SINGLE (one query, the existing path); consecutive missing queries -> ZERO (one clear_buffer of 8 x count bytes).
 * The destination bytes are the same: query i of the range still lands at offset + 8 i.
 * Plain C, header-only: C, C++ and the host tests.
 */
#ifndef AGX_WIN32_RESOLVE_RANGE_H
#define AGX_WIN32_RESOLVE_RANGE_H

enum {
   AGX_WIN32_RESOLVE_RANGE = 0,  /* First..First+Count-1 with one range launch */
   AGX_WIN32_RESOLVE_SINGLE = 1, /* one present query, the per-query path */
   AGX_WIN32_RESOLVE_ZERO = 2,   /* Count missing queries, one clear */
};

typedef struct AGX_WIN32_RESOLVE_RUN {
   unsigned First, Count, Kind;
} AGX_WIN32_RESOLVE_RUN;

/* queries[0..n): the heap's query objects of the resolved range (NULL = never written). max >= 2: the range
 * kernel's cap. Returns the run count (<= n), or 0 for n == 0, invalid input or a run list that would not fit cap
 * (the caller then keeps the per-query path). */
static inline unsigned
AgxWin32ResolvePlan(const void *const *queries, unsigned n, unsigned max, AGX_WIN32_RESOLVE_RUN *runs, unsigned cap)
{
   unsigned i = 0u, count = 0u;
   if (!n || !queries || !runs || max < 2u)
      return 0u;
   while (i < n) {
      unsigned j = i;
      const int present = queries[i] != 0;
      while (j < n && (queries[j] != 0) == present && (!present || j - i < max))
         ++j;
      if (count == cap)
         return 0u;
      runs[count].First = i;
      runs[count].Count = j - i;
      runs[count].Kind = !present ? AGX_WIN32_RESOLVE_ZERO : (j - i >= 2u ? AGX_WIN32_RESOLVE_RANGE : AGX_WIN32_RESOLVE_SINGLE);
      ++count;
      i = j;
   }
   return count;
}

#endif
