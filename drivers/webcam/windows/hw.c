/* AppleIsp hardware glue: MMIO windows, ISP DART, aisp_ops, IPC, IRQ. */
#include "appleisp.h"

#define AISP_WIN_COPROC 0u
#define AISP_WIN_DART0 2u
#define AISP_WIN_DART1 4u
#define AISP_WIN_DART2 6u
#define AISP_WIN_PMGR_PS 10u
static NTSTATUS PostBuffers(PAISP_DEVICE Dev, const struct aisp_buf_entry *e, ULONG n, ULONG batch);
static const ULONG DartWindow[AISP_DART_INSTANCES] = {AISP_WIN_DART0, AISP_WIN_DART1, AISP_WIN_DART2};

/* ------------------------------------------------------------ windows --- */
NTSTATUS AispHwMapWindows(PAISP_DEVICE Dev)
{
    for (ULONG i = 0; i < AISP_ACPI_WINDOW_COUNT; i++) {
        Dev->WindowVa[i] = MmMapIoSpaceEx(Dev->WindowPa[i], Dev->WindowSize[i],
                                          PAGE_READWRITE | PAGE_NOCACHE);
        if (Dev->WindowVa[i] == NULL) {
            AispHwUnmapWindows(Dev);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    return STATUS_SUCCESS;
}

VOID AispHwUnmapWindows(PAISP_DEVICE Dev)
{
    for (ULONG i = 0; i < AISP_ACPI_WINDOW_COUNT; i++) {
        if (Dev->WindowVa[i] != NULL)
            MmUnmapIoSpace((PVOID)Dev->WindowVa[i], Dev->WindowSize[i]);
        Dev->WindowVa[i] = NULL;
    }
}

static volatile ULONG *Reg(PAISP_DEVICE Dev, UINT64 IspOffset)
{
    static const struct aisp_mmio_window w[] = AISP_ACPI_WINDOWS;
    UINT64 off;
    int idx = aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, AISP_ISP_BASE_T8103, IspOffset, &off);
    /* The host test proves every register used is covered; a miss is a bug. */
    if (idx < 0 || Dev->WindowVa[idx] == NULL)
        KeBugCheckEx(DRIVER_VIOLATION, 0x15C0, (ULONG_PTR)IspOffset, 0, 0);
    return (volatile ULONG *)(Dev->WindowVa[idx] + off);
}

static uint32_t OpRead32(void *ctx, uint64_t off) { return READ_REGISTER_ULONG(Reg(ctx, off)); }
static void OpWrite32(void *ctx, uint64_t off, uint32_t v) { WRITE_REGISTER_ULONG(Reg(ctx, off), v); }

static volatile ULONG *PmgrReg(PAISP_DEVICE Dev, uint32_t PmgrOffset)
{
    /* Only the ISP-local states 0x4000..0x4060 are ours; parents belong to Mu. */
    if (PmgrOffset < AISP_PS_OFFSET(0) || PmgrOffset > AISP_PS_OFFSET(AISP_PS_COUNT - 1))
        KeBugCheckEx(DRIVER_VIOLATION, 0x15C1, PmgrOffset, 0, 0);
    return (volatile ULONG *)(Dev->WindowVa[AISP_WIN_PMGR_PS] + (PmgrOffset - 0x4000u));
}

static uint32_t OpPmgrRead32(void *ctx, uint32_t off) { return READ_REGISTER_ULONG(PmgrReg(ctx, off)); }
static void OpPmgrWrite32(void *ctx, uint32_t off, uint32_t v) { WRITE_REGISTER_ULONG(PmgrReg(ctx, off), v); }
static void OpBarrier(void *ctx) { UNREFERENCED_PARAMETER(ctx); KeMemoryBarrier(); }
static void OpStall(void *ctx, uint32_t us)
{
    UNREFERENCED_PARAMETER(ctx);
    LARGE_INTEGER t;
    t.QuadPart = -10ll * (LONGLONG)us;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/* --------------------------------------------------------------- DART --- */
static NTSTATUS AllocPage16k(SIZE_T Size, PVOID *Va, PVOID *Base, UINT64 *Pa)
{
    PHYSICAL_ADDRESS low = {0}, high, boundary = {0};
    high.QuadPart = (LONGLONG)AISP_GUEST_RAM_END - 1;
    /* Over-allocate one 16 KiB page and align: DART pages are 16 KiB. */
    PUCHAR p = MmAllocateContiguousMemorySpecifyCache(Size + AISP_PAGE, low, high, boundary, MmCached);
    if (p == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    UINT64 ipa = (UINT64)MmGetPhysicalAddress(p).QuadPart;
    UINT64 pad = (AISP_PAGE - (ipa & (AISP_PAGE - 1))) & (AISP_PAGE - 1);
    if (!aisp_dma_translate(ipa + pad, (Size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1), Pa)) {
        MmFreeContiguousMemory(p);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    RtlZeroMemory(p, Size + AISP_PAGE);
    *Va = p + pad;
    *Base = p;
    return STATUS_SUCCESS;
}

static VOID DartInvalidate(PAISP_DEVICE Dev)
{
    KeMemoryBarrier();
    for (ULONG i = 0; i < AISP_DART_INSTANCES; i++) {
        volatile UCHAR *d = Dev->WindowVa[DartWindow[i]];
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_STREAM_SELECT), 1u); /* stream 0 */
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_STREAM_COMMAND), AISP_DART_STREAM_CMD_INVAL);
        for (ULONG n = 0; n < 100; n++) {
            if (!(READ_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_STREAM_COMMAND)) &
                  AISP_DART_STREAM_CMD_BUSY))
                break;
            KeStallExecutionProcessor(1);
        }
    }
}

