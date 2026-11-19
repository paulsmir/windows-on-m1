/*
 * Speaker model (see apple_audio_spk_model.h for the contract and the
 * invariant; design: docs/drivers/audio/SPEAKER_STAGE3.md).
 *
 * Desired state, recomputed from the logical state at every AaSpkNext:
 *   link      = the stream FSM's desired hw (OFF / PREPARED / STREAMING)
 *   sense     on while the link is up, enabled, unfaulted, in power, and the
 *             last start did not fail
 *   sdz       high while the link is up and sense runs, enabled, unfaulted,
 *             not refused/revoked by m1n1 in this prepare
 *   active    amps ACTIVE while streaming in D0 with sense running
 *   open      volume above the floor while ACTIVE, PROTECTED, fresh (a block
 *             captured after ACTIVE, younger than AA_SPK_FRESH_UNITS)
 *   ceil      ceiling-only mode (D11): volume at the stage ceiling while ACTIVE
 *             and not fresh; sense is then no prerequisite for SDZ
 * The m1n1 lease (timer periods) never outlives the evidence while open: the
 * volume opens only after a renewal to (FRESH_UNITS - age), and every timer
 * tick renews to that bound again (or to the floor lease once at the floor).
 *
 * Teardown edges come first:
 *   1. SDZ low on a fault or loss of access (one m1n1 request, no I2C); if that
 *      request failed, the I2C path: floor, then software shutdown;
 *   2. a stale held register: the floor when `open` no longer holds, or the
 *      rewrite (AMP_DVC open) when only the value moved (dvc_dirty);
 *   3. amp shutdown, SDZ low, sense stop, then the stream FSM's STOP/UNPREPARE;
 *      the link goes down only with the amps unpowered and sense stopped.
 * A failed amp write latches FAULT and blocks further amp writes until the next
 * event; a failed SDZ_LOW is retried at the next event.
 */
#include "apple_audio_spk_model.h"

void AaSpkInit(struct aa_spk_model *m)
{
    unsigned i;

    for (i = 0; i < sizeof(*m); i++)
        ((unsigned char *)m)[i] = 0;
    m->power = AA_PWR_DX;
    m->prot = AA_SPK_LOCKED;
    AaFsmInit(&m->fsm);
}

static int Access(const struct aa_spk_model *m)
{
    return m->res && m->hw_ok;
}

static int InPower(const struct aa_spk_model *m)
{
    return Access(m) && m->res_wanted && m->power != AA_PWR_DX;
}

static int Healthy(const struct aa_spk_model *m)
{
    return m->enabled && !m->fault && m->prot != AA_SPK_FAULT;
}

static int WantLinkUp(const struct aa_spk_model *m)
{
    return AaFsmDesired(&m->fsm) != AA_HW_OFF && m->fsm.hw != AA_HW_OFF;
}

static int WantSense(const struct aa_spk_model *m)
{
    return InPower(m) && Healthy(m) && WantLinkUp(m) && !m->sense_failed;
}

/* F2 (first-sound review): SDZ only while the stream is meant to stream.  m1n1 revokes a grant whose
 * speaker link stops (LINK_OFF, checked every 10 ms), so a paused stream gives its grant back itself:
 * amps shut down, SDZ low, then the data stops; Run asks for a fresh grant before the data starts. */
static int WantStream(const struct aa_spk_model *m)
{
    return AaFsmDesired(&m->fsm) == AA_HW_STREAMING;
}

static int WantSdz(const struct aa_spk_model *m)
{
#if AA_SPK_CEILING_ONLY
    /* D11: at or below S no sense data is needed; a failed or absent sense start does not block. */
    return InPower(m) && Healthy(m) && WantLinkUp(m) && WantStream(m) && !m->sdz_denied;
#else
    return WantSense(m) && m->sense && WantStream(m) && !m->sdz_denied;
#endif
}

static int WantActive(const struct aa_spk_model *m)
{
    return WantSdz(m) && m->sdz && m->power == AA_PWR_D0 && m->fsm.hw == AA_HW_STREAMING &&
           AaFsmDesired(&m->fsm) == AA_HW_STREAMING;
}

