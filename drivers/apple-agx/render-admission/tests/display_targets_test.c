#include "display_targets.h"

#include <stdio.h>
#include <string.h>

/* TBX-S2a: the display-target table and the EDID/pipe/link mode merge.
 *
 * WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
 *  1. The default (switch off, or one broker instance) differs from the
 *     single-display driver: more than one child, a path other than 0 -> 0,
 *     a mode other than the panel's, a release or vsync target other than 0.
 *  2. A second target that Windows could commit while disconnected, with a
 *     mode its EDID, the pipe or the trained link cannot carry, or that keeps
 *     its committed state across an unplug.
 *  3. A hot-plug that does not tell dxgkrnl (no IndicateChildStatus), or one
 *     that tells it for an unchanged connector block.
 *  4. EDID decoding errors: wrong active size, refresh or preferred mode,
 *     interlaced or descriptor blocks taken as modes, a corrupt block used. */

static unsigned int Failures;

#define CHECK(Condition)                                                      \
  do {                                                                        \
    if (!(Condition)) {                                                       \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #Condition);         \
      ++Failures;                                                             \
    }                                                                         \
  } while (0)

static const ADMISSION_DISPLAY_MODE Panel = {2560u, 1600u, 60000u, 0u, 0u, 0u, 0u};

/* EXP2477 pipe list entries (refresh from the coprocessor's 16.16 values) */
static const ADMISSION_DISPLAY_MODE Pipe[] = {
    {3440u, 1440u, 59973u, 0u, 0u, 0u, 0u}, {3440u, 1440u, 49987u, 0u, 0u, 0u, 0u},
    {2560u, 1440u, 59951u, 0u, 0u, 0u, 0u}, {1920u, 1080u, 60000u, 0u, 0u, 0u, 0u},
    {3840u, 2160u, 60000u, 0u, 0u, 0u, 0u},
};
#define PIPE_COUNT ((unsigned int)(sizeof(Pipe) / sizeof(Pipe[0])))
#define LINK_2X_HBR2 8640000ull

static void PutDtd(unsigned char *D, unsigned int Clock10k, unsigned int HActive,
                   unsigned int HBlank, unsigned int VActive, unsigned int VBlank,
                   unsigned int Interlaced) {
  memset(D, 0, 18u);
  D[0] = (unsigned char)(Clock10k & 0xffu);
  D[1] = (unsigned char)(Clock10k >> 8);
  D[2] = (unsigned char)(HActive & 0xffu);
  D[3] = (unsigned char)(HBlank & 0xffu);
  D[4] = (unsigned char)(((HActive >> 8) << 4) | (HBlank >> 8));
  D[5] = (unsigned char)(VActive & 0xffu);
  D[6] = (unsigned char)(VBlank & 0xffu);
  D[7] = (unsigned char)(((VActive >> 8) << 4) | (VBlank >> 8));
  D[17] = (unsigned char)(Interlaced ? 0x80u : 0x18u);
}

static void Seal(unsigned char *Block) {
  unsigned int i, sum = 0u;
  for (i = 0u; i < 127u; ++i)
    sum += Block[i];
  Block[127] = (unsigned char)((256u - (sum & 0xffu)) & 0xffu);
}

/* A synthetic two-block EDID: base DTDs 3440x1440@59.973 (preferred),
 * 2560x1440@59.95, a monitor-name descriptor, an interlaced 1920x1080i;
 * CTA block with 1920x1080@60 and 3840x2160@60. */
static void MakeEdid(unsigned char *E) {
  memset(E, 0, 256u);
  E[0] = 0x00u;
  memset(E + 1, 0xff, 6u);
  E[7] = 0x00u;
  E[18] = 1u; /* version 1.4 */
  E[19] = 4u;
  PutDtd(E + 54, 31975u, 3440u, 160u, 1440u, 41u, 0u);  /* 3600 x 1481 */
  PutDtd(E + 72, 24150u, 2560u, 160u, 1440u, 41u, 0u);  /* 2720 x 1481: 59.951 */
  memset(E + 90, 0, 18u);
  E[90 + 3] = 0xfcu; /* monitor name descriptor: clock 0 */
  PutDtd(E + 108, 7425u, 1920u, 280u, 540u, 22u, 1u);   /* interlaced */
  E[126] = 1u;
  Seal(E);
  E[128] = 0x02u; /* CTA-861 */
  E[129] = 3u;
  E[130] = 4u;    /* DTDs start at 4 */
  PutDtd(E + 128 + 4, 14850u, 1920u, 280u, 1080u, 45u, 0u);  /* 2200 x 1125: 60.000 */
  PutDtd(E + 128 + 22, 59400u, 3840u, 560u, 2160u, 90u, 0u); /* 4400 x 2250: 60.000 */
  Seal(E + 128);
}

