#include "render_pool_demand.h"

#include <assert.h>
#include <string.h>

#define G ADMISSION_POOL_DEMAND_GRANULE
#define COUNT 4096u /* 256 MiB segment, including multi-run placements */

static unsigned char mapped[COUNT], busy[COUNT], broken[COUNT];
static unsigned commits, commit_calls, releases, fail_commit_call;

/* One call backs a run of granules, all or nothing. */
static int fake_commit(void *context, unsigned long long first, unsigned long long count)
{
    (void)context;
    assert(count && first < COUNT && count <= COUNT - first);
    for (unsigned long long i = first; i < first + count; ++i)
        assert(!mapped[i]);
    if (++commit_calls == fail_commit_call)
        return 0;
    for (unsigned long long i = first; i < first + count; ++i)
        mapped[i] = 1;
    commits += (unsigned)count;
    return 1;
}

static ADMISSION_POOL_RELEASE fake_release(void *context, unsigned long long index)
{
    (void)context;
    assert(index < COUNT && mapped[index]);
    if (broken[index])
        return AdmissionPoolReleaseFailed;
    if (busy[index])
        return AdmissionPoolReleaseBusy;
    mapped[index] = 0;
    ++releases;
    return AdmissionPoolReleased;
}

static ADMISSION_POOL_GRANULE granules[COUNT];
static unsigned long long candidates[COUNT];
static ADMISSION_POOL_DEMAND pool;

static void reset(void)
{
    static const ADMISSION_POOL_DEMAND_OPS ops = {0, fake_commit, fake_release, 0};
    memset(mapped, 0, sizeof(mapped));
    memset(busy, 0, sizeof(busy));
    memset(broken, 0, sizeof(broken));
    memset(granules, 0, sizeof(granules));
    memset(candidates, 0, sizeof(candidates));
    commits = commit_calls = releases = fail_commit_call = 0;
    assert(AdmissionPoolDemandInit(&pool, granules, candidates, COUNT, &ops));
}

static unsigned mapped_count(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < COUNT; ++i)
        n += mapped[i];
    return n;
}

static void test_place_commits_once_and_destroy_releases(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 2 * G, 3 * G) == AdmissionPoolPlaced);
    assert(a.Base == 2 * G && a.Bytes == 3 * G);
    assert(mapped_count() == 3 && mapped[2] && mapped[4] && commits == 3);
    /* Every later PTE batch of the same placement is free. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 2 * G, 3 * G) == AdmissionPoolPlaced);
    assert(commits == 3 && pool.Stats.CommittedGranules == 3 && pool.Stats.PeakGranules == 3);
    /* Owned granules never reclaim. */
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && mapped_count() == 3);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(a.Bytes == 0);
    assert(AdmissionPoolDemandReclaim(&pool) == 3 && mapped_count() == 0);
    assert(pool.Stats.CommittedGranules == 0 && pool.Stats.PeakGranules == 3 &&
           pool.Stats.Releases == 3);
    /* Unplacing twice is harmless. */
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
}

static void test_invalid_placements(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 0x1000, G) == AdmissionPoolPlaceInvalid);
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G + 0x1000) == AdmissionPoolPlaceInvalid);
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 0) == AdmissionPoolPlaceInvalid);
    assert(AdmissionPoolDemandPlace(&pool, &a, (COUNT - 1) * G, 2 * G) ==
           AdmissionPoolPlaceInvalid);
    assert(AdmissionPoolDemandPlace(&pool, &a, ~0ULL - G + 1, 2 * G) ==
           AdmissionPoolPlaceInvalid);
    assert(a.Bytes == 0 && mapped_count() == 0);
    /* The last granule is placeable. */
    assert(AdmissionPoolDemandPlace(&pool, &a, (COUNT - 1) * G, G) == AdmissionPoolPlaced);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C75b: a large placement must own and commit its entire range, including
 * the tail past 16 MiB and past one bounded commit run. Reclaim must not
 * remove that CPU-accessible tail while the allocation owns it. */
static void test_large_placement_backs_the_tail(void)
{
    static const unsigned counts[] = {257u, 400u, 1024u, 1025u};
    for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); ++c) {
        ADMISSION_POOL_PLACEMENT a = {0, 0};
        unsigned n = counts[c];
        reset();
        pool.MaxRun = 1024u;
        assert(AdmissionPoolDemandPlace(&pool, &a, 7 * G, n * G) == AdmissionPoolPlaced);
        assert(commits == n && commit_calls == (n == 1025u ? 2u : 1u));
        for (unsigned i = 7; i < 7 + n; ++i)
            assert(mapped[i] && granules[i].Owner == &a);
        assert(!mapped[6] && !mapped[7 + n]);
        assert(AdmissionPoolDemandReclaim(&pool) == 0);
        assert(mapped[7 + n - 1]);
        AdmissionPoolDemandUnplace(&pool, &a);
        assert(AdmissionPoolDemandReclaim(&pool) == n && mapped_count() == 0);
    }
    /* A failure in the second run never advertises a partial placement. */
    {
        ADMISSION_POOL_PLACEMENT a = {0, 0};
        reset();
        pool.MaxRun = 1024u;
        fail_commit_call = 2u;
        assert(AdmissionPoolDemandPlace(&pool, &a, 7 * G, 1025 * G) == AdmissionPoolPlaceNoMemory);
        assert(a.Bytes == 0 && mapped_count() == 1024 && !mapped[1031]);
        assert(AdmissionPoolDemandReclaim(&pool) == 1024 && mapped_count() == 0);
    }
}

static void test_commit_failure_owns_nothing(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0};
    reset();
    /* A failed run commits nothing. */
    fail_commit_call = 1;
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 4 * G) == AdmissionPoolPlaceNoMemory);
    assert(a.Bytes == 0 && pool.Stats.CommitFailures == 1 && mapped_count() == 0);
    /* Granule 1 is already committed: the placement needs runs [0] and [2, 3];
     * the second run fails and the first run's granule is not leaked. */
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &b, G, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &b);
    fail_commit_call = 3;
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 4 * G) == AdmissionPoolPlaceNoMemory);
    assert(a.Bytes == 0 && mapped[0] && mapped[1] && !mapped[2]);
    assert(AdmissionPoolDemandReclaim(&pool) == 2 && mapped_count() == 0);
}

/* M2-f3c: one commit call per run of uncommitted granules (EXP1258: one
 * MmAllocatePagesForMdlEx per 64 KiB cost 460-875 us). */
static void test_commit_runs(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0}, c = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 2 * G, 6 * G) == AdmissionPoolPlaced);
    assert(commit_calls == 1 && commits == 6 && pool.Stats.CommitCalls == 1 &&
           pool.Stats.Commits == 6);
    /* Granules 4 and 5 stay committed; a placement over [0, 10) needs the
     * runs [0, 4) and [6, 10) around them... after A's release of the rest. */
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandPlace(&pool, &b, 4 * G, 2 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandReclaim(&pool) == 4 && mapped_count() == 2);
    commit_calls = 0;
    assert(AdmissionPoolDemandPlace(&pool, &c, 0, 10 * G) == AdmissionPoolPlaced);
    assert(commit_calls == 2 && mapped_count() == 10 && b.Bytes == 0 && pool.Stats.Kills == 1);
    /* A run is capped so no single call backs an unbounded size. */
    reset();
    pool.MaxRun = 4;
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 10 * G) == AdmissionPoolPlaced);
    assert(commit_calls == 3 && mapped_count() == 10);
}

static void test_reused_range_kills_the_stale_placement(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0};
    reset();
    /* VidMm freed A's range without telling us and placed B over part of it. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 4 * G, 4 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandPlace(&pool, &b, 6 * G, 4 * G) == AdmissionPoolPlaced);
    assert(a.Bytes == 0 && pool.Stats.Kills == 1);
    /* B reused A's committed granules 6 and 7; only 8 and 9 were new. */
    assert(commits == 6 && mapped_count() == 6);
    /* A's granules 4 and 5 are no longer owned. */
    assert(AdmissionPoolDemandReclaim(&pool) == 2 && !mapped[4] && !mapped[5] && mapped[6]);
    /* A's later destroy changes nothing of B's. */
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && mapped_count() == 4);
}

