/*
 * AppleAudio speaker stage 3 glue (docs/drivers/audio/SPEAKER_STAGE3.md).
 *
 * Compiled only with the build flag AA_SPEAKER_PROTECTION (vcxproj property
 * AaSpeakerProtection, default false).  Even then nothing is reachable unless the
 * INF switch SpeakerProtection (device hardware key, written 0 at every install)
 * is 1: with the switch at 0 the speaker model is disabled, which refuses every
 * speaker event and returns no action (exhaustively tested), and the timer is
 * never started.
 *
 * Every speaker decision is the model's (apple_audio_spk_model.c); this file only
 * feeds it events and executes its actions one at a time:
 *   - the speaker model has its own wait lock (SpkLock): no headphone path
 *     (headset detection, mixer ramps, codec I2C timeouts under LinkLock) can
 *     delay it (cross-review finding 3).  The time bound itself does not depend
 *     on this driver at all: m1n1's lease, never longer than the evidence,
 *     drops SDZ even if this code never runs again;
 *   - before every event the elapsed timer periods are applied as the model's
 *     TIME (SsElapse), and after it any limit move (SsLimitEvent);
 *   - amp actions: plans from the supervisor (SpAmpDvcReg is the only volume
 *     writer) run through the one amp executor (SsAmpExecute: the amp-write gate with its
 *     write list and protection clamps, then the transfers; "volume written" = a completed
 *     transfer) on the amps' I2C buses;
 *   - SDZ: release / renew / drop requests to m1n1's audio guard page (P2, layout 4 / protocol
 *     v4) through the page protocol (speaker_sdz_page.c): one 32-bit CTRL write per command with
 *     a sequence echoed in RESULT, every outcome classified (retry later / revoked / fault / hard
 *     for the device's lifetime); a failed drop is reported as failed (finding 4).  The page is
 *     the optional guard-page _CRS range; without it every RELEASE is refused.  L7 minimal mode
 *     (compiled only with /p:AaSdzL7Probe=true, the outer guard until FACTS is proven on
 *     hardware): while the INF switch is off, PrepareHardware reads ID/VERSION/FACTS and, only if
 *     FACTS says level GUARD (the inner guard), asks one RELEASE (1 ms lease; GUARD answers DENIED
 *     NOT_BUILT) and DROPs; SdzGuardRcpt records the counts, the gate's counters and the clock;
 *   - sense: the V/I capture of the speaker link.  P3 will deliver blocks from
 *     the ADMAC DPC through a work item to SsSenseBlock under SpkLock (a DPC
 *     cannot take a wait lock; finding 7) - that latency is part of the block's
 *     age, which the model bounds.
 * Platform prerequisites that do not exist yet (SPEAKER_STAGE3.md section 5):
 * P1 the left amp's I2C1 and P3 the speaker circuit with its TX and sense DMA.  Until they exist
 * the matching executors fail closed (STATUS_NOT_SUPPORTED): a granted SDZ is dropped again when
 * the amp bring-up cannot run, so the amps are never left powered.
 */
#include "apple_audio_device.h"

#ifdef AA_SPEAKER_PROTECTION

static ULONGLONG Now100ns(VOID)
{
    return (ULONGLONG)KeQueryInterruptTime();
}

/* P2: m1n1's audio guard page (speaker_sdz_page.h).  The only two accesses to it: aligned 32-bit,
 * inside the page and the mapped length; unmapped or out of bounds reads all ones, which the
 * protocol treats as "page lost" (fail closed). */
#define AA_SDZ_CTRL_DROP SDZP_CTRL_DROP
#define AA_SDZ_CTRL_RELEASE SDZP_CTRL_RELEASE
#define AA_SDZ_CTRL_RENEW SDZP_CTRL_RENEW
static uint32_t PageRead(void *C, uint32_t Offset)
{
    const AA_MMIO *m = &((PAA_DEVICE_CONTEXT)C)->Mem[AA_MMIO_SDZ_GUARD];

    if (!m->Virtual || (Offset & 3u) || Offset >= SDZP_PAGE_BYTES || (SIZE_T)Offset + 4u > m->Length)
        return SDZP_DROPPED;
    return READ_REGISTER_ULONG((volatile ULONG *)(m->Virtual + Offset));
}

