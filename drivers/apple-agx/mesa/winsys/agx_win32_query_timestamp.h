/* SPDX-License-Identifier: MIT */
#pragma once

/* One source per live Asahi batch; the caller must check AGX_MAX_BATCHES. */
#define AGX_WIN32_QUERY_TIMESTAMP_MAX_SOURCES 128u

/* GPU-COLD-3 §9 (T): one launch resolves a ResolveQueryData range of timestamp queries. One descriptor per query, laid
 * out identically for the OpenCL kernel and the C caller; the per-query reduction equals
 * libagx_win32_query_timestamp's. The caller uses the range only for 2..RANGE_MAX queries. */
#define AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX 64u
struct agx_win32_query_timestamp_range_desc {
   uint64_t addresses_gpu;   /* the query's producer timestamp addresses (count of them) */
   uint64_t seed;            /* the immutable End seed */
   uint64_t destination_gpu; /* the query's 8-byte result */
   uint32_t count;
   uint32_t pad;
};
