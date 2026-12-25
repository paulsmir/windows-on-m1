/* Host test of the pure dx-visible logic: a software raster of the vertex list
 * is decoded again, and faulty pictures must not pass. */
#include "dxv_pattern.h"
#include "dxv_verdict.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

typedef struct { dxv_vertex v[DXV_MAX_VERTICES]; unsigned n; uint32_t clear; int swap, flip, all; uint32_t colour; } picture;

static double edge(const dxv_vertex *a, const dxv_vertex *b, double x, double y) {
    return (double)(b->x - a->x) * (y - a->y) - (double)(b->y - a->y) * (x - a->x);
}

static uint32_t raster(void *user, double x, double y) {
    const picture *p = (const picture *)user;
    uint32_t c = p->clear;
    if (p->all) return p->colour;
    if (p->flip) y = 1.0 - y;
    for (unsigned i = 0; i + 2 < p->n; i += 3) {
        const dxv_vertex *t = &p->v[i];
        /* the drivers cull back faces: only clockwise (y down) counts */
        if (edge(t, t + 1, x, y) >= 0 && edge(t + 1, t + 2, x, y) >= 0 && edge(t + 2, t, x, y) >= 0) c = t->rgb;
    }
    if (p->swap) c = ((c & 0xFF) << 16) | (c & 0xFF00) | (c >> 16);
    return c;
}

static picture make(uint16_t counter, uint16_t nonce) {
    picture p;
    memset(&p, 0, sizeof(p));
    p.clear = DXV_RGB_CLEAR;
    p.n = dxv_build(counter, nonce, p.v);
    return p;
}

static dxv_decoded solid(uint32_t rgb) {
    picture p = make(1, 1);
    p.all = 1;
    p.colour = rgb;
    return dxv_decode(raster, &p, 1);
}

static dxv_decoded good(uint16_t counter) {
    picture p = make(counter, 7);
    return dxv_decode(raster, &p, 7);
}

static dxv_evidence evidence(const char *name, uint16_t first, uint16_t step) {
    dxv_evidence e;
    memset(&e, 0, sizeof(e));
    e.c = dxv_find_case(name);
    e.child = DXV_CHILD_OK;
    e.presents = 100;
    e.mode_before = e.mode_during = DXV_MODE_COMPOSED;
    e.gdi.used = e.gdi.alive = 1;
    for (unsigned i = 0; i < DXV_SAMPLES; ++i) e.gdi.sample[i] = good((uint16_t)(first + i * step));
    return e;
}

static void fill(dxv_method *m, dxv_decoded d) {
    m->used = m->alive = 1;
    for (unsigned i = 0; i < DXV_SAMPLES; ++i) m->sample[i] = d;
}

static void expect(const dxv_evidence *e, dxv_verdict_code code, const char *reason, int line) {
    const dxv_verdict v = dxv_judge(e);
    if (v.code != code || strcmp(v.reason, reason)) {
        printf("FAIL line %d: %s %s, wanted %s %s\n", line, dxv_verdict_name(v.code), v.reason, dxv_verdict_name(code), reason);
        ++failures;
    }
}
#define EXPECT(e, code, reason) expect(&(e), code, reason, __LINE__)

static int dxv_goes_full_row(const dxv_case *c) {
    return c->screen == DXV_EXCLUSIVE || (c->special & (DXV_TOGGLE | DXV_ALT_TAB | DXV_ALT_ENTER));
}