static int Fresh(const struct aa_spk_model *m)
{
    return m->fresh && m->age < AA_SPK_FRESH_UNITS && m->prot == AA_SPK_PROTECTED;
}

static int WantOpen(const struct aa_spk_model *m)
{
    return WantActive(m) && m->amp == AA_AMP_ACTIVE && Fresh(m);
}

/* D11: the stage ceiling without evidence (never in an evidence-only build). */
static int WantCeil(const struct aa_spk_model *m)
{
#if AA_SPK_CEILING_ONLY
    return WantActive(m) && m->amp == AA_AMP_ACTIVE && !Fresh(m);
#else
    (void)m;
    return 0;
#endif
}

/* The held register may stay as it is: OPEN only while the evidence holds; CEIL (at or below S) while
 * the amps are meant to play at all - a raise to OPEN goes through the bring-up rule, not the floor. */
static int HeldOk(const struct aa_spk_model *m)
{
    if (m->dvc == AA_DVC_OPEN)
        return WantOpen(m);
    if (m->dvc == AA_DVC_CEIL)
        return WantCeil(m) || WantOpen(m);
    return 0;
}

/* The lease that never outlives the evidence (open) or the floor lease. */
static uint8_t LeaseWanted(const struct aa_spk_model *m)
{
    if (m->dvc == AA_DVC_OPEN || WantOpen(m))
        return (uint8_t)(AA_SPK_FRESH_UNITS - m->age);
    return (uint8_t)AA_SPK_LEASE_UNITS;
}

int AaSpkSafe(const struct aa_spk_model *m)
{
    if (!m->sdz || !m->lease || m->dvc == AA_DVC_FLOOR)
        return 1;
    if (m->dvc == AA_DVC_CEIL)
        return AA_SPK_CEILING_ONLY; /* D11: at or below S */
    return m->dvc == AA_DVC_OPEN && !m->dvc_dirty && Fresh(m) && m->lease <= AA_SPK_FRESH_UNITS - m->age &&
           m->sense && !m->fault && m->amp == AA_AMP_ACTIVE;
}

int AaSpkLeaseBound(const struct aa_spk_model *m)
{
    return m->drop_failed && (m->i2c_failed || !Access(m)) &&
           (m->amp != AA_AMP_ACTIVE || (m->age < AA_SPK_FRESH_UNITS && m->lease <= AA_SPK_FRESH_UNITS - m->age));
}

static void Fault(struct aa_spk_model *m)
{
    m->fault = 1;
    m->prot = AA_SPK_FAULT;
    m->fresh = 0;
}

static void AmpsUnpowered(struct aa_spk_model *m)
{
    m->sdz = 0;
    m->lease = 0;
    m->amp = AA_AMP_OFF;
    m->dvc = AA_DVC_UNKNOWN; /* registers reset with the supply */
    m->fresh = 0;
    m->dvc_dirty = 0;
    m->drop_failed = 0;
}

void AaSpkTime(struct aa_spk_model *m)
{
    if (m->fresh) {
        if (m->age < AA_SPK_FRESH_UNITS)
            m->age++;
        if (m->age >= AA_SPK_FRESH_UNITS)
            m->fresh = 0;
    }
    if (m->sdz && m->lease) {
        m->lease--;
        if (!m->lease) {
            AmpsUnpowered(m); /* m1n1 dropped SDZ: no driver involvement */
            m->sdz_denied = 1;
        }
    }
}

