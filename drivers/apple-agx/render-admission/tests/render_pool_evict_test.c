/* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 * The next step gives the memory of a GONE granule back to Windows. A granule
 * called GONE too early is a user's data lost. So GONE needs all four proofs,
 * every event that may change the content ends the proof, and tracking must
 * not change what the pool does today. The random part compares with a model
 * that knows for each page whether system memory holds its newest content. */
#include "render_pool_demand.h"
#include <assert.h>
#include <string.h>

#define G ADMISSION_POOL_DEMAND_GRANULE
#define N 8u
typedef unsigned long long u64;
static ADMISSION_POOL_DEMAND d;
static ADMISSION_POOL_GRANULE granules[N];
static u64 candidates[N];
static ADMISSION_POOL_EVICT track[N];
static u64 seq;
#define S d.EvictStats

static int commit(void *c, u64 f, u64 n) { (void)c; (void)f; (void)n; return 1; }
static ADMISSION_POOL_RELEASE release(void *c, u64 i) { (void)c; (void)i; return AdmissionPoolReleased; }
static void reset(void) {
  ADMISSION_POOL_DEMAND_OPS ops = {0, commit, release};
  memset(granules, 0, sizeof(granules));
  memset(track, 0, sizeof(track));
  memset(&d, 0, sizeof(d));
  assert(AdmissionPoolDemandInit(&d, granules, candidates, N, &ops));
  AdmissionPoolEvictStart(&d, track);
  seq = 0;
}
static void place(ADMISSION_POOL_PLACEMENT *p, u64 at, u64 size) {
  assert(AdmissionPoolDemandPlace(&d, p, at, (size + G - 1) / G * G) == AdmissionPoolPlaced);
  AdmissionPoolEvictPlaced(&d, p, size);
}
static void map(ADMISSION_POOL_PLACEMENT *p, u64 at) { AdmissionPoolEvictUserRef(&d, at, p, 7, 1); }
static void unmap(u64 at) { AdmissionPoolEvictUserRef(&d, at, 0, 7, -1); }
static u64 build_out(u64 at, u64 n) { AdmissionPoolDemandRecord(&d, at, n, ++seq); d.BuiltSeq = seq; return seq; }
static u64 build_in(u64 at, u64 n) {
  AdmissionPoolDemandRecord(&d, at, n, ++seq);
  AdmissionPoolEvictWriteBuilt(&d, at, n, seq);
  return seq;
}
static void done_out(u64 at, u64 n, u64 s) { AdmissionPoolEvictExecuted(&d, at, n, s, 1); }
static void done_in(u64 at, u64 n, u64 s) { AdmissionPoolEvictExecuted(&d, at, n, s, 0); }
#define GONE(i) (track[i].Gone)

static void test_four_proofs(void) {
  ADMISSION_POOL_PLACEMENT a = {0};
  u64 s;
  reset();
  place(&a, 0, G);
  map(&a, 0); map(&a, 0); /* two processes */
  unmap(0);
  s = build_out(0, G);
  assert(!GONE(0));       /* built, not executed */
  done_out(0, G, s);
  assert(!GONE(0) && S.OutMapped == 1); /* one still maps it */
  unmap(0);
  assert(GONE(0) && S.GoneByPte == 1 && S.Gone == 1);
  /* the other order */
  reset(); memset(&a, 0, sizeof(a));
  place(&a, 0, G); map(&a, 0); unmap(0);
  assert(!GONE(0));       /* no PTE is no proof */
  s = build_out(0, G / 2);
  done_out(0, G / 2, s);
  s = build_out(0, G / 2); /* the same half again */
  done_out(0, G / 2, s);
  assert(!GONE(0));
  d.NowMs = 40;
  AdmissionPoolEvictScan(&d, N);
  assert(S.NoCopy == 1 && S.Partial == 1 && S.NoCopyMsMax == 40);
  s = build_out(G / 2, G / 2);
  done_out(G / 2, G / 2, s);
  assert(GONE(0) && S.GoneByOut == 1 && S.OutUnmapped == 3 && S.UserRefUnderflows == 0);
  AdmissionPoolEvictScan(&d, N);
  assert(S.NoCopy == 0);
}

