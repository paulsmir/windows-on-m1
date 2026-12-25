/*
 * AppleAudio: DMA through the audio DART stream (machine table: dart type,
 * stream id, IOVA base, identity-RAM range, alias backing).
 *
 * Model (DESIGN.md 3.4): the driver owns exactly one DART stream, like
 * AppleAns owns its DMA addressing (ANS-DIRECT).  Guest RAM in the
 * identity range has IPA == PA, so the tables and buffers are allocated
 * there and their physical addresses are DART addresses.  m1n1 only maps the
 * DART MMIO.  Fail closed: a locked DART, a buffer outside the identity
 * range or touching the alias backing, or a TLB invalidate that never
 * completes stops the stream; translation is never set to bypass.
 */
#include "apple_audio_device.h"


static volatile ULONG *DartReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_DART].Virtual + Offset);
}

static NTSTATUS AllocAligned(PAA_DEVICE_CONTEXT Ctx, SIZE_T Bytes, PVOID *Raw, PVOID *Va, PHYSICAL_ADDRESS *Pa)
{
    const struct aa_dma_desc *dma = &Ctx->Machine->dma;
    PHYSICAL_ADDRESS low, high, boundary;
    ULONG_PTR off;

    *Raw = *Va = NULL;
    low.QuadPart = (LONGLONG)dma->ram_identity_base;
    high.QuadPart = (LONGLONG)dma->ram_identity_end - 1;
    boundary.QuadPart = 0;
    /* Over-allocate one DART page so the PA can be aligned to 16 KiB. */
    *Raw = MmAllocateContiguousNodeMemory(Bytes + AA_DART_PAGE, low, high, boundary,
                                          PAGE_READWRITE | PAGE_NOCACHE, MM_ANY_NODE_OK);
    if (!*Raw)
        return STATUS_INSUFFICIENT_RESOURCES;
    Pa->QuadPart = MmGetPhysicalAddress(*Raw).QuadPart;
    off = (ULONG_PTR)((AA_DART_PAGE - (Pa->QuadPart & (AA_DART_PAGE - 1))) & (AA_DART_PAGE - 1));
    *Va = (PUCHAR)*Raw + off;
    Pa->QuadPart += (LONGLONG)off;
    RtlZeroMemory(*Va, Bytes);
    if (!AaDmaRangeAllowed((uint64_t)Pa->QuadPart, Bytes, dma->ram_identity_base, dma->ram_identity_end,
                           dma->alias_pa, dma->alias_size)) {
        MmFreeContiguousMemory(*Raw);
        *Raw = *Va = NULL;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AaDartEnable(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    AA_DART_TABLES *t = &Ctx->Dart;
    struct aa_plan plan;
    PVOID va;
    NTSTATUS status;

    if (t->StreamEnabled)
        return STATUS_SUCCESS;
    if (Ctx->Machine->soc->dart_type != AA_DART_GEN1)
        return STATUS_NOT_SUPPORTED; /* no backend for this DART generation */
    if (AaDartLocked(READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_CONFIG))))
        return STATUS_DEVICE_CONFIGURATION_ERROR; /* tables owned by firmware */
    if (!t->Raw) {
        status = AllocAligned(Ctx, 2u * AA_DART_PAGE, &t->Raw, &va, &t->L1Pa);
        if (!NT_SUCCESS(status))
            return status;
        t->L1 = (volatile ULONGLONG *)va;
        t->L2 = (volatile ULONGLONG *)((PUCHAR)va + AA_DART_PAGE);
        t->L2Pa.QuadPart = t->L1Pa.QuadPart + AA_DART_PAGE;
    }
    t->L1[AaDartL1Index(Ctx->Machine->dma.iova_base)] = AaDartL1Entry((uint64_t)t->L2Pa.QuadPart);
    KeMemoryBarrier();
    if (AaDartPlanStreamEnable(Ctx->Machine->dma.dart_stream, (uint64_t)t->L1Pa.QuadPart, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (NT_SUCCESS(status))
        t->StreamEnabled = TRUE;
    return status;
}

NTSTATUS AaDmaAllocate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ SIZE_T Bytes, _Out_ AA_RT_BUFFER *Buffer)
{
    RtlZeroMemory(Buffer, sizeof(*Buffer));
    Buffer->Bytes = (Bytes + AA_DART_PAGE - 1) & ~((SIZE_T)AA_DART_PAGE - 1);
    if (!Buffer->Bytes || Buffer->Bytes > AaRtSlotBytes(Ctx->Machine->dma_window_bytes))
        return STATUS_INVALID_PARAMETER;
    return AllocAligned(Ctx, Buffer->Bytes, &Buffer->Raw, &Buffer->Va, &Buffer->Pa);
}

VOID AaDmaFree(_Inout_ AA_RT_BUFFER *Buffer)
{
    if (Buffer->Raw)
        MmFreeContiguousMemory(Buffer->Raw);
    Buffer->Raw = Buffer->Va = NULL;
}

#ifdef AA_SPK_DART_TEST
/* S-RING test build: two DWORDs in the service's Parameters key, read at every mapping of the speaker ring.  A value
 * that is not there is 0 (nothing changes); one that cannot be read leaves no address, so no stream starts. */
static VOID DartTestRead(PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vPlace, L"SpeakerDartPlace");
    DECLARE_CONST_UNICODE_STRING(vFlush, L"SpeakerDartFlushAll");
    struct aa_spk_dart_test_rcpt *t = &Ctx->SpkDartTest;
    ULONG place = 0, flush = 0, seq = t->seq;
    NTSTATUS a, b;
    WDFKEY key;

    RtlZeroMemory(t, sizeof(*t));
    t->version = AA_SDT_VERSION;
    t->bytes = AA_SDT_BYTES;
    t->seq = seq + 1u;
    t->place = AA_SDT_NOT_RUN;
    t->flush_status = AA_SDT_NOT_RUN;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    a = WdfRegistryQueryULong(key, &vPlace, &place);
    b = WdfRegistryQueryULong(key, &vFlush, &flush);
    WdfRegistryClose(key);
    if ((!NT_SUCCESS(a) && a != STATUS_OBJECT_NAME_NOT_FOUND) || (!NT_SUCCESS(b) && b != STATUS_OBJECT_NAME_NOT_FOUND) ||
        flush > 1u)
        return;
    t->place = NT_SUCCESS(a) ? place : 0;
    t->flush_all = NT_SUCCESS(b) ? flush : 0;
}