static void PageWrite(void *C, uint32_t Offset, uint32_t Value)
{
    const AA_MMIO *m = &((PAA_DEVICE_CONTEXT)C)->Mem[AA_MMIO_SDZ_GUARD];

    if (!m->Virtual || (Offset & 3u) || Offset >= SDZP_PAGE_BYTES || (SIZE_T)Offset + 4u > m->Length)
        return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(m->Virtual + Offset), Value);
}

/* Sense stage 1 power proof (speaker_sense.c): FACTS only from a page that answers with its ID. */
ULONG AaSpeakerGuardFacts(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    if (PageRead(Ctx, SDZP_REG_ID) != SDZP_ID_VALUE)
        return SDZP_DROPPED;
    return PageRead(Ctx, SDZP_REG_FACTS);
}

static uint64_t PageNow(void *C)
{
    UNREFERENCED_PARAMETER(C);
    return (uint64_t)KeQueryInterruptTime();
}

/* CTRL: 0 = drop, 1 = RELEASE (a new grant: the amps come up at reset defaults), 2 = RENEW (valid
 * only while GRANTED and before the deadline, else REVOKED with SDZ left low - re-review N1). */
/* LeaseEnd: SsLeaseEnd (the model's own end, interrupt-time units = the page clock); the page layer
 * computes the milliseconds right before the CTRL write and gives back a grant that landed late (F-B1). */
static NTSTATUS SdzRequest(PAA_DEVICE_CONTEXT Ctx, ULONG Ctrl, ULONGLONG LeaseEnd)
{
    return SsSdzRequest(&Ctx->Spk, Ctrl, LeaseEnd) == 0 ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

/*
 * The amp I2C adapter (F3), behind the gate: SsAmpExecute / SsAmpRead hand it only gated ops.
 * Each amp's controller (MMIO role) and 7-bit address come from the machine table: left 0x31 on
 * I2C1 (amp_i2c), right 0x34 on I2C3 (the codec's controller).  Every transfer holds I2cLock, the
 * lock of the codec and headset detection, so no MTXFIFO word of another thread can interleave on
 * I2C3.  Writes are exactly [reg, value]; reads one byte; every failure of the common sequence
 * (timeout, NAK, arbitration loss, jam, RX empty) is a failed transfer.
 */
/* I2cLock held.  F-A2: no amp controller is touched without m1n1's grant (SsAmpBusPowered: a grant is
 * given only after m1n1's amp-bus power action ran cleanly), for either role; I2C1 is brought up here,
 * lazily, at the first transfer of each D0 period (AmpI2cCtl is cleared after D0 exit). */
static BOOLEAN AmpRoleOk(PAA_DEVICE_CONTEXT Ctx, ULONG Role)
{
    if (!SsAmpBusPowered(&Ctx->Spk))
        return FALSE;
    if (Role == AA_MMIO_CODEC_I2C)
        return Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual && Ctx->I2cCtl ? TRUE : FALSE;
    if (Role == AA_MMIO_AMP_I2C) {
        if (!Ctx->Mem[AA_MMIO_AMP_I2C].Virtual)
            return FALSE;
        if (!Ctx->AmpI2cCtl)
            (VOID)AaI2cInitBus(Ctx, AA_MMIO_AMP_I2C, &Ctx->AmpI2cCtl); /* the codec's sequence; 0 on failure */
        return Ctx->AmpI2cCtl ? TRUE : FALSE;
    }
    return FALSE;
}

static int AmpBusWrite(void *C, uint32_t Amp, uint32_t Reg, uint32_t Value)
{
    PAA_DEVICE_CONTEXT Ctx = (PAA_DEVICE_CONTEXT)C;
    const struct aa_amp_link *l;
    UCHAR buf[2];
    NTSTATUS status;

    if (!Ctx->Machine || Amp >= Ctx->Machine->amps.count || Amp >= AA_MAX_AMPS || Reg > 0xffu || Value > 0xffu)
        return -1;
    l = &Ctx->Machine->amps.link[Amp];
    buf[0] = (UCHAR)Reg;
    buf[1] = (UCHAR)Value;
    WdfWaitLockAcquire(Ctx->I2cLock, NULL);
    if (!AmpRoleOk(Ctx, l->i2c_role))
        status = STATUS_DEVICE_NOT_READY;
    else
        status = AaI2cWriteOn(Ctx, l->i2c_role, l->i2c_addr, buf, 2);
    WdfWaitLockRelease(Ctx->I2cLock);
    return NT_SUCCESS(status) ? 0 : -1;
}

static int AmpBusRead(void *C, uint32_t Amp, uint32_t Reg, uint32_t *Value)
{
    PAA_DEVICE_CONTEXT Ctx = (PAA_DEVICE_CONTEXT)C;
    const struct aa_amp_link *l;
    UCHAR v = 0;
    NTSTATUS status;

    *Value = 0;
    if (!Ctx->Machine || Amp >= Ctx->Machine->amps.count || Amp >= AA_MAX_AMPS || Reg > 0xffu)
        return -1;
    l = &Ctx->Machine->amps.link[Amp];
    WdfWaitLockAcquire(Ctx->I2cLock, NULL);
    if (!AmpRoleOk(Ctx, l->i2c_role))
        status = STATUS_DEVICE_NOT_READY;
    else
        status = AaI2cReadRegOn(Ctx, l->i2c_role, l->i2c_addr, (UCHAR)Reg, &v, 1);
    WdfWaitLockRelease(Ctx->I2cLock);
    *Value = v;
    return NT_SUCCESS(status) ? 0 : -1;
}

/* May return early (timer granularity): SsAmpExecute measures each wait with AmpBusNow and waits
 * again until the clock shows it (F-A1); only a measured wait clears the gate's power-up. */
static void AmpBusDelay(void *C, uint32_t Us)
{
    UNREFERENCED_PARAMETER(C);
    if (Us >= 1000u && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER due;
        due.QuadPart = -10ll * (LONGLONG)Us; /* relative, 100 ns units */
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &due);
    } else {
        KeStallExecutionProcessor(Us);
    }
}

