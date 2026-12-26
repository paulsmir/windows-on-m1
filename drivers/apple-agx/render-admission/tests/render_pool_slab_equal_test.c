/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * The remembered slab (Packed) and the running live sum (LiveSlots) replace
 * two walks of the slab list. If either goes stale after a release, a refused
 * growth, a trim or a drain, a take uses another slab than before (worse
 * packing, more pages held), a freed slab, or misjudges the promised floor.
 * The old allocator (render_pool_slab_old.c) and the current one run the same
 * random sequence; every result, slab, counter and callback must agree. */
#include "render_pool_slab.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int OldPoolSlabTakePrivate(ADMISSION_POOL_SLABS *, ADMISSION_POOL_PRIVATE *);
int OldPoolSlabTakePrivateRange(ADMISSION_POOL_SLABS *, unsigned long long, ADMISSION_POOL_PRIVATE *);
int OldPoolSlabGivePrivate(ADMISSION_POOL_SLABS *, ADMISSION_POOL_PRIVATE *);
int OldPoolSlabTake(ADMISSION_POOL_SLABS *, unsigned long long, ADMISSION_POOL_SLAB **, unsigned *);
void OldPoolSlabGive(ADMISSION_POOL_SLABS *, ADMISSION_POOL_SLAB *, unsigned);
int OldPoolSlabReserve(ADMISSION_POOL_SLABS *, unsigned long long);
void OldPoolSlabUnreserve(ADMISSION_POOL_SLABS *, unsigned long long);
int OldPoolSlabHasSurplus(const ADMISSION_POOL_SLABS *, unsigned long long);
unsigned long long OldPoolSlabPrefillWants(const ADMISSION_POOL_SLABS *);
int OldPoolSlabAdopt(ADMISSION_POOL_SLABS *, ADMISSION_POOL_SLAB *);
unsigned long long OldPoolSlabMissingReserve(const ADMISSION_POOL_SLABS *, unsigned long long);
unsigned long long OldPoolSlabMissingPrivate(const ADMISSION_POOL_SLABS *, unsigned long long);
void OldPoolSlabDrain(ADMISSION_POOL_SLABS *);

#define LEASES 400u
#define NORMAL 4096u
#define RUN 100u
#define SAME(call, a, b) do { if ((a) != (b)) { \
  fprintf(stderr, "seed %u op %u: %s differs\n", seed, op, call); exit(3); } } while (0)

typedef struct {
  ADMISSION_POOL_SLABS P;
  ADMISSION_POOL_PRIVATE Lease[LEASES];
  ADMISSION_POOL_SLAB *Slab[NORMAL];
  unsigned Slot[NORMAL];
  unsigned long long Ids, Asked, Trace;
} WORLD;

static WORLD now, was;
static unsigned normal, seed, op, compare_only;
static unsigned long long rng, faults;
static unsigned low_memory, fail_one_in, live_slabs;

static unsigned Random(unsigned n) {
  rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
  return (unsigned)((rng >> 11) % n);
}
static void Note(WORLD *w, unsigned long long v) { w->Trace = (w->Trace ^ v) * 1099511628211ULL; }
/* A planted refusal depends only on this world's own call count, so both
 * allocators meet the same ones while they make the same calls. */
static int Refused(WORLD *w) {
  unsigned long long x = (++w->Asked + seed) * 0x9e3779b97f4a7c15ULL;
  int no = fail_one_in != 0u && (x >> 40) % fail_one_in == 0u;
  if (no) ++faults;
  return no;
}
static ADMISSION_POOL_SLAB *Make(WORLD *w) {
  ADMISSION_POOL_SLAB *s = calloc(1, sizeof(*s));
  assert(s);
  s->Handle = (void *)(size_t)++w->Ids;
  ++live_slabs;
  return s;
}
static ADMISSION_POOL_SLAB *New(void *c) {
  WORLD *w = c;
  Note(w, 1);
  return Refused(w) ? NULL : Make(w);
}
static void Free(void *c, ADMISSION_POOL_SLAB *s) {
  Note(c, 2 + 8 * (unsigned long long)(size_t)s->Handle);
  --live_slabs;
  free(s);
}
static int Grow(void *c) { Note(c, 3); return !low_memory && !Refused(c); }

