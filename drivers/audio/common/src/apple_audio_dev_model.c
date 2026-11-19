/* Device model; see apple_audio_dev_model.h. */
#include "apple_audio_dev_model.h"

static int Access(const struct aa_dev_model *m)
{
    return m->res && m->hw_ok;
}

static int WantPk(const struct aa_dir_model *d)
{
    uint32_t i;

    for (i = 0; i < AA_MODEL_STREAM_IDS; i++)
        if (d->tok_pk[i])
            return 1;
    return 0;
}

static int DartWanted(const struct aa_dev_model *m)
{
    return m->res_wanted && m->power != AA_PWR_DX;
}

/* What the FSM may plan with: DMA can be (or stay) valid for this direction. */
static void SyncDma(struct aa_dev_model *m)
{
    uint32_t d;

    for (d = 0; d < AA_RT_DIRS; d++) {
        struct aa_dir_model *x = &m->d[d];
        x->fsm.dma_ok = (uint8_t)(WantPk(x) && x->pk_alloc && !x->map_failed && DartWanted(m));
    }
}

void AaModelInit(struct aa_dev_model *m)
{
    uint8_t *b = (uint8_t *)m;
    uint32_t i;

    for (i = 0; i < sizeof(*m); i++)
        b[i] = 0;
    m->power = AA_PWR_DX;
    m->mixer_muted = 1;
    for (i = 0; i < AA_RT_DIRS; i++)
        AaFsmInit(&m->d[i].fsm);
}

/* DPC effects reach the FSM here (TakeFault): STOP via the error event. */
static void TakeFaults(struct aa_dev_model *m)
{
    uint32_t d;

    for (d = 0; d < AA_RT_DIRS; d++) {
        if (m->d[d].fault_pending) {
            m->d[d].fault_pending = 0;
            (void)AaFsmEvent(&m->d[d].fsm, AA_EV_ADMAC_ERROR);
        }
    }
}

static void PowerAll(struct aa_dev_model *m, enum aa_stream_event ev)
{
    uint32_t d;

    for (d = 0; d < AA_RT_DIRS; d++)
        (void)AaFsmEvent(&m->d[d].fsm, ev);
}