int AaSpkEvent(struct aa_spk_model *m, const struct aa_spk_ev *ev)
{
    enum aa_stream_event fe = AA_EV_COUNT;

    switch (ev->kind) {
    case AA_SE_PREPARE_HW: {
        struct aa_spk_model prev = *m;
        if (m->res || m->res_wanted)
            return -1;
        AaSpkInit(m);
        m->res = 1;
        m->res_wanted = 1;
        m->enabled = (ev->arg & 1u) ? 1u : 0u;
        if (m->enabled && !(ev->arg & 2u))
            Fault(m); /* switch on, protection parameters invalid: speakers never powered */
        if (prev.sdz) {
            /* A drop that failed before the last release: SDZ may still be high.  Keep what is
             * known and latch FAULT, so the first thing this start does is drop it. */
            m->enabled = 1;
            m->sdz = prev.sdz;
            m->lease = prev.lease;
            m->amp = prev.amp;
            m->dvc = prev.dvc;
            m->dvc_dirty = prev.dvc_dirty;
            Fault(m);
        }
        return 0;
    }
    case AA_SE_TIME:
        return -1; /* environment: AaSpkTime() */
    default:
        break;
    }
    if (!m->enabled) {
        /* Disabled: bookkeeping for PnP/power only, every speaker event refused. */
        switch (ev->kind) {
        case AA_SE_RELEASE_HW:
            if (!m->res_wanted)
                return -1;
            m->res_wanted = 0;
            m->res = 0;
            m->power = AA_PWR_DX;
            return 0;
        case AA_SE_D0_ENTRY:
            if (!m->res_wanted || m->power != AA_PWR_DX)
                return -1;
            m->power = AA_PWR_D0_NOIRQ;
            return 0;
        case AA_SE_POST_IRQ:
            if (m->power != AA_PWR_D0_NOIRQ)
                return -1;
            m->power = AA_PWR_D0;
            return 0;
        case AA_SE_PRE_IRQ:
            if (m->power != AA_PWR_D0)
                return -1;
            m->power = AA_PWR_D0_NOIRQ;
            return 0;
        case AA_SE_D0_EXIT:
            if (m->power == AA_PWR_DX)
                return -1;
            m->power = AA_PWR_DX;
            return 0;
        default:
            return -1;
        }
    }
    /* Every accepted driver event retries the failed safe-direction paths once. */
    switch (ev->kind) {
    case AA_SE_RELEASE_HW:
        if (!m->res_wanted)
            return -1;
        m->res_wanted = 0;
        m->power = AA_PWR_DX;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_EXIT);
        break;
    case AA_SE_D0_ENTRY:
        if (!m->res_wanted || m->power != AA_PWR_DX || m->hw_ok)
            return -1;
        m->hw_ok = 1;
        m->power = AA_PWR_D0_NOIRQ;
        m->sense_failed = 0;
        m->sdz_denied = 0;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_ENTRY);
        break;
    case AA_SE_POST_IRQ:
        if (m->power != AA_PWR_D0_NOIRQ)
            return -1;
        m->power = AA_PWR_D0;
        (void)AaFsmEvent(&m->fsm, AA_EV_POST_IRQ_ENABLED);
        break;
    case AA_SE_PRE_IRQ:
        if (m->power != AA_PWR_D0)
            return -1;
        m->power = AA_PWR_D0_NOIRQ;
        (void)AaFsmEvent(&m->fsm, AA_EV_PRE_IRQ_DISABLE);
        break;
    case AA_SE_D0_EXIT:
        if (m->power == AA_PWR_DX)
            return -1;
        m->power = AA_PWR_DX;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_EXIT);
        break;
    case AA_SE_CREATE: fe = AA_EV_CREATE; break;
    case AA_SE_PREPARE: fe = AA_EV_PREPARE; break;
    case AA_SE_RUN: fe = AA_EV_RUN; break;
    case AA_SE_PAUSE: fe = AA_EV_PAUSE; break;
    case AA_SE_RELEASE: fe = AA_EV_RELEASE; break;
    case AA_SE_CLEANUP: fe = AA_EV_CLEANUP; break;
    case AA_SE_DMA_FAULT: fe = AA_EV_ADMAC_ERROR; break;
    case AA_SE_SENSE_FRESH:
        /* Only a block captured with the amps ACTIVE, still young at delivery, proves the loop. */
        if (Healthy(m) && m->sense && m->amp == AA_AMP_ACTIVE && ev->arg < AA_SPK_FRESH_UNITS) {
            m->prot = AA_SPK_PROTECTED;
            if (!m->fresh || ev->arg < m->age)
                m->age = ev->arg;
            m->fresh = 1;
        }
        break;
    case AA_SE_SENSE_LOCKED:
        if (m->prot != AA_SPK_FAULT)
            m->prot = AA_SPK_LOCKED;
        m->fresh = 0;
        break;
    case AA_SE_PROT_FAULT:
        Fault(m);
        break;
    case AA_SE_SDZ_LOST:
        if (!m->sdz)
            return -1;
        AmpsUnpowered(m);
        m->sdz_denied = 1;
        break;
    case AA_SE_SDZ_RETRY:
        if (m->sdz || !m->sdz_denied)
            return -1;
        m->sdz_denied = 0;
        break;
    case AA_SE_USER_VOLUME:
    case AA_SE_LIMIT_CHANGED:
        if (m->dvc == AA_DVC_OPEN || m->dvc == AA_DVC_CEIL)
            m->dvc_dirty = 1;
        break;
    case AA_SE_TICK:
        if (m->sdz)
            m->renew_due = 1;
        break;
    default:
        return -1;
    }
    if (fe != AA_EV_COUNT) {
        if (AaFsmEvent(&m->fsm, fe))
            return -1;
        if (fe == AA_EV_PREPARE || fe == AA_EV_RELEASE || fe == AA_EV_CLEANUP) {
            m->sense_failed = 0; /* a new prepare retries a failed sense start / refused SDZ */
            m->sdz_denied = 0;
        }
    }
    if (m->res)
        m->drop_failed = 0; /* retry once per event, while the guard page is reachable */
    if (Access(m))
        m->i2c_failed = 0;
    return 0;
}