static NTSTATUS DartInit(PAISP_DEVICE Dev)
{
    if (Dev->L1Va == NULL) {
        PVOID base;
        NTSTATUS status = AllocPage16k(AISP_PAGE, &Dev->L1Va, &base, &Dev->L1Pa);
        if (!NT_SUCCESS(status))
            return status;
        UNREFERENCED_PARAMETER(base); /* tables live for the device lifetime (U8) */
    }
    /* Program TTBR0/TCR of stream 0 on all three instances (m1n1 isp_base.py
     * mirrors dart0's TTBR into dart1/2).  The remaining m1n1 DART tunables
     * and the DAPF filter need ADT data that is not yet published: DESIGN.md U6. */
    for (ULONG i = 0; i < AISP_DART_INSTANCES; i++) {
        volatile UCHAR *d = Dev->WindowVa[DartWindow[i]];
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_TTBR_OFF), aisp_dart_ttbr(Dev->L1Pa));
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_TCR_OFF), AISP_DART_TCR_TRANSLATE);
    }
    DartInvalidate(Dev);
    return STATUS_SUCCESS;
}

static NTSTATUS DartMap(PAISP_DEVICE Dev, UINT64 Iova, UINT64 Pa, UINT64 Size)
{
    if (!aisp_dart_iova_ok(Iova, Size))
        return STATUS_INVALID_PARAMETER;
    for (UINT64 o = 0; o < Size; o += AISP_PAGE) {
        UINT32 l1 = aisp_dart_l1_index(Iova + o), l2 = aisp_dart_l2_index(Iova + o);
        if (l1 >= AISP_MAX_L2)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (Dev->L2Va[l1] == NULL) {
            PVOID base;
            NTSTATUS status = AllocPage16k(AISP_PAGE, &Dev->L2Va[l1], &base, &Dev->L2Pa[l1]);
            if (!NT_SUCCESS(status))
                return status;
            ((volatile UINT64 *)Dev->L1Va)[l1] = aisp_dart_l1_entry(Dev->L2Pa[l1]);
        }
        volatile UINT64 *pte = &((volatile UINT64 *)Dev->L2Va[l1])[l2];
        if (*pte & AISP_DART_PTE_VALID)
            return STATUS_CONFLICTING_ADDRESSES;
        *pte = aisp_dart_pte(Pa + o);
    }
    DartInvalidate(Dev);
    return STATUS_SUCCESS;
}

static int OpMapNew(void *ctx, uint64_t iova, uint64_t size)
{
    PAISP_DEVICE Dev = ctx;
    if (Dev->RegionCount >= AISP_MAX_REGIONS)
        return -1;
    AISP_DMA_REGION *r = &Dev->Region[Dev->RegionCount];
    UINT64 pa;
    if (!NT_SUCCESS(AllocPage16k((SIZE_T)size, &r->Va, &r->AllocBase, &pa)))
        return -1;
    if (!NT_SUCCESS(DartMap(Dev, iova, pa, size))) {
        MmFreeContiguousMemory(r->AllocBase);
        return -1;
    }
    r->Iova = iova;
    r->Size = size;
    Dev->RegionCount++;
    return 0;
}