static void test_move_releases_the_old_range(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 2 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandPlace(&pool, &a, 10 * G, 2 * G) == AdmissionPoolPlaced);
    assert(a.Base == 10 * G && pool.Stats.Moves == 1 && mapped_count() == 4);
    assert(AdmissionPoolDemandReclaim(&pool) == 2 && !mapped[0] && mapped[10]);
    /* A move onto an overlapping range keeps the shared granules. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 11 * G, 2 * G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandReclaim(&pool) == 1 && !mapped[10] && mapped[11] && mapped[12]);
}

static void test_paging_refs_and_records_hold_a_released_range(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 2 * G) == AdmissionPoolPlaced);
    /* Eviction: the paging process maps the source, a transfer reads it, and the
     * placement is dropped before the transfer has executed. */
    AdmissionPoolDemandPagingRef(&pool, 0x3000, 1);
    AdmissionPoolDemandPagingRef(&pool, G + 0x1000, 1);
    AdmissionPoolDemandRecord(&pool, 0, 2 * G, 41);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && mapped_count() == 2);
    AdmissionPoolDemandPagingRef(&pool, 0x3000, -1);
    AdmissionPoolDemandPagingRef(&pool, G + 0x1000, -1);
    /* Still held by record 41 until it executes. */
    AdmissionPoolDemandExecuted(&pool, 40);
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && mapped_count() == 2);
    AdmissionPoolDemandExecuted(&pool, 41);
    assert(AdmissionPoolDemandReclaim(&pool) == 2 && mapped_count() == 0);
    /* An older Executed never moves the mark back. */
    AdmissionPoolDemandExecuted(&pool, 7);
    assert(pool.ExecutedSeq == 41);
}

static void test_pin_and_ref_underflow(void)
{
    reset();
    /* A reference outside the placement contract pins its granule. */
    assert(AdmissionPoolDemandPin(&pool, 3 * G + 0x2000, 0x1000));
    assert(mapped[3] && pool.Stats.PinnedGranules == 1);
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
    /* Underflow is counted, never wraps. */
    AdmissionPoolDemandPagingRef(&pool, 5 * G, -1);
    assert(pool.Stats.RefUnderflows == 1 && granules[5].PagingRefs == 0);
}

static void test_busy_and_failed_releases(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 3 * G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    busy[1] = 1;
    broken[2] = 1;
    assert(AdmissionPoolDemandReclaim(&pool) == 1);
    assert(pool.Stats.BusyRetries == 1 && pool.Stats.ReleaseFailures == 1);
    assert(mapped[1] && mapped[2] && granules[2].Pinned);
    /* Busy cannot spin on the same completed paging epoch. */
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && pool.Stats.BusyRetries == 1 &&
           pool.Stats.ReleaseFailures == 1);
    for (unsigned i = 0; i < 1000; ++i) {
        assert(AdmissionPoolDemandReclaimAged(&pool, i) == 0);
        assert(AdmissionPoolDemandReclaim(&pool) == 0);
    }
    assert(pool.Stats.BusyRetries == 1);
    AdmissionPoolDemandExecuted(&pool, 0); /* first executed sequence */
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
    assert(pool.Stats.BusyRetries == 2);
    AdmissionPoolDemandExecuted(&pool, 0); /* same: no progress */
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
    assert(pool.Stats.BusyRetries == 2);
    AdmissionPoolDemandExecuted(&pool, 7);
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
    assert(pool.Stats.BusyRetries == 3);
    AdmissionPoolDemandExecuted(&pool, 6); /* stale: no progress */
    busy[1] = 0;
    assert(AdmissionPoolDemandReclaim(&pool) == 0);
    AdmissionPoolDemandExecuted(&pool, 8);
    assert(AdmissionPoolDemandReclaim(&pool) == 1 && !mapped[1] && mapped[2]);
    assert(pool.Candidates == 0);
}

static void test_recommit_after_release(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0};
    reset();
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandRecord(&pool, 0, G, 5);
    AdmissionPoolDemandExecuted(&pool, 5);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaim(&pool) == 1);
    /* A released granule commits again, with no stale record holding it. */
    assert(AdmissionPoolDemandPlace(&pool, &b, 0, G) == AdmissionPoolPlaced);
    assert(mapped[0] && commits == 2 && !granules[0].Recorded);
    AdmissionPoolDemandUnplace(&pool, &b);
    assert(AdmissionPoolDemandReclaim(&pool) == 1);
    /* A candidate that is placed again before reclaim leaves the list. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandPlace(&pool, &b, 0, G) == AdmissionPoolPlaced);
    assert(AdmissionPoolDemandReclaim(&pool) == 0 && pool.Candidates == 0 && mapped[0]);
}

/* M2-f3b (EXP1257: churn cost 8k commits/releases in one benchmark): an idle
 * granule stays committed for ReleaseDelay, so VidMm's reuse of a freed range
 * costs nothing; only granules idle that long go back to Windows. */
static void test_aged_release(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0};
    reset();
    pool.ReleaseDelay = 100;
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, 2 * G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    /* First seen idle at 1000; not old enough until 1100. */
    assert(AdmissionPoolDemandReclaimAged(&pool, 1000) == 0 && mapped_count() == 2);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1099) == 0 && mapped_count() == 2);
    /* Reused within the delay: no commit, no release. */
    assert(AdmissionPoolDemandPlace(&pool, &b, 0, G) == AdmissionPoolPlaced);
    assert(commits == 2);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1100) == 1 && mapped[0] && !mapped[1]);
    /* Idle again: the clock restarts at the next pass. */
    AdmissionPoolDemandUnplace(&pool, &b);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1150) == 0);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1249) == 0 && mapped[0]);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1250) == 1 && mapped_count() == 0);
    assert(pool.Candidates == 0);
}

static void test_reuse_between_passes_restarts_the_clock(void)
{
    ADMISSION_POOL_PLACEMENT a = {0, 0}, b = {0, 0};
    reset();
    pool.ReleaseDelay = 100;
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1000) == 0);
    /* Used and freed again between two passes: idle only since 1101. */
    assert(AdmissionPoolDemandPlace(&pool, &b, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &b);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1101) == 0 && mapped[0]);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1200) == 0 && mapped[0]);
    assert(AdmissionPoolDemandReclaimAged(&pool, 1201) == 1 && !mapped[0]);
    /* A paging reference restarts it too. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaimAged(&pool, 2000) == 0);
    AdmissionPoolDemandPagingRef(&pool, 0x1000, 1);
    AdmissionPoolDemandPagingRef(&pool, 0x1000, -1);
    assert(AdmissionPoolDemandReclaimAged(&pool, 2100) == 0 && mapped[0]);
    assert(AdmissionPoolDemandReclaimAged(&pool, 2200) == 1);
    /* The immediate pass ignores age. */
    assert(AdmissionPoolDemandPlace(&pool, &a, 0, G) == AdmissionPoolPlaced);
    AdmissionPoolDemandUnplace(&pool, &a);
    assert(AdmissionPoolDemandReclaim(&pool) == 1);
}

