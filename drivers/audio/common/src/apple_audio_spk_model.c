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
 *   open      volume above the floor while ACTIVE, PROTECTED and fresh
 * Teardown edges come first, in this order: SDZ low on a fault (one request,
 * no I2C needed), the floor whenever `open` no longer holds, amp shutdown,
 * SDZ low, sense stop, then the stream FSM's own STOP/UNPREPARE; the link goes
 * down only with the amps unpowered and the sense capture stopped.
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

static int WantSdz(const struct aa_spk_model *m)
{
    return WantSense(m) && m->sense && !m->sdz_denied;
}

static int WantActive(const struct aa_spk_model *m)
{
    return WantSdz(m) && m->sdz && m->power == AA_PWR_D0 && m->fsm.hw == AA_HW_STREAMING &&
           AaFsmDesired(&m->fsm) == AA_HW_STREAMING;
}

static int WantOpen(const struct aa_spk_model *m)
{
    return WantActive(m) && m->amp == AA_AMP_ACTIVE && m->prot == AA_SPK_PROTECTED && m->fresh;
}

int AaSpkSafe(const struct aa_spk_model *m)
{
    if (!m->sdz || m->dvc == AA_DVC_FLOOR)
        return 1;
    return m->dvc == AA_DVC_OPEN && m->prot == AA_SPK_PROTECTED && m->fresh && m->sense && !m->fault &&
           m->amp == AA_AMP_ACTIVE;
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
    m->amp = AA_AMP_OFF;
    m->dvc = AA_DVC_UNKNOWN; /* registers reset with the supply */
    m->fresh = 0;
    m->vol_dirty = 0;
}

int AaSpkEvent(struct aa_spk_model *m, const struct aa_spk_ev *ev)
{
    enum aa_stream_event fe = AA_EV_COUNT;

    switch (ev->kind) {
    case AA_SE_PREPARE_HW:
        if (m->res || m->res_wanted)
            return -1;
        AaSpkInit(m);
        m->res = 1;
        m->res_wanted = 1;
        m->enabled = (ev->arg & 1u) ? 1u : 0u;
        if (m->enabled && !(ev->arg & 2u))
            Fault(m); /* switch on, protection parameters invalid: speakers never powered */
        return 0;
    case AA_SE_RELEASE_HW:
        if (!m->res_wanted)
            return -1;
        m->res_wanted = 0;
        m->power = AA_PWR_DX;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_EXIT);
        if (!m->enabled)
            m->res = 0; /* disabled: nothing was ever touched, no action needed */
        return 0;
    case AA_SE_D0_ENTRY:
        if (!m->res_wanted || m->power != AA_PWR_DX || m->hw_ok)
            return -1;
        m->hw_ok = m->enabled; /* disabled: the speaker hardware is never accessed */
        m->power = AA_PWR_D0_NOIRQ;
        m->sense_failed = 0;
        m->sdz_denied = 0;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_ENTRY);
        return 0;
    case AA_SE_POST_IRQ:
        if (m->power != AA_PWR_D0_NOIRQ)
            return -1;
        m->power = AA_PWR_D0;
        (void)AaFsmEvent(&m->fsm, AA_EV_POST_IRQ_ENABLED);
        return 0;
    case AA_SE_PRE_IRQ:
        if (m->power != AA_PWR_D0)
            return -1;
        m->power = AA_PWR_D0_NOIRQ;
        (void)AaFsmEvent(&m->fsm, AA_EV_PRE_IRQ_DISABLE);
        return 0;
    case AA_SE_D0_EXIT:
        if (m->power == AA_PWR_DX)
            return -1;
        m->power = AA_PWR_DX;
        (void)AaFsmEvent(&m->fsm, AA_EV_D0_EXIT);
        return 0;
    case AA_SE_CREATE: fe = AA_EV_CREATE; break;
    case AA_SE_PREPARE: fe = AA_EV_PREPARE; break;
    case AA_SE_RUN: fe = AA_EV_RUN; break;
    case AA_SE_PAUSE: fe = AA_EV_PAUSE; break;
    case AA_SE_RELEASE: fe = AA_EV_RELEASE; break;
    case AA_SE_CLEANUP: fe = AA_EV_CLEANUP; break;
    case AA_SE_DMA_FAULT: fe = AA_EV_ADMAC_ERROR; break;
    case AA_SE_SENSE_FRESH:
        if (!m->enabled)
            return -1;
        /* Only a block captured with the amps ACTIVE proves the loop is closed. */
        if (Healthy(m) && m->sense && m->amp == AA_AMP_ACTIVE) {
            m->prot = AA_SPK_PROTECTED;
            m->fresh = 1;
        }
        return 0;
    case AA_SE_SENSE_LOCKED:
        if (!m->enabled)
            return -1;
        if (m->prot != AA_SPK_FAULT)
            m->prot = AA_SPK_LOCKED;
        m->fresh = 0;
        return 0;
    case AA_SE_PROT_FAULT:
        if (!m->enabled)
            return -1;
        Fault(m);
        return 0;
    case AA_SE_SDZ_LOST:
        if (!m->sdz)
            return -1;
        AmpsUnpowered(m);
        m->sdz_denied = 1;
        return 0;
    case AA_SE_USER_VOLUME:
        if (!m->enabled)
            return -1;
        if (m->dvc == AA_DVC_OPEN)
            m->vol_dirty = 1;
        return 0;
    default:
        return -1;
    }
    /* Stream events: the speaker stream exists only when enabled. */
    if (!m->enabled)
        return -1;
    if (AaFsmEvent(&m->fsm, fe))
        return -1;
    if (fe == AA_EV_PREPARE || fe == AA_EV_RELEASE || fe == AA_EV_CLEANUP) {
        m->sense_failed = 0; /* a new prepare retries a failed sense start / refused SDZ */
        m->sdz_denied = 0;
    }
    return 0;
}