static PUCHAR IovaVa(PAISP_DEVICE Dev, UINT64 Iova, SIZE_T Len)
{
    for (ULONG i = 0; i < Dev->RegionCount; i++) {
        AISP_DMA_REGION *r = &Dev->Region[i];
        if (r->Va != NULL && Iova >= r->Iova && Iova + Len <= r->Iova + r->Size)
            return (PUCHAR)r->Va + (Iova - r->Iova);
    }
    return NULL; /* firmware text/data and unknown IOVAs are never CPU-accessed */
}

static int OpIoWrite(void *ctx, uint64_t iova, const void *data, size_t len)
{
    PUCHAR p = IovaVa(ctx, iova, len);
    if (p == NULL)
        return -1;
    RtlCopyMemory(p, data, len);
    return 0;
}

static int OpIoRead(void *ctx, uint64_t iova, void *data, size_t len)
{
    PUCHAR p = IovaVa(ctx, iova, len);
    if (p == NULL)
        return -1;
    RtlCopyMemory(data, p, len);
    return 0;
}

VOID AispHwInitOps(PAISP_DEVICE Dev)
{
    struct aisp_ops o = {OpRead32, OpWrite32, OpPmgrRead32, OpPmgrWrite32, OpIoWrite, OpIoRead,
                         OpMapNew, OpBarrier, OpStall, Dev};
    Dev->Ops = o;
}

/* --------------------------------------------------------- boot/stop --- */
NTSTATUS AispHwPowerUpAndBoot(PAISP_DEVICE Dev)
{
    NTSTATUS status;
    /* Parent domains (ps_rmx, ps_isp_sys) are raised by Mu _PS0 before D0. */
    if (aisp_power_on(&Dev->Ops) != AISP_OK)
        return STATUS_DEVICE_POWER_FAILURE;
    status = DartInit(Dev);
    if (!NT_SUCCESS(status))
        goto fail;
    for (ULONG i = 0; i < 2; i++) {
        UINT64 size = ((UINT64)Dev->Segment[i].size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
        if (!aisp_dma_segment_page(Dev->Segment[i].phys, size, Dev->Segment)) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto fail;
        }
        status = DartMap(Dev, Dev->Segment[i].iova, Dev->Segment[i].phys, size);
        if (!NT_SUCCESS(status))
            goto fail;
    }
    if (aisp_boot_firmware(&Dev->Ops, Dev->Segment, Dev->HeapTop, &Dev->Boot) != AISP_OK) {
        status = STATUS_DEVICE_NOT_READY;
        goto fail;
    }
    aisp_iova_init(&Dev->Dyn, Dev->Boot.plan.dyn_base, AISP_MAX_L2 * 0x2000000ull);
    return STATUS_SUCCESS;
fail:
    AispHwShutdown(Dev);
    return status;
}

VOID AispHwShutdown(PAISP_DEVICE Dev)
{
    if (Dev->Boot.phase == AISP_PHASE_OFF && Dev->RegionCount == 0)
        return;
    /* Halt the ASC first (no more DMA), then drop every translation before
     * the pages go back to Windows, then power the ISP-local domains off.
     * The DART stays reachable: it sits in ps_isp_sys, which Mu owns. */
    Dev->Ops.write32(Dev, AISP_REG_IRQ_ENABLE, 0);
    Dev->Ops.write32(Dev, AISP_REG_ASC_CONTROL, 0);
    for (ULONG i = 0; i < AISP_MAX_L2; i++)
        if (Dev->L2Va[i] != NULL)
            RtlZeroMemory(Dev->L2Va[i], AISP_PAGE);
    if (Dev->L1Va != NULL)
        DartInvalidate(Dev);
    aisp_shutdown(&Dev->Ops, &Dev->Boot);
    /* UNKNOWN U5: whether the iBoot data segment survives an ASC restart.
     * Until measured, a second boot in the same Windows session is refused
     * by the stage 2 pin (see pin.c), so DMA memory can be released here. */
    for (ULONG i = 0; i < Dev->RegionCount; i++) {
        if (Dev->Region[i].AllocBase != NULL)
            MmFreeContiguousMemory(Dev->Region[i].AllocBase);
    }
    RtlZeroMemory(Dev->Region, sizeof(Dev->Region));
    Dev->RegionCount = 0;
}

