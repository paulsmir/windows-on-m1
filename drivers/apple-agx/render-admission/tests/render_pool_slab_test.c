#include "render_pool_slab.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS ADMISSION_POOL_SLAB_SLOTS
#define ES ADMISSION_POOL_EMERGENCY_SLABS /* R1 reserve, in slabs */
static unsigned news, frees, fail_new_at, low_memory, growth_checks, fail_growth_at;
#define LIVE_SLABS 256u
static ADMISSION_POOL_SLAB *live_slabs[LIVE_SLABS];

static ADMISSION_POOL_SLAB *fake_new(void *context)
{
    (void)context;
    if (fail_new_at && news + 1 == fail_new_at) {
        ++news;
        return 0;
    }
    ADMISSION_POOL_SLAB *s = calloc(1, sizeof(*s));
    assert(s);
    s->Handle = (void *)(unsigned long)(news + 1);
    for (unsigned i = 0; i < SLOTS; ++i)
        s->Pa[i] = 0x900000000ULL + (unsigned long long)news * 0x200000ULL + i * 0x10000ULL;
    assert(news < LIVE_SLABS);
    live_slabs[news++] = s;
    return s;
}

static void fake_free(void *context, ADMISSION_POOL_SLAB *slab)
{
    (void)context;
    assert(slab->Live == 0);
    for (unsigned i = 0; i < LIVE_SLABS; ++i)
        if (live_slabs[i] == slab)
            live_slabs[i] = 0;
    ++frees;
    free(slab);
}

static int fake_may_grow(void *context)
{
    (void)context;
    ++growth_checks;
    return !low_memory && (!fail_growth_at || growth_checks < fail_growth_at);
}

/* R1: the pool's two emergency-reserve samples (pool_windows.c:
 * AdmissionPoolMayRefill, AdmissionPoolMayDraw). */
static unsigned may_refill, refill_checks, may_draw, draw_checks;
static int fake_may_refill(void *context)
{
    (void)context;
    ++refill_checks;
    return (int)may_refill;
}
static int fake_may_draw(void *context)
{
    (void)context;
    ++draw_checks;
    return (int)may_draw;
}

static ADMISSION_POOL_SLABS slabs;

static void reset(unsigned long long spare)
{
    AdmissionPoolSlabDrain(&slabs);
    memset(&slabs, 0, sizeof(slabs));
    memset(live_slabs, 0, sizeof(live_slabs));
    news = frees = fail_new_at = low_memory = growth_checks = fail_growth_at = 0;
    may_refill = refill_checks = may_draw = draw_checks = 0;
    slabs.NewSlab = fake_new;
    slabs.FreeSlab = fake_free;
    slabs.SpareLimit = spare;
}

static void test_one_slab_serves_32_granules(void)
{
    ADMISSION_POOL_SLAB *s[40];
    unsigned slot[40];
    reset(0);
    assert(AdmissionPoolSlabTake(&slabs, 3, s, slot));
    assert(news == 1 && s[0] == s[2] && s[0]->Live == 3);
    /* Distinct slots with 64 KiB-aligned addresses. */
    assert(slot[0] != slot[1] && slot[1] != slot[2]);
    for (unsigned i = 0; i < 3; ++i)
        assert(!(s[i]->Pa[slot[i]] & 0xffff));
    assert(AdmissionPoolSlabTake(&slabs, 29, s + 3, slot + 3));
    assert(news == 1 && s[3]->Live == 32 && s[3]->FreeMask == 0);
    /* The 33rd granule needs a second slab. */
    assert(AdmissionPoolSlabTake(&slabs, 1, s + 32, slot + 32));
    assert(news == 2 && s[32] != s[0] && slabs.Stats.Slabs == 2);
}