/* Every stream's TCR and table registers before this mapping (what the firmware left, and ours).  Reads only. */
static VOID DartTestLook(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_spk_dart_test_rcpt *t = &Ctx->SpkDartTest;
    ULONG s, i;

    t->enabled = READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_ENABLED_STREAMS));
    for (s = 0; s < RTL_NUMBER_OF(t->tcr); s++) {
        t->tcr[s] = READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_TCR(s)));
        for (i = 0; i < RTL_NUMBER_OF(t->ttbr[0]); i++)
            t->ttbr[s][i] = READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_TTBR(s, i)));
    }
}

static NTSTATUS DartTestDone(PAA_DEVICE_CONTEXT Ctx, enum aa_rt_dir Dir, NTSTATUS Status)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkDartTestRcpt");
    WDFKEY key;

    if (Dir != AA_RT_SPEAKER || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return Status;
    Ctx->SpkDartTest.map_status = (uint32_t)Status;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)AaRcptAssign(key, &vRcpt, &Ctx->SpkDartTest, (ULONG)sizeof(Ctx->SpkDartTest));
        WdfRegistryClose(key);
    }
    return Status;
}
#endif /* AA_SPK_DART_TEST */

NTSTATUS AaDmaMap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer, _In_ enum aa_rt_dir Dir,
                  _In_ ULONG Index)
{
    struct aa_plan plan;
    ULONGLONG iova, off;
    uint64_t slot_off;
    NTSTATUS status;

    /* Render packets in slots 0..1, capture in 2..3, speaker 4..5, sense chunks 6..7: no two share an IOVA. */
    if (!Buffer->Va || AaRtIovaOffset(Dir, Index, Ctx->Machine->dma_window_bytes, &slot_off) ||
        Buffer->Bytes > AaRtSlotBytes(Ctx->Machine->dma_window_bytes))
        return STATUS_INVALID_PARAMETER;
#ifdef AA_SPK_DART_TEST
    if (Dir == AA_RT_SPEAKER) {
        if (Index == 0) /* one reading for both packets */
            DartTestRead(Ctx);
        if (AaRtSpeakerTestOffset(Ctx->SpkDartTest.place, Index, Ctx->Machine->dma_window_bytes, &slot_off))
            return DartTestDone(Ctx, Dir, STATUS_INVALID_PARAMETER);
    }
#endif
    status = AaDartEnable(Ctx);
    if (!NT_SUCCESS(status))
        return status;
    iova = Ctx->Machine->dma.iova_base + slot_off;
#ifdef AA_SPK_DART_TEST
    if (Dir == AA_RT_SPEAKER && Index == 0)
        DartTestLook(Ctx);
    /* the speaker ring can stand at the headphones' address: whoever comes second is refused, in either order */
    if (AaDartRangeBusy(Ctx->Dart.L2, iova, (uint64_t)Buffer->Pa.QuadPart, Buffer->Bytes))
        return DartTestDone(Ctx, Dir, STATUS_DEVICE_BUSY);
#endif
    for (off = 0; off < Buffer->Bytes; off += AA_DART_PAGE) {
        ULONGLONG pte = AaDartPte((uint64_t)Buffer->Pa.QuadPart + off);
        if (!pte || AaDartL1Index(iova + off) != AaDartL1Index(Ctx->Machine->dma.iova_base))
            return STATUS_INVALID_PARAMETER;
        Ctx->Dart.L2[AaDartL2Index(iova + off)] = pte;
    }
    KeMemoryBarrier();
    Buffer->Iova = iova;
    Buffer->Mapped = TRUE;
    status = AaDartPlanInvalidate(Ctx->Machine->dma.dart_stream, &plan) ? STATUS_INTERNAL_ERROR : AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status)) {
        AaDmaUnmap(Ctx, Buffer, TRUE); /* the caller frees the buffer: no entry may stay (review D1) */
        return status;
    }
