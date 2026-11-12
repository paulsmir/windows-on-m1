/* AppleIsp hardware glue: MMIO windows, ISP DART, aisp_ops, IPC, IRQ. */
#include "appleisp.h"

#define AISP_WIN_COPROC 0u
#define AISP_WIN_DART0 2u
#define AISP_WIN_DART1 4u
#define AISP_WIN_DART2 6u
#define AISP_WIN_PMGR_PS 10u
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
    /* Stream 0 on all three instances shares one table (Asahi: three iommus,
     * one domain).  Same steps as m1n1 src/dart.c dart_init for t8020:
     * refuse a locked DART, enable stream 0, TTBR0 = L1, TTBR1..3 invalid,
     * TCR = translate.  The DAPF is programmed by m1n1 before guest entry
     * (dapf_init "/arm-io/dart-isp", DESIGN.md U6), never by this driver. */
    for (ULONG i = 0; i < AISP_DART_INSTANCES; i++) {
        volatile UCHAR *d = Dev->WindowVa[DartWindow[i]];
        if (READ_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_CONFIG)) & AISP_DART_CONFIG_LOCK)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_ENABLED_STREAMS),
                             READ_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_ENABLED_STREAMS)) | 1u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_TTBR_OFF), aisp_dart_ttbr(Dev->L1Pa));
        for (ULONG t = 1; t < 4; t++)
            WRITE_REGISTER_ULONG((volatile ULONG *)(d + AISP_DART_TTBR_OFF + 4 * t), 0);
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

/* --------------------------------------------------------------- IPC ---- */
static BOOLEAN ReadSlot(PAISP_DEVICE Dev, const struct aisp_ring *r, ULONG idx, struct aisp_msg *m)
{
    UCHAR b[AISP_MSG_SIZE];
    if (OpIoRead(Dev, aisp_ring_slot_iova(r, idx), b, sizeof(b)))
        return FALSE;
    aisp_msg_unpack(b, m);
    return TRUE;
}

/* arg1..7 first, arg0 (the validity word) last (Asahi chan_write_msg_index). */
static VOID WriteSlotAndRing(PAISP_DEVICE Dev, struct aisp_ring *r, const struct aisp_msg *m)
{
    UCHAR b[AISP_MSG_SIZE];
    UINT64 slot = aisp_ring_slot_iova(r, r->cursor);
    aisp_msg_pack(m, b);
    (void)OpIoWrite(Dev, slot + 8, b + 8, AISP_MSG_SIZE - 8);
    KeMemoryBarrier();
    (void)OpIoWrite(Dev, slot, b, 8);
    KeMemoryBarrier();
    OpWrite32(Dev, AISP_REG_IRQ_DOORBELL, aisp_ring_doorbell(r));
}

/* TERMINAL: firmware log lines; acknowledged without reading them. */
static VOID ServiceTerminal(PAISP_DEVICE Dev)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_TERMINAL];
    struct aisp_msg req, rsp;
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        aisp_tm_reply(&rsp);
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
}

/* SHAREDMALLOC needs contiguous allocations: PASSIVE_LEVEL only. */
static VOID ServiceSharedMalloc(PAISP_DEVICE Dev)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_SHAREDMALLOC];
    struct aisp_msg req, rsp;
    PAGED_CODE();
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        struct aisp_sm_request sm;
        if (aisp_sm_decode(&req, &sm) != AISP_OK)
            break;
        if (!sm.is_free) {
            UINT64 iova, size = (sm.size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
            if (aisp_iova_alloc(&Dev->Dyn, size, 0, &iova) != AISP_OK || OpMapNew(Dev, iova, size))
                break; /* no reply: the waiting command times out and fails closed */
            aisp_sm_malloc_reply(iova, 0, &rsp);
        } else {
            /* Asahi: the firmware keeps using "freed" surfaces; they stay
             * mapped until shutdown.  Only the reply is sent. */
            aisp_sm_free_reply(sm.iova, &rsp);
        }
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
}

/* Send one command and wait for its acknowledgement (3 s, Asahi
 * CISP_TIMEOUT), servicing SHAREDMALLOC and TERMINAL meanwhile.  For "out"
 * commands the reply overwrites Cmd->buf. */