static void TestDefaultIsToday(void) {
  ADMISSION_DISPLAY_TARGETS t;
  ADMISSION_DISPLAY_CHILD c;
  ADMISSION_DISPLAY_MODE m;

  AdmissionDisplayTargetsInit(&t, 0u, 2u, 1u, &Panel); /* switch off */
  CHECK(t.Count == 1u);
  CHECK(AdmissionDisplayTargetsChild(&t, 0u, &c) && c.ChildUid == 0u && c.AcpiUid == 0u &&
        c.Output == AdmissionDisplayOutputInternal);
  CHECK(!AdmissionDisplayTargetsChild(&t, 1u, &c));
  CHECK(AdmissionDisplayTargetsSourceOk(&t, 0u) && !AdmissionDisplayTargetsSourceOk(&t, 1u));
  CHECK(AdmissionDisplayTargetsPathOk(&t, 0u, 0u) && !AdmissionDisplayTargetsPathOk(&t, 0u, 1u));
  CHECK(AdmissionDisplayTargetsConnected(&t, 0u));
  CHECK(AdmissionDisplayTargetsModeOk(&t, 0u, 2560u, 1600u, 60000u));
  CHECK(!AdmissionDisplayTargetsModeOk(&t, 0u, 3440u, 1440u, 59973u));
  CHECK(AdmissionDisplayTargetsPreferred(&t, 0u, &m) && m.Width == 2560u);
  CHECK(AdmissionDisplayTargetsPostTarget(&t, 0u) == 0u &&
        AdmissionDisplayTargetsPostTarget(&t, 0xffffffffu) == 0u);
  CHECK(AdmissionDisplayTargetsVsyncTarget(&t, 0u) == 0u &&
        AdmissionDisplayTargetsVsyncTarget(&t, 1u) == 0u);
  CHECK(!AdmissionDisplayTargetsConnector(&t, 1u, 1u, 1u, Pipe, PIPE_COUNT));
  AdmissionDisplayTargetsInit(&t, 1u, 1u, 0u, &Panel); /* old m1n1: one instance */
  CHECK(t.Count == 1u);
}

static void TestEdid(void) {
  unsigned char e[256];
  ADMISSION_DISPLAY_MODE m[ADMISSION_DISPLAY_MODES_MAX];
  unsigned int n = 99u;

  MakeEdid(e);
  CHECK(AdmissionDisplayEdidModes(e, 256u, m, ADMISSION_DISPLAY_MODES_MAX, &n));
  CHECK(n == 4u); /* 2 base DTDs (name and interlaced skipped) + 2 CTA DTDs */
  CHECK(m[0].Width == 3440u && m[0].Height == 1440u && m[0].RefreshMilliHz == 59973u &&
        m[0].PixelClockKHz == 319750u && m[0].HTotal == 3600u && m[0].VTotal == 1481u &&
        m[0].Preferred == 1u);
  CHECK(m[1].Width == 2560u && m[1].RefreshMilliHz == 59951u && m[1].Preferred == 0u);
  CHECK(m[2].Width == 1920u && m[2].Height == 1080u && m[2].RefreshMilliHz == 60000u);
  CHECK(m[3].Width == 3840u && m[3].RefreshMilliHz == 60000u);
  /* base block only (no extension present in the buffer) */
  CHECK(AdmissionDisplayEdidModes(e, 128u, m, ADMISSION_DISPLAY_MODES_MAX, &n) && n == 2u);
  /* a corrupt extension is skipped, the base block still counts */
  e[200] ^= 1u;
  CHECK(AdmissionDisplayEdidModes(e, 256u, m, ADMISSION_DISPLAY_MODES_MAX, &n) && n == 2u);
  e[200] ^= 1u;
  /* bad base checksum or header: not an EDID */
  e[60] ^= 1u;
  CHECK(!AdmissionDisplayEdidModes(e, 256u, m, ADMISSION_DISPLAY_MODES_MAX, &n) && n == 0u);
  e[60] ^= 1u;
  e[0] = 0x01u;
  CHECK(!AdmissionDisplayEdidModes(e, 256u, m, ADMISSION_DISPLAY_MODES_MAX, &n));
  e[0] = 0x00u;
  CHECK(!AdmissionDisplayEdidModes(e, 100u, m, ADMISSION_DISPLAY_MODES_MAX, &n));
  /* Max bounds the output */
  CHECK(AdmissionDisplayEdidModes(e, 256u, m, 1u, &n) && n == 1u);
}