static void test_packing_prefers_partly_used_slabs(void)
{
    ADMISSION_POOL_SLAB *s[64];
    unsigned slot[64];
    reset(1);
    assert(AdmissionPoolSlabTake(&slabs, 40, s, slot)); /* slabs A (32) and B (8) */
    assert(news == 2);
    ADMISSION_POOL_SLAB *a = s[0], *b = s[39];
    assert(a != b && b->Live == 8);
    /* Free 4 slots of A: a new request fills B first (more used? no: B has
     * 8 live, A has 28) -- the most used partial slab is A. */
    for (unsigned i = 0; i < 4; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    assert(a->Live == 28);
    ADMISSION_POOL_SLAB *t[4];
    unsigned ts[4];
    assert(AdmissionPoolSlabTake(&slabs, 4, t, ts));
    for (unsigned i = 0; i < 4; ++i)
        assert(t[i] == a);
    assert(news == 2 && a->Live == 32);
}

static void test_empty_slabs_return_beyond_the_spare(void)
{
    ADMISSION_POOL_SLAB *s[96];
    unsigned slot[96];
    reset(1);
    assert(AdmissionPoolSlabTake(&slabs, 96, s, slot)); /* three full slabs */
    assert(news == 3);
    for (unsigned i = 0; i < 32; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    /* One empty slab is kept as the spare. */
    assert(frees == 0 && slabs.Empty == 1);
    for (unsigned i = 32; i < 64; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    assert(frees == 1 && slabs.Empty == 1 && slabs.Stats.Slabs == 2);
    /* The spare serves the next commit without Windows. */
    ADMISSION_POOL_SLAB *t[1];
    unsigned ts[1];
    assert(AdmissionPoolSlabTake(&slabs, 1, t, ts));
    assert(news == 3 && slabs.Empty == 0);
}

static void test_take_is_all_or_nothing(void)
{
    ADMISSION_POOL_SLAB *s[64];
    unsigned slot[64];
    reset(0);
    assert(AdmissionPoolSlabTake(&slabs, 30, s, slot));
    fail_new_at = 2; /* the second slab cannot be had */
    assert(!AdmissionPoolSlabTake(&slabs, 10, s + 30, slot + 30));
    assert(slabs.Stats.NewSlabFailures == 1 && s[0]->Live == 30);
    /* The two slots taken from the first slab went back. */
    assert(s[0]->FreeMask == 0xc0000000u);
    fail_new_at = 0;
    assert(AdmissionPoolSlabTake(&slabs, 10, s + 30, slot + 30));
    assert(s[0]->Live == 32 && slabs.Stats.Slabs == 2);
}

static void test_drain(void)
{
    ADMISSION_POOL_SLAB *s[40];
    unsigned slot[40];
    reset(2);
    assert(AdmissionPoolSlabTake(&slabs, 40, s, slot));
    for (unsigned i = 0; i < 40; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    assert(frees == 0 && slabs.Empty == 2);
    AdmissionPoolSlabDrain(&slabs);
    assert(frees == 2 && slabs.List == 0 && slabs.Stats.Slabs == 0);
}

/* M2-f5: a live allocation's pages are reserved when it is created, so a
 * later placement never needs Windows (the paging path cannot fail for
 * memory) and a refusal is reported at creation (STATUS_NO_MEMORY). */
static void test_reserve_backs_later_takes(void)
{
    ADMISSION_POOL_SLAB *s[40];
    unsigned slot[40];
    reset(0);
    slabs.ReserveCap = 1000;
    assert(AdmissionPoolSlabReserve(&slabs, 40));
    assert(news == 2 && slabs.Stats.Slabs == 2 && slabs.Reserved == 40);
    fail_new_at = 3; /* Windows has no pages from here on */
    assert(AdmissionPoolSlabTake(&slabs, 40, s, slot));
    assert(news == 2 && slabs.Stats.NewSlabFailures == 0);
    /* Released slots stay held while the reservation covers them. */
    for (unsigned i = 0; i < 40; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    assert(frees == 0 && slabs.Stats.Slabs == 2);
    assert(AdmissionPoolSlabTake(&slabs, 40, s, slot));
    for (unsigned i = 0; i < 40; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    /* Ending the reservation returns the slabs beyond the spare. */
    AdmissionPoolSlabUnreserve(&slabs, 40);
    assert(slabs.Reserved == 0 && frees == 2 && slabs.Stats.Slabs == 0);
}

static void test_reserve_failure_is_all_or_nothing(void)
{
    reset(0);
    slabs.ReserveCap = 1000;
    assert(AdmissionPoolSlabReserve(&slabs, 10));
    fail_new_at = 3; /* the third slab cannot be had */
    assert(!AdmissionPoolSlabReserve(&slabs, 60));
    assert(slabs.Reserved == 10 && slabs.Stats.ReserveFailures == 1);
    /* The second slab taken for the refused reservation went back. */
    assert(slabs.Stats.Slabs == 1 && frees == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Failed creation must not retain newly allocated pages as the spare cache.
 * Both a physical failure and a headroom veto after partial growth must undo
 * only that transaction, preserving older promises, slots and cached slabs. */
static void test_failed_growth_returns_new_slabs_even_with_spare_cache(void)
{
    for (unsigned pressure = 0; pressure != 2; ++pressure) {
        ADMISSION_POOL_SLAB *s[1];
        unsigned slot[1];
        reset(1);
        slabs.ReserveCap = 128;
        slabs.MayGrow = fake_may_grow;
        assert(AdmissionPoolSlabReserve(&slabs, 32));
        assert(AdmissionPoolSlabTake(&slabs, 1, s, slot));
        if (pressure) fail_growth_at = 3;
        else fail_new_at = 3;
        assert(!AdmissionPoolSlabReserve(&slabs, 64));
        assert(slabs.Reserved == 32 && slabs.Stats.PeakReserved == 32);
        assert(slabs.Stats.Slabs == 1 && frees == 1 && slabs.Empty == 0);
        assert(slabs.List == s[0] && s[0]->Live == 1);
        assert(slabs.Stats.ReserveFailures == 1);
        assert(slabs.Stats.FloorRefusals == pressure);
        assert(slabs.Stats.NewSlabFailures == !pressure);
        AdmissionPoolSlabGive(&slabs, s[0], slot[0]);
        assert(slabs.Stats.Slabs == 1); /* older promise still covered */
    }
    /* Rollback is not a global cache trim: retain preexisting spares. */
    reset(2);
    slabs.ReserveCap = 128;
    ADMISSION_POOL_SLAB *s[33];
    unsigned slot[33];
    assert(AdmissionPoolSlabTake(&slabs, 33, s, slot));
    for (unsigned i = 0; i != 33; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    ADMISSION_POOL_SLAB *old_head = slabs.List;
    fail_new_at = 4;
    assert(!AdmissionPoolSlabReserve(&slabs, 128));
    assert(slabs.Reserved == 0 && slabs.Empty == 2 && slabs.Stats.Slabs == 2);
    assert(slabs.List == old_head && frees == 1);
    /* No preexisting list: unwind more than one newly allocated slab. */
    for (unsigned pressure = 0; pressure != 2; ++pressure) {
        reset(3);
        slabs.ReserveCap = 128;
        slabs.MayGrow = fake_may_grow;
        if (pressure) fail_growth_at = 3;
        else fail_new_at = 3;
        assert(!AdmissionPoolSlabReserve(&slabs, 96));
        assert(slabs.Reserved == 0 && slabs.Stats.PeakReserved == 0);
        assert(slabs.List == 0 && slabs.Empty == 0 && slabs.Stats.Slabs == 0);
        assert(frees == 2 && slabs.Stats.FreedSlabs == 2);
        assert(slabs.Stats.NewSlabs == 2 && slabs.Stats.ReserveFailures == 1);
        assert(slabs.Stats.FloorRefusals == pressure);
        assert(slabs.Stats.NewSlabFailures == !pressure);
    }
}

static void test_reserve_is_capped_at_the_segment(void)
{
    ADMISSION_POOL_SLAB *s[64];
    unsigned slot[64];
    reset(0);
    slabs.ReserveCap = 64; /* two slabs: the whole segment */
    assert(AdmissionPoolSlabReserve(&slabs, 50));
    fail_new_at = 3;
    /* Beyond the segment VidMm cannot place more, so no pages are needed. */
    assert(AdmissionPoolSlabReserve(&slabs, 50));
    assert(slabs.Reserved == 100 && slabs.Stats.Slabs == 2 && news == 2);
    assert(slabs.Stats.PeakReserved == 100);
    assert(AdmissionPoolSlabTake(&slabs, 64, s, slot));
    for (unsigned i = 0; i < 64; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    /* 40 reserved slots still need both slabs; 20 need one. */
    AdmissionPoolSlabUnreserve(&slabs, 60);
    assert(slabs.Stats.Slabs == 2 && frees == 0);
    AdmissionPoolSlabUnreserve(&slabs, 20);
    assert(slabs.Stats.Slabs == 1 && frees == 1);
    AdmissionPoolSlabUnreserve(&slabs, 100); /* clamps at zero */
    assert(slabs.Reserved == 0 && slabs.Stats.Slabs == 0);
}

/* M2-f7 (EXP1304/EXP1305: the guest starved under PRESSURE): while Windows
 * reports low memory a reservation takes no slab and is refused, so
 * CreateAllocation fails with STATUS_NO_MEMORY instead of the pool draining
 * the last free pages; slabs already held still serve it, and the paging
 * path (Take) is not gated. */
static void test_reserve_keeps_the_windows_memory_floor(void)
{
    ADMISSION_POOL_SLAB *s[40];
    unsigned slot[40];
    reset(0);
    slabs.ReserveCap = 1000;
    slabs.MayGrow = fake_may_grow;
    assert(AdmissionPoolSlabReserve(&slabs, 20));
    assert(news == 1);
    low_memory = 1;
    /* Covered by the slab already held: no Windows pages needed. */
    assert(AdmissionPoolSlabReserve(&slabs, 10));
    assert(news == 1 && slabs.Reserved == 30);
    assert(!AdmissionPoolSlabReserve(&slabs, 40));
    assert(news == 1 && slabs.Reserved == 30);
    assert(slabs.Stats.ReserveFailures == 1 && slabs.Stats.FloorRefusals == 1);
    assert(slabs.Stats.NewSlabFailures == 0);
    /* A placement beyond the reservation (a move's overlap) still asks. */
    assert(AdmissionPoolSlabTake(&slabs, 40, s, slot));
    assert(news == 2);
    for (unsigned i = 0; i < 40; ++i)
        AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
    low_memory = 0;
    assert(AdmissionPoolSlabReserve(&slabs, 40));
    assert(slabs.Reserved == 70);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * Reservation addition must not wrap and erase an existing backing promise.
 * Reject before allocator callbacks; preserve backing for later paging even
 * when an oversized request arrives while Windows refuses further growth. */
static void test_reserve_overflow_preserves_backing(void)
{
    ADMISSION_POOL_SLAB *s[1];
    unsigned slot[1];
    reset(0);
    slabs.ReserveCap = 64;
    slabs.MayGrow = fake_may_grow;
    assert(AdmissionPoolSlabReserve(&slabs, 1));
    low_memory = 1;
    assert(!AdmissionPoolSlabReserve(&slabs, ~0ULL));
    assert(slabs.Reserved == 1 && slabs.Stats.PeakReserved == 1);
    assert(slabs.Stats.ReserveFailures == 1 && slabs.Stats.FloorRefusals == 0);
    assert(news == 1 && frees == 0 && growth_checks == 1);
    AdmissionPoolSlabUnreserve(&slabs, 0);
    assert(slabs.Stats.Slabs == 1);
    assert(AdmissionPoolSlabTake(&slabs, 1, s, slot));
    AdmissionPoolSlabGive(&slabs, s[0], slot[0]);
    assert(news == 1 && frees == 0);
    /* The largest representable total is valid; only the next unit fails. */
    assert(AdmissionPoolSlabReserve(&slabs, 31));
    slabs.ReserveCap = 32;
    assert(AdmissionPoolSlabReserve(&slabs, ~0ULL - 32));
    assert(slabs.Reserved == ~0ULL);
    assert(AdmissionPoolSlabReserve(&slabs, 0));
    assert(!AdmissionPoolSlabReserve(&slabs, 1));
    assert(slabs.Reserved == ~0ULL && news == 1 && frees == 0);
    AdmissionPoolSlabUnreserve(&slabs, ~0ULL);
    assert(slabs.Reserved == 0 && frees == 1);
}

/* R1 fixture: a pool with the emergency reserve configured (ES slabs). */
static void reset_emergency(void)
{
    reset(0);
    slabs.ReserveCap = 100000;
    slabs.MayGrow = fake_may_grow;
    slabs.MayRefill = fake_may_refill;
    slabs.MayDraw = fake_may_draw;
    slabs.EmergencyTarget = ADMISSION_POOL_EMERGENCY_SLABS;
    may_draw = 1;
}
static void fill_emergency(void)
{
    may_refill = 1;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == ADMISSION_POOL_EMERGENCY_SLABS);
    assert(slabs.EmergencySlabs == ADMISSION_POOL_EMERGENCY_SLABS);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 rule 3 (EXP1911: DWM starved under a low floor): the emergency reserve
 * takes a slab only on a sample that allows it and NEVER while that sample
 * refuses (LowMemoryCondition set); without the sampler it takes nothing;
 * one call takes at most MaxNew slabs; it stops at the target. */
static void test_emergency_reserve_is_taken_only_when_memory_is_not_low(void)
{
    reset_emergency();
    assert(ES == 16u); /* 16 x 2 MiB = 32 MiB */
    may_refill = 0;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 0);
    assert(news == 0 && slabs.EmergencySlabs == 0 && refill_checks == 1);
    may_refill = 1;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, 8) == 8);
    assert(news == 8 && slabs.EmergencySlabs == 8 && slabs.Stats.Slabs == 8);
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, 0) == 0 && news == 8);
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == ES - 8);
    assert(news == ES && slabs.EmergencySlabs == ES && slabs.Stats.EmergencyRefills == ES);
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 0 && news == ES);
    /* Windows has no page: the reserve stays where it is. */
    reset_emergency();
    may_refill = 1;
    fail_new_at = 3;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 2);
    assert(slabs.EmergencySlabs == 2 && slabs.Stats.Slabs == 2);
    assert(slabs.Stats.NewSlabFailures == 1);
    /* No sampler, or no target: nothing is ever taken. */
    reset_emergency();
    slabs.MayRefill = 0;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 0 && news == 0);
    reset_emergency();
    slabs.EmergencyTarget = 0;
    may_refill = 1;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 0 && news == 0);
    assert(AdmissionPoolSlabEmergencyRefill(0, 1) == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 rule 3: pressure reclaim (SpareLimit 0 + Unreserve(0), exactly
 * AdmissionPoolReclaimLocked) and every later trim must leave the reserve's
 * slabs; only ordinary surplus goes back to Windows. */
static void test_pressure_reclaim_leaves_the_emergency_reserve(void)
{
    reset_emergency();
    fill_emergency();
    assert(!AdmissionPoolSlabHasSurplus(&slabs, 0));
    AdmissionPoolSlabUnreserve(&slabs, 0);
    assert(frees == 0 && slabs.Stats.Slabs == ES && slabs.EmergencySlabs == ES);
    /* An ordinary allocation comes and goes: its slabs return, the reserve stays. */
    assert(AdmissionPoolSlabReserve(&slabs, 3 * SLOTS));
    assert(news == ES + 3 && slabs.Stats.Slabs == ES + 3);
    AdmissionPoolSlabUnreserve(&slabs, 3 * SLOTS);
    assert(frees == 3 && slabs.Stats.Slabs == ES && slabs.EmergencySlabs == ES);
    AdmissionPoolSlabUnreserve(&slabs, 0);
    assert(frees == 3);
    /* The ordinary spare cache is counted beside the reserve, not out of it:
     * SpareLimit 2 keeps two empty slabs more, the prefill still wants them,
     * and pressure (SpareLimit 0) returns exactly those two. */
    slabs.SpareLimit = 2;
    assert(AdmissionPoolSlabPrefillWants(&slabs) == 2);
    assert(AdmissionPoolSlabReserve(&slabs, 3 * SLOTS));
    AdmissionPoolSlabUnreserve(&slabs, 3 * SLOTS);
    assert(slabs.Stats.Slabs == ES + 2 && frees == 4);
    assert(AdmissionPoolSlabPrefillWants(&slabs) == 0);
    assert(AdmissionPoolSlabHasSurplus(&slabs, 1) && !AdmissionPoolSlabHasSurplus(&slabs, 2));
    slabs.SpareLimit = 0;
    AdmissionPoolSlabUnreserve(&slabs, 0);
    assert(slabs.Stats.Slabs == ES && frees == 6 && slabs.EmergencySlabs == ES);
    /* Slots that outlive their promise do not eat the reserve either. */
    {
        ADMISSION_POOL_SLAB *s[SLOTS];
        unsigned slot[SLOTS];
        assert(AdmissionPoolSlabReserve(&slabs, SLOTS));
        assert(AdmissionPoolSlabTake(&slabs, SLOTS, s, slot));
        AdmissionPoolSlabUnreserve(&slabs, SLOTS);
        assert(slabs.Stats.Slabs == ES + 1 && slabs.LiveSlots == SLOTS);
        for (unsigned i = 0; i < SLOTS; ++i)
            AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
        assert(slabs.Stats.Slabs == ES && slabs.LiveSlots == 0);
    }
    AdmissionPoolSlabDrain(&slabs);
    assert(slabs.EmergencySlabs == 0 && slabs.Stats.Slabs == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 rule 4: at a floor refusal a must-complete reservation is covered from
 * the reserve (partly, exactly, after partial growth) without one Windows
 * page; an ordinary reservation never draws; a request larger than what the
 * reserve holds takes exactly today's refusal path (promise rolled back,
 * ReserveFailures and FloorRefusals counted) and leaves the reserve whole. */
static void test_must_complete_draws_on_the_emergency_reserve(void)
{
    reset_emergency();
    fill_emergency();
    assert(AdmissionPoolSlabReserve(&slabs, 20)); /* 12 slots of this slab stay free */
    assert(news == ES + 1);
    low_memory = 1;
    /* Ordinary: refused as today, the reserve untouched and not even asked. */
    assert(!AdmissionPoolSlabReserve(&slabs, 40));
    assert(!AdmissionPoolSlabReserveEx(&slabs, 40, 0u));
    assert(slabs.EmergencySlabs == ES && draw_checks == 0);
    assert(slabs.Stats.ReserveFailures == 2 && slabs.Stats.FloorRefusals == 2);
    assert(slabs.Stats.MustCompleteDraws == 0 && slabs.Stats.MustCompleteExhausted == 0);
    /* Partial: 12 held slots + one reserve slab cover 40. */
    assert(AdmissionPoolSlabReserveEx(&slabs, 40, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Reserved == 60 && slabs.EmergencySlabs == ES - 1 && news == ES + 1);
    assert(slabs.Stats.MustCompleteDraws == 1 && slabs.Stats.MustCompleteDrawSlabs == 1);
    assert(slabs.Stats.ReserveFailures == 2 && slabs.Stats.FloorRefusals == 2);
    assert(slabs.Stats.Slabs == ES + 1); /* the drawn slab is an ordinary held slab now */
    /* Covered by held slots (4 left): no floor, no draw. */
    assert(AdmissionPoolSlabReserveEx(&slabs, 4, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == ES - 1 && slabs.Stats.MustCompleteDraws == 1);
    /* Too large (ES slabs wanted, ES - 1 held): today's path, nothing drawn. */
    assert(!AdmissionPoolSlabReserveEx(&slabs, ES * SLOTS, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Reserved == 64 && slabs.EmergencySlabs == ES - 1 && news == ES + 1 && frees == 0);
    assert(slabs.Stats.MustCompleteExhausted == 1 && slabs.Stats.MustCompleteDraws == 1);
    assert(slabs.Stats.ReserveFailures == 3 && slabs.Stats.FloorRefusals == 3);
    /* Exact: all ES - 1 remaining slabs. */
    assert(AdmissionPoolSlabReserveEx(&slabs, (ES - 1) * SLOTS, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == 0 && news == ES + 1 && slabs.Stats.Slabs == ES + 1);
    assert(slabs.Stats.MustCompleteDraws == 2 && slabs.Stats.MustCompleteDrawSlabs == ES);
    /* Exhausted: fail closed, exactly an ordinary floor refusal. */
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.MustCompleteExhausted == 2 && slabs.Reserved == 64 + (ES - 1) * SLOTS);
    assert(slabs.Stats.ReserveFailures == 4 && slabs.Stats.FloorRefusals == 4);
    /* NEVER refilled while memory is low; refilled on the first allowed sample. */
    may_refill = 0;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == 0);
    assert(slabs.EmergencySlabs == 0 && news == ES + 1);
    low_memory = 0;
    may_refill = 1;
    assert(AdmissionPoolSlabEmergencyRefill(&slabs, ~0ULL) == ES);
    assert(slabs.EmergencySlabs == ES && news == 2 * ES + 1 && slabs.Stats.Slabs == 2 * ES + 1);
    /* The drawn slabs belong to the allocation: ending it returns them. */
    AdmissionPoolSlabUnreserve(&slabs, 64 + (ES - 1) * SLOTS);
    assert(slabs.Reserved == 0 && slabs.Stats.Slabs == ES && slabs.EmergencySlabs == ES);

    /* Growth that the floor cuts short is completed from the reserve. */
    reset_emergency();
    fill_emergency();
    fail_growth_at = growth_checks + 2; /* first slab allowed, second refused */
    assert(AdmissionPoolSlabReserveEx(&slabs, 3 * SLOTS, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(news == ES + 1 && slabs.EmergencySlabs == ES - 2 && slabs.Stats.Slabs == ES + 1);
    assert(slabs.Stats.MustCompleteDrawSlabs == 2 && frees == 0);

    /* A refusal the reserve does not cover (missing signal: MayDraw 0) and a
     * backing failure are today's path and are not "exhausted". */
    reset_emergency();
    fill_emergency();
    low_memory = 1;
    may_draw = 0;
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == ES && draw_checks == 1);
    assert(slabs.Stats.MustCompleteExhausted == 0 && slabs.Stats.FloorRefusals == 1);
    low_memory = 0;
    may_draw = 1;
    fail_new_at = news + 1;
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == ES && slabs.Stats.NewSlabFailures == 1);
    assert(slabs.Stats.MustCompleteDraws == 0 && slabs.Stats.MustCompleteExhausted == 0);

    /* No reserve configured (old behaviour): the mark changes nothing. */
    reset(0);
    slabs.ReserveCap = 1000;
    slabs.MayGrow = fake_may_grow;
    low_memory = 1;
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.MustCompleteExhausted == 0 && slabs.Stats.FloorRefusals == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 rule 9 (no change for unmarked work): with the reserve held, a private
 * lease and an ordinary reservation meet the floor exactly where they met it
 * without the reserve - neither may be satisfied from the reserve's slots. */
static void test_unmarked_work_never_uses_the_emergency_reserve(void)
{
    for (unsigned with = 0; with < 2; ++with) {
        ADMISSION_POOL_SLAB *s[SLOTS];
        unsigned slot[SLOTS];
        ADMISSION_POOL_PRIVATE lease = {0}, second = {0};
        reset_emergency();
        slabs.PrivateCap = 4;
        if (with) fill_emergency();
        /* 32 live slots outlive their promise (a move's overlap). */
        assert(AdmissionPoolSlabReserve(&slabs, SLOTS));
        assert(AdmissionPoolSlabTake(&slabs, SLOTS, s, slot));
        AdmissionPoolSlabUnreserve(&slabs, SLOTS);
        assert(slabs.Stats.Slabs == 1u + (with ? ES : 0u));
        low_memory = 1;
        assert(!AdmissionPoolSlabTakePrivate(&slabs, &lease));
        /* a promise the held slab count covers needs no page, as before */
        assert(AdmissionPoolSlabReserve(&slabs, SLOTS));
        assert(!AdmissionPoolSlabReserve(&slabs, 1));
        AdmissionPoolSlabUnreserve(&slabs, SLOTS);
        assert(slabs.EmergencySlabs == (with ? ES : 0u));
        assert(news == 1u + (with ? ES : 0u));
        low_memory = 0;
        assert(AdmissionPoolSlabTakePrivate(&slabs, &lease));
        assert(slabs.Stats.Slabs == 2u + (with ? ES : 0u));
        /* the lease's slab has 31 free slots: the next lease needs no growth */
        low_memory = 1;
        assert(AdmissionPoolSlabTakePrivate(&slabs, &second));
        assert(AdmissionPoolSlabGivePrivate(&slabs, &second));
        assert(AdmissionPoolSlabGivePrivate(&slabs, &lease));
        for (unsigned i = 0; i < SLOTS; ++i)
            AdmissionPoolSlabGive(&slabs, s[i], slot[i]);
        assert(slabs.Stats.Slabs == (with ? ES : 0u));
        assert(slabs.EmergencySlabs == (with ? ES : 0u));
    }
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 drill at the slab layer: ADMISSION_POOL_RESERVE_DRILL_FLOOR makes the
 * floor refuse regardless of memory and of free held slots, through the same
 * rollback and counters as a real floor refusal and without sampling the
 * floor; a marked reservation then runs the reserve path (whole slabs for
 * its size, as if no held slab had room); DRILL_EMPTY forces the exhausted
 * path. Without the flag nothing changes. */
static void test_drill_forces_the_floor_path(void)
{
    reset_emergency();
    fill_emergency();
    assert(AdmissionPoolSlabReserve(&slabs, 4)); /* 28 free held slots */
    growth_checks = 0;
    /* ordinary */
    assert(!AdmissionPoolSlabReserveEx(&slabs, 2, ADMISSION_POOL_RESERVE_DRILL_FLOOR));
    assert(slabs.Reserved == 4 && growth_checks == 0 && draw_checks == 0);
    assert(slabs.Stats.ReserveFailures == 1 && slabs.Stats.FloorRefusals == 1);
    assert(slabs.EmergencySlabs == ES && news == ES + 1 && frees == 0);
    assert(AdmissionPoolSlabReserveEx(&slabs, 2, 0u)); /* the same request, undrilled */
    assert(slabs.Reserved == 6);
    /* must-complete: 40 slots -> two reserve slabs, no Windows page */
    assert(AdmissionPoolSlabReserveEx(&slabs, 40, ADMISSION_POOL_RESERVE_DRILL_FLOOR |
                                                  ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Reserved == 46 && slabs.EmergencySlabs == ES - 2 && news == ES + 1);
    assert(slabs.Stats.MustCompleteDraws == 1 && slabs.Stats.MustCompleteDrawSlabs == 2);
    assert(slabs.Stats.ReserveFailures == 1 && growth_checks == 0 && draw_checks == 1);
    /* must-complete with the reserve treated as empty: the exhausted path */
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_DRILL_FLOOR |
        ADMISSION_POOL_RESERVE_DRILL_EMPTY | ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Reserved == 46 && slabs.EmergencySlabs == ES - 2);
    assert(slabs.Stats.MustCompleteExhausted == 1 && slabs.Stats.MustCompleteDraws == 1);
    assert(slabs.Stats.ReserveFailures == 2 && slabs.Stats.FloorRefusals == 2);
    /* DRILL_EMPTY alone (no drill floor) is not a flag anybody passes: no effect */
    assert(AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_DRILL_EMPTY |
                                                 ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.MustCompleteExhausted == 1 && slabs.EmergencySlabs == ES - 2);
    /* more than the reserve holds: exhausted, not a partial draw */
    assert(!AdmissionPoolSlabReserveEx(&slabs, (ES - 1) * SLOTS, ADMISSION_POOL_RESERVE_DRILL_FLOOR |
                                                           ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == ES - 2 && slabs.Stats.MustCompleteExhausted == 2);
    /* an overflowing request is refused before the drill is reached */
    assert(!AdmissionPoolSlabReserveEx(&slabs, ~0ULL, ADMISSION_POOL_RESERVE_DRILL_FLOOR));
    assert(slabs.Stats.ReserveFailures == 4 && slabs.Stats.FloorRefusals == 3);
    /* no reserve configured: a drilled marked reservation is simply refused */
    reset(0);
    slabs.ReserveCap = 1000;
    assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_DRILL_FLOOR |
                                                  ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.FloorRefusals == 1 && slabs.Stats.MustCompleteExhausted == 0 && news == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * D4 (cross-review of R1): the emergency reserve is a count of slabs, not
 * specific slabs, so its free slots exist only while
 *     held slots >= live slots + reserve slots.
 * A Take beyond the promise (a move overlap: the destination is taken before
 * the source is given back) found those free slots and handed them out; the
 * count still said all its slabs, a must-complete draw then "succeeded" by count,
 * and the Take of the drawn reservation had to get a new slab from Windows
 * (or fail) - the one thing the reserve exists to avoid. Take now leaves the
 * reserve's slots alone: beyond them it grows as it did before R1 (when no
 * free slot was left), and a drawn reservation's Take never needs NewSlab. */
static int reserve_is_whole(void)
{
    return slabs.Stats.Slabs * SLOTS >=
           slabs.LiveSlots + slabs.EmergencySlabs * SLOTS;
}
static void test_take_leaves_the_emergency_reserve_slots(void)
{
    static ADMISSION_POOL_SLAB *slab[(ES + 2) * SLOTS];
    static unsigned slot[(ES + 2) * SLOTS];
    ADMISSION_POOL_SLAB **src = slab, **dst = slab + SLOTS, **drawn = slab + 2 * SLOTS;
    unsigned *src_slot = slot, *dst_slot = slot + SLOTS, *drawn_slot = slot + 2 * SLOTS;

    /* No overlap: must-complete draw, then its Take with NewSlab unavailable. */
    reset_emergency();
    fill_emergency();
    assert(AdmissionPoolSlabReserve(&slabs, 20) && news == ES + 1);
    assert(AdmissionPoolSlabTake(&slabs, 20, src, src_slot) && reserve_is_whole());
    low_memory = 1;
    assert(AdmissionPoolSlabReserveEx(&slabs, 40, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == ES - 1 && news == ES + 1);
    fail_new_at = news + 1; /* Windows has nothing to give */
    assert(AdmissionPoolSlabTake(&slabs, 40, drawn, drawn_slot));
    assert(news == ES + 1 && slabs.Stats.NewSlabFailures == 0);
    assert(slabs.LiveSlots == 60 && slabs.EmergencySlabs == ES - 1 && reserve_is_whole());

    /* Move overlap: 32 promised and live, then the destination's 32. */
    reset_emergency();
    fill_emergency();
    assert(AdmissionPoolSlabReserve(&slabs, SLOTS) && news == ES + 1);
    assert(AdmissionPoolSlabTake(&slabs, SLOTS, src, src_slot));
    assert(slabs.LiveSlots == SLOTS && slabs.Empty == ES && reserve_is_whole());
    /* NewSlab unavailable: the overlap Take fails as it did before R1 (no
     * free slot then), all or nothing, and the reserve keeps its slots. */
    fail_new_at = news + 1;
    assert(!AdmissionPoolSlabTake(&slabs, SLOTS, dst, dst_slot));
    assert(slabs.Stats.NewSlabFailures == 1 && news == ES + 2);
    assert(slabs.LiveSlots == SLOTS && slabs.Empty == ES && slabs.EmergencySlabs == ES);
    assert(slabs.Stats.Slabs == ES + 1 && reserve_is_whole());
    /* NewSlab available: it grows by one slab instead of using the reserve. */
    fail_new_at = 0;
    assert(AdmissionPoolSlabTake(&slabs, SLOTS, dst, dst_slot));
    assert(news == ES + 3 && slabs.Stats.Slabs == ES + 2 && slabs.LiveSlots == 2 * SLOTS);
    assert(slabs.EmergencySlabs == ES && slabs.Empty == ES && reserve_is_whole());
    /* A draw of the whole reserve during the overlap: every drawn slot
     * exists, so its Take needs no slab from Windows. */
    low_memory = 1;
    assert(AdmissionPoolSlabReserveEx(&slabs, ES * SLOTS, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.EmergencySlabs == 0 && slabs.Stats.MustCompleteDrawSlabs == ES && news == ES + 3);
    fail_new_at = news + 1;
    assert(AdmissionPoolSlabTake(&slabs, ES * SLOTS, drawn, drawn_slot));
    assert(news == ES + 3 && slabs.Stats.NewSlabFailures == 1 && slabs.Empty == 0);
    assert(slabs.LiveSlots == (ES + 2) * SLOTS && reserve_is_whole());
    /* The overlap ends: the source's slots come back, its slab is surplus. */
    for (unsigned i = 0; i < SLOTS; ++i) AdmissionPoolSlabGive(&slabs, src[i], src_slot[i]);
    assert(slabs.LiveSlots == (ES + 1) * SLOTS && slabs.Stats.Slabs == ES + 1 && frees == 1);

    /* No reserve configured: Take is exactly the pre-R1 one. */
    reset(0);
    assert(AdmissionPoolSlabTake(&slabs, SLOTS, src, src_slot) && news == 1);
    assert(AdmissionPoolSlabTake(&slabs, 1, dst, dst_slot) && news == 2);
    for (unsigned i = 0; i < SLOTS; ++i) AdmissionPoolSlabGive(&slabs, src[i], src_slot[i]);
    AdmissionPoolSlabGive(&slabs, dst[0], dst_slot[0]);
    assert(slabs.LiveSlots == 0 && slabs.Stats.Slabs == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C1 (reserve 32 MiB): a must-complete request larger than the whole reserve
 * must stay VISIBLE: refused through today's floor-refusal path (promise
 * rolled back, ReserveFailures and FloorRefusals counted), counted in
 * MustCompleteExhausted, nothing drawn, the reserve left whole. 40 MiB is
 * above the 32 MiB reserve (and was below the former 64 MiB one, which drew
 * it). With memory available the same request is an ordinary reservation. */
static void test_request_larger_than_the_reserve_is_exhausted(void)
{
    const unsigned long long forty_mib = (40ULL << 20) / (64ULL << 10); /* granules */
    assert(forty_mib == 20u * SLOTS && 20u > ES);
    reset_emergency();
    fill_emergency();
    low_memory = 1;
    assert(!AdmissionPoolSlabReserveEx(&slabs, forty_mib, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.MustCompleteExhausted == 1 && slabs.Stats.MustCompleteDraws == 0);
    assert(slabs.Stats.ReserveFailures == 1 && slabs.Stats.FloorRefusals == 1);
    assert(slabs.Reserved == 0 && slabs.EmergencySlabs == ES && news == ES && frees == 0);
    /* drilled (DRILL_FLOOR): the same exhausted path */
    low_memory = 0;
    assert(!AdmissionPoolSlabReserveEx(&slabs, forty_mib, ADMISSION_POOL_RESERVE_DRILL_FLOOR |
                                                          ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(slabs.Stats.MustCompleteExhausted == 2 && slabs.Stats.FloorRefusals == 2);
    assert(slabs.EmergencySlabs == ES && news == ES);
    /* plenty of memory: an ordinary reservation, the reserve untouched */
    assert(AdmissionPoolSlabReserveEx(&slabs, forty_mib, ADMISSION_POOL_RESERVE_MUST_COMPLETE));
    assert(news == ES + 20 && slabs.EmergencySlabs == ES && slabs.Stats.MustCompleteExhausted == 2);
    AdmissionPoolSlabUnreserve(&slabs, forty_mib);
    assert(slabs.Stats.Slabs == ES && slabs.EmergencySlabs == ES);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * OOM note A4 (R4 measurement): the trial on a floor refusal is read-only.
 * Off (default): a refusal never calls NewSlab. On: exactly one NewSlab per
 * refused ordinary reservation, freed at once (no slab kept, Reserved and
 * held slabs unchanged, the reservation still refused), counted in
 * TrialAttempts / TrialSlabs; a Windows refusal counts an attempt only; the
 * drill path never tries. */
static void test_a4_trial_on_floor_refusal_is_read_only(void)
{
    unsigned long long held;
    reset(0);
    slabs.ReserveCap = 1000;
    slabs.MayGrow = fake_may_grow;
    assert(AdmissionPoolSlabReserve(&slabs, 20));
    low_memory = 1;
    assert(!AdmissionPoolSlabReserve(&slabs, 40));          /* off: no trial */
    assert(news == 1 && slabs.TrialAttempts == 0);
    slabs.TrialOnRefusal = 1;
    held = slabs.Stats.Slabs;
    assert(!AdmissionPoolSlabReserve(&slabs, 40));          /* on: Windows gives */
    assert(news == 2 && frees == 1 && slabs.Stats.Slabs == held && slabs.Reserved == 20);
    assert(slabs.TrialAttempts == 1 && slabs.TrialSlabs == 1);
    assert(slabs.Stats.ReserveFailures == 2 && slabs.Stats.FloorRefusals == 2);
    fail_new_at = news + 1;
    assert(!AdmissionPoolSlabReserve(&slabs, 40));          /* on: Windows refuses */
    assert(slabs.TrialAttempts == 2 && slabs.TrialSlabs == 1 && slabs.Stats.Slabs == held);
    fail_new_at = 0;
    {   /* the drill path never tries */
        unsigned long long n = news;
        assert(!AdmissionPoolSlabReserveEx(&slabs, 1, ADMISSION_POOL_RESERVE_DRILL_FLOOR));
        assert(news == n && slabs.TrialAttempts == 2);
    }
    low_memory = 0;
    assert(AdmissionPoolSlabReserve(&slabs, 40));
    assert(slabs.Reserved == 60);
}

int main(void)
{
    test_a4_trial_on_floor_refusal_is_read_only();
    test_request_larger_than_the_reserve_is_exhausted();
    test_take_leaves_the_emergency_reserve_slots();
    test_drill_forces_the_floor_path();
    test_emergency_reserve_is_taken_only_when_memory_is_not_low();
    test_pressure_reclaim_leaves_the_emergency_reserve();
    test_must_complete_draws_on_the_emergency_reserve();
    test_unmarked_work_never_uses_the_emergency_reserve();
    test_reserve_overflow_preserves_backing();
    test_one_slab_serves_32_granules();
    test_packing_prefers_partly_used_slabs();
    test_empty_slabs_return_beyond_the_spare();
    test_take_is_all_or_nothing();
    test_drain();
    test_reserve_backs_later_takes();
    test_reserve_failure_is_all_or_nothing();
    test_failed_growth_returns_new_slabs_even_with_spare_cache();
    test_reserve_is_capped_at_the_segment();
    test_reserve_keeps_the_windows_memory_floor();
    reset(0);
    AdmissionPoolSlabDrain(&slabs);
    return 0;
}