/* A failed or dropped record is never reported; a later one of another part
 * must not stand for it, and a later record that names the granule and has
 * not executed keeps it. */
static void test_dropped_and_later_records(void) {
  ADMISSION_POOL_PLACEMENT a = {0};
  u64 s, later;
  reset();
  place(&a, 0, G);
  (void)build_out(0, 0x1000);
  s = build_out(0x1000, G - 0x1000);
  AdmissionPoolDemandExecuted(&d, s);
  done_out(0x1000, G - 0x1000, s);
  assert(!GONE(0));
  s = build_out(0, G);
  later = build_out(0, 0x1000);
  done_out(0, G, s);
  assert(!GONE(0));
  done_out(0, 0x1000, later);
  assert(GONE(0));
}

static void test_content_changes(void) {
  ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
  u64 s, in;
  reset();
  place(&a, 0, G);
  s = build_out(0, G);
  in = build_in(0, 0x1000); /* a page-in after the copy was built */
  done_out(0, G, s);
  assert(!GONE(0) && S.LateOuts == 1);
  done_in(0, 0x1000, in);
  /* a new user PTE between the building and the report */
  s = build_out(0, G);
  map(&a, 0); unmap(0);
  done_out(0, G, s);
  assert(!GONE(0) && S.LateOuts == 2);
  /* the late report of the old allocation, for the next one there */
  s = build_out(0, G);
  AdmissionPoolDemandUnplace(&d, &a);
  place(&b, 0, G);
  done_out(0, G, s);
  assert(!GONE(0) && S.LateOuts == 3);
  /* also without an Unplace: Windows does not tell */
  s = build_out(0, G);
  memset(&a, 0, sizeof(a));
  place(&a, 0, G);
  done_out(0, G, s);
  assert(!GONE(0) && S.LateOuts == 4 && d.Stats.Kills == 1);
}

static void go(ADMISSION_POOL_PLACEMENT *p, u64 at) {
  u64 s = build_out(at, G);
  (void)p;
  done_out(at, G, s);
  assert(GONE(at / G));
}

static void test_returns(void) {
  ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
  u64 s;
  reset();
  place(&a, G, G);
  go(&a, G);
  place(&a, G, G); /* the unchanged placement is reported as well */
  assert(GONE(1));
  s = build_in(G, G);
  assert(!GONE(1));
  done_in(G, G, s);
  map(&a, G); map(&a, G + 0x1000);
  assert(S.ReturnedInDone == 1 && S.ReturnedInBuilt + S.ReturnedNoIn == 0);
  unmap(G); unmap(G + 0x1000);
  go(&a, G);
  (void)build_in(G, G);
  map(&a, G);
  assert(S.ReturnedInBuilt == 1 && S.ReturnedNoIn == 0);
  unmap(G);
  go(&a, G);
  s = build_in(G, G / 2); /* half of it is not enough */
  done_in(G, G / 2, s);
  map(&a, G + 0x3000);
  assert(S.ReturnedNoIn == 1 && S.FirstReturn == G + 0x3001 && S.FirstReturnSeq == seq &&
         S.FirstReturnProcess == 7);
  unmap(G + 0x3000);
  /* another allocation in the old place is not a return, even at the same address */
  go(&a, G);
  AdmissionPoolDemandUnplace(&d, &a);
  memset(&a, 0, sizeof(a));
  place(&a, G, G);
  map(&a, G);
  assert(S.ReturnedNoIn == 1);
  unmap(G);
  /* the same allocation, after it lost the place and got it back, is one */
  go(&a, G);
  AdmissionPoolDemandUnplace(&d, &a);
  place(&a, G, G);
  map(&a, G);
  assert(S.ReturnedNoIn == 2 && S.Gone == 0 && b.Id == 0);
}

/* Windows may bring content back to another offset. Without its own counter
 * all three others stay 0 and the run looks as if nothing had come back. */