/* M2-f4a: segment-3 size from Windows' own graphics-memory formula. */
static void test_segment_size(void)
{
    const unsigned long long MiB = 1ULL << 20, GiB = 1ULL << 30, win = 4 * GiB;
    /* J313: 6,279,270,400 B -> 50% = 2.92 GiB - 256 MiB, capped by the broker
     * at 2 GiB - 256 MiB. */
    assert(AdmissionPoolDemandSegmentBytes(6279270400ULL, win) == 1792 * MiB);
    /* 4 GiB of RAM: 2 GiB - 256 MiB = the broker cap too. */
    assert(AdmissionPoolDemandSegmentBytes(4 * GiB, win) == 1792 * MiB);
    /* 2 GiB: 1 GiB - 256 MiB. */
    assert(AdmissionPoolDemandSegmentBytes(2 * GiB, win) == 768 * MiB);
    /* 3 GiB - 1 MiB: 1.5 GiB - 0.5 MiB - 256 MiB, rounded down to 64 MiB. */
    assert(AdmissionPoolDemandSegmentBytes(3 * GiB - MiB, win) == 1216 * MiB);
    /* 1 GiB: 512 MiB - 256 MiB = 256 MiB, the minimum. */
    assert(AdmissionPoolDemandSegmentBytes(GiB, win) == 256 * MiB);
    /* Smaller machines get no pool. */
    assert(AdmissionPoolDemandSegmentBytes(GiB - 64 * MiB, win) == 0);
    /* 32 GiB: MIN(80%, MAX(16 GiB, 50%)) = 16 GiB, still broker-capped. */
    assert(AdmissionPoolDemandSegmentBytes(32 * GiB, win) == 1792 * MiB);
    /* M2-f6: with the broker table m1n1 sized from RAM (REG_BROKER_PAGES),
     * the formula and the window bound segment 3, not the 2 GiB table. J313:
     * 2.92 GiB - 256 MiB = 2738 MiB, in 64 MiB steps 2688 MiB. */
    assert(AdmissionPoolDemandSegmentBytesEx(6279270400ULL, win, 4608 * MiB) ==
           2688 * MiB);
    /* 16 and 32 GiB Macs: the 4 GiB window bounds it. */
    assert(AdmissionPoolDemandSegmentBytesEx(16 * GiB, win, 4608 * MiB) == 4 * GiB);
    assert(AdmissionPoolDemandSegmentBytesEx(32 * GiB, win, 4608 * MiB) == 4 * GiB);
    /* An unpublished table (0) is the built-in 2 GiB one; a small one caps. */
    assert(AdmissionPoolDemandSegmentBytesEx(6279270400ULL, win, 0) == 1792 * MiB);
    assert(AdmissionPoolDemandSegmentBytesEx(6279270400ULL, win, GiB) == 768 * MiB);
    assert(AdmissionPoolDemandSegmentBytesEx(6279270400ULL, win, 256 * MiB) == 0);
    /* A smaller window caps it. */
    assert(AdmissionPoolDemandSegmentBytes(8 * GiB, GiB) == GiB);
    assert(AdmissionPoolDemandSegmentBytes(8 * GiB, GiB + MiB) == GiB);
    /* Unknown RAM keeps the validated 1 GiB (within the window). */
    assert(AdmissionPoolDemandSegmentBytes(0, win) == GiB);
    assert(AdmissionPoolDemandSegmentBytes(0, 512 * MiB) == 512 * MiB);
}

/* rc109: an independent transcription of dxgmms2 0x74830 (system partition,
 * feature path) after the 0xaa3c8 clamps, in bytes. */
static unsigned long long vidmm_share(unsigned long long ram, unsigned p,
                                      unsigned m, unsigned c_mib)
{
    unsigned long long x9, x8, x11, cpu = (unsigned long long)c_mib << 20;
    unsigned g360;
    if (p <= 5) p = 5;
    if (p >= 100) p = 100;
    g360 = (m < 100 ? m : 100) <= p ? p : (m < 100 ? m : 100);
    x9 = p * ram / 100;
    x8 = g360 * ram / 100;
    x11 = ram > cpu && ram - cpu > x9 ? ram - cpu : x9;
    return x8 < x11 ? x8 : x11;
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * dxgmms2 refuses the adapter (STATUS_UNSUCCESSFUL, "system policy
 * violated") when segment 3 exceeds VidMm's graphics share less 8 MiB, so a
 * larger pool must never outrun the machine policy VidMm actually holds;
 * Wom1PoolPercent=0 and Windows' default policy must keep the exact pre-rc109
 * size; a key written after boot must not enlarge the segment. */
static void test_graphics_policy(void)
{
    const unsigned long long MiB = 1ULL << 20, GiB = 1ULL << 30;
    const unsigned long long win = 4 * GiB, broker = 4608 * MiB;
    const unsigned long long j313 = 7218794496ULL; /* EXP2046 ram_bytes */
    static const unsigned percents[] = {0, 3, 5, 30, 49, 50, 60, 75, 80, 99, 100, 150};
    static const unsigned maxes[] = {0, 50, 80, 100, 150};
    static const unsigned cpu[] = {0, 4096, 16384};
    static const unsigned pool[] = {0, 1, 50, 67, 75, 100, 250};
    ADMISSION_POOL_GRAPHICS_POLICY policy;
    AdmissionPoolGraphicsPolicyDefault(&policy);
    assert(policy.Percent == 50 && policy.MaxPercent == 80 &&
           policy.CpuOnlyMiB == 16384 && policy.WrittenAfterBoot == 0);
    /* The defaults are the documented formula the pre-rc109 code used. */
    for (unsigned long long ram = 512 * MiB; ram <= 160 * GiB; ram += 333 * MiB) {
        unsigned long long pre = AdmissionPoolDemandSegmentBytesReserve(
            ram, win, broker, ADMISSION_POOL_DEMAND_APERTURE_RESERVE);
        assert(AdmissionPoolGraphicsShareBytes(ram, 0) ==
               vidmm_share(ram, 50, 80, 16384));
        assert(AdmissionPoolGraphicsShareBytes(ram, &policy) ==
               AdmissionPoolGraphicsShareBytes(ram, 0));
        for (unsigned i = 0; i != sizeof(pool) / sizeof(pool[0]); ++i)
            assert(AdmissionPoolDemandSegmentBytesShare(ram, win, broker,
                       ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
                       AdmissionPoolDemandShareBytes(ram, &policy, pool[i])) == pre);
    }
    /* Never past VidMm's share less its margin, whatever the inputs. */
    for (unsigned long long ram = GiB; ram <= 96 * GiB; ram += 1777 * MiB)
    for (unsigned a = 0; a != sizeof(percents) / sizeof(percents[0]); ++a)
    for (unsigned b = 0; b != sizeof(maxes) / sizeof(maxes[0]); ++b)
    for (unsigned c = 0; c != sizeof(cpu) / sizeof(cpu[0]); ++c)
    for (unsigned d = 0; d != sizeof(pool) / sizeof(pool[0]); ++d)
    for (unsigned after = 0; after != 2; ++after) {
        unsigned long long vidmm = vidmm_share(ram, percents[a], maxes[b], cpu[c]);
        unsigned long long boot = vidmm_share(ram, 50, 80, 16384);
        unsigned long long share, seg;
        policy.Percent = percents[a]; policy.MaxPercent = maxes[b];
        policy.CpuOnlyMiB = cpu[c]; policy.WrittenAfterBoot = after;
        share = AdmissionPoolDemandShareBytes(ram, &policy, pool[d]);
        assert(AdmissionPoolGraphicsShareBytes(ram, &policy) == vidmm);
        seg = AdmissionPoolDemandSegmentBytesShare(ram, 1ULL << 40, 1ULL << 40,
                  ADMISSION_POOL_DEMAND_APERTURE_RESERVE_HALF, share);
        if (pool[d] == 0) {
            assert(share == boot); /* kill switch: the pre-rc109 formula */
            continue;
        }
        assert(share <= vidmm);
        assert(seg == 0 || seg + ADMISSION_POOL_POLICY_SEGMENT_MARGIN <= vidmm);
        if (after) assert(share <= boot);
        /* Wom1PoolPercent only grows the segment. */
        if (!after || vidmm >= boot)
            assert(share >= (vidmm < boot ? vidmm : boot));
    }
    /* J313 (6884 MiB): Windows' default policy keeps 3136 MiB. */
    AdmissionPoolGraphicsPolicyDefault(&policy);
    assert(AdmissionPoolDemandSegmentBytesShare(j313, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy,
                                             ADMISSION_POOL_PERCENT_DEFAULT)) ==
           3136 * MiB);
    /* SystemPartitionCommitLimitPercentage=75: 5163 - 256 MiB, the 4 GiB
     * window binds; 60: 4130 - 256 MiB in 64 MiB steps. */
    policy.Percent = 75;
    assert(AdmissionPoolDemandSegmentBytesShare(j313, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy, 75)) == 4 * GiB);
    assert(AdmissionPoolDemandSegmentBytesShare(j313, 8 * GiB, 8 * GiB,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy, 75)) == 4864 * MiB);
    policy.Percent = 60;
    assert(AdmissionPoolDemandSegmentBytesShare(j313, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy, 75)) == 3840 * MiB);
    /* Written after boot: VidMm still holds the boot value. */
    policy.Percent = 75; policy.WrittenAfterBoot = 1;
    assert(AdmissionPoolDemandSegmentBytesShare(j313, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy, 75)) == 3136 * MiB);
    /* A lowered policy is honoured (the pre-rc109 size would fail start). */
    policy.Percent = 40; policy.WrittenAfterBoot = 0;
    assert(AdmissionPoolDemandSegmentBytesShare(j313, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE,
               AdmissionPoolDemandShareBytes(j313, &policy, 75)) == 2496 * MiB);
    /* Even with no aperture reserve the 8 MiB margin holds. */
    assert(AdmissionPoolDemandSegmentBytesShare(8 * GiB, win, 8 * GiB, 0,
                                                GiB + 4 * MiB) == 960 * MiB);
    /* Unknown RAM keeps the validated 1 GiB. */
    assert(AdmissionPoolDemandSegmentBytesShare(0, win, broker,
               ADMISSION_POOL_DEMAND_APERTURE_RESERVE, 0) == GiB);
}