static void TestMerge(void) {
  unsigned char e[256];
  ADMISSION_DISPLAY_MODE em[ADMISSION_DISPLAY_MODES_MAX], out[ADMISSION_DISPLAY_MODES_MAX];
  unsigned int en, n;

  MakeEdid(e);
  CHECK(AdmissionDisplayEdidModes(e, 256u, em, ADMISSION_DISPLAY_MODES_MAX, &en));
  /* 2 x HBR2, 24 wire bits: 3840x2160@60 does not fit; 3440x1440@50 is
   * not in the EDID */
  n = AdmissionDisplayModesMerge(em, en, Pipe, PIPE_COUNT, LINK_2X_HBR2, 24u, out,
                                 ADMISSION_DISPLAY_MODES_MAX);
  CHECK(n == 3u);
  CHECK(out[0].Width == 3440u && out[0].RefreshMilliHz == 59973u && out[0].Preferred == 1u &&
        out[0].HTotal == 3600u);
  CHECK(out[1].Width == 2560u && out[2].Width == 1920u);
  /* 4 lanes HBR2: the 4K mode fits */
  n = AdmissionDisplayModesMerge(em, en, Pipe, PIPE_COUNT, 2ull * LINK_2X_HBR2, 24u, out,
                                 ADMISSION_DISPLAY_MODES_MAX);
  CHECK(n == 4u && out[3].Width == 3840u);
  /* no EDID: the pipe list filtered by the link */
  n = AdmissionDisplayModesMerge(em, 0u, Pipe, PIPE_COUNT, LINK_2X_HBR2, 24u, out,
                                 ADMISSION_DISPLAY_MODES_MAX);
  CHECK(n == 4u); /* all but 4K */
  /* refresh tolerance 0.5 %: an EDID 59.94 vs pipe 60.000 matches */
  {
    ADMISSION_DISPLAY_MODE e2 = {1920u, 1080u, 59940u, 148352u, 2200u, 1125u, 1u};
    n = AdmissionDisplayModesMerge(&e2, 1u, Pipe, PIPE_COUNT, LINK_2X_HBR2, 24u, out, 4u);
    CHECK(n == 1u && out[0].RefreshMilliHz == 60000u && out[0].Preferred == 1u);
    e2.RefreshMilliHz = 50000u;
    n = AdmissionDisplayModesMerge(&e2, 1u, Pipe, PIPE_COUNT, LINK_2X_HBR2, 24u, out, 4u);
    CHECK(n == 0u);
  }
}