NTSTATUS AispHwSendCommand(PAISP_DEVICE Dev, struct aisp_cmd *Cmd)
{
    struct aisp_ring *io = &Dev->Boot.chans.ring[AISP_CHAN_IO];
    struct aisp_msg req, slot;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    if (Dev->Boot.phase != AISP_PHASE_READY)
        return STATUS_DEVICE_NOT_READY;
    ExAcquireFastMutex(&Dev->CommandLock);
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, Cmd->buf, Cmd->len);
    aisp_cmd_request(Cmd, Dev->Boot.plan.cmd_iova, &req);
    WriteSlotAndRing(Dev, io, &req);
    for (ULONG us = 0; us < AISP_CMD_TIMEOUT_US; us += 1000) {
        KeMemoryBarrier();
        if (ReadSlot(Dev, io, io->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        ServiceSharedMalloc(Dev);
        ServiceTerminal(Dev);
        OpStall(Dev, 1000);
    }
    if (NT_SUCCESS(status)) {
        aisp_ring_advance(io); /* Asahi advances only on success */
        if (Cmd->outsize != 0)
            (void)OpIoRead(Dev, Dev->Boot.plan.cmd_iova, Cmd->buf, Cmd->outsize);
    }
    ExReleaseFastMutex(&Dev->CommandLock);
    return status;
}

/* --------------------------------------------------------- boot/stop --- */
static VOID ReleaseDma(PAISP_DEVICE Dev)
{
    for (ULONG i = 0; i < Dev->RegionCount; i++)
        if (Dev->Region[i].AllocBase != NULL)
            MmFreeContiguousMemory(Dev->Region[i].AllocBase);
    RtlZeroMemory(Dev->Region, sizeof(Dev->Region));
    Dev->RegionCount = 0;
    RtlZeroMemory(Dev->Meta, sizeof(Dev->Meta));
    RtlZeroMemory(Dev->Frame, sizeof(Dev->Frame));
    Dev->DataVa = NULL;
    Dev->DataIova = 0;
}

static NTSTATUS AllocSurface(PAISP_DEVICE Dev, UINT64 Size, UINT64 *Iova, PUCHAR *Va)
{
    Size = (Size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
    if (aisp_iova_alloc(&Dev->Dyn, Size, 0, Iova) != AISP_OK || OpMapNew(Dev, *Iova, Size))
        return STATUS_INSUFFICIENT_RESOURCES;
    *Va = IovaVa(Dev, *Iova, (SIZE_T)Size);
    return STATUS_SUCCESS;
}

static NTSTATUS SendPlan(PAISP_DEVICE Dev, struct aisp_cmd *Cmds, uint32_t Count)
{
    for (uint32_t i = 0; i < Count; i++) {
        NTSTATUS status = AispHwSendCommand(Dev, &Cmds[i]);
        if (!NT_SUCCESS(status))
            return status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AispHwPowerUpAndBoot(PAISP_DEVICE Dev)
{
    NTSTATUS status;
    struct aisp_soc_addrs soc;
    struct aisp_cmd plan[AISP_PLAN_MAX];
    uint32_t n;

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
    if (aisp_boot_firmware(&Dev->Ops, Dev->Segment, Dev->HeapTop, AISP_PLATFORM_ID_J313, &Dev->Boot) !=
        AISP_OK) {
        status = STATUS_DEVICE_NOT_READY;
        goto fail;
    }
    Dev->FirmwareBoots++;
    aisp_iova_init(&Dev->Dyn, Dev->Boot.plan.dyn_base, AISP_MAX_L2 * 0x2000000ull);
    aisp_soc_addrs_t8103(&soc);
    if (aisp_plan_session_start(&soc, plan, AISP_PLAN_MAX, &n) != AISP_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto fail;
    }
    status = SendPlan(Dev, plan, n);
    if (NT_SUCCESS(status))
        return STATUS_SUCCESS;
fail:
    AispHwShutdown(Dev);
    return status;
}

VOID AispHwShutdown(PAISP_DEVICE Dev)
{
    if (Dev->Boot.phase == AISP_PHASE_OFF && Dev->RegionCount == 0)
        return;
    if (Dev->Boot.phase == AISP_PHASE_READY) {
        /* Asahi isp_stop_command_processor: GPIO0 kick, SUSPEND, wait GPIO0
         * magic.  A failure here still continues to the hard halt. */
        struct aisp_cmd suspend;
        OpWrite32(Dev, AISP_REG_GPIO(0), AISP_SUSPEND_KICK);
        if (aisp_cmd_suspend(&suspend) == AISP_OK && NT_SUCCESS(AispHwSendCommand(Dev, &suspend)))
            (void)aisp_wait_suspended(&Dev->Ops);
    }
    /* Halt the ASC (no more DMA), drop every translation before the pages go
     * back to Windows, then power the ISP-local domains off.  The DART stays
     * reachable: it sits in ps_isp_sys, which Mu owns. */
    Dev->Ops.write32(Dev, AISP_REG_IRQ_ENABLE, 0);
    Dev->Ops.write32(Dev, AISP_REG_ASC_CONTROL, 0);
    for (ULONG i = 0; i < AISP_MAX_L2; i++)
        if (Dev->L2Va[i] != NULL)
            RtlZeroMemory(Dev->L2Va[i], AISP_PAGE);
    if (Dev->L1Va != NULL)
        DartInvalidate(Dev);
    aisp_shutdown(&Dev->Ops, &Dev->Boot);
    ReleaseDma(Dev);
}

/* Stage 1 checkpoint (Asahi apple_isp_detect_camera). */
NTSTATUS AispHwDetect(PAISP_DEVICE Dev)
{
    struct aisp_cmd c, stop[2];
    struct aisp_config_info cfg;
    uint32_t n;
    NTSTATUS status = AispHwPowerUpAndBoot(Dev);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (aisp_cmd_config_get(&c) == AISP_OK && NT_SUCCESS(AispHwSendCommand(Dev, &c)) &&
        aisp_config_decode(c.buf, c.outsize, &cfg) == AISP_OK && aisp_cmd_ch_info_get(0, &c) == AISP_OK &&
        NT_SUCCESS(AispHwSendCommand(Dev, &c)) && aisp_ch_info_decode(c.buf, c.outsize, &Dev->Sensor) == AISP_OK &&
        Dev->Sensor.version == 0x248)
        status = STATUS_SUCCESS;
    if (aisp_plan_capture_stop(0, stop, 2, &n) == AISP_OK)
        (void)SendPlan(Dev, stop, n);
    AispHwShutdown(Dev);
    return status;
}

/* ------------------------------------------------------------- setfile ---- */
/* Optional calibration (Asahi isp_ch_load_setfile): the user's own file,
 * extracted from their macOS, installed under AISP_SETFILE_PATH.  Missing or
 * malformed -> stream uncalibrated, exactly like Asahi. */
static VOID LoadSetfile(PAISP_DEVICE Dev)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(AISP_SETFILE_PATH);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    uint32_t size;
    Dev->SetfileSize = 0;
    if (Dev->DataVa == NULL)
        return;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)))
        return;
    if (NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &iosb, Dev->DataVa, AISP_DATA_SURFACE_SIZE, NULL, NULL)) &&
        aisp_setfile_check(Dev->DataVa, iosb.Information, &size) == AISP_OK)
        Dev->SetfileSize = size;
    ZwClose(h);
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
    OpWrite32(Dev, AISP_REG_IRQ_ACK, pending); /* Asahi apple_isp_isr */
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