/* Monotonic microseconds (interrupt time). */
static uint64_t AmpBusNow(void *C)
{
    ULONGLONG qpc;
    UNREFERENCED_PARAMETER(C);
    return (uint64_t)(KeQueryInterruptTimePrecise(&qpc) / 10ull);
}

/* The adapter, or NULL while any amp's controller is not up (then every plan fails closed). */
static const struct ss_amp_bus *AmpBus(PAA_DEVICE_CONTEXT Ctx)
{
    ULONG i;

    if (!Ctx->Machine || !Ctx->Machine->amps.count)
        return NULL;
    for (i = 0; i < Ctx->Machine->amps.count && i < AA_MAX_AMPS; i++) {
        ULONG role = Ctx->Machine->amps.link[i].i2c_role;
        if ((role != AA_MMIO_CODEC_I2C && role != AA_MMIO_AMP_I2C) || !Ctx->Mem[role].Virtual)
            return NULL; /* a bus outside this contract: every plan fails closed */
    }
    Ctx->SpkAmpBus.read = AmpBusRead;
    Ctx->SpkAmpBus.write = AmpBusWrite;
    Ctx->SpkAmpBus.delay_us = AmpBusDelay;
    Ctx->SpkAmpBus.now_us = AmpBusNow;
    Ctx->SpkAmpBus.ctx = Ctx;
    return &Ctx->SpkAmpBus;
}

/* SpkB3Rcpt (service Parameters key): the B3 prepare-without-run receipt (d0-receipt-decode.ps1). */
static VOID B3ReceiptWrite(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkB3Rcpt");
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRcpt, &Ctx->SpkB3, (ULONG)(sizeof(Ctx->SpkB3)));
        WdfRegistryClose(key);
    }
}

#ifdef AA_SPK_GUARD_TEST
/* Guard checkpoints 2 and 3 (test package, silent ceiling only). */
#define AA_GT_CLOCK_TICKS 40u /* 2 s of a muted, running stream before the clock test */

static VOID GuardTestReceiptWrite(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkGuardTestRcpt");
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRcpt, &Ctx->SpkGt, (ULONG)(sizeof(Ctx->SpkGt)));
        WdfRegistryClose(key);
    }
}

