#include "dxv_verdict.h"

typedef enum { SEEN, FROZEN, MISSING } sight;

/* What one method saw. The counter must advance; a stale picture is not enough. */
static sight look(const dxv_method *m, dxv_pic *why) {
    unsigned valid = 0, advances = 0, tally[DXV_PIC_COUNT] = {0}, best = 0;
    const dxv_decoded *last = 0;
    int backwards = 0;
    for (unsigned i = 0; i < DXV_SAMPLES; ++i) {
        const dxv_decoded *s = &m->sample[i];
        if ((unsigned)s->pic < DXV_PIC_COUNT) ++tally[s->pic];
        if (s->pic != DXV_PIC_VALID) continue;
        ++valid;
        if (last) {
            if (dxv_after(s->counter, last->counter)) ++advances;
            else if (s->counter != last->counter) backwards = 1;
        }
        last = s;
    }
    *why = DXV_PIC_NONE;
    for (unsigned p = DXV_PIC_VALID + 1; p < DXV_PIC_COUNT; ++p)
        if (tally[p] > best) { best = tally[p]; *why = (dxv_pic)p; }
    if (valid >= DXV_MIN_VALID && advances >= 2 && !backwards) return SEEN;
    if (valid && valid >= best) return FROZEN; /* also: too few, or running backwards */
    return MISSING;
}

static dxv_verdict verdict(dxv_verdict_code code, const char *reason) {
    dxv_verdict v;
    v.code = code;
    v.reason = reason;
    return v;
}

dxv_verdict dxv_judge(const dxv_evidence *e) {
    const uint32_t modes = e->mode_before | e->mode_during;
    const dxv_method *methods[2] = {&e->gdi, &e->dup};
    unsigned alive = 0, seen = 0, frozen = 0;
    dxv_pic why = DXV_PIC_NONE;
    if (e->child == DXV_CHILD_CRASHED) return verdict(DXV_CRASH, "process-died");
    if (e->child == DXV_CHILD_HUNG) return verdict(DXV_CRASH, "process-hung");
    if (e->child == DXV_CHILD_REFUSED) return verdict(DXV_REFUSED, "call-failed");
    if (e->c->special == DXV_RENDER) {
        if (e->software_adapter) return verdict(DXV_REFUSED, "software-adapter");
        if (e->compared == 1) return verdict(DXV_PASS, "as-the-reference");
        return e->compared ? verdict(DXV_WRONG, "differs-from-the-reference") : verdict(DXV_NOT_PROVABLE, "no-reference");
    }
    if (e->software_adapter) return verdict(DXV_REFUSED, "software-adapter");
    if (!e->presents) return verdict(DXV_REFUSED, "not-ten-presents-in-time");
    if (e->c->screen == DXV_EXCLUSIVE) return verdict(DXV_NOT_PROVABLE, e->other_mode ? "exclusive-in-another-mode" : "exclusive-full-screen");
    if (e->covered) return verdict(DXV_NOT_PROVABLE, "covered-by-another-window");
    for (unsigned i = 0; i < 2; ++i) {
        dxv_pic p;
        sight s;
        if (!methods[i]->used || !methods[i]->alive) continue;
        ++alive;
        s = look(methods[i], &p);
        if (s == SEEN) ++seen;
        else if (s == FROZEN) ++frozen;
        else if (why == DXV_PIC_NONE) why = p;
    }
    if (!alive) return verdict(DXV_NOT_PROVABLE, "capture-does-not-work");
    if (seen && seen != alive) return verdict(DXV_NOT_PROVABLE, "captures-disagree");
    if (!dxv_is_blt(e->c)) {
        if (modes & DXV_MODE_OVERLAY) return verdict(DXV_NOT_PROVABLE, "independent-flip-or-overlay");
        /* a flip window over the whole screen is the usual candidate; without word from
         * Windows its path is not known */
        if (e->c->screen == DXV_BORDERLESS && (e->mode_during & DXV_MODE_COMPOSED) == 0u)
            return verdict(DXV_NOT_PROVABLE, seen ? "flip-path-unknown" : "flip-path-unknown-not-seen");
    }
    if (seen) return verdict(DXV_PASS, "counter-advances");
    if (frozen) return verdict(DXV_INVISIBLE, "frozen");
    return verdict(DXV_INVISIBLE, dxv_pic_name(why));
}

const char *dxv_verdict_name(dxv_verdict_code code) {
    static const char *const names[] = {"PASS", "INVISIBLE", "REFUSED", "CRASH", "NOT_PROVABLE", "NOT_RUN", "WRONG"};
    return (unsigned)code < (unsigned)DXV_VERDICTS ? names[code] : "?";
}

int dxv_exit_code(const unsigned counts[DXV_VERDICTS]) {
    if (counts[DXV_INVISIBLE] || counts[DXV_REFUSED] || counts[DXV_CRASH] || counts[DXV_NOT_RUN] || counts[DXV_WRONG]) return 1;
    if (counts[DXV_NOT_PROVABLE]) return 3;
    return counts[DXV_PASS] ? 0 : 1;
}
