/* Stream / power state machine; see apple_audio_stream_fsm.h for the table. */
#include "apple_audio_stream_fsm.h"

void AaFsmInit(struct aa_stream_fsm *f)
{
    f->acx = AA_ACX_STOP;
    f->power = AA_PWR_DX;
    f->hw = AA_HW_OFF;
    f->faulted = 0;
    f->owned = 0;
    f->dma_ok = 1;
    f->prep_failed = 0;
}

int AaFsmEvent(struct aa_stream_fsm *f, enum aa_stream_event ev)
{
    switch (ev) {
    case AA_EV_CREATE:
        if (f->owned)
            return -1; /* one ACXSTREAM per direction */
        f->owned = 1;
        return 0;
    case AA_EV_PREPARE:
        if (!f->owned || f->acx != AA_ACX_STOP)
            return -1;
        f->acx = AA_ACX_PAUSE;
        f->faulted = 0;
        f->prep_failed = 0;
        return 0;
    case AA_EV_RUN:
        if (f->acx == AA_ACX_STOP)
            return -1;
        f->acx = AA_ACX_RUN; /* idempotent when already running */
        f->faulted = 0;      /* a Run is the restart request after a fault */
        f->prep_failed = 0;  /* ... and after a failed restore */
        return 0;
    case AA_EV_PAUSE:
        if (f->acx == AA_ACX_RUN)
            f->acx = AA_ACX_PAUSE;
        return 0;
    case AA_EV_RELEASE:
        f->acx = AA_ACX_STOP;
        f->faulted = 0;
        f->prep_failed = 0;
        return 0;
    case AA_EV_CLEANUP:
        f->acx = AA_ACX_STOP; /* deletion without Release (defensive) */
        f->faulted = 0;
        f->prep_failed = 0;
        f->owned = 0;
        return 0;
    case AA_EV_D0_ENTRY:
        f->power = AA_PWR_D0_NOIRQ;
        return 0;
    case AA_EV_POST_IRQ_ENABLED:
        f->power = AA_PWR_D0;
        return 0;
    case AA_EV_PRE_IRQ_DISABLE:
        if (f->power == AA_PWR_D0)
            f->power = AA_PWR_D0_NOIRQ;
        return 0;
    case AA_EV_D0_EXIT:
        f->power = AA_PWR_DX;
        f->faulted = 0; /* hardware is re-initialised on the way back */
        return 0;
    case AA_EV_ADMAC_ERROR:
        if (f->hw == AA_HW_STREAMING)
            f->faulted = 1;
        return 0;
    default:
        return -1;
    }
}

uint8_t AaFsmDesired(const struct aa_stream_fsm *f)
{
    if (f->acx == AA_ACX_STOP || f->power == AA_PWR_DX || f->prep_failed)
        return AA_HW_OFF;
    if (f->acx == AA_ACX_RUN && f->power == AA_PWR_D0 && !f->faulted && f->dma_ok)
        return AA_HW_STREAMING;
    return AA_HW_PREPARED;
}

uint32_t AaFsmNextAction(const struct aa_stream_fsm *f)
{
    uint8_t want = AaFsmDesired(f);

    if (f->hw == want)
        return 0;
    if (f->hw == AA_HW_OFF)
        return AA_ACT_PREPARE;
    if (f->hw == AA_HW_STREAMING)
        return AA_ACT_STOP;
    return want == AA_HW_STREAMING ? AA_ACT_START : AA_ACT_UNPREPARE; /* from PREPARED */
}

void AaFsmActionDone(struct aa_stream_fsm *f, uint32_t action, int ok)
{
    switch (action) {
    case AA_ACT_PREPARE:
        if (ok)
            f->hw = AA_HW_PREPARED;
        else
            f->acx = AA_ACX_STOP;
        break;
    case AA_ACT_START:
        if (ok)
            f->hw = AA_HW_STREAMING;
        else
            f->faulted = 1;
        break;
    case AA_ACT_STOP:
        f->hw = AA_HW_PREPARED;
        break;
    case AA_ACT_UNPREPARE:
        f->hw = AA_HW_OFF;
        break;
    default:
        break;
    }
}

void AaFsmActionDoneRestore(struct aa_stream_fsm *f, uint32_t action, int ok)
{
    if (action == AA_ACT_PREPARE && !ok) {
        f->prep_failed = 1; /* ACX still believes PAUSE/RUN: keep acx, stay OFF */
        return;
    }
    AaFsmActionDone(f, action, ok);
}

int AaFsmHsDetectAllowed(const struct aa_stream_fsm *capture)
{
    return capture->acx == AA_ACX_STOP && capture->hw == AA_HW_OFF;
}