/* The one-shot value: read, deleted, and only then used.  0 when absent or when the delete failed. */
static ULONG GuardTestTake(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vTest, L"SpeakerGuardTest");
    WDFKEY key;
    ULONG v = 0;

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 0;
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &vTest, &v)))
        v = 0;
    else if (!NT_SUCCESS(WdfRegistryRemoveValue(key, &vTest)))
        v = 0; /* it would run again: not at all */
    else if (!NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(key))))
        v = 0; /* a crash during the test could bring it back */
    WdfRegistryClose(key);
    return v;
}

static int GuardTestClock(void *C, int On)
{
    return NT_SUCCESS(AaSpeakerClockGate((PAA_DEVICE_CONTEXT)C, On ? TRUE : FALSE)) ? 0 : -1;
}
#endif /* AA_SPK_GUARD_TEST */

/* The only amp executor: SsAmpExecute gates every plan (SPEAKER_STAGE3.md 4.8: write list, stage
 * ceiling, protection clamps; a refused op refuses the whole plan), writes only the gated copy
 * through the adapter and reports every transfer to the gate ("volume written" = completed). */
static NTSTATUS AmpRun(PAA_DEVICE_CONTEXT Ctx, const struct aa_plan *Plan)
{
    int r = SsAmpExecute(&Ctx->Spk, AmpBus(Ctx), Plan);

    if (r == SS_AMP_REFUSED)
        return STATUS_ACCESS_DENIED;
    return r == SS_AMP_OK ? STATUS_SUCCESS : STATUS_DEVICE_PROTOCOL_ERROR;
}

/* P3: speaker link and TX DMA (track B, speaker_stream.c); V/I sense capture (stage 1, diagnostic: speaker_sense.c). */
static NTSTATUS LinkAction(PAA_DEVICE_CONTEXT Ctx, UCHAR Kind)
{
    return AaSpeakerLinkAction(Ctx, Kind);
}

/* Executes one model action; TRUE = done. */
static BOOLEAN Execute(PAA_DEVICE_CONTEXT Ctx, struct aa_spk_act A, ULONGLONG Now)
{
    struct aa_plan plan;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    switch (A.kind) {
    case AA_SA_SDZ_RELEASE:
        status = SdzRequest(Ctx, AA_SDZ_CTRL_RELEASE, SsLeaseEnd(&Ctx->Spk, A));
        if (!NT_SUCCESS(status))
            break;
        /* Amps powered at their defaults: bring-up (reset, link config, no volume write). */
        for (i = 0; i < Ctx->Spk.amp_count && NT_SUCCESS(status); i++)
            status = SsAmpInitPlan(&Ctx->Spk, i, &plan) ? STATUS_INVALID_PARAMETER : AmpRun(Ctx, &plan);
        if (!NT_SUCCESS(status))
            (VOID)SdzRequest(Ctx, AA_SDZ_CTRL_DROP, 0u); /* a failed bring-up leaves SDZ low before reporting;
                                                          * a DROP that fails holds link bring-up off until
                                                          * m1n1's deadline + bound (SsSdzRequest, F7(i)) */
        break;
    case AA_SA_SDZ_RENEW:
        /* Never re-grants: a late renewal is REVOKED and the model drops SDZ next. */
        status = SdzRequest(Ctx, AA_SDZ_CTRL_RENEW, SsLeaseEnd(&Ctx->Spk, A));
        break;
    case AA_SA_SDZ_LOW:
        status = SdzRequest(Ctx, AA_SDZ_CTRL_DROP, 0u); /* a failure is reported: SDZ may still be high */
        break;
    case AA_SA_AMP_DVC:
    case AA_SA_AMP_ACTIVE:
    case AA_SA_AMP_SHUTDOWN:
        status = SsAmpPlan(&Ctx->Spk, A, &plan) ? STATUS_INVALID_PARAMETER : AmpRun(Ctx, &plan);
        break;
    case AA_SA_FSM_PREPARE:
    case AA_SA_FSM_START:
    case AA_SA_SENSE_START:
        /* F7: no clock or data while FAULT is latched or SDZ may still be high after a lease ran out */
        status = SsLinkAllowed(&Ctx->Spk, Now) ? LinkAction(Ctx, A.kind) : STATUS_DEVICE_BUSY;
        break;
    case AA_SA_FSM_STOP:
    case AA_SA_FSM_UNPREPARE:
    case AA_SA_SENSE_STOP:
        (VOID)LinkAction(Ctx, A.kind); /* teardown always advances */
        return TRUE;
    default:
        return TRUE; /* HW_OFF, RES_RELEASE: bookkeeping */
    }
    if (!NT_SUCCESS(status))
        Ctx->SpkLastStatus = status;
    return NT_SUCCESS(status) ? TRUE : FALSE;
}

