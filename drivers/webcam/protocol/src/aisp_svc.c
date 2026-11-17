/* Service ownership + teardown model; contract in apple_isp.h, breadth-first
 * test in tests/apple_isp_test.c (test_svc_model). */
#include "apple_isp.h"

void aisp_svc_init(struct aisp_svc *s)
{
    if (s) {
        s->phase = AISP_SVC_OFF;
        s->owner = AISP_SVC_NONE;
        s->pending = s->queued = s->wrun = s->leaked = s->retries = s->faulted = 0;
    }
}

static bool busy(const struct aisp_svc *s)
{
    return s->queued || s->wrun || s->owner != AISP_SVC_NONE;
}

int aisp_svc_boot(struct aisp_svc *s)
{
    if (!s)
        return AISP_E_ARG;
    if (s->phase != AISP_SVC_OFF)
        return AISP_E_STATE; /* WEDGED never boots again (DMA leaked) */
    s->phase = AISP_SVC_RUN;
    s->pending = 0;
    s->retries = 0;
    s->faulted = 0;
    return AISP_OK;
}

static uint32_t queue_if_pending(struct aisp_svc *s)
{
    if (s->phase == AISP_SVC_RUN && s->pending && !s->queued) {
        s->queued = 1;
        return AISP_SVC_QUEUE;
    }
    return 0;
}

uint32_t aisp_svc_dpc(struct aisp_svc *s)
{
    if (!s || s->phase != AISP_SVC_RUN)
        return 0; /* stopping: the ISR only acknowledges, nothing is queued */
    s->pending = 1;
    return queue_if_pending(s);
}

int aisp_svc_work_start(struct aisp_svc *s)
{
    if (!s || !s->queued)
        return AISP_E_STATE;
    s->queued = 0;
    s->wrun = 1;
    return s->phase == AISP_SVC_RUN ? AISP_OK : AISP_E_STATE;
}

void aisp_svc_work_end(struct aisp_svc *s)
{
    if (s)
        s->wrun = 0;
}

int aisp_svc_enter(struct aisp_svc *s, uint32_t role)
{
    if (!s || role < AISP_SVC_CMD || role > AISP_SVC_HOST)
        return AISP_E_ARG;
    if (s->owner != AISP_SVC_NONE)
        return AISP_E_STATE; /* busy: the caller skips (CMD/WORK) or retries (HOST); pending stays */
    switch (role) {
    case AISP_SVC_CMD:
        if (s->phase != AISP_SVC_RUN && s->phase != AISP_SVC_DRAINED)
            return AISP_E_STATE;
        break;
    case AISP_SVC_WORK:
        if (s->phase != AISP_SVC_RUN || !s->wrun)
            return AISP_E_STATE;
        break;
    default: /* HOST */
        if (s->phase != AISP_SVC_RUN)
            return AISP_E_STATE;
        break;
    }
    s->owner = (uint8_t)role;
    if (role != AISP_SVC_HOST)
        s->pending = 0; /* this pass reads the ring to empty */
    return AISP_OK;
}

uint32_t aisp_svc_exit(struct aisp_svc *s, uint32_t role)
{
    if (!s || s->owner != role || role == AISP_SVC_NONE)
        return 0;
    s->owner = AISP_SVC_NONE;
    if (role != AISP_SVC_HOST)
        s->retries = 0; /* the rings were served to empty */
    return queue_if_pending(s); /* a request that arrived or was skipped meanwhile */
}

uint32_t aisp_svc_exit_failed(struct aisp_svc *s, uint32_t role)
{
    if (!s || s->owner != role || (role != AISP_SVC_CMD && role != AISP_SVC_WORK))
        return 0;
    s->owner = AISP_SVC_NONE;
    s->pending = 1; /* the request is still in the ring */
    if (s->retries >= AISP_SVC_RETRY_MAX) {
        s->faulted = 1; /* explicit: the glue records it, nothing is silently lost */
        return 0;
    }
    s->retries++;
    return queue_if_pending(s);
}

bool aisp_svc_faulted(const struct aisp_svc *s)
{
    return s && s->faulted;
}

int aisp_svc_stop(struct aisp_svc *s)
{
    if (!s)
        return AISP_E_ARG;
    if (s->phase == AISP_SVC_OFF)
        return AISP_OK; /* nothing booted */
    if (s->phase != AISP_SVC_RUN)
        return AISP_E_STATE;
    s->phase = AISP_SVC_QUIESCING;
    return AISP_OK;
}

int aisp_svc_drain(struct aisp_svc *s)
{
    if (!s)
        return AISP_E_ARG;
    if (s->phase == AISP_SVC_DRAINED)
        return AISP_OK;
    if (s->phase != AISP_SVC_QUIESCING || busy(s))
        return AISP_E_STATE;
    s->phase = AISP_SVC_DRAINED;
    return AISP_OK;
}

void aisp_svc_timeout(struct aisp_svc *s)
{
    if (s && s->phase == AISP_SVC_QUIESCING && busy(s)) {
        s->phase = AISP_SVC_WEDGED;
        s->leaked = 1;
    }
}

int aisp_svc_release(struct aisp_svc *s)
{
    if (!s)
        return AISP_E_ARG;
    if (s->phase != AISP_SVC_DRAINED || busy(s))
        return AISP_E_STATE;
    s->phase = AISP_SVC_OFF;
    return AISP_OK;
}

bool aisp_svc_may_unmap(const struct aisp_svc *s)
{
    return s && s->phase == AISP_SVC_OFF;
}

int aisp_svc_remove(struct aisp_svc *s)
{
    if (!s)
        return AISP_E_ARG;
    if (s->phase == AISP_SVC_OFF || (s->phase == AISP_SVC_WEDGED && !busy(s))) {
        s->phase = AISP_SVC_GONE;
        return AISP_OK;
    }
    if (s->phase == AISP_SVC_WEDGED) {
        s->phase = AISP_SVC_GONE;
        s->leaked = 1;
        return AISP_E_STATE; /* the work item is still live: leak the context with it */
    }
    return AISP_E_STATE;
}