struct aa_spk_act AaSpkNext(const struct aa_spk_model *m)
{
    struct aa_spk_act a = {AA_SA_NONE, 0};
    uint32_t fa;
    int amp_ok = m->sdz && !m->i2c_failed && Access(m);
    int can_drop = m->sdz && !m->drop_failed && m->res; /* the guard page lives with the resources */
    /* Amps unpowered, or every way to unpower them failed for this event (m1n1's lease is the
     * bound; the amps also fall to shutdown when the link clock stops): teardown continues. */
    int quiet = !m->sdz || (m->drop_failed && !(amp_ok && (m->dvc != AA_DVC_FLOOR || m->amp == AA_AMP_ACTIVE)));

    if (!m->enabled)
        return a;
    /* 1. Fault or loss of access: SDZ low first; if that failed, the I2C path. */
    if (m->sdz && (!Healthy(m) || !Access(m)) && (can_drop || amp_ok)) {
        if (can_drop) {
            a.kind = AA_SA_SDZ_LOW;
            return a;
        }
        if (amp_ok && m->dvc != AA_DVC_FLOOR) {
            a.kind = AA_SA_AMP_DVC; /* floor */
            return a;
        }
        if (amp_ok && m->amp == AA_AMP_ACTIVE) {
            a.kind = AA_SA_AMP_SHUTDOWN;
            return a;
        }
    }
    /* 1b. Both drop paths failed and the amps may still play: take the link down (no data,
     *     then no clock: the amps fall to shutdown), whatever ACX wants; m1n1's lease ends SDZ. */
    if (m->sdz && m->drop_failed && !amp_ok && Access(m) && m->amp == AA_AMP_ACTIVE) {
        if (m->fsm.hw == AA_HW_STREAMING) {
            a.kind = AA_SA_FSM_STOP;
            return a;
        }
        if (m->sense) {
            a.kind = AA_SA_SENSE_STOP;
            return a;
        }
        if (m->fsm.hw == AA_HW_PREPARED) {
            a.kind = AA_SA_FSM_UNPREPARE;
            return a;
        }
    }
    /* 2. A stale held register. */
    if (m->sdz && m->dvc != AA_DVC_FLOOR && !HeldOk(m)) {
        if (amp_ok) {
            a.kind = AA_SA_AMP_DVC; /* the floor: also right after a release (unknown register) */
            if (m->dvc == AA_DVC_OPEN && WantCeil(m))
                a.arg = 2; /* evidence gone in ceiling-only mode: straight down to the ceiling */
            return a;
        }
        if (can_drop) {
            a.kind = AA_SA_SDZ_LOW;
            return a;
        }
    }
    if (m->sdz && m->dvc == AA_DVC_OPEN && m->dvc_dirty && amp_ok) {
        a.kind = AA_SA_AMP_DVC; /* rewrite: the held value is SpAmpDvcReg of an older limit */
        a.arg = 1;
        return a;
    }
    if (m->sdz && m->dvc == AA_DVC_CEIL && m->dvc_dirty && amp_ok) {
        a.kind = AA_SA_AMP_DVC; /* rewrite under the ceiling (user level moved) */
        a.arg = 2;
        return a;
    }
    /* 3. Ordered teardown. */
    if (m->amp == AA_AMP_ACTIVE && !WantActive(m) && amp_ok) {
        a.kind = AA_SA_AMP_SHUTDOWN;
        return a;
    }
    if (!WantSdz(m) && can_drop) {
        a.kind = AA_SA_SDZ_LOW;
        return a;
    }
    if (m->sense && !WantSense(m) && Access(m) && quiet && (m->amp != AA_AMP_ACTIVE || m->sdz)) {
        a.kind = AA_SA_SENSE_STOP;
        return a;
    }
    fa = AaFsmNextAction(&m->fsm);
    if (Access(m) && fa == AA_ACT_STOP && (m->amp != AA_AMP_ACTIVE || quiet)) {
        a.kind = AA_SA_FSM_STOP;
        return a;
    }
    if (Access(m) && fa == AA_ACT_UNPREPARE && quiet && !m->sense) {
        a.kind = AA_SA_FSM_UNPREPARE;
        return a;
    }
    if (m->hw_ok && m->power == AA_PWR_DX && quiet && !m->sense && m->fsm.hw == AA_HW_OFF) {
        a.kind = AA_SA_HW_OFF;
        return a;
    }
    if (m->res && !m->res_wanted && !m->hw_ok && quiet) {
        a.kind = AA_SA_RES_RELEASE;
        return a;
    }
    /* 4. Lease: the timer's renewal, and a shorter lease before the volume opens. */
    if (m->sdz && m->res && WantSdz(m) && m->lease &&
        (m->renew_due || (WantOpen(m) && m->dvc != AA_DVC_OPEN && m->lease > LeaseWanted(m)))) {
        a.kind = AA_SA_SDZ_RENEW;
        a.arg = LeaseWanted(m);
        return a;
    }
    /* 5. Bring-up - never while a faulted model may still have SDZ high (the stuck drop): the
     *    link stays down so the amps stay in clock-loss shutdown until m1n1's lease ends it. */
    if (!InPower(m) || (m->sdz && !Healthy(m)))
        return a;
    if (fa == AA_ACT_PREPARE) {
        a.kind = AA_SA_FSM_PREPARE;
        return a;
    }
    if (WantSense(m) && !m->sense) {
        a.kind = AA_SA_SENSE_START;
        return a;
    }
    if (WantSdz(m) && !m->sdz) {
        a.kind = AA_SA_SDZ_RELEASE;
        return a;
    }
    if (fa == AA_ACT_START && m->power == AA_PWR_D0) {
        a.kind = AA_SA_FSM_START;
        return a;
    }
    if (WantActive(m) && m->amp == AA_AMP_SHUT && m->dvc == AA_DVC_FLOOR && amp_ok) {
        a.kind = AA_SA_AMP_ACTIVE;
        return a;
    }
    if (WantOpen(m) && m->dvc != AA_DVC_OPEN && amp_ok && m->lease <= LeaseWanted(m)) {
        a.kind = AA_SA_AMP_DVC;
        a.arg = 1;
        return a;
    }
    if (WantCeil(m) && m->dvc == AA_DVC_FLOOR && amp_ok) {
        a.kind = AA_SA_AMP_DVC;
        a.arg = 2;
        return a;
    }
    return a;
}