/* SpkAmpRcpt (service Parameters key): the stream-path amp read-back (C3), d0-receipt-decode.ps1. */
static VOID AmpReceiptWrite(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkAmpRcpt");
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRcpt, &Ctx->Spk.rb, (ULONG)(sizeof(Ctx->Spk.rb)));
        WdfRegistryClose(key);
    }
}

static VOID DrainLocked(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_spk_act a;
    ULONGLONG now;
    ULONG guard = 0, reads;
    int snap;

    while ((a = AaSpkNext(&Ctx->Spk.model)).kind != AA_SA_NONE && guard++ < 64u) {
        now = Now100ns();
        reads = Ctx->Spk.rb.reads + Ctx->Spk.rb.read_fail;
        /* C3: the latched baseline before ACTIVE, the stop read before SHUTDOWN; a read that changed the
         * model (fault, SDZ lost) re-plans */
        if (SsReadBackBefore(&Ctx->Spk, AmpBus(Ctx), a, now)) {
            AmpReceiptWrite(Ctx);
            continue;
        }
        /* run order (after EXP2774): the 32-register snapshot after the amp init, before FSM_START executes */
        snap = SsReadBackInit(&Ctx->Spk, AmpBus(Ctx), a, now);
        AaSenseAmpBefore(Ctx, a); /* sense receipts v2: no chunk straddling a teardown or volume write is ACTIVE */
        {
            int done = Execute(Ctx, a, now) ? 1 : 0;
#ifdef AA_SPK_SENSE_EVIDENCE
            WdfSpinLockAcquire(Ctx->StreamLock);
            Ctx->SpkSenseSeq = Ctx->SenseFeed.seq; /* the chunk running now is the last one not all ACTIVE */
            WdfSpinLockRelease(Ctx->StreamLock);
#endif
            SsActionDone(&Ctx->Spk, a, done, now, Ctx->SpkSenseSeq);
        }
        AaSenseAmpAfter(Ctx, a);
        (VOID)SsReadBackAfter(&Ctx->Spk, AmpBus(Ctx), a, now); /* the registers after ACTIVE */
        if (snap || Ctx->Spk.rb.reads + Ctx->Spk.rb.read_fail != reads)
            AmpReceiptWrite(Ctx);
    }
}

/* SpkLock held: time first, then one event and every action it causes, then any limit move. */
static VOID SubmitLocked(PAA_DEVICE_CONTEXT Ctx, struct aa_spk_ev Ev)
{
    (VOID)SsElapse(&Ctx->Spk, Now100ns());
    if (Ev.kind != SS_NO_EVENT)
        (VOID)AaSpkEvent(&Ctx->Spk.model, &Ev); /* refused (e.g. disabled): nothing follows */
    DrainLocked(Ctx);
    Ev = SsLimitEvent(&Ctx->Spk);
    if (Ev.kind != SS_NO_EVENT && !AaSpkEvent(&Ctx->Spk.model, &Ev))
        DrainLocked(Ctx);
}

VOID AaSpeakerEvent(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Kind)
{
    struct aa_spk_ev ev;

    ev.kind = Kind;
    ev.arg = 0;
    if (Kind == AA_SE_D0_ENTRY && Ctx->SpkB3Armed) {
        /* B3, once per PrepareHardware: I2C3 is up (D0Entry); I2C1 comes up inside the adapter after
         * B3's granted RELEASE (F-A2) */
        Ctx->SpkB3Armed = FALSE;
        WdfWaitLockAcquire(Ctx->SpkLock, NULL);
        (VOID)SsB3Prepare(&Ctx->Spk, AmpBus(Ctx), 1, &Ctx->SpkB3);
        WdfWaitLockRelease(Ctx->SpkLock);
        B3ReceiptWrite(Ctx);
    }
#ifdef AA_SPK_GUARD_TEST
    if (Kind == AA_SE_D0_ENTRY && Ctx->SpkGtLease) {
        /* checkpoint 2: SpkLock is held through the silence, so no other path touches the page */
        Ctx->SpkGtLease = FALSE;
        WdfWaitLockAcquire(Ctx->SpkLock, NULL);
        (VOID)SsLeaseTest(&Ctx->Spk, AmpBus(Ctx), &Ctx->SpkGt);
        WdfWaitLockRelease(Ctx->SpkLock);
        GuardTestReceiptWrite(Ctx);
    }
#endif
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    SubmitLocked(Ctx, ev);
    if (Kind == AA_SE_D0_EXIT)
        Ctx->AmpI2cCtl = 0; /* after the teardown's amp writes; brought up again at the next granted transfer */
    if (Kind == AA_SE_RELEASE_HW)
        SdzpDetach(&Ctx->Spk.page); /* SDZ_LOW ran above; the mapping goes next */
    WdfWaitLockRelease(Ctx->SpkLock);
}