/* --------------------------------------------------------------- IPC ---- */
static BOOLEAN ReadSlot(PAISP_DEVICE Dev, const struct aisp_ring *r, ULONG idx, struct aisp_msg *m)
{
    UCHAR b[AISP_MSG_SIZE];
    if (OpIoRead(Dev, aisp_ring_slot_iova(r, idx), b, sizeof(b)))
        return FALSE;
    aisp_msg_unpack(b, m);
    return TRUE;
}

static VOID WriteSlotAndRing(PAISP_DEVICE Dev, struct aisp_ring *r, const struct aisp_msg *m)
{
    UCHAR b[AISP_MSG_SIZE];
    aisp_msg_pack(m, b);
    (void)OpIoWrite(Dev, aisp_ring_slot_iova(r, r->cursor), b, sizeof(b));
    KeMemoryBarrier();
    OpWrite32(Dev, AISP_REG_IRQ_DOORBELL, aisp_ring_doorbell(r));
}

static VOID ServiceSharedMalloc(PAISP_DEVICE Dev)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_SHAREDMALLOC];
    struct aisp_msg req, rsp;
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        struct aisp_sm_request sm;
        if (aisp_sm_decode(&req, &sm) != AISP_OK)
            break;
        if (!sm.is_free) {
            UINT64 iova;
            if (aisp_iova_alloc(&Dev->Dyn, sm.size, 0, &iova) != AISP_OK ||
                OpMapNew(Dev, iova, (sm.size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1)))
                break; /* firmware sees no reply; command timeout follows */
            aisp_sm_malloc_reply(iova, Dev->RegionCount, &rsp);
        } else {
            /* Pages stay mapped until shutdown (no reuse while the ASC may
             * still hold the IOVA); only the reply is sent. */
            aisp_sm_free_reply(sm.iova, &rsp);
        }
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
}

NTSTATUS AispHwSendCommand(PAISP_DEVICE Dev, const struct aisp_cmd *Cmd)
{
    struct aisp_ring *io = &Dev->Boot.chans.ring[AISP_CHAN_IO];
    struct aisp_msg req, slot;
    UCHAR zero[AISP_CMD_SCRATCH] = {0};
    NTSTATUS status = STATUS_IO_TIMEOUT;

    if (Dev->Boot.phase != AISP_PHASE_READY)
        return STATUS_DEVICE_NOT_READY;
    ExAcquireFastMutex(&Dev->CommandLock);
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, zero, sizeof(zero));
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, Cmd->buf, Cmd->len);
    aisp_cmd_request(Cmd, Dev->Boot.plan.cmd_iova, &req);
    WriteSlotAndRing(Dev, io, &req);
    for (ULONG n = 0; n < 1000; n++) { /* 1 s, m1n1 has no bound at all */
        if (ReadSlot(Dev, io, io->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        ServiceSharedMalloc(Dev);
        OpStall(Dev, 1000);
    }
    OpWrite32(Dev, AISP_REG_IRQ_ACK, OpRead32(Dev, AISP_REG_IRQ_INTERRUPT));
    aisp_ring_advance(io);
    ExReleaseFastMutex(&Dev->CommandLock);
    return status;
}

/* --------------------------------------------------------------- IRQ ---- */
BOOLEAN AispIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    PAISP_DEVICE Dev = Context;
    UNREFERENCED_PARAMETER(Interrupt);
    if (Dev->Boot.phase != AISP_PHASE_READY)
        return FALSE;
    ULONG pending = OpRead32(Dev, AISP_REG_IRQ_INTERRUPT);
    if (pending == 0)
        return FALSE;
    OpWrite32(Dev, AISP_REG_IRQ_ACK, pending); /* m1n1: ACK <- INTERRUPT */
    KeInsertQueueDpc(&Dev->Dpc, NULL, NULL);
    return TRUE;
}

VOID AispDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    AispHwServiceRings(Context);
}