static unsigned long long Id(const ADMISSION_POOL_SLAB *s) {
  return s ? (unsigned long long)(size_t)s->Handle : 0ULL;
}
static void Compare(void) {
  const ADMISSION_POOL_SLAB *a = now.P.List, *b = was.P.List;
  ADMISSION_POOL_SLAB_STATS stats = now.P.Stats;
  unsigned long long live = 0;
  for (; a && b; a = a->Next, b = b->Next) {
    SAME("slab order", Id(a), Id(b));
    SAME("free mask", a->FreeMask, b->FreeMask);
    SAME("clean mask", a->CleanMask, b->CleanMask);
    SAME("live", a->Live, b->Live);
    for (unsigned i = 0; i < ADMISSION_POOL_SLAB_SLOTS; ++i)
      SAME("owner", a->PrivateOwner[i] ? a->PrivateOwner[i] - now.Lease : -1,
           b->PrivateOwner[i] ? b->PrivateOwner[i] - was.Lease : -1);
    live += a->Live;
  }
  SAME("slab count", a == NULL, b == NULL);
  SAME("empty", now.P.Empty, was.P.Empty);
  SAME("reserved", now.P.Reserved, was.P.Reserved);
  SAME("private", now.P.PrivateCount, was.P.PrivateCount);
  SAME("callbacks", now.Trace, was.Trace);
  stats.PackWalks = 0;
  SAME("stats", memcmp(&stats, &was.P.Stats, sizeof(stats)), 0);
  for (unsigned i = 0; i < LEASES; ++i) {
    SAME("lease slab", Id(now.Lease[i].Slab), Id(was.Lease[i].Slab));
    SAME("lease slot", now.Lease[i].Slot, was.Lease[i].Slot);
    SAME("lease zero", now.Lease[i].Zero, was.Lease[i].Zero);
  }
  if (compare_only) return;
  assert(now.P.LiveSlots == live);
  if (now.P.Packed) {
    unsigned found = 0;
    for (a = now.P.List; a; a = a->Next)
      if (a == now.P.Packed) ++found;
      else assert(a->FreeMask == 0u || a->Live < now.P.Packed->Live);
    assert(found == 1u && now.P.Packed->FreeMask != 0u);
  }
}

static void GiveNormal(unsigned i) {
  AdmissionPoolSlabGive(&now.P, now.Slab[i], now.Slot[i]);
  OldPoolSlabGive(&was.P, was.Slab[i], was.Slot[i]);
  --normal;
  now.Slab[i] = now.Slab[normal]; now.Slot[i] = now.Slot[normal];
  was.Slab[i] = was.Slab[normal]; was.Slot[i] = was.Slot[normal];
}
static void GiveLease(unsigned i, unsigned zero) {
  if (now.Lease[i].Slab) now.Lease[i].Zero = was.Lease[i].Zero = zero;
  int a = AdmissionPoolSlabGivePrivate(&now.P, &now.Lease[i]);
  int b = OldPoolSlabGivePrivate(&was.P, &was.Lease[i]);
  SAME("give private", a, b);
}
static void Clear(void) {
  while (normal) GiveNormal(normal - 1u);
  for (unsigned i = 0; i < LEASES; ++i) GiveLease(i, i & 1u);
}

