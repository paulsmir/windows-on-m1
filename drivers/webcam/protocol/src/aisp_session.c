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
    rc = o->step(o->ctx, AISP_SS_POWER_ON);
    if (rc == AISP_OK)
        rc = o->step(o->ctx, AISP_SS_SVC_BOOT);
    if (rc != AISP_OK) {
        o->power_off(o->ctx); /* review P2: partial or complete power-on undone */
        return rc;
    }
    rc = o->step(o->ctx, AISP_SS_FW_BOOT);
    if (rc != AISP_OK)
        o->shutdown(o->ctx);
    return rc;
}

int aisp_session_start(const struct aisp_session_ops *o, bool hold_only)
{
    int rc = aisp_session_power_up(o);
    if (rc != AISP_OK)
        return rc; /* power_up left nothing powered */
    rc = o->step(o->ctx, AISP_SS_CONFIGURE);
    if (rc == AISP_OK && hold_only) {
        rc = o->step(o->ctx, AISP_SS_HOLD);
        if (rc == AISP_OK)
            rc = AISP_E_STATE; /* S2a: a hold never becomes a stream */
    }
    if (rc == AISP_OK)
        rc = o->step(o->ctx, AISP_SS_CH_START);
    if (rc == AISP_OK)
        rc = o->step(o->ctx, AISP_SS_SUBMIT_FRAMES);
    if (rc != AISP_OK)
        teardown_booted(o); /* review P1: every failure after boot ends OFF */
    return rc;
}

void aisp_session_stop(const struct aisp_session_ops *o)
{
    if (o && o->stop_channel && o->scrub && o->shutdown)
        teardown_booted(o);
}