/* A5-F1: VidMm's in-boot dedicated-memory limit as observed (EXP2459: boot
 * 4 GiB, restart 1 4 GiB OK, restart 2 4 GiB 0xC0000017; EXP2461: 2 GiB x 4
 * OK). BootWrites selects whether the boot-time instance also lowers the limit
 * (the architect's disassembly reading) or only restarted instances do (what
 * EXP2459 shows); the restart rule must start every instance under both. */
typedef struct {
    unsigned long long Share, Limit;
    int BootWrites;
} VIDMM_MODEL;

static int vidmm_start(VIDMM_MODEL *m, unsigned long long seg, int boot)
{
    if (seg + ADMISSION_POOL_POLICY_SEGMENT_MARGIN > m->Limit)
        return 0; /* "Driver dedicated too much system memory for video" */
    if (!boot || m->BootWrites)
        m->Limit = m->Share - seg;
    return 1;
}

/* Starts the boot instance and Restarts restarted ones with the driver rule;
 * returns how many instances started, sizes in Sizes[0..]. */
static unsigned run_boot(int boot_writes, unsigned long long share,
                         unsigned long long base, unsigned restarts,
                         int use_rule, unsigned long long *sizes)
{
    VIDMM_MODEL m = {share, share, boot_writes};
    unsigned long long previous = 0; /* boot-stamped device-key record */
    unsigned started = 0;
    for (unsigned i = 0; i <= restarts; ++i) {
        unsigned long long seg = use_rule
            ? AdmissionPoolDemandRestartBytes(base, share, previous) : base;
        sizes[i] = seg;
        if (!vidmm_start(&m, seg, i == 0))
            continue;
        ++started;
        previous = seg;
    }
    return started;
}

static void test_restart_segment_rule(void)
{
    const unsigned long long MiB = 1ULL << 20, GiB = 1ULL << 30;
    const unsigned long long share = 5016 * MiB; /* bench: 4.898 GiB */
    unsigned long long sizes[8];
    /* The model reproduces the hardware without a restart rule. */
    assert(run_boot(0, share, 4 * GiB, 2, 0, sizes) == 2);  /* EXP2459 */
    assert(run_boot(0, share, 2 * GiB, 3, 0, sizes) == 4);  /* EXP2461 */
    /* The rule: first start keeps the size; then the pair fits the share. */
    assert(AdmissionPoolDemandRestartBytes(4 * GiB, share, 0) == 4 * GiB);
    assert(AdmissionPoolDemandRestartBytes(4 * GiB, share, 4 * GiB) ==
           (share - 4 * GiB - ADMISSION_POOL_POLICY_SEGMENT_MARGIN) /
               ADMISSION_POOL_DEMAND_SIZE_STEP * ADMISSION_POOL_DEMAND_SIZE_STEP);
    assert(AdmissionPoolDemandRestartBytes(4 * GiB, share, 832 * MiB) == 4 * GiB);
    assert(AdmissionPoolDemandRestartBytes(2 * GiB, share, 2 * GiB) == 2 * GiB);
    /* Too little left: no pool rather than a refused adapter. */
    assert(AdmissionPoolDemandRestartBytes(4 * GiB, share, share) == 0);
    assert(AdmissionPoolDemandRestartBytes(4 * GiB, share, share - 200 * MiB) == 0);
    assert(AdmissionPoolDemandRestartBytes(0, share, 4 * GiB) == 0);
    /* Every instance of a boot starts under both readings of VidMm. */
    for (int boot_writes = 0; boot_writes <= 1; ++boot_writes) {
        assert(run_boot(boot_writes, share, 4 * GiB, 7, 1, sizes) == 8);
        for (unsigned i = 1; i < 8; ++i)
            assert(sizes[i] == 0 ||
                   sizes[i] + sizes[i - 1] + ADMISSION_POOL_POLICY_SEGMENT_MARGIN <= share);
    }
}

/* KMD-D1 T2: the previous-instance record under failure injection. Kinds:
 * 0 normal (budgeted, confirmed); 1 fails before its record write and before
 * VidMm budgets it; 2 budgeted by VidMm, then fails (never confirmed);
 * 3 budgeted, runs, confirmation never arrives; 4 the record is corrupt when this
 * instance starts; 5 corrupt record and the instance fails between its record
 * write and VidMm's budget. Every instance not of kind 1 or 5 must pass VidMm's limit, and
 * Previous must never be below the size VidMm last budgeted. */
static unsigned run_record(int boot_writes, unsigned long long share,
                           unsigned long long base, const int *kinds,
                           unsigned count)
{
    VIDMM_MODEL m = {share, share, boot_writes};
    ADMISSION_POOL_RESTART_RECORD rec;
    int present = 0, valid = 0;
    unsigned long long last_budget = 0;
    unsigned started = 0;
    memset(&rec, 0, sizeof(rec));
    for (unsigned i = 0; i < count; ++i) {
        unsigned long long prev, seg;
        if ((kinds[i] == 4 || kinds[i] == 5) && present) valid = 0; /* corrupt */
        prev = AdmissionPoolRestartPrevious(present ? &rec : 0, valid, share, base);
        assert(prev >= last_budget);
        seg = AdmissionPoolDemandRestartBytes(base, share, prev);
        if (kinds[i] == 1) continue;  /* failed before the record write */
        AdmissionPoolRestartOnStart(&rec, !present ? ADMISSION_POOL_RESTART_ABSENT :
                                    valid ? ADMISSION_POOL_RESTART_VALID :
                                    ADMISSION_POOL_RESTART_CORRUPT, share, base, seg);
        present = 1; valid = 1;
        if (kinds[i] == 5) continue; /* fails between the record write and the budget */
        if (!vidmm_start(&m, seg, i == 0)) {
            assert(0 && "instance refused by VidMm");
        }
        last_budget = (i == 0 && !boot_writes) ? last_budget : seg;
        ++started;
        if (kinds[i] == 0 || kinds[i] == 4)
            AdmissionPoolRestartOnConfirm(&rec, seg);
    }
    return started;
}

