/*
 * Apple DART (IOMMU) table and register planning, first-generation layout
 * (machine table dart_type).  Facts: m1n1 src/dart.c (MIT) first-generation parameters - 16 KiB pages, L1/L2
 * tables of 2048 64-bit entries, PTE offset [39:14], SP_END [51:40] = 0xfff,
 * DISABLE_SP bit1, VALID bit0; per-stream TCR at 0x100 + 4*sid (bit7
 * TRANSLATE_ENABLE, bits 8/12 bypass), TTBR at 0x200 + 16*sid + 4*i
 * (bit31 VALID, [30:0] = PA >> 12); ENABLED_STREAMS 0xfc; CONFIG 0x60 bit15
 * LOCK; TLB invalidate = STREAM_SELECT(0x34) <- BIT(sid), STREAM_COMMAND(0x20)
 * <- bit20, poll bit2 BUSY clear.  Other DART generations get their own
 * backend selected by aa_dart_type (machine table), never by SoC name.
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_DART_PAGE 0x4000u
#define AA_DART_TABLE_ENTRIES 2048u
#define AA_DART_REG_STREAM_COMMAND 0x20u
#define AA_DART_STREAM_COMMAND_BUSY 0x4u
#define AA_DART_STREAM_COMMAND_INVALIDATE 0x100000u
#define AA_DART_REG_STREAM_SELECT 0x34u
#define AA_DART_REG_ERROR 0x40u /* bit 31 a fault is recorded, 27:24 its stream, 4:0 read, write, no PTE, no PMD, no TTBR */
#define AA_DART_REG_ERROR_ADDR_LO 0x50u /* the device address of that fault */
#define AA_DART_REG_ERROR_ADDR_HI 0x54u
#define AA_DART_REG_CONFIG 0x60u
#define AA_DART_CONFIG_LOCK 0x8000u
#define AA_DART_REG_ENABLED_STREAMS 0xfcu
#define AA_DART_REG_TCR(sid) (0x100u + 4u * (sid))
#define AA_DART_TCR_TRANSLATE_ENABLE 0x80u
#define AA_DART_TCR_BYPASS_MASK 0x1100u
#define AA_DART_REG_TTBR(sid, i) (0x200u + 16u * (sid) + 4u * (i))
#define AA_DART_TTBR_VALID 0x80000000u
#define AA_DART_MAX_STREAMS 16u

/* Leaf PTE for a 16 KiB page at pa (0 if pa is not page aligned / too high). */
uint64_t AaDartPte(uint64_t pa);
/* L1 entry pointing at an L2 table at l2_pa. */
uint64_t AaDartL1Entry(uint64_t l2_pa);
/* Indices of an IOVA: l1 (32 MiB granule) and l2 (16 KiB). */
uint32_t AaDartL1Index(uint64_t iova);
uint32_t AaDartL2Index(uint64_t iova);

/*
 * Stream bring-up: enable the stream bit, TTBR[0] <- L1 table, TTBR[1..3]
 * cleared, TCR <- translate (never bypass), TLB invalidate for this stream
 * only.  The executor must check CONFIG.LOCK first (AaDartLocked) and fail
 * closed when set.
 */
int AaDartPlanStreamEnable(uint32_t sid, uint64_t l1_pa, struct aa_plan *plan);
/* Invalidate this stream's TLB (after PTE changes). */
int AaDartPlanInvalidate(uint32_t sid, struct aa_plan *plan);
/* The cached translations of all streams at once (Linux apple_dart_hw_reset selects every stream); no table, TCR or
 * TTBR changes.  Used by the S-RING test build only. */
int AaDartPlanInvalidateAll(struct aa_plan *plan);
/* 1: an entry of the range [iova, iova + bytes) already leads to other memory than [pa, pa + bytes), or the range
 * leaves the one table at l2, or an argument is not usable.  Used by the S-RING test build only. */
int AaDartRangeBusy(const volatile uint64_t *l2, uint64_t iova, uint64_t pa, uint64_t bytes);
/* Stream teardown: TCR <- 0 (translation off, no bypass), TTBRs invalid, invalidate. */
int AaDartPlanStreamDisable(uint32_t sid, struct aa_plan *plan);
int AaDartLocked(uint32_t config_value);
/* The physical address of a table or page entry's target; 0 when the entry is not valid. */
uint64_t AaDartEntryPa(uint64_t entry);
/* The physical address of the L1 table a TTBR value names; 0 when it is not valid. */
uint64_t AaDartTtbrPa(uint32_t ttbr);

/* True if [pa, pa+len) may be used for audio DMA: inside the identity RAM
 * range, outside the alias backing, 16 KiB aligned. */
int AaDmaRangeAllowed(uint64_t pa, uint64_t len, uint64_t ram_base, uint64_t ram_end,
                      uint64_t alias_pa, uint64_t alias_size);

#ifdef __cplusplus
}
#endif