static void TestTwoTargets(void) {
  ADMISSION_DISPLAY_TARGETS t;
  ADMISSION_DISPLAY_CHILD c;
  ADMISSION_DISPLAY_MODE m, out[ADMISSION_DISPLAY_MODES_MAX], em[ADMISSION_DISPLAY_MODES_MAX];
  unsigned char e[256];
  unsigned int en, n;

  MakeEdid(e);
  CHECK(AdmissionDisplayEdidModes(e, 256u, em, ADMISSION_DISPLAY_MODES_MAX, &en));
  n = AdmissionDisplayModesMerge(em, en, Pipe, PIPE_COUNT, LINK_2X_HBR2, 24u, out,
                                 ADMISSION_DISPLAY_MODES_MAX);

  AdmissionDisplayTargetsInit(&t, 1u, 2u, 0u, &Panel);
  CHECK(t.Count == 2u);
  CHECK(AdmissionDisplayTargetsChild(&t, 1u, &c) && c.ChildUid == 1u && c.Instance == 1u &&
        c.Output == AdmissionDisplayOutputDisplayPortExternal);
  CHECK(!AdmissionDisplayTargetsConnected(&t, 1u) && !AdmissionDisplayTargetsPathOk(&t, 1u, 1u));
  CHECK(!AdmissionDisplayTargetsPreferred(&t, 1u, &m));
  /* connector block: notify once */
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 7u, out, n));
  CHECK(!AdmissionDisplayTargetsConnector(&t, 1u, 1u, 7u, out, n));
  CHECK(AdmissionDisplayTargetsPathOk(&t, 1u, 1u) && !AdmissionDisplayTargetsPathOk(&t, 0u, 1u) &&
        !AdmissionDisplayTargetsPathOk(&t, 1u, 0u));
  CHECK(AdmissionDisplayTargetsPreferred(&t, 1u, &m) && m.Width == 3440u &&
        m.RefreshMilliHz == 59973u);
  CHECK(AdmissionDisplayTargetsCommit(&t, 0u, 0u, &Panel));
  CHECK(AdmissionDisplayTargetsCommit(&t, 1u, 1u, &m));
  CHECK(AdmissionDisplayTargetsPresentMask(&t, 0u) == 1u &&
        AdmissionDisplayTargetsPresentMask(&t, 1u) == 2u);
  CHECK(AdmissionDisplayTargetsVsyncTarget(&t, 1u) == 1u);
  {
    ADMISSION_DISPLAY_MODE bad = {3840u, 2160u, 60000u, 0u, 0u, 0u, 0u};
    CHECK(!AdmissionDisplayTargetsCommit(&t, 1u, 1u, &bad));
    CHECK(t.Target[1].Mode.Width == 3440u);
    CHECK(!AdmissionDisplayTargetsCommit(&t, 0u, 0u, &m)); /* panel keeps its mode */
  }
  CHECK(AdmissionDisplayTargetsPostTarget(&t, 1u) == 0u);
  /* unplug: notify, commit dropped, no path, no present */
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 0u, 0u, 0, 0u));
  CHECK(!t.Target[1].Committed && !AdmissionDisplayTargetsPathOk(&t, 1u, 1u) &&
        AdmissionDisplayTargetsPresentMask(&t, 1u) == 0u);
  /* replug, a new list: notify, recommit needed */
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 9u, &Pipe[3], 1u));
  CHECK(!t.Target[1].Committed);
  CHECK(AdmissionDisplayTargetsPreferred(&t, 1u, &m) && m.Width == 1920u);
  CHECK(!AdmissionDisplayTargetsConnector(&t, 0u, 0u, 0u, 0, 0u) && t.Target[0].Connected);
}

static void TestClone(void) {
  ADMISSION_DISPLAY_TARGETS t;
  ADMISSION_DISPLAY_MODE m;

  AdmissionDisplayTargetsInit(&t, 1u, 2u, 1u, &Panel);
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 1u, Pipe, 1u));
  CHECK(AdmissionDisplayTargetsPathOk(&t, 0u, 1u) && !AdmissionDisplayTargetsPathOk(&t, 1u, 0u));
  CHECK(AdmissionDisplayTargetsPreferred(&t, 1u, &m));
  CHECK(AdmissionDisplayTargetsCommit(&t, 0u, 0u, &Panel) &&
        AdmissionDisplayTargetsCommit(&t, 0u, 1u, &m));
  CHECK(AdmissionDisplayTargetsPresentMask(&t, 0u) == 3u);
}