static void test_restart_record_state_machine(void)
{
    const unsigned long long MiB = 1ULL << 20, GiB = 1ULL << 30;
    const unsigned long long share = 5016 * MiB;
    static const int normal[16] = {0};
    static const int faults[16] = {0, 2, 0, 3, 3, 0, 1, 0, 2, 2, 4, 0, 3, 1, 4, 0};
    static const int tail[16] = {3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};
    static const int corrupt_gap[16] = {0, 0, 3, 5, 0, 2, 5, 3, 0, 5, 5, 0, 3, 4, 0, 0};
    ADMISSION_POOL_RESTART_RECORD r;
    for (int bw = 0; bw <= 1; ++bw) {
        assert(run_record(bw, share, 4 * GiB, normal, 16) == 16);
        assert(run_record(bw, share, 4 * GiB, faults, 16) == 14);
        assert(run_record(bw, share, 4 * GiB, tail, 16) == 16);
        assert(run_record(bw, share, 4 * GiB, corrupt_gap, 16) == 12);
    }
    /* Pure-function edges. */
    memset(&r, 0, sizeof(r));
    assert(AdmissionPoolRestartPrevious(0, 0, share, 4 * GiB) == 0);
    AdmissionPoolRestartOnStart(&r, ADMISSION_POOL_RESTART_ABSENT, share, 4 * GiB, 4 * GiB);
    assert(r.Version == ADMISSION_POOL_RESTART_RECORD_VERSION && r.Bytes == sizeof(r));
    assert(r.Instances == 1 && r.UnconfirmedStarts == 1 && r.UnconfirmedMaxBytes == 4 * GiB);
    assert(AdmissionPoolRestartPrevious(&r, 1, share, 4 * GiB) == 4 * GiB);
    AdmissionPoolRestartOnConfirm(&r, 4 * GiB);
    assert(r.ConfirmedBytes == 4 * GiB && r.UnconfirmedMaxBytes == 0 && r.UnconfirmedStarts == 0);
    AdmissionPoolRestartOnStart(&r, ADMISSION_POOL_RESTART_VALID, share, 4 * GiB, 832 * MiB);
    assert(AdmissionPoolRestartPrevious(&r, 1, share, 4 * GiB) == 4 * GiB); /* max */
    assert(AdmissionPoolRestartPrevious(&r, 0, share, 4 * GiB) == 4 * GiB); /* corrupt -> base */
    assert(AdmissionPoolRestartPrevious(&r, 1, share + MiB, 3 * GiB) == 3 * GiB); /* share changed */
    r.Version = 2;
    assert(AdmissionPoolRestartPrevious(&r, 1, share, 3 * GiB) == 3 * GiB);
    /* Corrupt record replaced: the fresh record keeps the base as a floor. */
    AdmissionPoolRestartOnStart(&r, ADMISSION_POOL_RESTART_CORRUPT, share, 4 * GiB, 832 * MiB);
    assert(r.Version == ADMISSION_POOL_RESTART_RECORD_VERSION && r.UnconfirmedMaxBytes == 4 * GiB);
    assert(r.BaseBytes == 4 * GiB && r.Instances == 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * F1 latent trap: an instance that starts WITHOUT segment 3 (0 bytes) must
 * still describe itself in the restart record, and confirm 0, so the next
 * restart of the boot sizes against 0 (-> the base) instead of the older
 * instance. Before the fix the start returned before the record was written
 * and the confirmation skipped PoolBytes 0: the next restart sized against a
 * stale instance (896 after a 4096 one at the bench share; 0 for ever when
 * the rule itself had produced the 0). The 4096/896 alternation is kept. */
static unsigned long long restart_instance(ADMISSION_POOL_RESTART_RECORD *rec,
                                           unsigned *state,
                                           unsigned long long share,
                                           unsigned long long base)
{
    unsigned long long previous = ~0ULL, chosen, own = ~0ULL;
    chosen = AdmissionPoolRestartStart(rec, *state, share, base, &previous);
    assert(previous != ~0ULL);
    *state = ADMISSION_POOL_RESTART_VALID; /* the start wrote the record */
    if (AdmissionPoolRestartConfirmBytes(1, chosen, &own)) {
        assert(own == chosen);
        AdmissionPoolRestartOnConfirm(rec, own);
    }
    return chosen;
}

static void test_restart_zero_instance_is_recorded(void)
{
    const unsigned long long MiB = 1ULL << 20;
    const unsigned long long share = 0x1397bd400ULL; /* 5015.74 MiB, EXP2733 */
    const unsigned long long base = 4096 * MiB;
    ADMISSION_POOL_RESTART_RECORD rec;
    unsigned state = ADMISSION_POOL_RESTART_ABSENT;
    unsigned long long own = 7;
    /* Normal alternation is unchanged. */
    memset(&rec, 0, sizeof(rec));
    assert(restart_instance(&rec, &state, share, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, share, base) == 896 * MiB);
    assert(restart_instance(&rec, &state, share, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, share, base) == 896 * MiB);
    /* A forced 0-byte instance after a 4096 one (base 0 for that start). */
    memset(&rec, 0, sizeof(rec));
    state = ADMISSION_POOL_RESTART_ABSENT;
    assert(restart_instance(&rec, &state, share, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, share, 0) == 0);
    assert(rec.Instances == 2);
    assert(restart_instance(&rec, &state, share, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, share, base) == 896 * MiB);
    /* The rule's own 0 (share too small for a second instance) is not
     * sticky: 4096 -> 0 -> 4096 -> 0. */
    memset(&rec, 0, sizeof(rec));
    state = ADMISSION_POOL_RESTART_ABSENT;
    assert(restart_instance(&rec, &state, 4300 * MiB, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, 4300 * MiB, base) == 0);
    assert(restart_instance(&rec, &state, 4300 * MiB, base) == 4096 * MiB);
    assert(restart_instance(&rec, &state, 4300 * MiB, base) == 0);
    /* Unconfirmed 0-byte instance: the older budget stays the floor. */
    memset(&rec, 0, sizeof(rec));
    state = ADMISSION_POOL_RESTART_ABSENT;
    assert(restart_instance(&rec, &state, share, base) == 4096 * MiB);
    assert(AdmissionPoolRestartStart(&rec, state, share, 0, 0) == 0);
    assert(AdmissionPoolRestartPrevious(&rec, 1, share, base) == 4096 * MiB);
    /* Confirmation: a start that wrote the record confirms its size, 0
     * included; the fixed-pool path (no record written) only a pool. */
    assert(AdmissionPoolRestartConfirmBytes(1, 0, &own) == 1 && own == 0);
    assert(AdmissionPoolRestartConfirmBytes(1, base, &own) == 1 && own == base);
    own = 7;
    assert(AdmissionPoolRestartConfirmBytes(0, 0, &own) == 0 && own == 7);
    assert(AdmissionPoolRestartConfirmBytes(0, base, &own) == 1 && own == base);
    assert(AdmissionPoolRestartConfirmBytes(1, base, 0) == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 measurement (read-only): how long LowMemoryCondition stays set around
 * floor refusals. A span opens at the first refusal that sampled the event
 * set and closes at the first later sample that saw it clear; a set sample
 * that is no refusal opens nothing; a missing signal is no sample; the
 * longest span survives shorter ones and a clock that does not advance. */
static void test_low_memory_span(void)
{
    ADMISSION_POOL_LOW_SPAN span;
    memset(&span, 0, sizeof(span));
    AdmissionPoolLowSpanSample(&span, 0u, 0, 100);       /* clear, nothing open */
    AdmissionPoolLowSpanSample(&span, 1u, 0, 150);       /* set, but no refusal */
    AdmissionPoolLowSpanSample(&span, 2u, 1, 160);       /* no signal */
    assert(!span.Open && !span.SetCount && !span.LastSetMs && !span.LastClearMs);
    AdmissionPoolLowSpanSample(&span, 1u, 1, 1000);      /* first refusal */
    assert(span.Open == 1u && span.SetCount == 1 && span.OpenSinceMs == 1000);
    assert(span.LastSetMs == 1000 && span.LongestSetMs == 0);
    AdmissionPoolLowSpanSample(&span, 1u, 0, 1050);      /* wait loop: still set */
    AdmissionPoolLowSpanSample(&span, 1u, 1, 3050);      /* another refusal, same span */
    assert(span.SetCount == 2 && span.OpenSinceMs == 1000 && span.LastSetMs == 3050);
    AdmissionPoolLowSpanSample(&span, 2u, 0, 3060);      /* no signal: still open */
    assert(span.Open == 1u);
    AdmissionPoolLowSpanSample(&span, 0u, 0, 4200);      /* first clear sample */
    assert(!span.Open && !span.OpenSinceMs && span.LongestSetMs == 3200);
    assert(span.LastClearMs == 4200 && span.LastSetMs == 3050 && span.SetCount == 2);
    AdmissionPoolLowSpanSample(&span, 0u, 0, 5000);      /* further clear samples */
    assert(span.LastClearMs == 4200 && span.LongestSetMs == 3200);
    AdmissionPoolLowSpanSample(&span, 1u, 1, 6000);      /* a shorter second dip */
    AdmissionPoolLowSpanSample(&span, 0u, 0, 6050);
    assert(span.SetCount == 3 && span.LongestSetMs == 3200 && span.LastClearMs == 6050);
    AdmissionPoolLowSpanSample(&span, 1u, 1, 7000);      /* a longer third one */
    AdmissionPoolLowSpanSample(&span, 0u, 0, 17000);
    assert(span.LongestSetMs == 10000 && span.LastSetMs == 7000);
    AdmissionPoolLowSpanSample(&span, 1u, 1, 20000);     /* clock went back: no wrap */
    AdmissionPoolLowSpanSample(&span, 0u, 0, 19000);
    assert(!span.Open && span.LongestSetMs == 10000 && span.LastClearMs == 19000);
    AdmissionPoolLowSpanSample(0, 1u, 1, 1);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * R1 drill (Wom1PoolRefuseDrill, diagnostic, default off): bits 0-15 count
 * ordinary reservations to refuse at the floor, bits 16-23 must-complete
 * ones, bit 31 makes the reserve look empty for the latter; bits 24-30 are
 * not defined and switch the whole value off. Each affected reservation
 * uses up one count of its own kind only; once both are zero the switch has
 * no effect, whatever bit 31 says. */
static void test_refuse_drill_decode_and_counting(void)
{
    ADMISSION_POOL_DRILL drill;
    memset(&drill, 0xff, sizeof(drill));
    AdmissionPoolDrillDecode(&drill, 0u);
    assert(!drill.Ordinary && !drill.MustComplete && !drill.ReserveEmpty && !drill.Refusals);
    assert(AdmissionPoolDrillPending(&drill) == 0u);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == 0u && AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    AdmissionPoolDrillDecode(&drill, 0x00030002u);
    assert(drill.Ordinary == 2u && drill.MustComplete == 3u && !drill.ReserveEmpty);
    assert(AdmissionPoolDrillPending(&drill) == 0x00030002u);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillPending(&drill) == 0x00020002u);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == 0u); /* ordinary used up */
    assert(AdmissionPoolDrillPending(&drill) == 0x00020000u);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == 0u && AdmissionPoolDrillTake(&drill, 0, 0u) == 0u);
    assert(AdmissionPoolDrillPending(&drill) == 0u);
    /* bit 31: only for the must-complete count, gone with it */
    AdmissionPoolDrillDecode(&drill, 0x80010001u);
    assert(drill.Ordinary == 1u && drill.MustComplete == 1u && drill.ReserveEmpty == 1u);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillPending(&drill) == 0x80010000u);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) ==
           (ADMISSION_POOL_DRILL_FLOOR | ADMISSION_POOL_DRILL_RESERVE_EMPTY));
    assert(AdmissionPoolDrillPending(&drill) == 0u);
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    AdmissionPoolDrillDecode(&drill, 0x80000005u); /* bit 31 without a must count */
    assert(AdmissionPoolDrillPending(&drill) == 5u && !drill.ReserveEmpty);
    /* limits and undefined bits */
    AdmissionPoolDrillDecode(&drill, 0x80ffffffu);
    assert(drill.Ordinary == 0xffffu && drill.MustComplete == 0xffu && drill.ReserveEmpty == 1u);
    for (unsigned bit = 24u; bit < 31u; ++bit) {
        AdmissionPoolDrillDecode(&drill, 0x00010001u | (1u << bit));
        assert(AdmissionPoolDrillPending(&drill) == 0u);
        assert(AdmissionPoolDrillTake(&drill, 0, 0u) == 0u && AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    }
    AdmissionPoolDrillDecode(0, 1u);
    assert(AdmissionPoolDrillTake(0, 0, 0u) == 0u && AdmissionPoolDrillPending(0) == 0u);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * D1 (cross-review of R1): Wom1PoolRefuseDrill was read at every pool start
 * and never cleared, so a value left in the device key refused the first
 * reservations of the next boot's first creator (DWM). The drill is one-shot:
 * a non-zero value is written back as 0 BEFORE it is armed, a second pool
 * start then reads 0 and arms nothing, and a failed write-back arms nothing
 * and is reported (receipt DrillPending bit 32). The store below stands for
 * the registry value; the Windows glue is pinned by a source-contract test. */
struct drill_store { unsigned int Value; int FailClear; unsigned int Clears; unsigned int Pid, Skip; };
static const ADMISSION_POOL_DRILL *drill_seen_at_clear;
static int drill_store_clear(void *context)
{
    struct drill_store *store = context;
    /* consume-then-arm: nothing is armed while the value is still stored */
    assert(AdmissionPoolDrillPending(drill_seen_at_clear) == 0u);
    ++store->Clears;
    if (store->FailClear) return 0;
    store->Value = store->Pid = store->Skip = 0u;
    return 1;
}
static void test_refuse_drill_is_one_shot(void)
{
    struct drill_store store = { 0x00020003u, 0, 0u, 0u, 0u };
    ADMISSION_POOL_DRILL drill;
    memset(&drill, 0, sizeof(drill));
    drill_seen_at_clear = &drill;
    /* first pool start: consumed, then armed */
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(store.Clears == 1u && store.Value == 0u);
    assert(AdmissionPoolDrillPending(&drill) == 0x00020003u);
    assert(AdmissionPoolDrillReceiptPending(&drill) == (0x00020003ULL | (1ULL << 40))); /* C2: 1 arm */
    /* second pool start (next boot, driver restart): reads 0, arms nothing */
    memset(&drill, 0, sizeof(drill));
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(store.Clears == 1u && AdmissionPoolDrillPending(&drill) == 0u);
    assert(AdmissionPoolDrillReceiptPending(&drill) == 0ULL);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == 0u && AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    /* a write-back that fails arms nothing and says so */
    store.Value = 0x80010001u; store.FailClear = 1;
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(store.Clears == 2u && store.Value == 0x80010001u);
    assert(AdmissionPoolDrillPending(&drill) == 0u && !drill.Refusals);
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == 0u && AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    assert(AdmissionPoolDrillReceiptPending(&drill) ==
           ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED);
    /* no way to clear: the same */
    AdmissionPoolDrillArmOnce(&drill, 5u, 0u, 0u, 0, 0);
    assert(AdmissionPoolDrillPending(&drill) == 0u);
    assert(AdmissionPoolDrillReceiptPending(&drill) ==
           ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED);
    /* an undefined value is consumed too (it must not outlive the boot) and
     * stays off; a later good start clears the failure mark */
    store.Value = 0x01000001u; store.FailClear = 0;
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(store.Clears == 3u && store.Value == 0u);
    assert(AdmissionPoolDrillReceiptPending(&drill) == (1ULL << 40)); /* consumed: one arm */
    AdmissionPoolDrillArmOnce(0, 1u, 0u, 0u, drill_store_clear, &store);
    assert(store.Clears == 3u && AdmissionPoolDrillReceiptPending(0) == 0ULL);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C2 (run-time arm): every drill arm needed an adapter restart, which gave
 * the next device instance a much smaller segment. The pool's periodic
 * worker now consumes the value into a fresh drill outside the pool lock
 * (exactly the start path) and adopts it under the lock only while no drill
 * is pending. Arms counts consumed values and, like Refusals, is never reset
 * by a later arm, so the bench sees an arm without a restart (receipt
 * DrillPending bits 40-63); a failed clear arms nothing and sets bit 32;
 * a value read while a drill is pending is never adopted. */
static void test_refuse_drill_rearms_at_run_time(void)
{
    struct drill_store store = { 0x00000002u, 0, 0u, 0u, 0u };
    ADMISSION_POOL_DRILL drill, fresh;
    memset(&drill, 0, sizeof(drill));
    memset(&fresh, 0, sizeof(fresh));
    drill_seen_at_clear = &fresh;
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(fresh.Arms == 1u && store.Value == 0u && store.Clears == 1u);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1);
    assert(drill.Arms == 1u && AdmissionPoolDrillPending(&drill) == 2u);
    assert(AdmissionPoolDrillReceiptPending(&drill) == (2ULL | (1ULL << 40)));
    /* pending: a value consumed meanwhile is not adopted (the worker does
     * not even read while a drill is pending) */
    store.Value = 0x00010000u;
    memset(&fresh, 0, sizeof(fresh));
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 0);
    assert(AdmissionPoolDrillPending(&drill) == 2u && drill.Arms == 1u);
    /* used up; the refusals the pool counted survive the next arm */
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) && AdmissionPoolDrillTake(&drill, 0, 0u));
    drill.Refusals = 2u;
    store.Value = 0x00010000u;
    memset(&fresh, 0, sizeof(fresh));
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1);
    assert(drill.Arms == 2u && drill.Refusals == 2u && AdmissionPoolDrillPending(&drill) == 0x10000u);
    /* ArmOnce on a used-up drill keeps both cumulative counts as well */
    assert(AdmissionPoolDrillTake(&drill, 1, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    store.Value = 3u;
    drill_seen_at_clear = &drill;
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(drill.Arms == 3u && drill.Refusals == 2u && AdmissionPoolDrillPending(&drill) == 3u);
    while (AdmissionPoolDrillTake(&drill, 0, 0u)) {}
    /* nothing stored: nothing changes */
    memset(&fresh, 0, sizeof(fresh));
    drill_seen_at_clear = &fresh;
    AdmissionPoolDrillArmOnce(&fresh, 0u, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 0 && drill.Arms == 3u);
    /* a failed clear arms nothing and says so; the counts stay */
    store.Value = 5u; store.FailClear = 1;
    memset(&fresh, 0, sizeof(fresh));
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1);
    assert(AdmissionPoolDrillPending(&drill) == 0u && drill.ClearFailed && drill.Arms == 3u);
    assert(AdmissionPoolDrillReceiptPending(&drill) ==
           (ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED | (3ULL << 40)));
    /* the next good wake consumes it and clears the mark */
    store.FailClear = 0;
    memset(&fresh, 0, sizeof(fresh));
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1 && store.Value == 0u);
    assert(!drill.ClearFailed && drill.Arms == 4u && AdmissionPoolDrillPending(&drill) == 5u);
    /* the receipt carries Arms modulo 2^24 */
    drill.Arms = 0x1000001u;
    assert((AdmissionPoolDrillReceiptPending(&drill) >> 40) == 1u);
    assert(AdmissionPoolDrillAdopt(0, &fresh) == 0 && AdmissionPoolDrillAdopt(&drill, 0) == 0);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C3 (filter and skip): an arm hit the first creations of whoever created
 * first (DWM) instead of the process and creation under test. Two more
 * REG_DWORD values are read and consumed with Wom1PoolRefuseDrill:
 * Wom1PoolRefuseDrillPid (0: any process) and Wom1PoolRefuseDrillSkip (one
 * shared count of matching reservations to let pass first). A reservation of
 * another process never refuses and consumes nothing; a reservation of a
 * kind whose count is zero consumes no skip; skip K lets exactly K matching
 * reservations pass; the three values are cleared together before anything
 * is armed, and a failed clear arms none of them. */