void AaSpkDone(struct aa_spk_model *m, struct aa_spk_act a, int ok)
{
    switch (a.kind) {
    case AA_SA_FSM_PREPARE:
        AaFsmActionDone(&m->fsm, AA_ACT_PREPARE, ok);
        break;
    case AA_SA_FSM_START:
        AaFsmActionDone(&m->fsm, AA_ACT_START, ok);
        break;
    case AA_SA_FSM_STOP:
        AaFsmActionDone(&m->fsm, AA_ACT_STOP, ok);
        break;
    case AA_SA_FSM_UNPREPARE:
        AaFsmActionDone(&m->fsm, AA_ACT_UNPREPARE, ok);
        if (m->amp == AA_AMP_ACTIVE) {
            m->amp = AA_AMP_SHUT; /* stuck path only: the amps drop to shutdown when the link clock stops */
            m->fresh = 0;
        }
        break;
    case AA_SA_SENSE_START:
        if (ok)
            m->sense = 1;
        else
            m->sense_failed = 1;
        break;
    case AA_SA_SENSE_STOP:
        m->sense = 0; /* best effort, always advances (amps already unpowered) */
        m->fresh = 0;
        if (m->prot != AA_SPK_FAULT)
            m->prot = AA_SPK_LOCKED; /* the glue calls SpSense(ctx, 0) */
        break;
    case AA_SA_SDZ_RELEASE:
        if (ok) {
            m->sdz = 1;
            m->lease = AA_SPK_LEASE_UNITS;
            m->amp = AA_AMP_SHUT;      /* software shutdown, register defaults */
            m->dvc = AA_DVC_UNKNOWN;
            m->fresh = 0;
            m->dvc_dirty = 0;
        } else {
            m->sdz_denied = 1;
        }
        break;
    case AA_SA_SDZ_RENEW:
        m->renew_due = 0;
        if (ok)
            m->lease = a.arg;
        else
            m->sdz_denied = 1; /* the lease runs out on its own; SDZ_LOW is requested next */
        break;
    case AA_SA_SDZ_LOW:
        if (ok) {
            AmpsUnpowered(m);
        } else {
            m->drop_failed = 1; /* SDZ may still be high: keep it so, fall back to I2C */
            Fault(m);
        }
        m->renew_due = 0;
        break;
    case AA_SA_AMP_DVC:
        if (!ok && !m->sdz)
            break; /* F2: SDZ was lost meanwhile (the supervisor learnt it first): the amps are unpowered */
        if (!ok) {
            Fault(m); /* an amp that cannot be written is not controlled: SDZ low next */
            m->i2c_failed = 1;
            break;
        }
        m->dvc = a.arg == 1u ? AA_DVC_OPEN : (a.arg == 2u && AA_SPK_CEILING_ONLY) ? AA_DVC_CEIL : AA_DVC_FLOOR;
        m->dvc_dirty = 0;
        break;
    case AA_SA_AMP_ACTIVE:
        if (!ok && !m->sdz)
            break; /* F2: a NAK from amps m1n1 unpowered: ask again, no fault */
        if (!ok) {
            Fault(m);
            m->i2c_failed = 1;
            break;
        }
        m->amp = AA_AMP_ACTIVE;
        m->fresh = 0; /* only a block captured from now on opens the volume */
        break;
    case AA_SA_AMP_SHUTDOWN:
        if (!ok && !m->sdz)
            break; /* F2: unpowered amps are shut down */
        if (!ok) {
            Fault(m); /* still ACTIVE as far as anyone knows: SDZ low next */
            m->i2c_failed = 1;
            break;
        }
        m->amp = AA_AMP_SHUT;
        m->fresh = 0;
        break;
    case AA_SA_HW_OFF:
        m->hw_ok = 0;
        break;
    case AA_SA_RES_RELEASE:
        m->res = 0;
        break;
    default:
        break;
    }
}