static void Step(unsigned grow) {
  unsigned i = Random(LEASES), n = 1u + Random(RUN), kind = Random(100);
  int a, b;
  if (kind < 30u + grow) {
    a = AdmissionPoolSlabTakePrivate(&now.P, &now.Lease[i]);
    b = OldPoolSlabTakePrivate(&was.P, &was.Lease[i]);
    SAME("take private", a, b);
  } else if (kind < 50u) {
    GiveLease(i, Random(2));
  } else if (kind < 60u) {
    if (normal + n > NORMAL) return;
    a = AdmissionPoolSlabTake(&now.P, n, now.Slab + normal, now.Slot + normal);
    b = OldPoolSlabTake(&was.P, n, was.Slab + normal, was.Slot + normal);
    SAME("take", a, b);
    if (a) for (unsigned end = normal + n; normal < end; ++normal) {
      SAME("taken slab", Id(now.Slab[normal]), Id(was.Slab[normal]));
      SAME("taken slot", now.Slot[normal], was.Slot[normal]);
    }
  } else if (kind < 75u) {
    while (normal && n--) GiveNormal(Random(normal));
  } else if (kind < 80u) {
    a = AdmissionPoolSlabReserve(&now.P, n);
    b = OldPoolSlabReserve(&was.P, n);
    SAME("reserve", a, b);
  } else if (kind < 84u) {
    AdmissionPoolSlabUnreserve(&now.P, n);
    OldPoolSlabUnreserve(&was.P, n);
  } else if (kind < 87u) {
    unsigned at = Random(LEASES - RUN);
    a = AdmissionPoolSlabTakePrivateRange(&now.P, 1u + n / 8u, &now.Lease[at]);
    b = OldPoolSlabTakePrivateRange(&was.P, 1u + n / 8u, &was.Lease[at]);
    SAME("take range", a, b);
  } else if (kind < 89u) {
    /* A copied lease and a slot that a lease owns are both refused. */
    ADMISSION_POOL_PRIVATE x = now.Lease[i], y = was.Lease[i];
    assert(!AdmissionPoolSlabGivePrivate(&now.P, &x) && !OldPoolSlabGivePrivate(&was.P, &y));
    AdmissionPoolSlabGive(&now.P, x.Slab, x.Slot);
    OldPoolSlabGive(&was.P, y.Slab, y.Slot);
  } else if (kind < 91u) {
    ADMISSION_POOL_SLAB *x = Make(&now), *y = Make(&was);
    a = AdmissionPoolSlabAdopt(&now.P, x);
    b = OldPoolSlabAdopt(&was.P, y);
    SAME("adopt", a, b);
    if (!a) { Free(&now, x); Free(&was, y); }
  } else if (kind < 94u) {
    /* The pressure reclaim: no empty slab is kept. */
    unsigned long long keep = now.P.SpareLimit;
    now.P.SpareLimit = was.P.SpareLimit = 0;
    AdmissionPoolSlabUnreserve(&now.P, 0);
    OldPoolSlabUnreserve(&was.P, 0);
    now.P.SpareLimit = was.P.SpareLimit = keep;
  } else if (kind < 96u) {
    low_memory = !low_memory;
  } else if (kind < 97u) {
    fail_one_in = Random(3) ? 0u : 1u + Random(6);
  } else if (kind < 98u) {
    if (Random(2)) { while (normal) GiveNormal(normal - 1u); }
    else {
      /* Refused while a lease is out; else normal slots still out are lost. */
      if (Random(3)) for (unsigned k = 0; k < LEASES; ++k) GiveLease(k, k & 1u);
      a = now.P.PrivateCount == 0u;
      AdmissionPoolSlabDrain(&now.P);
      OldPoolSlabDrain(&was.P);
      assert(!a || (!now.P.List && !live_slabs));
      if (a) normal = 0;
    }
  }
  SAME("missing private", AdmissionPoolSlabMissingPrivate(&now.P, n), OldPoolSlabMissingPrivate(&was.P, n));
  SAME("missing reserve", AdmissionPoolSlabMissingReserve(&now.P, n), OldPoolSlabMissingReserve(&was.P, n));
  SAME("prefill", AdmissionPoolSlabPrefillWants(&now.P), OldPoolSlabPrefillWants(&was.P));
  SAME("surplus", AdmissionPoolSlabHasSurplus(&now.P, 1), OldPoolSlabHasSurplus(&was.P, 1));
}

static void Start(WORLD *w, unsigned long long reserve, unsigned long long private_cap,
                  unsigned long long spare) {
  memset(w, 0, sizeof(*w));
  w->P.Context = w; w->P.NewSlab = New; w->P.FreeSlab = Free; w->P.MayGrow = Grow;
  w->P.ReserveCap = reserve; w->P.PrivateCap = private_cap; w->P.SpareLimit = spare;
}

/* A long run of leases beside many full slabs searches the list once per
 * slab it fills, not once per lease. */
static void Walks(void) {
  static ADMISSION_POOL_PRIVATE lease[2000];
  static ADMISSION_POOL_SLAB *slab[32000];
  static unsigned slot[32000];
  Start(&now, 40000, 2000, 64);
  low_memory = fail_one_in = 0;
  assert(AdmissionPoolSlabReserve(&now.P, 1100u * 32u));
  assert(AdmissionPoolSlabTake(&now.P, 32000, slab, slot));
  now.P.Stats.PackWalks = 0;
  assert(AdmissionPoolSlabTakePrivateRange(&now.P, 2000, lease));
  assert(now.P.Stats.PackWalks == (2000u + 31u) / 32u);
  while (now.P.PrivateCount) assert(AdmissionPoolSlabGivePrivate(&now.P, &lease[now.P.PrivateCount - 1u]));
  AdmissionPoolSlabDrain(&now.P);
  assert(!live_slabs);
}

int main(int argc, char **argv) {
  unsigned seeds = argc > 1 ? (unsigned)atoi(argv[1]) : 200u;
  unsigned long long ops = 0, walks = 0;
  compare_only = argc > 2;
  alarm(8); /* a stale full slab makes a take spin */
  for (seed = 1; seed <= seeds; ++seed) {
    rng = seed * 0x2545f4914f6cdd1dULL;
    unsigned long long reserve = 32u * (1u + Random(40)), cap = Random(500), spare = Random(12);
    unsigned grow = Random(20);
    Start(&now, reserve, cap, spare);
    Start(&was, reserve, cap, spare);
    low_memory = fail_one_in = 0;
    for (op = 0; op < 800; ++op, ++ops) { Step(grow); Compare(); }
    Clear(); Compare();
    walks += now.P.Stats.PackWalks;
    AdmissionPoolSlabDrain(&now.P);
    OldPoolSlabDrain(&was.P);
    Compare();
    assert(!live_slabs);
  }
  if (!compare_only) Walks();
  assert(faults > seeds);
  printf("%llu operations equal, %llu refusals, %llu walks\n", ops, faults, walks);
  return 0;
}