#ifdef AA_SPK_DART_TEST
    if (Dir == AA_RT_SPEAKER) {
        if (Ctx->SpkDartTest.flush_all) { /* after the stream's own invalidate: the only thing this switch adds */
            status = AaDartPlanInvalidateAll(&plan) ? STATUS_INTERNAL_ERROR : AaRunPlan(Ctx, &plan);
            Ctx->SpkDartTest.flush_status = (uint32_t)status;
        }
        if (!NT_SUCCESS(DartTestDone(Ctx, Dir, status)))
            return status; /* mapped: the caller's unmap clears the entries */
    }
#endif
#ifdef AA_SPEAKER_PROTECTION
    if (Dir == AA_RT_SPEAKER) /* receipts only: every page entry of the buffer (SpkLinkRcpt keeps those it lists) */
        for (off = 0; off < Buffer->Bytes; off += AA_DART_PAGE)
            AaSpeakerRcptPte(Ctx, (ULONG)(iova + off), AaDartPte((uint64_t)Buffer->Pa.QuadPart + off));
#endif
    return STATUS_SUCCESS;
}

/* PTEs cleared; the TLB invalidate only when the model says hardware is
 * accessible and translation is on (otherwise the next enable invalidates). */
VOID AaDmaUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer, _In_ BOOLEAN Invalidate)
{
    struct aa_plan plan;
    ULONGLONG off;

    if (!Buffer->Mapped)
        return;
    if (Ctx->Dart.L2) {
        for (off = 0; off < Buffer->Bytes; off += AA_DART_PAGE)
            Ctx->Dart.L2[AaDartL2Index(Buffer->Iova + off)] = 0;
        KeMemoryBarrier();
        if (Invalidate && !AaDartPlanInvalidate(Ctx->Machine->dma.dart_stream, &plan))
            (VOID)AaRunPlan(Ctx, &plan);
    }
    Buffer->Mapped = FALSE;
    Buffer->Iova = 0;
}

/*
 * Dx (review audio-0160 #1): translation off, tables and PTEs KEPT.  The ACX RT
 * packets belong to the client until it closes the stream ("release it only
 * when the user mode client closes the stream's handle", MS Learn acx-streaming)
 * and ACX restores streams to their previous state after D0Entry
 * (acx-device-enumeration), so their IOVAs must stay valid across Dx.
 */
VOID AaDartSuspend(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;

    if (Ctx->Dart.StreamEnabled && Ctx->Mem[AA_MMIO_DART].Virtual &&
        !AaDartPlanStreamDisable(Ctx->Machine->dma.dart_stream, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    Ctx->Dart.StreamEnabled = FALSE;
}

/* Model action DART_FREE (ReleaseHardware, after DART_DISABLE): tables freed,
 * every packet unmapped (memory only; translation is already off). */
VOID AaDartFreeTables(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG d, i;

    if (Ctx->Dart.Raw)
        MmFreeContiguousMemory(Ctx->Dart.Raw);
    RtlZeroMemory(&Ctx->Dart, sizeof(Ctx->Dart));
    for (d = 0; d < AA_RT_DIRS; d++)
        for (i = 0; i < AA_RT_PACKETS; i++) {
            Ctx->Strm[d].Packets[i].Mapped = FALSE;
            Ctx->Strm[d].Packets[i].Iova = 0;
        }
#ifdef AA_SPEAKER_PROTECTION
    AaSenseDartFreed(Ctx);
#endif
}