int main(void) {
    dxv_evidence e;
    picture p;
    /* pattern: every counter value survives, whatever the nonce */
    for (unsigned c = 0; c < 65536u; c += 251u) {
        dxv_decoded d;
        p = make((uint16_t)c, (uint16_t)(c * 7u + 1u));
        d = dxv_decode(raster, &p, (uint16_t)(c * 7u + 1u));
        CHECK(d.pic == DXV_PIC_VALID && d.counter == c);
    }
    CHECK(p.n <= DXV_MAX_VERTICES && p.n % 3 == 0);
    CHECK(solid(DXV_RGB_CURTAIN).pic == DXV_PIC_TRANSPARENT);
    CHECK(solid(0).pic == DXV_PIC_BLACK);
    CHECK(solid(DXV_RGB_CLEAR).pic == DXV_PIC_CLEAR_ONLY);
    CHECK(solid(0xFFFFFF).pic == DXV_PIC_UNIFORM);
    p = make(5, 7); p.swap = 1; CHECK(dxv_decode(raster, &p, 7).pic == DXV_PIC_CHANNELS);
    p = make(5, 7); p.flip = 1; CHECK(dxv_decode(raster, &p, 7).pic == DXV_PIC_FLIPPED);
    p = make(5, 8); CHECK(dxv_decode(raster, &p, 7).pic == DXV_PIC_WRONG_CASE);
    p = make(5, 7); p.n -= 3; CHECK(dxv_decode(raster, &p, 7).pic == DXV_PIC_NO_TRIANGLE);
    { /* upper half of one frame, lower half of the next: rows 3 and 4 disagree */
        const picture next = make(6, 7);
        p = make(5, 7);
        memcpy(&p.v[(8 + 32) * 6], &next.v[(8 + 32) * 6], 16 * 6 * sizeof(dxv_vertex));
        CHECK(dxv_decode(raster, &p, 7).pic == DXV_PIC_TORN);
    }
    for (int i = 0; i < 256; ++i) {
        const float back = dxv_to_srgb(dxv_to_linear((float)i / 255.0f)) * 255.0f;
        CHECK(back > (float)i - 0.1f && back < (float)i + 0.1f);
    }
    /* a missing or doubled sRGB step is outside the decoder's tolerance */
    CHECK(!dxv_near(DXV_RGB_CLEAR, (uint32_t)(dxv_to_linear(64.0f / 255.0f) * 255.0f) * 0x010101u));
    CHECK(!dxv_near(DXV_RGB_CLEAR, (uint32_t)(dxv_to_srgb(64.0f / 255.0f) * 255.0f) * 0x010101u));
    CHECK(dxv_after(1, 0) && dxv_after(3, 65530) && !dxv_after(0, 1) && !dxv_after(4, 4));

    /* verdicts: the good ones */
    e = evidence("d3d9-discard-x8-win", 10, 9); EXPECT(e, DXV_PASS, "counter-advances");
    e = evidence("d3d9-discard-x8-win", 65520, 9); EXPECT(e, DXV_PASS, "counter-advances");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.gdi.sample[1].pic = DXV_PIC_TORN; e.gdi.sample[4].pic = DXV_PIC_TORN;
    EXPECT(e, DXV_PASS, "counter-advances");
    e = evidence("d3d9ex-flipex-x8-win", 10, 9); e.mode_before = e.mode_during = DXV_MODE_UNKNOWN;
    EXPECT(e, DXV_PASS, "counter-advances");
    e = evidence("d3d11-flipdiscard-borderless", 10, 9); EXPECT(e, DXV_PASS, "counter-advances");

    /* thousands of successful presents and no picture: Portal 2 */
    e = evidence("d3d9-discard-x8-win", 10, 9); e.presents = 10831; fill(&e.gdi, solid(DXV_RGB_CURTAIN));
    EXPECT(e, DXV_INVISIBLE, "transparent");
    e.gdi.sample[5] = good(3); EXPECT(e, DXV_INVISIBLE, "transparent");
    fill(&e.gdi, solid(0)); EXPECT(e, DXV_INVISIBLE, "black");
    fill(&e.gdi, solid(DXV_RGB_CLEAR)); EXPECT(e, DXV_INVISIBLE, "clear-only");
    e = evidence("d3d9-discard-x8-win", 10, 0); EXPECT(e, DXV_INVISIBLE, "frozen");
    e = evidence("d3d9-discard-x8-win", 500, 65535); EXPECT(e, DXV_INVISIBLE, "frozen");
    /* one step only, then still */
    e = evidence("d3d9-discard-x8-win", 10, 0); e.gdi.sample[0] = good(9); EXPECT(e, DXV_INVISIBLE, "frozen");
    /* the picture of the case before is still there */
    p = make(5, 6); e = evidence("d3d9-discard-x8-win", 10, 9); fill(&e.gdi, dxv_decode(raster, &p, 7));
    EXPECT(e, DXV_INVISIBLE, "wrong-case");
    /* no pictures at all from a living method */
    e = evidence("d3d9-discard-x8-win", 10, 9); memset(e.gdi.sample, 0, sizeof(e.gdi.sample));
    EXPECT(e, DXV_INVISIBLE, "none");

    /* what a capture cannot prove */
    e = evidence("d3d9-discard-x8-exclusive", 10, 9); EXPECT(e, DXV_NOT_PROVABLE, "exclusive-full-screen");
    e = evidence("d3d11-flipdiscard-win", 10, 9); e.mode_before = DXV_MODE_OVERLAY;
    EXPECT(e, DXV_NOT_PROVABLE, "independent-flip-or-overlay");
    e = evidence("d3d11-flipdiscard-borderless", 10, 9); e.mode_during = DXV_MODE_UNKNOWN;
    EXPECT(e, DXV_NOT_PROVABLE, "flip-path-unknown");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.gdi.alive = 0; EXPECT(e, DXV_NOT_PROVABLE, "capture-does-not-work");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.covered = 1; EXPECT(e, DXV_NOT_PROVABLE, "covered-by-another-window");
    e = evidence("d3d9-discard-x8-win", 10, 9); fill(&e.dup, solid(DXV_RGB_CURTAIN));
    EXPECT(e, DXV_NOT_PROVABLE, "captures-disagree");
    e.dup.alive = 0; EXPECT(e, DXV_PASS, "counter-advances");

    /* refusals and crashes come first, also with a good picture */
    e = evidence("d3d9-discard-x8-win", 10, 9); e.child = DXV_CHILD_REFUSED; EXPECT(e, DXV_REFUSED, "call-failed");
    e = evidence("d3d9-discard-x8-exclusive", 10, 9); e.child = DXV_CHILD_CRASHED; EXPECT(e, DXV_CRASH, "process-died");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.child = DXV_CHILD_HUNG; EXPECT(e, DXV_CRASH, "process-hung");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.software_adapter = 1; EXPECT(e, DXV_REFUSED, "software-adapter");
    e = evidence("d3d9-discard-x8-win", 10, 9); e.presents = 0; EXPECT(e, DXV_REFUSED, "not-ten-presents-in-time");

    /* exit codes */
    { unsigned n[DXV_VERDICTS] = {3, 0, 0, 0, 0, 0}; CHECK(dxv_exit_code(n) == 0); n[DXV_NOT_PROVABLE] = 1; CHECK(dxv_exit_code(n) == 3);
      n[DXV_INVISIBLE] = 1; CHECK(dxv_exit_code(n) == 1); }
    { unsigned n[DXV_VERDICTS] = {3, 0, 0, 0, 0, 1}; CHECK(dxv_exit_code(n) == 1); }
    { unsigned n[DXV_VERDICTS] = {0}; CHECK(dxv_exit_code(n) == 1); }

    { unsigned n[DXV_VERDICTS] = {3}; n[DXV_WRONG] = 1; CHECK(dxv_exit_code(n) == 1); }

    /* drawing against the reference: a missing reference is no pass */
    e = evidence("render-d3d11", 0, 0); e.presents = 0; e.compared = 1; EXPECT(e, DXV_PASS, "as-the-reference");
    e.compared = 2; EXPECT(e, DXV_WRONG, "differs-from-the-reference");
    e.compared = 0; EXPECT(e, DXV_NOT_PROVABLE, "no-reference");
    e.compared = 1; e.software_adapter = 1; EXPECT(e, DXV_REFUSED, "software-adapter");
    e = evidence("d3d9-exclusive-1280x720", 10, 9); e.other_mode = 1; EXPECT(e, DXV_NOT_PROVABLE, "exclusive-in-another-mode");

    /* case table */
    unsigned smoke = 0, full = 0, games = 0;
    for (unsigned i = 0; i < dxv_case_count; ++i) {
        const dxv_case *c = &dxv_cases[i];
        CHECK(dxv_find_case(c->name) == c);
        if (c->api == DXV_GDI) { CHECK(!c->archs && !c->smoke_archs && !c->extra); continue; }
        CHECK(!(c->smoke_archs & ~c->archs) && !(c->smoke_archs && (c->extra || c->screen == DXV_EXCLUSIVE)));
        CHECK(c->samples == 1 || c->present == DXV_BLT_DISCARD || c->special == DXV_RENDER);
        CHECK(!(c->games & ~c->archs));
        CHECK(!(c->special & (c->special - 1)) && c->special <= DXV_LAST_SPECIAL);
        CHECK(!c->special || c->screen == DXV_WINDOWED || (c->special & (DXV_OLD_CREATE | DXV_ANY_MODE)));
        CHECK(!c->size || dxv_goes_full_row(c));
        CHECK(!c->level || c->api == DXV_D3D10 || c->api == DXV_D3D11);
        CHECK(c->api != DXV_D3D8 || c->archs == DXV_X86);
        CHECK((c->special == DXV_RENDER) == (c->present == DXV_NO_PRESENT));
        CHECK(!(c->special & (DXV_ALT_ENTER | DXV_WAITABLE | DXV_COMPOSITION | DXV_GETDC | DXV_ON12 | DXV_DEFERRED | DXV_COMPUTE_ONLY)) || c->api >= DXV_D3D10);
        CHECK(!(c->special & (DXV_LOCKABLE | DXV_OTHER_WINDOW)) || c->api == DXV_D3D9);
        CHECK(c->special != DXV_SMALL_BACK || dxv_is_blt(c));
        CHECK(c->special != DXV_OWN_RESOLVE || (c->api == DXV_D3D11 && c->samples == 1));
        CHECK(c->api != DXV_D3D12 || !dxv_is_blt(c) || c->special == DXV_RENDER);
        CHECK((c->api <= DXV_D3D9EX) == (c->format <= DXV_R5G6B5));
        /* DXGI refuses sRGB buffers in the flip model; the drawing of these exists in Direct3D 11 only */
        CHECK(c->format != DXV_RGBA8_SRGB || dxv_is_blt(c));
        CHECK(!(c->special & (DXV_SRGB_VIEW | DXV_COMPUTE)) || (c->api == DXV_D3D11 && c->samples == 1 && c->format == DXV_RGBA8));
        for (unsigned a = 1; a <= 4; a <<= 1) { smoke += dxv_in_set(c, "smoke", a); full += dxv_in_set(c, "full", a); games += dxv_in_set(c, "games", a); }
    }
    printf("smoke %u full %u games %u\n", smoke, full, games);
    CHECK(games <= 80 && dxv_is_set("games") && !dxv_is_set("game"));
    CHECK(smoke <= 24); /* 2 minutes at 5 s */
    /* left-out cases: exactly the named ones, and a pattern without a case is refused */
    CHECK(dxv_matches("d3d9ex-flipex-x8-win", "d3d9ex-flipex*") && !dxv_matches("d3d9-discard-x8-win", "d3d9ex-flipex*"));
    CHECK(dxv_matches("d3d11-discard-4x-win", "gl-*,*-4x-*") && dxv_matches("d3d11-discard-win", "d3d11-discard-win"));
    CHECK(!dxv_matches("d3d11-discard-win", "d3d11-discard") && !dxv_matches("d3d11-discard-win", "") && dxv_matches("a", "*"));
    CHECK(dxv_patterns_hit("d3d9ex-flipex*", "full", DXV_ALL) && dxv_patterns_hit("d3d9ex-flipex*,*-4x-*", "full", DXV_X86));
    CHECK(!dxv_patterns_hit("d3d9ex-flipx*", "full", DXV_ALL) && !dxv_patterns_hit("d3d9ex-flipex*,typo", "full", DXV_ALL));
    CHECK(!dxv_patterns_hit("", "full", DXV_ALL) && !dxv_patterns_hit("d3d9ex-flipex*,", "full", DXV_ALL));
    CHECK(!dxv_patterns_hit("gl-swapbuffers-win", "full", DXV_ARM64) && !dxv_patterns_hit("control-gdi-win", "full", DXV_ALL));
    printf(failures ? "DXV_HOST_TEST FAIL %d\n" : "DXV_HOST_TEST PASS\n", failures);
    return failures != 0;
}