static void test_returns_elsewhere(void) {
  ADMISSION_POOL_PLACEMENT a = {0}, b = {0};
  u64 s;
  reset();
  place(&a, G, 2 * G);
  map(&a, G); unmap(G);
  go(&a, G); /* one of its two granules */
  place(&a, 4 * G, 2 * G);
  assert(S.Gone == 0 && S.ReturnedElsewhere == 0);
  s = build_in(4 * G, 2 * G);
  done_in(4 * G, 2 * G, s);
  map(&a, 4 * G); map(&a, 4 * G + 0x1000); map(&a, 5 * G);
  assert(S.ReturnedElsewhere == 1); /* once, and not more than went GONE */
  unmap(4 * G); unmap(4 * G + 0x1000); unmap(5 * G);
  /* a move of what was not GONE is no return */
  place(&a, 6 * G, 2 * G);
  map(&a, 6 * G); map(&a, 7 * G);
  assert(S.ReturnedElsewhere == 1);
  unmap(6 * G); unmap(7 * G);
  /* its old place, but another one was there meanwhile */
  go(&a, 6 * G); go(&a, 7 * G);
  AdmissionPoolDemandUnplace(&d, &a);
  place(&b, 6 * G, 2 * G);
  map(&b, 6 * G); unmap(6 * G);
  assert(S.ReturnedElsewhere == 1);
  AdmissionPoolDemandUnplace(&d, &b);
  place(&a, 6 * G, 2 * G);
  map(&a, 6 * G); map(&a, 6 * G + 0x1000);
  assert(S.ReturnedElsewhere == 2); /* only the first entry of a granule */
  map(&a, 7 * G);
  assert(S.ReturnedElsewhere == 3 && S.ReturnedNoIn == 0);
  unmap(6 * G); unmap(6 * G + 0x1000); unmap(7 * G);
  /* a return at the same place is counted there and leaves nothing over */
  for (unsigned lost = 0; lost < 2; ++lost) {
    go(&a, 6 * G);
    if (lost) AdmissionPoolDemandUnplace(&d, &a);
    place(&a, 6 * G, 2 * G);
    s = build_in(6 * G, G);
    done_in(6 * G, G, s);
    map(&a, 6 * G); unmap(6 * G);
  }
  assert(S.ReturnedInDone == 2 && S.ReturnedElsewhere == 3);
  /* back to a place where it was mapped before */
  place(&a, 4 * G, 2 * G);
  map(&a, 4 * G); map(&a, 5 * G);
  assert(S.ReturnedElsewhere == 3);
  unmap(4 * G); unmap(5 * G);
  go(&a, 5 * G);
  place(&a, 6 * G, 2 * G);
  map(&a, 6 * G); map(&a, 7 * G);
  assert(S.ReturnedElsewhere == 4 && S.ReturnedNoIn == 0 && a.Away == 0 && a.Left == 0);
}

static void test_tail_and_hold(void) {
  ADMISSION_POOL_PLACEMENT a = {0};
  u64 s;
  reset();
  place(&a, 0, G + 0x2800); /* its last granule uses three pages */
  s = build_out(0, G + 0x3000);
  AdmissionPoolDemandPagingRef(&d, 0, 1);
  d.NowMs = 100;
  done_out(0, G + 0x3000, s);
  assert(GONE(0) && GONE(1) && S.Held == 1);
  AdmissionPoolDemandPagingRef(&d, 0, 1);
  assert(S.Held == 1);
  d.NowMs = 130;
  AdmissionPoolEvictScan(&d, N);
  assert(S.HeldMsMax == 30);
  AdmissionPoolDemandPagingRef(&d, 0, -1);
  d.NowMs = 170;
  AdmissionPoolDemandPagingRef(&d, 0, -1);
  assert(S.Held == 0 && S.HeldPeak == 1 && S.HeldMsMax == 70 && S.GonePeak == 2);
  AdmissionPoolEvictUserRef(&d, 0, 0, 7, -1);
  assert(S.UserRefUnderflows == 1);
}

/* Model of the truth. Out copies a page as it is when it executes.
 * ASSUMPTION, not proven by this test: Windows lets nothing write through a
 * user PTE that is still valid after a page-out of the granule has executed.
 * Without it GONE by PTE is wrong; OutMapped counts on the guest how often
 * the assumption is needed at all. */