static void test_refuse_drill_filter_and_skip(void)
{
    struct drill_store store = { 0x00010002u, 0, 0u, 4242u, 2u };
    ADMISSION_POOL_DRILL drill, fresh;
    memset(&drill, 0, sizeof(drill));
    drill_seen_at_clear = &drill;
    AdmissionPoolDrillArmOnce(&drill, store.Value, store.Pid, store.Skip, drill_store_clear, &store);
    assert(store.Clears == 1u && !store.Value && !store.Pid && !store.Skip);
    assert(drill.Pid == 4242u && drill.Skip == 2u && drill.Arms == 1u);
    assert(AdmissionPoolDrillPending(&drill) == 0x00010002u);
    /* another process: never refused, nothing consumed */
    for (unsigned i = 0; i < 5; ++i) {
        assert(AdmissionPoolDrillTake(&drill, 0, 77u) == 0u);
        assert(AdmissionPoolDrillTake(&drill, 1, 0u) == 0u);
    }
    assert(drill.Skip == 2u && AdmissionPoolDrillPending(&drill) == 0x00010002u);
    /* skip 2 (shared): the first two matching reservations pass */
    assert(AdmissionPoolDrillTake(&drill, 0, 4242u) == 0u);
    assert(AdmissionPoolDrillTake(&drill, 1, 4242u) == 0u);
    assert(drill.Skip == 0u && AdmissionPoolDrillPending(&drill) == 0x00010002u);
    assert(AdmissionPoolDrillTake(&drill, 0, 4242u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 0, 77u) == 0u);
    assert(AdmissionPoolDrillTake(&drill, 1, 4242u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillTake(&drill, 0, 4242u) == ADMISSION_POOL_DRILL_FLOOR);
    assert(AdmissionPoolDrillPending(&drill) == 0u);
    assert(AdmissionPoolDrillTake(&drill, 0, 4242u) == 0u);
    /* a kind whose count is zero consumes no skip */
    store.Value = 0x00000001u; store.Pid = 0u; store.Skip = 1u;
    AdmissionPoolDrillArmOnce(&drill, store.Value, store.Pid, store.Skip, drill_store_clear, &store);
    assert(drill.Pid == 0u && drill.Skip == 1u && drill.Arms == 2u);
    assert(AdmissionPoolDrillTake(&drill, 1, 9u) == 0u && drill.Skip == 1u);
    assert(AdmissionPoolDrillTake(&drill, 0, 9u) == 0u && drill.Skip == 0u); /* pid 0: any */
    assert(AdmissionPoolDrillTake(&drill, 0, 10u) == ADMISSION_POOL_DRILL_FLOOR);
    /* a failed clear arms none of the three */
    store.Value = 1u; store.Pid = 5u; store.Skip = 3u; store.FailClear = 1;
    AdmissionPoolDrillArmOnce(&drill, store.Value, store.Pid, store.Skip, drill_store_clear, &store);
    assert(store.Value == 1u && store.Pid == 5u && store.Skip == 3u && drill.ClearFailed);
    assert(!drill.Pid && !drill.Skip && !AdmissionPoolDrillPending(&drill) && drill.Arms == 2u);
    assert(AdmissionPoolDrillTake(&drill, 0, 5u) == 0u);
    /* no drill value: a filter alone is inert and is not consumed */
    store.Value = 0u; store.FailClear = 0;
    AdmissionPoolDrillArmOnce(&drill, store.Value, store.Pid, store.Skip, drill_store_clear, &store);
    assert(store.Pid == 5u && store.Skip == 3u && !drill.Pid && !drill.Skip && !drill.ClearFailed);
    /* the worker adopts the filter with the counts */
    store.Value = 2u;
    memset(&fresh, 0, sizeof(fresh));
    drill_seen_at_clear = &fresh;
    AdmissionPoolDrillArmOnce(&fresh, store.Value, store.Pid, store.Skip, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1);
    assert(drill.Pid == 5u && drill.Skip == 3u && AdmissionPoolDrillPending(&drill) == 2u);
    assert(!store.Value && !store.Pid && !store.Skip);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * C4: the run-time poll is opt-in (REG_DWORD Wom1PoolRefuseDrillPoll=1, read
 * once at pool start; one-shot since G1). Its state is part of the drill, is
 * kept by every decode, arm and adoption, and is reported in receipt
 * DrillPending bit 33 (ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED); off by
 * default, so a default receipt is unchanged. */
static void test_refuse_drill_poll_switch_in_receipt(void)
{
    struct drill_store store = { 1u, 0, 0u, 0u, 0u };
    ADMISSION_POOL_DRILL drill, fresh;
    memset(&drill, 0, sizeof(drill));
    memset(&fresh, 0, sizeof(fresh));
    assert(ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED == (1ULL << 33));
    assert(AdmissionPoolDrillReceiptPending(&drill) == 0ULL);
    drill.PollEnabled = 1u;
    assert(AdmissionPoolDrillReceiptPending(&drill) == ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED);
    drill_seen_at_clear = &drill;
    AdmissionPoolDrillArmOnce(&drill, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(drill.PollEnabled == 1u && AdmissionPoolDrillPending(&drill) == 1u);
    assert(AdmissionPoolDrillReceiptPending(&drill) ==
           (1ULL | ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED | (1ULL << 40)));
    assert(AdmissionPoolDrillTake(&drill, 0, 0u) == ADMISSION_POOL_DRILL_FLOOR);
    AdmissionPoolDrillDecode(&drill, 0u);
    assert(drill.PollEnabled == 1u);
    store.Value = 2u;
    drill_seen_at_clear = &fresh;
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1 && drill.PollEnabled == 1u);
    store.Value = 3u; store.FailClear = 1;
    while (AdmissionPoolDrillTake(&drill, 0, 0u)) {}
    memset(&fresh, 0, sizeof(fresh));
    AdmissionPoolDrillArmOnce(&fresh, store.Value, 0u, 0u, drill_store_clear, &store);
    assert(AdmissionPoolDrillAdopt(&drill, &fresh) == 1 && drill.PollEnabled == 1u);
}

/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * G1 (cross-review of C4): Wom1PoolRefuseDrillPoll was not consumed, so a
 * stale 1 kept the 500 ms timer and a registry read on every idle wake for
 * ever. It is one-shot like the drill value: a 1 is written back as 0 and
 * flushed BEFORE the poll is enabled; a second pool start then reads 0,
 * writes nothing and leaves the poll off; a failed clear enables nothing,
 * leaves the stored value and sets PollClearFailed (receipt DrillPending bit
 * 34); absent or 0 writes nothing; any other value is off and untouched. */
struct poll_store { unsigned int Value; int FailClear; unsigned int Clears; };
static const ADMISSION_POOL_DRILL *poll_seen_at_clear;
static int poll_store_clear(void *context)
{
    struct poll_store *store = context;
    /* consume, then enable */
    assert(!poll_seen_at_clear->PollEnabled);
    ++store->Clears;
    if (store->FailClear) return 0;
    store->Value = 0u;
    return 1;
}
static void test_refuse_drill_poll_switch_is_one_shot(void)
{
    struct poll_store store = { 1u, 0, 0u };
    ADMISSION_POOL_DRILL drill;
    memset(&drill, 0, sizeof(drill));
    poll_seen_at_clear = &drill;
    assert(ADMISSION_POOL_DRILL_PENDING_POLL_CLEAR_FAILED == (1ULL << 34));
    /* (1) 1: cleared to 0, then enabled */
    AdmissionPoolDrillPollArmOnce(&drill, store.Value, poll_store_clear, &store);
    assert(store.Clears == 1u && store.Value == 0u);
    assert(drill.PollEnabled == 1u && !drill.PollClearFailed);
    assert(AdmissionPoolDrillReceiptPending(&drill) == ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED);
    /* (2) the next pool start without a new 1: off, no clear */
    memset(&drill, 0, sizeof(drill));
    AdmissionPoolDrillPollArmOnce(&drill, store.Value, poll_store_clear, &store);
    assert(store.Clears == 1u && !drill.PollEnabled && !drill.PollClearFailed);
    assert(AdmissionPoolDrillReceiptPending(&drill) == 0ULL);
    /* (3) a failed clear: off, the value left, bit 34 */
    store.Value = 1u; store.FailClear = 1;
    AdmissionPoolDrillPollArmOnce(&drill, store.Value, poll_store_clear, &store);
    assert(store.Clears == 2u && store.Value == 1u);
    assert(!drill.PollEnabled && drill.PollClearFailed == 1u);
    assert(AdmissionPoolDrillReceiptPending(&drill) ==
           ADMISSION_POOL_DRILL_PENDING_POLL_CLEAR_FAILED);
    /* no way to write (the key could not be opened for writing): the same */
    memset(&drill, 0, sizeof(drill));
    AdmissionPoolDrillPollArmOnce(&drill, 1u, 0, 0);
    assert(!drill.PollEnabled && drill.PollClearFailed == 1u);
    /* (4) absent or 0, and any other value: nothing written, off */
    store.FailClear = 0;
    for (unsigned v = 0u; v < 4u; ++v) {
        if (v == 1u) continue;
        memset(&drill, 0, sizeof(drill));
        store.Value = v;
        AdmissionPoolDrillPollArmOnce(&drill, store.Value, poll_store_clear, &store);
        assert(store.Clears == 2u && store.Value == v);
        assert(!drill.PollEnabled && !drill.PollClearFailed);
    }
    /* the poll state survives the drill's own arm and decode */
    store.Value = 1u;
    memset(&drill, 0, sizeof(drill));
    AdmissionPoolDrillPollArmOnce(&drill, store.Value, poll_store_clear, &store);
    AdmissionPoolDrillDecode(&drill, 0u);
    assert(drill.PollEnabled == 1u);
    AdmissionPoolDrillPollArmOnce(0, 1u, poll_store_clear, &store);
    assert(store.Clears == 3u);
}

int main(void)
{
    test_low_memory_span();
    test_refuse_drill_decode_and_counting();
    test_refuse_drill_is_one_shot();
    test_refuse_drill_rearms_at_run_time();
    test_refuse_drill_filter_and_skip();
    test_refuse_drill_poll_switch_in_receipt();
    test_refuse_drill_poll_switch_is_one_shot();
    test_large_placement_backs_the_tail();
    test_place_commits_once_and_destroy_releases();
    test_invalid_placements();
    test_commit_failure_owns_nothing();
    test_commit_runs();
    test_reused_range_kills_the_stale_placement();
    test_move_releases_the_old_range();
    test_paging_refs_and_records_hold_a_released_range();
    test_pin_and_ref_underflow();
    test_busy_and_failed_releases();
    test_recommit_after_release();
    test_aged_release();
    test_reuse_between_passes_restarts_the_clock();
    test_segment_size();
    test_graphics_policy();
    test_restart_segment_rule();
    test_restart_record_state_machine();
    test_restart_zero_instance_is_recorded();
    return 0;
}