static void TestSignal(void) {
  ADMISSION_DISPLAY_SIGNAL sig;
  ADMISSION_DISPLAY_MODE edid = {3440u, 1440u, 59973u, 319750u, 3600u, 1481u, 1u};
  ADMISSION_DISPLAY_MODE pipe = {3440u, 1440u, 59973u, 0u, 0u, 0u, 0u};
  ADMISSION_DISPLAY_MODE bad = {0u, 1440u, 60000u, 0u, 0u, 0u, 0u};

  /* EDID-known totals and clock are used as they are */
  CHECK(AdmissionDisplaySignalFromMode(&edid, &sig));
  CHECK(sig.TotalWidth == 3600u && sig.TotalHeight == 1481u && sig.PixelRate == 319750000ull);
  CHECK(sig.HSyncNumerator == 319750000u && sig.HSyncDenominator == 3600u);
  CHECK(sig.VSyncNumerator == 59973u && sig.VSyncDenominator == 1000u);
  /* pipe-only mode: CVT-RB minimum blanking, rate from Hz */
  CHECK(AdmissionDisplaySignalFromMode(&pipe, &sig));
  CHECK(sig.TotalWidth == 3600u && sig.TotalHeight == 1481u);
  CHECK(sig.PixelRate == (3600ull * 1481ull * 59973ull + 500ull) / 1000ull);
  CHECK(!AdmissionDisplaySignalFromMode(&bad, &sig));
}

static void TestTopology(void) {
  ADMISSION_DISPLAY_TARGETS t;
  ADMISSION_DISPLAY_PATH extend[2] = {{0u, 0u}, {1u, 1u}};
  ADMISSION_DISPLAY_PATH clone[2] = {{0u, 0u}, {0u, 1u}};
  ADMISSION_DISPLAY_PATH swapped[2] = {{1u, 0u}, {0u, 1u}};
  ADMISSION_DISPLAY_PATH twice[2] = {{0u, 0u}, {0u, 0u}};
  ADMISSION_DISPLAY_PATH onlyext[1] = {{1u, 1u}};

  AdmissionDisplayTargetsInit(&t, 1u, 2u, 0u, &Panel);
  /* disconnected target 1: only the panel path */
  CHECK(AdmissionDisplayTopologyOk(&t, extend, 1u));
  CHECK(!AdmissionDisplayTopologyOk(&t, extend, 2u));
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 1u, Pipe, PIPE_COUNT));
  CHECK(AdmissionDisplayTopologyOk(&t, extend, 2u));
  CHECK(AdmissionDisplayTopologyOk(&t, onlyext, 1u)); /* "second screen only" */
  CHECK(!AdmissionDisplayTopologyOk(&t, clone, 2u));  /* clone off */
  CHECK(!AdmissionDisplayTopologyOk(&t, swapped, 2u));
  CHECK(!AdmissionDisplayTopologyOk(&t, twice, 2u));
  t.Clone = 1u;
  CHECK(AdmissionDisplayTopologyOk(&t, clone, 2u));
  /* default (switch off): only 0 -> 0 */
  AdmissionDisplayTargetsInit(&t, 0u, 2u, 1u, &Panel);
  CHECK(AdmissionDisplayTopologyOk(&t, extend, 1u) && !AdmissionDisplayTopologyOk(&t, extend, 2u));
}

static void TestExternalPath(void) {
  ADMISSION_DISPLAY_TARGETS t;

  AdmissionDisplayTargetsInit(&t, 1u, 2u, 0u, &Panel);
  CHECK(!AdmissionDisplayExternalPathOk(&t, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u)); /* not connected */
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 1u, Pipe, PIPE_COUNT));
  CHECK(AdmissionDisplayExternalPathOk(&t, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u));
  CHECK(AdmissionDisplayExternalPathOk(&t, 1u, 0u, 0u, 0u, 1u, 3440u, 1440u, 59973u));
  CHECK(!AdmissionDisplayExternalPathOk(&t, 1u, 0u, 0u, 0u, 1u, 3440u, 1440u, 60000u));
  CHECK(AdmissionDisplayExternalPathOk(&t, 1u, 1u, 3440u, 1440u, 1u, 3440u, 1440u, 59973u));
  CHECK(!AdmissionDisplayExternalPathOk(&t, 1u, 1u, 2560u, 1440u, 1u, 3440u, 1440u, 59973u));
  CHECK(AdmissionDisplayExternalPathOk(&t, 1u, 1u, 2560u, 1440u, 0u, 0u, 0u, 0u));
  CHECK(!AdmissionDisplayExternalPathOk(&t, 1u, 1u, 2560u, 1600u, 0u, 0u, 0u, 0u));
  CHECK(!AdmissionDisplayExternalPathOk(&t, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u)); /* panel: not here */
}