int AaModelEvent(struct aa_dev_model *m, const struct aa_model_ev *ev)
{
    struct aa_dir_model *x;
    uint32_t id;

    if (!ev || ev->kind >= AA_ME_COUNT)
        return -1;
    if (ev->kind >= AA_ME_CREATE && (ev->dir >= AA_RT_DIRS || ev->id >= AA_MODEL_STREAM_IDS))
        return -1;
    x = &m->d[ev->dir < AA_RT_DIRS ? ev->dir : 0];
    id = ev->id;

    /* Refusals first: a refused event leaves the model unchanged. */
    switch (ev->kind) {
    case AA_ME_D0_ENTRY:
        if (!m->res || !m->res_wanted)
            return -1; /* no resources: the glue fails D0Entry */
        break;
    case AA_ME_CREATE:
        if (x->exists[id] || x->owner)
            return -1; /* one ACXSTREAM per direction (BUSY) */
        break;
    case AA_ME_ALLOC:
        if (!x->exists[id] || x->owner != id + 1u || WantPk(x) || x->pk_alloc)
            return -1; /* only the owner, only once */
        break;
    case AA_ME_FREE: case AA_ME_PREPARE: case AA_ME_RUN: case AA_ME_PAUSE:
    case AA_ME_RELEASE: case AA_ME_CLEANUP:
        if (!x->exists[id])
            return -1; /* ACX never calls back a deleted object */
        if (ev->kind == AA_ME_PREPARE && (x->fsm.acx != AA_ACX_STOP || !x->fsm.owned))
            return -1;
        if (ev->kind == AA_ME_RUN && x->fsm.acx == AA_ACX_STOP)
            return -1;
        break;
    default:
        break;
    }

    m->in_restore = 0;
    if (ev->kind != AA_ME_DPC_FAULT) {
        uint32_t d, pending = 0;
        for (d = 0; d < AA_RT_DIRS; d++)
            pending |= m->d[d].fault_pending;
        if (pending) {
            /* The fault's STOP (mixer mute) must execute before an event that could
             * clear it (e.g. Run): take it now, the caller drains and resubmits. */
            TakeFaults(m);
            SyncDma(m);
            return 1;
        }
    }
    switch (ev->kind) {
    case AA_ME_PREPARE_HW:
        m->res = 1;
        m->res_wanted = 1;
        break;
    case AA_ME_RELEASE_HW:
        /* Also correct without a preceding D0Exit (ordering undocumented for
         * surprise removal): power goes to DX and the teardown runs while the
         * resources are still mapped. */
        m->res_wanted = 0;
        m->power = AA_PWR_DX;
        PowerAll(m, AA_EV_D0_EXIT);
        break;
    case AA_ME_D0_ENTRY:
        m->hw_ok = 1;
        m->probed = 0;
        m->power = AA_PWR_D0_NOIRQ;
        m->in_restore = 1;
        for (id = 0; id < AA_RT_DIRS; id++)
            m->d[id].map_failed = 0;
        PowerAll(m, AA_EV_D0_ENTRY);
        break;
    case AA_ME_POST_IRQ:
        if (m->hw_ok && m->power != AA_PWR_DX) {
            m->power = AA_PWR_D0;
            m->in_restore = 1;
            PowerAll(m, AA_EV_POST_IRQ_ENABLED);
        }
        break;
    case AA_ME_PRE_IRQ:
        if (m->power == AA_PWR_D0) {
            m->power = AA_PWR_D0_NOIRQ;
            PowerAll(m, AA_EV_PRE_IRQ_DISABLE);
        }
        break;
    case AA_ME_D0_EXIT:
        m->power = AA_PWR_DX;
        PowerAll(m, AA_EV_D0_EXIT);
        break;
    case AA_ME_CREATE:
        x->exists[id] = 1;
        x->owner = (uint8_t)(id + 1u);
        (void)AaFsmEvent(&x->fsm, AA_EV_CREATE);
        break;
    case AA_ME_ALLOC:
        x->tok_pk[id] = 1; /* PK_ALLOC, then MAP when the DART is available */
        x->map_failed = 0;
        break;
    case AA_ME_FREE:
        x->tok_pk[id] = 0; /* idempotent: after cleanup or twice, nothing */
        break;
    case AA_ME_PREPARE:
        (void)AaFsmEvent(&x->fsm, AA_EV_PREPARE);
        break;
    case AA_ME_RUN:
        (void)AaFsmEvent(&x->fsm, AA_EV_RUN);
        x->map_failed = 0; /* a Run is also the retry for a failed map */
        break;
    case AA_ME_PAUSE:
        (void)AaFsmEvent(&x->fsm, AA_EV_PAUSE);
        break;
    case AA_ME_RELEASE:
        (void)AaFsmEvent(&x->fsm, AA_EV_RELEASE);
        break;
    case AA_ME_CLEANUP:
        /* Order-independent: release if ACX did not, drop the packet token if
         * FreeRtPackets has not come (it then finds nothing), give the slot back. */
        (void)AaFsmEvent(&x->fsm, AA_EV_CLEANUP);
        x->tok_pk[id] = 0;
        x->exists[id] = 0;
        if (x->owner == id + 1u)
            x->owner = 0;
        break;
    case AA_ME_DPC_FAULT:
        if (x->dmarun) {
            x->dmarun = 0;        /* the DPC stopped SERDES + channel itself */
            x->fault_pending = 1; /* the FSM learns it at the next event */
        }
        break;
    case AA_ME_FAULT_WORK:
    default:
        break;
    }
    SyncDma(m);
    return 0;
}

struct aa_model_act AaModelNext(const struct aa_dev_model *mc)
{
    struct aa_dev_model tmp = *mc;
    struct aa_dev_model *m = &tmp;
    struct aa_model_act a;
    uint32_t i, act;
    int all_off = 1;

    SyncDma(m);
    a.kind = AA_MA_NONE;
    a.dir = 0;