struct aa_spk_act AaSpkNext(const struct aa_spk_model *m)
{
    struct aa_spk_act a = {AA_SA_NONE, 0};
    uint32_t fa;

    if (!m->enabled)
        return a;
    /* Teardown, most urgent first. */
    if (m->sdz && (!Healthy(m) || !Access(m))) {
        a.kind = AA_SA_SDZ_LOW;
        return a;
    }
    if (m->sdz && m->dvc != AA_DVC_FLOOR && !WantOpen(m)) {
        a.kind = AA_SA_AMP_DVC; /* the floor: also right after a release (unknown register) */
        return a;
    }
    if (m->amp == AA_AMP_ACTIVE && !WantActive(m)) {
        a.kind = AA_SA_AMP_SHUTDOWN;
        return a;
    }
    if (m->sdz && !WantSdz(m)) {
        a.kind = AA_SA_SDZ_LOW;
        return a;
    }
    if (m->sense && !WantSense(m) && Access(m)) {
        a.kind = AA_SA_SENSE_STOP;
        return a;
    }
    fa = AaFsmNextAction(&m->fsm);
    if (Access(m) && fa == AA_ACT_STOP) {
        a.kind = AA_SA_FSM_STOP;
        return a;
    }
    if (Access(m) && fa == AA_ACT_UNPREPARE && !m->sdz && !m->sense) {
        a.kind = AA_SA_FSM_UNPREPARE;
        return a;
    }
    if (m->hw_ok && m->power == AA_PWR_DX && !m->sdz && !m->sense && m->fsm.hw == AA_HW_OFF) {
        a.kind = AA_SA_HW_OFF;
        return a;
    }
    if (m->res && !m->res_wanted && !m->hw_ok) {
        a.kind = AA_SA_RES_RELEASE;
        return a;
    }
    /* Bring-up. */
    if (!InPower(m))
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
    if (WantActive(m) && m->amp == AA_AMP_SHUT && m->dvc == AA_DVC_FLOOR) {
        a.kind = AA_SA_AMP_ACTIVE;
        return a;
    }
    if (WantOpen(m) && (m->dvc != AA_DVC_OPEN || m->vol_dirty)) {
        a.kind = AA_SA_AMP_DVC;
        a.arg = 1;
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
        break;
    case AA_SA_SENSE_START:
        if (ok)
            m->sense = 1;
        else
            m->sense_failed = 1;
        break;
    case AA_SA_SENSE_STOP:
        m->sense = 0; /* best effort, always advances */
        m->fresh = 0;
        if (m->prot != AA_SPK_FAULT)
            m->prot = AA_SPK_LOCKED; /* the glue calls SpSense(ctx, 0) */
        break;
    case AA_SA_SDZ_RELEASE:
        if (ok) {
            m->sdz = 1;
            m->amp = AA_AMP_SHUT;      /* software shutdown, register defaults */
            m->dvc = AA_DVC_UNKNOWN;
            m->fresh = 0;
        } else {
            m->sdz_denied = 1;
        }
        break;
    case AA_SA_SDZ_LOW:
        AmpsUnpowered(m); /* m1n1 never refuses a drop; a failed request is a fault the glue logs */
        break;
    case AA_SA_AMP_DVC:
        if (!ok) {
            Fault(m); /* an amp that cannot be written is not controlled: SDZ low next */
            break;
        }
        m->dvc = a.arg ? AA_DVC_OPEN : AA_DVC_FLOOR;
        m->vol_dirty = 0;
        break;
    case AA_SA_AMP_ACTIVE:
        if (!ok) {
            Fault(m);
            break;
        }
        m->amp = AA_AMP_ACTIVE;
        m->fresh = 0; /* only a block captured from now on opens the volume */
        break;
    case AA_SA_AMP_SHUTDOWN:
        if (!ok)
            Fault(m);
        m->amp = AA_AMP_SHUT; /* best effort; a failure also drops SDZ next */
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
