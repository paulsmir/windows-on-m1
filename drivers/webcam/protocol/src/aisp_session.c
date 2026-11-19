/* Session sequencer: see apple_isp.h "Session sequencer".  No platform
 * calls here; the Windows layer (hw.c) supplies the steps. */
#include "apple_isp.h"

static void teardown_booted(const struct aisp_session_ops *o)
{
    o->stop_channel(o->ctx);
    o->scrub(o->ctx);
    o->shutdown(o->ctx);
}

int aisp_session_power_up(const struct aisp_session_ops *o)
{
    int rc;
    if (!o || !o->step || !o->power_off || !o->shutdown || !o->stop_channel || !o->scrub)
        return AISP_E_ARG;
    rc = o->step(o->ctx, AISP_SS_PARENT);
    if (rc != AISP_OK)
        return rc; /* nothing powered yet */
    /* A failed POWER_ON step undoes its own partial power-on (aisp_power_on
     * powers off on its timeout): no second power-off (round 2, R8). */
    rc = o->step(o->ctx, AISP_SS_POWER_ON);
    if (rc != AISP_OK)
        return rc;
    rc = o->step(o->ctx, AISP_SS_SVC_BOOT);
    if (rc != AISP_OK) {
        o->power_off(o->ctx); /* review P2: complete power-on undone */
        return rc;
    }
    rc = o->step(o->ctx, AISP_SS_FW_BOOT);
    if (rc != AISP_OK)
        o->shutdown(o->ctx);
    return rc;
}

/* Round 3 H3: a fault seen since the start began fails it (checked after the
 * firmware boot and after every later step). */
static int start_step(const struct aisp_session_ops *o, enum aisp_session_step s)
{
    int rc = o->step(o->ctx, s);
    if (rc == AISP_OK && o->faulted && o->faulted(o->ctx))
        rc = AISP_E_STATE;
    return rc;
}

int aisp_session_start(const struct aisp_session_ops *o, bool hold_only)
{
    int rc = aisp_session_power_up(o);
    if (rc != AISP_OK)
        return rc; /* power_up left nothing powered */
    if (o->faulted && o->faulted(o->ctx)) {
        teardown_booted(o); /* a fault during the firmware boot */
        return AISP_E_STATE;
    }
    rc = start_step(o, AISP_SS_CONFIGURE);
    if (rc == AISP_OK && hold_only) {
        rc = start_step(o, AISP_SS_HOLD);
        if (rc == AISP_OK)
            rc = AISP_E_STATE; /* S2a: a hold never becomes a stream */
    }
    if (rc == AISP_OK)
        rc = start_step(o, AISP_SS_CH_START);
    if (rc == AISP_OK)
        rc = start_step(o, AISP_SS_SUBMIT_FRAMES);
    if (rc != AISP_OK)
        teardown_booted(o); /* review P1: every failure after boot ends OFF */
    return rc;
}

void aisp_session_stop(const struct aisp_session_ops *o)
{
    if (o && o->stop_channel && o->scrub && o->shutdown)
        teardown_booted(o);
}

void aisp_policy_acquire(struct aisp_dev_state *d)
{
    if (!d)
        return;
    d->client_acquired = true;
    d->device_fault = false;
    d->dart_faulted = false;
    d->gen++;
}

void aisp_policy_isr_fault(struct aisp_dev_state *d)
{
    if (!d)
        return;
    d->dart_faulted = true;
    d->device_fault = true;
}

bool aisp_policy_teardown(struct aisp_dev_state *d)
{
    if (!d)
        return false;
    bool held = aisp_stream_needs_teardown(d->stream);
    if (d->stream == AISP_STREAM_FAULT || d->dart_faulted || d->device_fault) {
        d->device_fault = true;
        d->client_acquired = false; /* no restart without a new user action */
    }
    d->dart_faulted = false;
    return held;
}

bool aisp_policy_resume_restart(const struct aisp_dev_state *d)
{
    return d && d->in_d0 && d->client_acquired && !d->device_fault && !d->dart_faulted &&
           d->stream == AISP_STREAM_IDLE;
}

bool aisp_policy_dart_fault(struct aisp_dev_state *d, uint32_t *gen)
{
    if (!d)
        return false;
    d->device_fault = true; /* sticky, whatever the stream state (round 3 H1) */
    if (!aisp_stream_needs_teardown(d->stream)) {
        d->dart_faulted = false; /* no channel: nothing to tear down (round 2, R8) */
        return false;
    }
    d->stream = AISP_STREAM_FAULT;
    if (gen)
        *gen = d->gen;
    return true;
}

bool aisp_policy_fault_work(const struct aisp_dev_state *d, uint32_t gen)
{
    return d && gen == d->gen && aisp_stream_needs_teardown(d->stream);
}

bool aisp_policy_start_faulted(const struct aisp_dev_state *d)
{
    return d && (d->device_fault || d->dart_faulted);
}