VOID AispHwServiceRings(PAISP_DEVICE Dev)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_BUF_T2H];
    struct aisp_msg req, rsp;
    KIRQL irql;
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        UCHAR meta[AISP_FRAME_META_SIZE];
        struct aisp_frame_meta f;
        /* Privacy: outside STREAMING the frame is returned unread.  The lock
         * also serialises the staging copy against AispCopyReadyFrame. */
        KeAcquireSpinLock(&Dev->StreamLock, &irql);
        if (aisp_stream_may_deliver(Dev->Stream) && OpIoRead(Dev, req.arg[0], meta, sizeof(meta)) == 0 &&
            aisp_frame_decode(&req, meta, sizeof(meta), &f) == AISP_OK) {
            /* Copy before replying: the reply hands the buffer back. */
            for (LONG i = 0; i < (LONG)AISP_RING_FRAMES; i++) {
                if (Dev->FrameLumaIova[i] != f.luma_iova || Dev->FrameCbcrIova[i] != f.cbcr_iova)
                    continue;
                LONG w = Dev->StagingWrite;
                RtlCopyMemory(Dev->Staging[w], Dev->FrameLumaVa[i], aisp_nv12_luma_size(AISP_WIDTH, AISP_HEIGHT));
                RtlCopyMemory(Dev->Staging[w] + aisp_nv12_luma_size(AISP_WIDTH, AISP_HEIGHT), Dev->FrameCbcrVa[i],
                              aisp_nv12_chroma_size(AISP_WIDTH, AISP_HEIGHT));
                Dev->ReadyFrame = w;
                Dev->StagingWrite = w ^ 1;
            }
        } else {
            Dev->FramesDropped++;
        }
        KeReleaseSpinLock(&Dev->StreamLock, irql);
        aisp_frame_reply(&req, &rsp);
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
    if (Dev->Pin != NULL && Dev->ReadyFrame >= 0)
        KsPinAttemptProcessing(Dev->Pin, TRUE);
    /* m1n1's working loop re-posts the NV12 and metadata pools after every
     * returned frame; posting needs PASSIVE_LEVEL (command lock, polling). */
    if (aisp_stream_may_deliver(Dev->Stream) && InterlockedCompareExchange(&Dev->RepostQueued, 1, 0) == 0)
        IoQueueWorkItem(Dev->RepostWork, AispRepostWork, DelayedWorkQueue, Dev);
}

VOID AispRepostWork(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAISP_DEVICE Dev = Context;
    UNREFERENCED_PARAMETER(DeviceObject);
    InterlockedExchange(&Dev->RepostQueued, 0);
    if (!aisp_stream_may_deliver(Dev->Stream))
        return;
    (void)PostBuffers(Dev, Dev->YuvPool, 10, AISP_RING_FRAMES);
    (void)PostBuffers(Dev, Dev->MetaPool, 10, AISP_RING_FRAMES);
}