/*
 * Clock ratio (architect 2026-11-19): m1n1 times leases with the generic timer, this driver with
 * the interrupt time.  Two samples of both, AA_CLOCK_SAMPLE_MS apart, plus CNTFRQ go into the
 * receipt as counts; the decoder prints the ratio.  The virtual count (CNTVCT_EL0) runs at the
 * physical count's rate (CNTPCT minus a constant offset).  PASSIVE_LEVEL, no lock held.
 */
#ifndef ARM64_SYSREG
#define ARM64_SYSREG(op0, op1, crn, crm, op2)                                                       \
    ((((op0) & 1) << 14) | (((op1) & 7) << 11) | (((crn) & 15) << 7) | (((crm) & 15) << 3) | ((op2) & 7))
#endif
#ifndef ARM64_CNTVCT
#define ARM64_CNTVCT ARM64_SYSREG(3, 3, 14, 0, 2)
#endif
#define AA_ARM64_CNTFRQ ARM64_SYSREG(3, 3, 14, 0, 0)
#define AA_CLOCK_SAMPLE_MS 100

static VOID ClockSample(PAA_DEVICE_CONTEXT Ctx)
{
    struct sdzp_clock c;
    LARGE_INTEGER due;

    RtlZeroMemory(&c, sizeof(c));
    c.it0 = (uint64_t)KeQueryInterruptTime();
    c.cnt0 = (uint64_t)_ReadStatusReg(ARM64_CNTVCT);
    due.QuadPart = -10ll * 1000ll * AA_CLOCK_SAMPLE_MS;
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &due);
    c.it1 = (uint64_t)KeQueryInterruptTime();
    c.cnt1 = (uint64_t)_ReadStatusReg(ARM64_CNTVCT);
    c.cntfrq = (uint32_t)_ReadStatusReg(AA_ARM64_CNTFRQ);
    c.sampled = 1;
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    Ctx->SpkClock = c;
    WdfWaitLockRelease(Ctx->SpkLock);
}

/* PrepareHardware: the INF switch decides whether the model is enabled at all. */
VOID AaSpeakerPrepare(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vSwitch, L"SpeakerProtection");
    DECLARE_CONST_UNICODE_STRING(vB3, L"SpeakerB3Prepare");
    struct aa_spk_ev none = {SS_NO_EVENT, 0};
    WDFKEY key;
    ULONG on = 0;
    ULONG b3 = 0;

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &vSwitch, &on)))
            on = 0;
        /* B3 "prepare without run" (bench step, default 0 = absent): only with the speaker model off */
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &vB3, &b3)))
            b3 = 0;
        WdfRegistryClose(key);
    }
    Ctx->SpkB3Armed = (b3 == 1u && on != 1u) ? TRUE : FALSE;
#ifdef AA_SPK_GUARD_TEST
    {
        ULONG gt = GuardTestTake(Ctx);
        Ctx->SpkGtLease = (gt == SS_GT_LEASE && on != 1u && b3 != 1u) ? TRUE : FALSE;
        Ctx->SpkGtClock = (gt == SS_GT_CLOCK && on == 1u) ? TRUE : FALSE;
        Ctx->SpkGtTicks = 0;
        if (gt) {
            SsGuardTestReset(&Ctx->SpkGt, gt, Ctx->SpkGtLease || Ctx->SpkGtClock ? SS_GT_ARMED : SS_GT_NOT_ALLOWED);
            GuardTestReceiptWrite(Ctx);
        }
    }