static void test_random(unsigned seed, int tracked) {
  enum { A = 3, Q = 64 };
  static struct { u64 at, n, seq; int out, owner; } queue[Q];
  static ADMISSION_POOL_PLACEMENT own[A];
  static ADMISSION_POOL_GRANULE plain[N];
  unsigned content[N * 16] = {0}, saved[N * 16] = {0}, version = 0, head = 0, tail = 0;
  unsigned refs[N * 16] = {0}, copied[N] = {0};
  u64 r = seed * 0x9e3779b97f4a7c15ull + 1;
  static u64 released[2];
  reset();
  if (!tracked) d.Evict = 0;
  memset(own, 0, sizeof(own));
  for (unsigned step = 0; step < 4000; ++step) {
    r ^= r << 13; r ^= r >> 7; r ^= r << 17;
    unsigned g = (r >> 8) % N, page = g * 16 + (r >> 16) % 16, what = (r >> 24) % 16;
    unsigned o = (r >> 32) % A, first = (r >> 40) % 3 ? 0 : 8, n = first ? 8 : 16;
    ADMISSION_POOL_PLACEMENT *p = &own[o];
    d.NowMs = step;
    if (what == 0) { /* place, maybe over another one */
      place(p, g * G, G);
      for (unsigned i = 0; i < 16; ++i) if (tracked && !GONE(g)) saved[g * 16 + i] = ~0u;
    } else if (what == 1 && p->Bytes) {
      AdmissionPoolDemandUnplace(&d, p);
    } else if (what < 6 && granules[g].Owner) { /* map and write */
      AdmissionPoolEvictUserRef(&d, page * 0x1000ull, granules[g].Owner, 1, 1);
      ++refs[page];
      copied[g] = 0;
      content[page] = ++version;
    } else if (what < 10 && refs[page]) {
      if (!copied[g]) content[page] = ++version;
      --refs[page];
      AdmissionPoolEvictUserRef(&d, page * 0x1000ull, 0, 1, -1);
    } else if (what < 14 && head - tail < Q && granules[g].Owner) {
      int out = what != 13;
      queue[head % Q].at = (g * 16 + first) * 0x1000ull;
      queue[head % Q].n = n * 0x1000ull;
      queue[head % Q].out = out;
      queue[head++ % Q].seq = out ? build_out((g * 16 + first) * 0x1000ull, n * 0x1000ull)
                                  : build_in((g * 16 + first) * 0x1000ull, n * 0x1000ull);
    } else if (head != tail) {
      unsigned q = tail++ % Q, from = (unsigned)(queue[q].at / 0x1000);
      if ((r >> 48) % 8 == 0) continue; /* dropped or failed */
      AdmissionPoolDemandExecuted(&d, queue[q].seq);
      for (unsigned i = from; i < from + queue[q].n / 0x1000; ++i)
        if (queue[q].out) saved[i] = content[i];
        else content[i] = ++version;
      if (queue[q].out) copied[from / 16] = 1;
      AdmissionPoolEvictExecuted(&d, queue[q].at, queue[q].n, queue[q].seq, queue[q].out);
    }
    if (tracked) {
      u64 gone = 0;
      for (unsigned i = 0; i < N; ++i) {
        unsigned sum = 0;
        for (unsigned k = i * 16; k < i * 16 + 16; ++k) {
          sum += refs[k];
          if (GONE(i)) assert(saved[k] == content[k] && !refs[k]);
        }
        assert(track[i].UserRefs == sum);
        gone += GONE(i);
        if (GONE(i)) assert(granules[i].Owner);
      }
      assert(gone == S.Gone);
    }
    if (step % 16 == 0) released[tracked] += AdmissionPoolDemandReclaim(&d);
  }
  if (tracked) assert(S.GoneTotal > 5 && S.UserRefUnderflows == 0);
  /* Observing changes nothing: the same run without it ends the same. */
  if (!tracked) memcpy(plain, granules, sizeof(plain));
  else {
    assert(!memcmp(plain, granules, sizeof(plain)) && released[0] == released[1]);
  }
}

int main(void) {
  test_four_proofs();
  test_dropped_and_later_records();
  test_content_changes();
  test_returns();
  test_returns_elsewhere();
  test_tail_and_hold();
  for (unsigned seed = 1; seed <= 40; ++seed) {
    test_random(seed, 0);
    test_random(seed, 1);
  }
  return 0;
}