/* BUF_T2H at DISPATCH_LEVEL: copy rendered frames, release returned
 * buffers, acknowledge; SHAREDMALLOC and resubmission run in the work item. */
VOID AispHwServiceRings(PAISP_DEVICE Dev)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_BUF_T2H];
    struct aisp_msg req, rsp;
    struct aisp_buf_entry ret[AISP_BUFX_MAX_ENTRIES];
    UCHAR list[AISP_BUFX_HEADER_SIZE + AISP_BUFX_MAX_ENTRIES * AISP_BUFX_ENTRY_SIZE];
    KIRQL irql;

    ServiceTerminal(Dev);
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        uint32_t count = 0;
        bool rendered = false;
        SIZE_T len = (SIZE_T)min(req.arg[1], (UINT64)sizeof(list));
        BOOLEAN ok = OpIoRead(Dev, req.arg[0], list, len) == 0 &&
                     aisp_bufx_decode(&req, list, len, ret, AISP_BUFX_MAX_ENTRIES, &count, &rendered) == AISP_OK;
        KeAcquireSpinLock(&Dev->StreamLock, &irql);
        for (uint32_t k = 0; ok && k < count; k++) {
            if (ret[k].pool == AISP_POOL_META) {
                for (ULONG m = 0; m < AISP_MAX_BUFFERS; m++)
                    if ((UINT32)Dev->Meta[m].Iova == (UINT32)ret[k].iova[0])
                        Dev->Meta[m].Submitted = FALSE;
                continue;
            }
            for (ULONG f = 0; f < AISP_RING_FRAMES; f++) {
                if ((UINT32)Dev->Frame[f].Iova != (UINT32)ret[k].iova[0])
                    continue;
                /* Privacy: pixels are read only while STREAMING and only
                 * for buffers the firmware marks rendered. */
                if (rendered && aisp_stream_may_deliver(Dev->Stream)) {
                    LONG w = Dev->StagingWrite;
                    RtlCopyMemory(Dev->Staging[w], Dev->Frame[f].Va, AISP_FRAME_BYTES);
                    Dev->ReadyFrame = w;
                    Dev->StagingWrite = w ^ 1;
                } else {
                    Dev->FramesDropped++;
                }
                Dev->Frame[f].Submitted = FALSE;
            }
        }
        KeReleaseSpinLock(&Dev->StreamLock, irql);
        aisp_bufx_reply(&req, &rsp);
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
    if (Dev->Pin != NULL && Dev->ReadyFrame >= 0)
        KsPinAttemptProcessing(Dev->Pin, TRUE);
    if (InterlockedCompareExchange(&Dev->ServiceQueued, 1, 0) == 0)
        IoQueueWorkItem(Dev->ServiceWork, AispServiceWork, DelayedWorkQueue, Dev);
}