#endif
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    /* Cold-boot proof (volatile marker) is not implemented yet: always the warm, worst-case
     * start (coil at its limit), the conservative choice. */
    (VOID)SsPrepare(&Ctx->Spk, Ctx->Machine, on == 1u, 0, Now100ns());
    /* The guard page, when the optional range is mapped; without it every RELEASE is refused. */
    Ctx->SpkPageIo.read32 = PageRead;
    Ctx->SpkPageIo.write32 = PageWrite;
    Ctx->SpkPageIo.now = PageNow;
    Ctx->SpkPageIo.ctx = Ctx;
    (VOID)SdzpAttach(&Ctx->Spk.page, Ctx->Mem[AA_MMIO_SDZ_GUARD].Virtual ? &Ctx->SpkPageIo : NULL);
#ifdef AA_SDZ_L7_PROBE
    /* L7 minimal mode (GUARD-level package only): with the speaker model off nothing else talks to
     * the page, so ask once and count the answer (no amp access exists in that state). */
    SdzpProbe(&Ctx->Spk.page, on != 1u, &Ctx->SpkProbe);
#endif
    SubmitLocked(Ctx, none);
    WdfWaitLockRelease(Ctx->SpkLock);
    ClockSample(Ctx);
    AaSpeakerGuardReceipt(Ctx);
    if (Ctx->Spk.model.enabled)
        WdfTimerStart(Ctx->SpkTimer, WDF_REL_TIMEOUT_IN_MS(SS_TICK_MS));
}

/* SdzGuardRcpt (service Parameters key): the page protocol's counts and the page's layout-4
 * counters (reads only, no side effect) (d0-receipt-decode.ps1).  PrepareHardware and every live jack-poll publication.
 * Counts only: no decision reads it. */
VOID AaSpeakerGuardReceipt(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SdzGuardRcpt");
    struct sdzp_rcpt *r;
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    r = (struct sdzp_rcpt *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), AA_POOL_TAG);
    if (!r)
        return;
    WdfWaitLockAcquire(Ctx->SpkLock, NULL);
    SsReceipt(&Ctx->Spk, &Ctx->SpkProbe, &Ctx->SpkClock, r);
    r->publishes = ++Ctx->SpkRcptPublishes;
    WdfWaitLockRelease(Ctx->SpkLock);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRcpt, r, (ULONG)(sizeof(*r)));
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(r, AA_POOL_TAG);
}

/* Protection timer: one-shot, re-armed here (the jack timer's pattern), passive level. */
VOID AaSpeakerTimer(_In_ WDFTIMER Timer)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfTimerGetParentObject(Timer));
    struct aa_spk_ev tick = {AA_SE_TICK, 0};
    struct aa_spk_ev none = {SS_NO_EVENT, 0};
    ULONGLONG now;
    ULONG reads;

    WdfWaitLockAcquire(ctx->SpkLock, NULL);
    SubmitLocked(ctx, SsTick(&ctx->Spk, Now100ns()));
    SubmitLocked(ctx, SsSdzRetryEvent(&ctx->Spk)); /* a transient page answer has backed off */
    SubmitLocked(ctx, tick);
    /* C3: after the renewal (the model's time applied), at most once a second while the amps are ACTIVE;
     * PASSIVE, SpkLock held, I2cLock per transfer */
    now = Now100ns();
    reads = ctx->Spk.rb.reads + ctx->Spk.rb.read_fail;
    if (SsReadBackTick(&ctx->Spk, AmpBus(ctx), now))
        SubmitLocked(ctx, none); /* a fault or a lost SDZ: the model's teardown now */
    if (ctx->Spk.rb.reads + ctx->Spk.rb.read_fail != reads)
        AmpReceiptWrite(ctx);
#ifdef AA_SPK_GUARD_TEST
    if (ctx->SpkGtClock) {
        /* checkpoint 3: right after this tick's renewal, about 50 ms of a 250 ms lease */
        ctx->SpkGtTicks = SsClockTestReady(&ctx->Spk) ? ctx->SpkGtTicks + 1u : 0u;
        if (ctx->SpkGtTicks >= AA_GT_CLOCK_TICKS) {
            ctx->SpkGtClock = FALSE;
            if (SsClockTest(&ctx->Spk, AmpBus(ctx), GuardTestClock, ctx, &ctx->SpkGt)) {
                if (!ctx->SpkGt.restored) {
                    /* the clock did not come back: the amps off, as after any fault */
                    struct aa_spk_ev f = {AA_SE_PROT_FAULT, 0};
                    SpAmpFault(&ctx->Spk.prot);
                    SubmitLocked(ctx, f);
                } else {
                    SubmitLocked(ctx, none); /* a latched amplifier fault: the model's teardown now */
                }
            }
            GuardTestReceiptWrite(ctx);
        }
    }