    /* 1. Codec probe at the start of every D0 (mixer to mute, known state). */
    if (Access(m) && m->res_wanted && m->power != AA_PWR_DX && !m->probed) {
        a.kind = AA_MA_PROBE;
        return a;
    }
    /* 2. Teardown edges of the stream FSMs (capture first). */
    for (i = AA_RT_DIRS; i-- > 0;) {
        act = AaFsmNextAction(&m->d[i].fsm);
        if ((act == AA_ACT_STOP || act == AA_ACT_UNPREPARE) && Access(m)) {
            a.kind = act == AA_ACT_STOP ? AA_MA_FSM_STOP : AA_MA_FSM_UNPREPARE;
            a.dir = (uint8_t)i;
            return a;
        }
    }
    /* 3. Packets nobody holds any more: unmap, then free (DMA already stopped). */
    for (i = 0; i < AA_RT_DIRS; i++) {
        struct aa_dir_model *x = &m->d[i];
        if (x->pk_alloc && !WantPk(x) && x->fsm.hw != AA_HW_STREAMING && !x->dmarun) {
            a.kind = x->pk_mapped ? AA_MA_UNMAP : AA_MA_PK_FREE;
            a.dir = (uint8_t)i;
            return a;
        }
    }
    /* 4. DART down: translation off out of D0 / at release, tables freed at release. */
    for (i = 0; i < AA_RT_DIRS; i++)
        if (m->d[i].fsm.hw != AA_HW_OFF || m->d[i].dmarun)
            all_off = 0;
    if (m->dart_on && !DartWanted(m) && all_off && Access(m)) {
        a.kind = AA_MA_DART_DISABLE;
        return a;
    }
    if (m->dart_tables && !m->res_wanted && !m->dart_on) {
        a.kind = AA_MA_DART_FREE;
        return a;
    }
    /* 5. End of D0 / end of resources. */
    if (m->hw_ok && m->power == AA_PWR_DX && all_off && !m->dart_on) {
        a.kind = AA_MA_HW_OFF;
        return a;
    }
    if (m->res && !m->res_wanted && !m->hw_ok && !m->dart_tables) {
        a.kind = AA_MA_RES_UNMAP;
        return a;
    }
    /* 6. Memory for a new packet token (no hardware). */
    for (i = 0; i < AA_RT_DIRS; i++) {
        if (WantPk(&m->d[i]) && !m->d[i].pk_alloc) {
            a.kind = AA_MA_PK_ALLOC;
            a.dir = (uint8_t)i;
            return a;
        }
    }
    /* 7. Bring-up (D0, resources kept, probed). */
    if (Access(m) && m->res_wanted && m->power != AA_PWR_DX && m->probed) {
        int need_dart = 0;
        for (i = 0; i < AA_RT_DIRS; i++)
            if (m->d[i].pk_alloc && WantPk(&m->d[i]) && !m->d[i].map_failed)
                need_dart = 1;
        if (need_dart && !m->dart_on) {
            a.kind = AA_MA_DART_ENABLE;
            return a;
        }
        for (i = 0; i < AA_RT_DIRS; i++) {
            struct aa_dir_model *x = &m->d[i];
            if (x->pk_alloc && WantPk(x) && !x->pk_mapped && !x->map_failed && m->dart_on) {
                a.kind = AA_MA_MAP;
                a.dir = (uint8_t)i;
                return a;
            }
        }
        for (i = 0; i < AA_RT_DIRS; i++) { /* render first */
            struct aa_dir_model *x = &m->d[i];
            act = AaFsmNextAction(&x->fsm);
            if (act == AA_ACT_PREPARE) {
                a.kind = AA_MA_FSM_PREPARE;
                a.dir = (uint8_t)i;
                return a;
            }
            /* START only over real DMA: mapped packets and translation on. */
            if (act == AA_ACT_START && x->pk_mapped && m->dart_on) {
                a.kind = AA_MA_FSM_START;
                a.dir = (uint8_t)i;
                return a;
            }
        }
    }
    /* 8. Receipts (no hardware). */
    for (i = 0; i < AA_RT_DIRS; i++) {
        if (m->d[i].restore_failed) {
            a.kind = AA_MA_RECEIPT_RESTORE;
            a.dir = (uint8_t)i;
            return a;
        }
    }
    return a;
}

