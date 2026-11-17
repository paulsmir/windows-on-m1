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

static NTSTATUS DartEnable(PAA_DEVICE_CONTEXT Ctx)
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

NTSTATUS AaDmaMap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer, _In_ enum aa_rt_dir Dir,
                  _In_ ULONG Index)
{
    struct aa_plan plan;
    ULONGLONG iova, off;
    uint64_t slot_off;
    NTSTATUS status;

    /* Render packets in slots 0..1, capture in 2..3: the two directions never share an IOVA. */
    if (!Buffer->Va || AaRtIovaOffset(Dir, Index, Ctx->Machine->dma_window_bytes, &slot_off) ||
        Buffer->Bytes > AaRtSlotBytes(Ctx->Machine->dma_window_bytes))
        return STATUS_INVALID_PARAMETER;
    status = DartEnable(Ctx);
    if (!NT_SUCCESS(status))
        return status;
    iova = Ctx->Machine->dma.iova_base + slot_off;
    for (off = 0; off < Buffer->Bytes; off += AA_DART_PAGE) {
        ULONGLONG pte = AaDartPte((uint64_t)Buffer->Pa.QuadPart + off);
        if (!pte || AaDartL1Index(iova + off) != AaDartL1Index(Ctx->Machine->dma.iova_base))
            return STATUS_INVALID_PARAMETER;
        Ctx->Dart.L2[AaDartL2Index(iova + off)] = pte;
    }
    KeMemoryBarrier();
    if (AaDartPlanInvalidate(Ctx->Machine->dma.dart_stream, &plan))
        return STATUS_INTERNAL_ERROR;
    status = AaRunPlan(Ctx, &plan);
    if (!NT_SUCCESS(status))
        return status;
    Buffer->Iova = iova;
    Buffer->Mapped = TRUE;
    return STATUS_SUCCESS;
}

VOID AaDmaUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer)
{
    struct aa_plan plan;
    ULONGLONG off;

    if (!Buffer->Mapped)
        return;
    if (!Ctx->Dart.L2) {
        Buffer->Mapped = FALSE; /* tables already gone (ReleaseHardware): nothing to clear */
        Buffer->Iova = 0;
        return;
    }
    for (off = 0; off < Buffer->Bytes; off += AA_DART_PAGE)
        Ctx->Dart.L2[AaDartL2Index(Buffer->Iova + off)] = 0;
    KeMemoryBarrier();
    if (!AaDartPlanInvalidate(Ctx->Machine->dma.dart_stream, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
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

/* D0Entry: re-enable translation over the kept tables (no-op without tables). */
NTSTATUS AaDartResume(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    NTSTATUS status = Ctx->Dart.Raw ? DartEnable(Ctx) : STATUS_SUCCESS;
    ULONG d, i;

    /* After a ReleaseHardware/PrepareHardware cycle (rebalance) with a stream still
     * open the tables were freed: map every live packet again (same IOVA slots). */
    for (d = 0; d < AA_RT_DIRS && NT_SUCCESS(status); d++)
        for (i = 0; i < AA_RT_PACKETS && NT_SUCCESS(status); i++) {
            AA_RT_BUFFER *b = &Ctx->Strm[d].Packets[i];
            if (b->Va && !b->Mapped)
                status = AaDmaMap(Ctx, b, (enum aa_rt_dir)d, i);
        }
    return status;
}

/* ReleaseHardware only: translation off and the tables freed. */
VOID AaDartShutdown(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_plan plan;

    if (Ctx->Dart.StreamEnabled && Ctx->Mem[AA_MMIO_DART].Virtual &&
        !AaDartPlanStreamDisable(Ctx->Machine->dma.dart_stream, &plan))
        (VOID)AaRunPlan(Ctx, &plan);
    Ctx->Dart.StreamEnabled = FALSE;
    if (Ctx->Dart.Raw)
        MmFreeContiguousMemory(Ctx->Dart.Raw);
    RtlZeroMemory(&Ctx->Dart, sizeof(Ctx->Dart));
    {
        ULONG d, i;
        /* No table, no mapping: live packets are mapped again by AaDartResume. */
        for (d = 0; d < AA_RT_DIRS; d++)
            for (i = 0; i < AA_RT_PACKETS; i++) {
                Ctx->Strm[d].Packets[i].Mapped = FALSE;
                Ctx->Strm[d].Packets[i].Iova = 0;
            }
    }
}