/* ------------------------------------------------------------ stream ---- */
static NTSTATUS PostBuffers(PAISP_DEVICE Dev, const struct aisp_buf_entry *e, ULONG n, ULONG batch)
{
    UCHAR raw[AISP_BUFX_HEADER_SIZE + AISP_BUFX_MAX_ENTRIES * AISP_BUFX_ENTRY_SIZE];
    size_t len;
    struct aisp_msg req, slot;
    struct aisp_ring *h2t = &Dev->Boot.chans.ring[AISP_CHAN_BUF_H2T];
    if (aisp_bufx_pack(e, n, batch, raw, sizeof(raw), &len) != AISP_OK)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&Dev->CommandLock);
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, raw, len);
    aisp_bufx_request(Dev->Boot.plan.cmd_iova, &req);
    WriteSlotAndRing(Dev, h2t, &req);
    NTSTATUS status = STATUS_IO_TIMEOUT;
    for (ULONG k = 0; k < 1000; k++) {
        if (ReadSlot(Dev, h2t, h2t->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        ServiceSharedMalloc(Dev);
        OpStall(Dev, 1000);
    }
    aisp_ring_advance(h2t);
    ExReleaseFastMutex(&Dev->CommandLock);
    return status;
}

static NTSTATUS AllocBuffer(PAISP_DEVICE Dev, UINT64 Size, UINT64 *Iova, PVOID *Va)
{
    Size = (Size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
    if (aisp_iova_alloc(&Dev->Dyn, Size, 0, Iova) != AISP_OK || OpMapNew(Dev, *Iova, Size))
        return STATUS_INSUFFICIENT_RESOURCES;
    *Va = IovaVa(Dev, *Iova, (SIZE_T)Size);
    return STATUS_SUCCESS;
}

NTSTATUS AispHwStartStream(PAISP_DEVICE Dev)
{
    struct aisp_stream_cfg cfg = {0};
    struct aisp_cmd plan[AISP_PLAN_MAX], start;
    uint32_t n;
    struct aisp_buf_entry *meta = Dev->MetaPool, *yuv = Dev->YuvPool;
    PVOID va;
    NTSTATUS status;
    KIRQL irql;

#ifndef AISP_ALLOW_REBOOT
#define AISP_ALLOW_REBOOT 0 /* until U5 (data segment after ASC restart) is measured */
#endif
    if (Dev->FirmwareBoots >= 1 && !AISP_ALLOW_REBOOT)
        return STATUS_DEVICE_NOT_READY;
    for (ULONG i = 0; i < 2; i++) {
        if (Dev->Staging[i] == NULL)
            Dev->Staging[i] = ExAllocatePool2(POOL_FLAG_NON_PAGED, AISP_FRAME_BYTES, AISP_POOL_TAG);
        if (Dev->Staging[i] == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    Dev->FirmwareBoots++;
    status = AispHwPowerUpAndBoot(Dev);
    if (!NT_SUCCESS(status))
        return status;
    cfg.chan = 0;
    cfg.temporal_filter = false;
    cfg.preset = aisp_preset_imx248(0);
    cfg.fps_num = AISP_FPS;
    cfg.fps_den = 1;
    aisp_soc_addrs_t8103(&cfg.soc);
    if (aisp_plan_stream_start(&cfg, plan, AISP_PLAN_MAX, &n) != AISP_OK)
        return STATUS_INVALID_PARAMETER;
    for (uint32_t i = 0; i < n; i++) {
        status = AispHwSendCommand(Dev, &plan[i]);
        if (!NT_SUCCESS(status))
            goto fail;
    }
    /* Pools exactly as m1n1 isp_vid.py: 10 metadata buffers; NV12 frames
     * plus pool-2 fillers up to 10 entries. */
    for (ULONG i = 0; i < 10; i++) {
        status = AllocBuffer(Dev, AISP_META_BUF_SIZE, &meta[i].iova0, &va);
        if (!NT_SUCCESS(status))
            goto fail;
        meta[i].iova1 = 0, meta[i].planes = 1, meta[i].pool = AISP_POOL_META, meta[i].tag = i + 1;
        Dev->MetaIova[i] = meta[i].iova0;
    }
    for (ULONG i = 0; i < 10; i++) {
        if (i < AISP_RING_FRAMES) {
            status = AllocBuffer(Dev, aisp_nv12_luma_size(AISP_WIDTH, AISP_HEIGHT), &yuv[i].iova0,
                                 &Dev->FrameLumaVa[i]);
            if (NT_SUCCESS(status))
                status = AllocBuffer(Dev, aisp_nv12_chroma_size(AISP_WIDTH, AISP_HEIGHT), &yuv[i].iova1,
                                     &Dev->FrameCbcrVa[i]);
            yuv[i].planes = 2, yuv[i].pool = AISP_POOL_YUV;
            Dev->FrameLumaIova[i] = yuv[i].iova0;
            Dev->FrameCbcrIova[i] = yuv[i].iova1;
        } else {
            status = AllocBuffer(Dev, AISP_UNK2_BUF_SIZE, &yuv[i].iova0, &va);
            yuv[i].iova1 = 0, yuv[i].planes = 1, yuv[i].pool = AISP_POOL_UNK2;
        }
        if (!NT_SUCCESS(status))
            goto fail;
        yuv[i].tag = 0x100 + i;
    }
    status = PostBuffers(Dev, meta, 10, AISP_RING_FRAMES);
    if (!NT_SUCCESS(status))
        goto fail;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CONFIGURE, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    aisp_cmd_ch_start(0, &start);
    status = AispHwSendCommand(Dev, &start);
    if (!NT_SUCCESS(status))
        goto fail;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CH_START_ACK, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return PostBuffers(Dev, yuv, 10, AISP_RING_FRAMES);
fail:
    AispHwStopStream(Dev);
    AispHwShutdown(Dev);
    return status;
}

VOID AispHwStopStream(PAISP_DEVICE Dev)
{
    struct aisp_cmd stop[3];
    uint32_t n;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    BOOLEAN active = Dev->Stream == AISP_STREAM_STREAMING || Dev->Stream == AISP_STREAM_CONFIGURED;
    if (active)
        (void)aisp_stream_next(Dev->Stream, AISP_EV_STOP, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    if (!active)
        return;
    if (aisp_plan_stream_stop(0, stop, 3, &n) == AISP_OK)
        for (uint32_t i = 0; i < n; i++)
            (void)AispHwSendCommand(Dev, &stop[i]);
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CH_STOP_ACK, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    Dev->ReadyFrame = -1;
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    AispHwShutdown(Dev);
}