#endif
    if (ctx->Spk.model.enabled && ctx->Spk.model.res_wanted)
        WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(SS_TICK_MS));
    WdfWaitLockRelease(ctx->SpkLock);
}

#ifdef AA_SPK_SENSE_EVIDENCE
/* PASSIVE: every queued sense block, judged and fed (SsSenseFeed), one model event each.  A block of an earlier stream
 * is discarded by AaFeedPeek; one that finds the device out of D0 or the capture stopped changes nothing. */
VOID AaSenseWork(_In_ WDFWORKITEM WorkItem)
{
    PAA_DEVICE_CONTEXT ctx = AaGetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    const struct aa_feed_block *b;
    ULONG guard = 0;

    WdfWaitLockAcquire(ctx->SpkLock, NULL);
    while (guard++ < 2u * AA_FEED_SLOTS && (b = AaFeedPeek(&ctx->SenseFeed)) != NULL) {
        ULONGLONG now = Now100ns();
        (VOID)SsElapse(&ctx->Spk, now);
        SubmitLocked(ctx, SsSenseFeed(&ctx->Spk, b, now));
        AaFeedPop(&ctx->SenseFeed);
    }
    WdfWaitLockRelease(ctx->SpkLock);
}

/* No sense work runs or waits after this (the interrupt is already disconnected).  SpkLock not held. */
VOID AaSenseWorkFlush(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    WdfWorkItemFlush(Ctx->SenseWork);
}

/* The queue's slots (non-paged, 4 x 19 KB) and its worker; a failure fails the device, it never runs unprotected. */
static NTSTATUS SenseFeedCreate(WDFDEVICE Device, PAA_DEVICE_CONTEXT Ctx)
{
    WDF_WORKITEM_CONFIG wc;
    WDF_OBJECT_ATTRIBUTES oa;
    PVOID slots = NULL;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT(&oa);
    oa.ParentObject = Device;
    status = WdfMemoryCreate(&oa, NonPagedPoolNx, AA_POOL_TAG, AA_FEED_SLOTS * sizeof(struct aa_feed_block),
                             &Ctx->SenseFeedMemory, &slots);
    if (!NT_SUCCESS(status))
        return status;
    RtlZeroMemory(slots, AA_FEED_SLOTS * sizeof(struct aa_feed_block));
    AaFeedInit(&Ctx->SenseFeed, (struct aa_feed_block *)slots, AA_FEED_SLOTS);
    WDF_WORKITEM_CONFIG_INIT(&wc, AaSenseWork);
    wc.AutomaticSerialization = FALSE;
    return WdfWorkItemCreate(&wc, &oa, &Ctx->SenseWork);
}
#endif /* AA_SPK_SENSE_EVIDENCE */

NTSTATUS AaSpeakerCreate(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx)
{
    WDF_TIMER_CONFIG tc;
    WDF_OBJECT_ATTRIBUTES ta;
    NTSTATUS status;

    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &Ctx->SpkLock);
    if (!NT_SUCCESS(status))
        return status;
#ifdef AA_SPK_SENSE_EVIDENCE
    status = SenseFeedCreate(Device, Ctx);
    if (!NT_SUCCESS(status))
        return status;
#endif
    WDF_TIMER_CONFIG_INIT(&tc, AaSpeakerTimer);
    WDF_OBJECT_ATTRIBUTES_INIT(&ta);
    ta.ParentObject = Device;
    ta.ExecutionLevel = WdfExecutionLevelPassive;
    tc.AutomaticSerialization = FALSE;
    AaSpkInit(&Ctx->Spk.model); /* disabled until PrepareHardware reads the switch */
    return WdfTimerCreate(&tc, &ta, &Ctx->SpkTimer);
}

#endif /* AA_SPEAKER_PROTECTION */