/* Review findings 1 and 7: the external primary and the cofunctional
 * target modes are identity-sized. */
static void TestReviewFixes(void) {
  ADMISSION_DISPLAY_TARGETS t;
  ADMISSION_DISPLAY_MODE m4k = {3840u, 2160u, 60000u, 0u, 0u, 0u, 0u};
  ADMISSION_DISPLAY_MODE m1080 = {1920u, 1080u, 60000u, 0u, 0u, 0u, 0u};

  CHECK(AdmissionDisplayTargetModeFitsSource(&m4k, 0u, 0u, 0u));
  CHECK(!AdmissionDisplayTargetModeFitsSource(&m4k, 1u, 1920u, 1080u));
  CHECK(AdmissionDisplayTargetModeFitsSource(&m1080, 1u, 1920u, 1080u));

  AdmissionDisplayTargetsInit(&t, 1u, 2u, 0u, &Panel);
  CHECK(!AdmissionDisplayExternalPrimaryOk(&t, 1u, 3440u, 1440u)); /* not connected */
  CHECK(AdmissionDisplayTargetsConnector(&t, 1u, 1u, 1u, Pipe, PIPE_COUNT));
  CHECK(AdmissionDisplayExternalPrimaryOk(&t, 1u, 3440u, 1440u));
  CHECK(AdmissionDisplayExternalPrimaryOk(&t, 1u, 1920u, 1080u));
  CHECK(!AdmissionDisplayExternalPrimaryOk(&t, 1u, 2560u, 1600u)); /* the panel's size */
  CHECK(!AdmissionDisplayExternalPrimaryOk(&t, 0u, 2560u, 1600u)); /* source 0 is the panel's path */
  CHECK(!AdmissionDisplayExternalPrimaryOk(&t, 2u, 3440u, 1440u)); /* past Count */

  /* overlay check of an external plane: only the committed full-screen primary */
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 1u, 0u, 3440u, 1440u, 0, 0, 3440u, 1440u, 1u)); /* not committed */
  CHECK(AdmissionDisplayTargetsCommit(&t, 1u, 1u, &Pipe[0])); /* 3440x1440@59.973 */
  CHECK(AdmissionDisplayExternalPlaneOk(&t, 1u, 0u, 3440u, 1440u, 0, 0, 3440u, 1440u, 1u));
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 1u, 1u, 3440u, 1440u, 0, 0, 3440u, 1440u, 1u)); /* layer 1 */
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 1u, 0u, 1920u, 1080u, 0, 0, 3440u, 1440u, 1u)); /* scaled */
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 1u, 0u, 3440u, 1440u, 10, 0, 3440u, 1440u, 1u)); /* moved */
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 1u, 0u, 3440u, 1440u, 0, 0, 3440u, 1440u, 0u)); /* rotated */
  CHECK(!AdmissionDisplayExternalPlaneOk(&t, 0u, 0u, 2560u, 1600u, 0, 0, 2560u, 1600u, 1u)); /* panel: not here */
}

/* Review finding 6: an external target that is not flipping still gets a
 * vsync per refresh period of its committed mode.  The latch of a real flip
 * restarts the period grid and is itself that period's vsync; a period
 * without a latch gives exactly one software vsync; missed periods are
 * coalesced, not replayed; nothing before the first latch or for a mode
 * with no usable refresh. */