void AaModelDone(struct aa_dev_model *m, struct aa_model_act a, int ok)
{
    struct aa_dir_model *x = &m->d[a.dir < AA_RT_DIRS ? a.dir : 0];
    uint32_t i;

    switch (a.kind) {
    case AA_MA_PROBE:
        m->probed = 1; /* a failed probe fails D0Entry in the glue; nothing else to track */
        m->mixer_muted = 1;
        break;
    case AA_MA_DART_ENABLE:
        if (ok) {
            m->dart_tables = 1;
            m->dart_on = 1;
        } else {
            for (i = 0; i < AA_RT_DIRS; i++)
                if (m->d[i].pk_alloc && WantPk(&m->d[i]))
                    m->d[i].map_failed = 1; /* locked/unusable DART: no DMA this D0 */
        }
        break;
    case AA_MA_DART_DISABLE:
        m->dart_on = 0; /* best effort: translation off */
        break;
    case AA_MA_DART_FREE:
        m->dart_tables = 0;
        for (i = 0; i < AA_RT_DIRS; i++)
            m->d[i].pk_mapped = 0;
        break;
    case AA_MA_MAP:
        if (ok)
            x->pk_mapped = 1;
        else
            x->map_failed = 1;
        break;
    case AA_MA_UNMAP:
        x->pk_mapped = 0;
        break;
    case AA_MA_PK_ALLOC:
        if (ok) {
            x->pk_alloc = 1;
        } else {
            for (i = 0; i < AA_MODEL_STREAM_IDS; i++)
                x->tok_pk[i] = 0; /* the allocation is refused */
        }
        break;
    case AA_MA_PK_FREE:
        x->pk_alloc = 0;
        x->map_failed = 0;
        break;
    case AA_MA_FSM_PREPARE:
    case AA_MA_FSM_START:
    case AA_MA_FSM_STOP:
    case AA_MA_FSM_UNPREPARE: {
        uint32_t fa = a.kind == AA_MA_FSM_PREPARE ? AA_ACT_PREPARE :
                      a.kind == AA_MA_FSM_START ? AA_ACT_START :
                      a.kind == AA_MA_FSM_STOP ? AA_ACT_STOP : AA_ACT_UNPREPARE;
        if (m->in_restore && !ok && (fa == AA_ACT_PREPARE || fa == AA_ACT_START))
            x->restore_failed = 1;
        if (m->in_restore)
            AaFsmActionDoneRestore(&x->fsm, fa, ok);
        else
            AaFsmActionDone(&x->fsm, fa, ok);
        if (fa == AA_ACT_START) {
            /* START failure ends in HwStop (mute first); success: data runs, ramp done. */
            x->dmarun = (uint8_t)ok;
            if (a.dir == AA_RT_RENDER)
                m->mixer_muted = (uint8_t)!ok;
        } else if (fa == AA_ACT_STOP) {
            x->dmarun = 0;
            if (a.dir == AA_RT_RENDER)
                m->mixer_muted = 1; /* mixer mute is the first write of STOP */
        } else {
            /* PREPARE (LinkAcquire) and UNPREPARE (LinkDown / HP mute) both mute.  The speaker
             * direction is not on the headphone link: its actions never touch the mixer. */
            if (a.dir == AA_RT_RENDER || (fa == AA_ACT_PREPARE && a.dir != AA_RT_SPEAKER))
                m->mixer_muted = 1;
        }
        break;
    }
    case AA_MA_HW_OFF:
        m->hw_ok = 0;
        m->probed = 0;
        break;
    case AA_MA_RES_UNMAP:
        m->res = 0;
        break;
    case AA_MA_RECEIPT_RESTORE:
        x->restore_failed = 0;
        break;
    default:
        break;
    }
    SyncDma(m);
}

int AaModelActionIsMmio(const struct aa_dev_model *m, struct aa_model_act a)
{
    switch (a.kind) {
    case AA_MA_PROBE: case AA_MA_DART_ENABLE: case AA_MA_DART_DISABLE: case AA_MA_MAP:
    case AA_MA_FSM_PREPARE: case AA_MA_FSM_START: case AA_MA_FSM_STOP: case AA_MA_FSM_UNPREPARE:
        return 1;
    case AA_MA_UNMAP:
        return Access(m) && m->dart_on; /* invalidate only with translation on; else PTE memory only */
    default:
        return 0; /* PK_ALLOC/FREE, DART_FREE, HW_OFF, RES_UNMAP, receipts: memory or bookkeeping */
    }
}

int AaModelHsDetectAllowed(const struct aa_dev_model *m)
{
    return AaFsmHsDetectAllowed(&m->d[AA_RT_CAPTURE].fsm);
}