/* ------------------------------------------------------------ stream ---- */
/* Asahi isp_submit_buffers: every meta surface not with the firmware plus
 * every free frame, one list, BUF_H2T, 1.5 s timeout. */
static NTSTATUS SubmitBuffers(PAISP_DEVICE Dev)
{
    struct aisp_buf_entry e[AISP_BUFX_MAX_ENTRIES];
    UCHAR raw[AISP_BUFX_HEADER_SIZE + AISP_BUFX_MAX_ENTRIES * AISP_BUFX_ENTRY_SIZE];
    uint32_t n = 0;
    size_t len;
    struct aisp_msg req, slot;
    struct aisp_ring *h2t = &Dev->Boot.chans.ring[AISP_CHAN_BUF_H2T];
    KIRQL irql;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    RtlZeroMemory(e, sizeof(e));
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    for (ULONG m = 0; m < AISP_MAX_BUFFERS; m++) {
        if (Dev->Meta[m].Submitted || Dev->Meta[m].Iova == 0)
            continue;
        e[n].iova[0] = Dev->Meta[m].Iova, e[n].planes = 1, e[n].pool = AISP_POOL_META;
        Dev->Meta[m].Submitted = TRUE;
        n++;
    }
    for (ULONG f = 0; f < AISP_RING_FRAMES && aisp_stream_may_deliver(Dev->Stream); f++) {
        if (Dev->Frame[f].Submitted || Dev->Frame[f].Iova == 0)
            continue;
        e[n].iova[0] = Dev->Frame[f].Iova;
        e[n].iova[1] = Dev->Frame[f].Iova + aisp_nv12_luma_size(AISP_WIDTH, AISP_HEIGHT);
        e[n].planes = 2, e[n].pool = AISP_POOL_RENDERED;
        Dev->Frame[f].Submitted = TRUE;
        n++;
    }
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    if (n == 0)
        return STATUS_SUCCESS;
    if (aisp_bufx_pack(e, n, raw, sizeof(raw), &len) != AISP_OK)
        return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&Dev->CommandLock);
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, raw, len);
    aisp_bufx_request(Dev->Boot.plan.cmd_iova, len, &req);
    WriteSlotAndRing(Dev, h2t, &req);
    for (ULONG us = 0; us < AISP_BUF_TIMEOUT_US; us += 1000) {
        if (ReadSlot(Dev, h2t, h2t->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        ServiceSharedMalloc(Dev);
        OpStall(Dev, 1000);
    }
    if (NT_SUCCESS(status))
        aisp_ring_advance(h2t);
    ExReleaseFastMutex(&Dev->CommandLock);
    if (!NT_SUCCESS(status)) {
        /* Asahi: on failure the buffers count as not submitted. */
        KeAcquireSpinLock(&Dev->StreamLock, &irql);
        for (uint32_t k = 0; k < n; k++) {
            for (ULONG m = 0; m < AISP_MAX_BUFFERS; m++)
                if (Dev->Meta[m].Iova == e[k].iova[0])
                    Dev->Meta[m].Submitted = FALSE;
            for (ULONG f = 0; f < AISP_RING_FRAMES; f++)
                if (Dev->Frame[f].Iova == e[k].iova[0])
                    Dev->Frame[f].Submitted = FALSE;
        }
        KeReleaseSpinLock(&Dev->StreamLock, irql);
    }
    return status;
}

VOID AispServiceWork(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAISP_DEVICE Dev = Context;
    UNREFERENCED_PARAMETER(DeviceObject);
    InterlockedExchange(&Dev->ServiceQueued, 0);
    if (Dev->Boot.phase != AISP_PHASE_READY)
        return;
    ServiceSharedMalloc(Dev);
    if (aisp_stream_may_deliver(Dev->Stream))
        (void)SubmitBuffers(Dev);
}

NTSTATUS AispHwStartStream(PAISP_DEVICE Dev)
{
    struct aisp_stream_cfg cfg = {0};
    struct aisp_cmd plan[AISP_PLAN_MAX], start;
    uint32_t n;
    NTSTATUS status;
    KIRQL irql;

    for (ULONG i = 0; i < 2; i++) {
        if (Dev->Staging[i] == NULL)
            Dev->Staging[i] = ExAllocatePool2(POOL_FLAG_NON_PAGED, AISP_FRAME_BYTES, AISP_POOL_TAG);
        if (Dev->Staging[i] == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* Asahi boots the firmware for every stream (apple_isp_start_camera). */
    status = AispHwPowerUpAndBoot(Dev);
    if (!NT_SUCCESS(status))
        return status;
    status = AllocSurface(Dev, AISP_DATA_SURFACE_SIZE, &Dev->DataIova, &Dev->DataVa);
    for (ULONG m = 0; NT_SUCCESS(status) && m < AISP_MAX_BUFFERS; m++)
        status = AllocSurface(Dev, AISP_META_BUF_SIZE, &Dev->Meta[m].Iova, &Dev->Meta[m].Va);
    for (ULONG f = 0; NT_SUCCESS(status) && f < AISP_RING_FRAMES; f++)
        status = AllocSurface(Dev, AISP_FRAME_BYTES, &Dev->Frame[f].Iova, &Dev->Frame[f].Va);
    if (!NT_SUCCESS(status))
        goto fail;
    LoadSetfile(Dev);

    cfg.chan = 0;
    cfg.temporal_filter = 0;
    cfg.preset = aisp_preset_imx248(0);
    cfg.fps_max_q8 = AISP_FPS_MAX_Q8;
    cfg.fps_min_q8 = AISP_FPS_MIN_Q8;
    cfg.fw = Dev->OsFirmware;
    cfg.setfile_iova = Dev->SetfileSize ? Dev->DataIova : 0;
    cfg.setfile_size = Dev->SetfileSize;
    if (aisp_plan_capture(&cfg, plan, AISP_PLAN_MAX, &n) != AISP_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto fail;
    }
    status = SendPlan(Dev, plan, n);
    if (!NT_SUCCESS(status))
        goto fail;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CONFIGURE, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    status = SubmitBuffers(Dev); /* metadata only: frames wait for STREAMING */
    if (!NT_SUCCESS(status))
        goto fail;
    aisp_cmd_ch_start(0, &start);
    status = AispHwSendCommand(Dev, &start);
    if (!NT_SUCCESS(status))
        goto fail;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CH_START_ACK, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return SubmitBuffers(Dev);
fail:
    AispHwStopStream(Dev);
    AispHwShutdown(Dev);
    return status;
}

VOID AispHwStopStream(PAISP_DEVICE Dev)
{
    struct aisp_cmd stop[2];
    uint32_t n;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    BOOLEAN active = Dev->Stream == AISP_STREAM_STREAMING || Dev->Stream == AISP_STREAM_CONFIGURED;
    if (active)
        (void)aisp_stream_next(Dev->Stream, AISP_EV_STOP, &Dev->Stream);
    Dev->ReadyFrame = -1;
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    if (!active)
        return;
    if (aisp_plan_capture_stop(0, stop, 2, &n) == AISP_OK)
        (void)SendPlan(Dev, stop, n);
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CH_STOP_ACK, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    AispHwShutdown(Dev); /* suspend + power down (Asahi apple_isp_stop_camera) */
}