static void TestVsync(void) {
  ADMISSION_DISPLAY_VSYNC v;
  unsigned long long d = 0ull, t0 = 1000000000ull;

  AdmissionDisplayVsyncStart(&v, 60000u);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0));           /* no latch yet */
  CHECK(!AdmissionDisplayVsyncDeadline(&v, &d));
  AdmissionDisplayVsyncLatch(&v, t0);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0 + 1000ull)); /* same period as the latch */
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d));
  CHECK(d == t0 + 166667ull);                             /* ceil(1e7 / 60) */
  CHECK(!AdmissionDisplayVsyncAdvance(&v, d - 1ull));
  CHECK(AdmissionDisplayVsyncAdvance(&v, d));             /* one software vsync */
  CHECK(!AdmissionDisplayVsyncAdvance(&v, d + 10ull));    /* not twice */
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d));
  CHECK(d == t0 + 333334ull);                             /* ceil(2e7 / 60) */
  /* five periods late: one vsync, then the grid continues from period 7 */
  CHECK(AdmissionDisplayVsyncAdvance(&v, t0 + 6ull * 166667ull + 5ull));
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0 + 6ull * 166667ull + 50ull));
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d));
  CHECK(d == t0 + 1166667ull);                            /* ceil(7e7 / 60) */
  /* a real latch restarts the grid */
  AdmissionDisplayVsyncLatch(&v, t0 + 1100000ull);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0 + 1166667ull));
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d));
  CHECK(d == t0 + 1100000ull + 166667ull);
  /* 59.973 Hz (the bench monitor): period 166741.7 -> deadlines round up,
   * period n from the latch, not n times a rounded period */
  AdmissionDisplayVsyncStart(&v, 59973u);
  AdmissionDisplayVsyncLatch(&v, 0ull);
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d) && d == 166742ull);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, 166741ull));
  CHECK(AdmissionDisplayVsyncAdvance(&v, 166742ull));
  CHECK(AdmissionDisplayVsyncDeadline(&v, &d) && d == 333484ull);
  /* a time before the phase (clock read on another CPU) is not a period */
  AdmissionDisplayVsyncLatch(&v, t0);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0 - 1ull));
  /* a late timeline (about 58 000 years of 100 ns) still advances */
  AdmissionDisplayVsyncLatch(&v, 0ull);
  CHECK(AdmissionDisplayVsyncAdvance(&v, 0xfffffffffff00000ull));
  /* no usable refresh: never a software vsync */
  AdmissionDisplayVsyncStart(&v, 0u);
  AdmissionDisplayVsyncLatch(&v, t0);
  CHECK(!AdmissionDisplayVsyncAdvance(&v, t0 + 100000000ull));
  CHECK(!AdmissionDisplayVsyncDeadline(&v, &d));
  AdmissionDisplayVsyncStart(&v, 1000001u); /* above 1000 Hz */
  AdmissionDisplayVsyncLatch(&v, t0);
  CHECK(!AdmissionDisplayVsyncDeadline(&v, &d));
}

static void TestInstancePresence(void) {
  /* today's m1n1: capabilities without a count, whatever the page says */
  CHECK(AdmissionDisplayInstancesAdvertised(0x000001ffu) == 1u);
  CHECK(AdmissionDisplayInstanceCount(0x000001ffu, 0x0201u) == 1u);
  CHECK(AdmissionDisplayInstancesAdvertised(0x000101ffu) == 1u);
  CHECK(AdmissionDisplayInstancesAdvertised(0x000201ffu) == 2u);
  CHECK(AdmissionDisplayInstancesAdvertised(0xfff201ffu) == 2u);
  CHECK(AdmissionDisplayInstanceCount(0x000201ffu, 0x0201u) == 2u);
  /* disagreement, RAZ page, or a page that is not instance 1 */
  CHECK(AdmissionDisplayInstanceCount(0x000201ffu, 0x0301u) == 1u);
  CHECK(AdmissionDisplayInstanceCount(0x000201ffu, 0u) == 1u);
  CHECK(AdmissionDisplayInstanceCount(0x000201ffu, 0x0202u) == 1u);
}

int main(void) {
  TestInstancePresence();
  TestDefaultIsToday();
  TestEdid();
  TestMerge();
  TestTwoTargets();
  TestClone();
  TestSignal();
  TestTopology();
  TestExternalPath();
  TestReviewFixes();
  TestVsync();
  if (Failures) {
    fprintf(stderr, "display_targets_test: %u failures\n", Failures);
    return 1;
  }
  printf("display_targets_test: OK\n");
  return 0;
}
