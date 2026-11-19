/* AppleIsp hardware glue: MMIO windows, ISP DART, aisp_ops, IPC, IRQ. */
#include "appleisp.h"

#include <ntstrsafe.h>

/* _CRS role order (tools/generate_isp_contract.py): window 0 = coproc,
 * windows 1..dart_count = DART instances, then the power-states window. */
#define WIN_COPROC 0u
#define WIN_DART(i) (1u + (i))
#define WIN_PS(dev) (1u + (dev)->Soc->dart_count)

/* ------------------------------------------------------------ windows --- */
NTSTATUS AispHwMapWindows(PAISP_DEVICE Dev)
{
    for (ULONG i = 0; i < Dev->WindowCount; i++) {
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
    for (ULONG i = 0; i < Dev->WindowCount; i++) {
        if (Dev->WindowVa[i] != NULL)
            MmUnmapIoSpace((PVOID)Dev->WindowVa[i], Dev->WindowSize[i]);
        Dev->WindowVa[i] = NULL;
    }
}

static int Resolve(PAISP_DEVICE Dev, UINT64 IspOffset, UINT64 *Off)
{
    struct aisp_mmio_window w[AISP_MAX_WINDOWS];
    for (ULONG i = 0; i < Dev->WindowCount; i++)
        w[i].base = (UINT64)Dev->WindowPa[i].QuadPart, w[i].size = Dev->WindowSize[i];
    return aisp_mmio_resolve(w, Dev->WindowCount, (UINT64)Dev->WindowPa[WIN_COPROC].QuadPart, IspOffset, Off);
}

/* StartDevice gate: every coproc-relative register of the SoC table must be
 * covered by a declared window (a new machine with a missing page fails
 * here, not with a bus fault). */
NTSTATUS AispHwCheckWindows(PAISP_DEVICE Dev)
{
    const struct aisp_soc *soc = Dev->Soc;
    const struct aisp_soc_regs *r = &soc->reg;
    UINT64 off;
    const UINT32 regs[] = {r->fabric[0], r->fabric[1], r->fabric[2], r->fabric[3], r->busy[0], r->busy[1],
                           r->edprcr, r->control, r->status, r->irq_mask0, r->irq_mask0 + 20, r->revision,
                           r->mbox_irq_status, r->mbox_irq_enable, aisp_reg_gpio(soc, 0), aisp_reg_gpio(soc, 7),
                           r->sensor_clock_en, r->doorbell, r->ack};
    for (ULONG i = 0; i < RTL_NUMBER_OF(regs); i++)
        if (Resolve(Dev, regs[i], &off) < 0)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG i = 0; i < soc->off_write_count; i++)
        if (Resolve(Dev, soc->off_writes[i].offset, &off) < 0)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    const struct aisp_dart_format *f = aisp_dart_format(soc->dart_gen);
    if (f == NULL)
        return STATUS_NOT_SUPPORTED;
    for (ULONG i = 1; i <= soc->dart_count; i++)
        if (Dev->WindowSize[i] < aisp_dart_ttbr_reg(f, soc->dart_sid, f->ttbr_count - 1) + 4 ||
            Dev->WindowSize[i] < aisp_dart_tcr_reg(f, soc->dart_sid) + 4)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (Dev->WindowSize[WIN_PS(Dev)] < aisp_ps_offset(soc, soc->ps_count - 1) + 4)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* Every DAPF slot the IDAP names lies in a declared window (the "dapf"
     * _CRS window): first and last byte of each slot's registers. */
    for (ULONG i = 0; i < Dev->Dapf.count; i++) {
        UINT64 slot = Dev->Dapf.base + (UINT64)AISP_DAPF_SLOT * i;
        UINT64 o1, o2;
        int w1 = Resolve(Dev, slot, &o1), w2 = Resolve(Dev, slot + 0x17, &o2);
        if (w1 < 0 || w1 != w2)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static volatile ULONG *Reg(PAISP_DEVICE Dev, UINT64 IspOffset)
{
    UINT64 off;
    int idx = Resolve(Dev, IspOffset, &off);
    /* AispHwCheckWindows proved coverage at start; a miss is a driver bug. */
    if (idx < 0 || Dev->WindowVa[idx] == NULL)
        KeBugCheckEx(DRIVER_VIOLATION, 0x15C0, (ULONG_PTR)IspOffset, 0, 0);
    return (volatile ULONG *)(Dev->WindowVa[idx] + off);
}

static uint32_t OpRead32(void *ctx, uint64_t off) { return READ_REGISTER_ULONG(Reg(ctx, off)); }
static volatile ULONG64 *Reg64(PAISP_DEVICE Dev, UINT64 IspOffset)
{
    if (IspOffset & 7)
        KeBugCheckEx(DRIVER_VIOLATION, 0x15C2, (ULONG_PTR)IspOffset, 0, 0);
    (void)Reg(Dev, IspOffset + 4); /* both halves inside one checked window */
    return (volatile ULONG64 *)Reg(Dev, IspOffset);
}
static void OpWrite32(void *ctx, uint64_t off, uint32_t v) { WRITE_REGISTER_ULONG(Reg(ctx, off), v); }

static volatile ULONG *PmgrReg(PAISP_DEVICE Dev, uint32_t PmgrOffset)
{
    /* Only the ISP-local states of the power-states window are ours; the
     * parent domains belong to Mu. */
    if (PmgrOffset > aisp_ps_offset(Dev->Soc, Dev->Soc->ps_count - 1))
        KeBugCheckEx(DRIVER_VIOLATION, 0x15C1, PmgrOffset, 0, 0);
    return (volatile ULONG *)(Dev->WindowVa[WIN_PS(Dev)] + PmgrOffset);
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

/* Every bounded wait is a deadline in interrupt time: a 1 ms
 * KeDelayExecutionThread lasts a whole timer tick (15.6 ms by default), so
 * counting iterations stretched the 1 s firmware wait to 16 s (CAM-E2d). */
static uint64_t OpNowUs(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    return KeQueryInterruptTime() / 10;
}

static BOOLEAN Elapsed(ULONG64 Start100ns, ULONG Us)
{
    return KeQueryInterruptTime() - Start100ns >= 10ull * Us;
}

/* --------------------------------------------------------------- DART --- */
static NTSTATUS AllocPage16k(PAISP_DEVICE Dev, SIZE_T Size, PVOID *Va, PVOID *Base, UINT64 *Pa)
{
    PHYSICAL_ADDRESS low = {0}, high, boundary = {0};
    high.QuadPart = (LONGLONG)Dev->Machine.dma.ram_end - 1;
    /* Over-allocate one 16 KiB page and align: DART pages are 16 KiB. */
    PUCHAR p = MmAllocateContiguousMemorySpecifyCache(Size + AISP_PAGE, low, high, boundary, MmCached);
    if (p == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    UINT64 ipa = (UINT64)MmGetPhysicalAddress(p).QuadPart;
    UINT64 pad = (AISP_PAGE - (ipa & (AISP_PAGE - 1))) & (AISP_PAGE - 1);
    if (!aisp_dma_translate(&Dev->Machine.dma, ipa + pad, (Size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1), Pa)) {
        MmFreeContiguousMemory(p);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    RtlZeroMemory(p, Size + AISP_PAGE);
    *Va = p + pad;
    *Base = p;
    return STATUS_SUCCESS;
}

#define DREG(d, off) ((volatile ULONG *)((d) + (off)))
static uint32_t IsrDartRead(void *Ctx, uint32_t Inst, uint32_t Off);
static void IsrDartWrite(void *Ctx, uint32_t Inst, uint32_t Off, uint32_t V);

/* Register sequences follow m1n1 src/dart.c for the SoC's DART format. */
/* Returns FALSE if any instance still reported busy after 100 us: the
 * invalidation is then not proven complete (round-3 minor). */
static BOOLEAN DartInvalidate(PAISP_DEVICE Dev)
{
    const struct aisp_dart_format *f = aisp_dart_format(Dev->Soc->dart_gen);
    UINT32 select, cmd;
    BOOLEAN done = TRUE;
    aisp_dart_inval(f, Dev->Soc->dart_sid, &select, &cmd);
    KeMemoryBarrier();
    for (ULONG i = 0; i < Dev->Soc->dart_count; i++) {
        volatile UCHAR *d = Dev->WindowVa[WIN_DART(i)];
        BOOLEAN idle = FALSE;
        if (f->inval_select_reg != 0)
            WRITE_REGISTER_ULONG(DREG(d, f->inval_select_reg), select);
        WRITE_REGISTER_ULONG(DREG(d, f->inval_cmd_reg), cmd);
        for (ULONG n = 0; n < 100; n++) {
            if (!(READ_REGISTER_ULONG(DREG(d, f->inval_cmd_reg)) & f->inval_busy)) {
                idle = TRUE;
                break;
            }
            KeStallExecutionProcessor(1);
        }
        done = done && idle;
    }
    if (!done)
        Dev->DartInvalTimeouts++;
    return done;
}

static NTSTATUS DartInit(PAISP_DEVICE Dev)
{
    const struct aisp_dart_format *f = aisp_dart_format(Dev->Soc->dart_gen);
    const UINT32 sid = Dev->Soc->dart_sid;
    if (f == NULL)
        return STATUS_NOT_SUPPORTED;
    if (Dev->L1Va == NULL) {
        PVOID base;
        NTSTATUS status = AllocPage16k(Dev, AISP_PAGE, &Dev->L1Va, &base, &Dev->L1Pa);
        if (!NT_SUCCESS(status))
            return status;
        UNREFERENCED_PARAMETER(base); /* tables live for the device lifetime (U8) */
    }
    /* All instances share one table (Asahi: several iommus, one domain).
     * m1n1 dart_init steps: refuse a locked DART, enable the stream, TTBR0 =
     * L1, other TTBRs invalid, TCR = translate.  The DAPF was programmed just
     * before by DapfProgram (DAPF.md option A). */
    const struct aisp_diag_addrs *ea = aisp_diag_addrs_lookup(Dev->Soc->soc_id);
    RtlZeroMemory(Dev->DartErrorAtInit, sizeof(Dev->DartErrorAtInit));
    for (ULONG i = 0; i < Dev->Soc->dart_count; i++) {
        volatile UCHAR *d = Dev->WindowVa[WIN_DART(i)];
        if (READ_REGISTER_ULONG(DREG(d, f->lock_reg)) & f->lock_bit)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        /* Clean error baseline (E2-DAPF.md section 1): record what the
         * error registers hold from before this boot, then clear ERROR
         * (write-1-to-clear, as m1n1 proxyclient hw/dart8020.py at init), so a
         * FLAG seen at a later failure was latched during this boot. */
        if (ea != NULL && i < AISP_DART_ERR_SLOTS) {
            Dev->DartErrorAtInit[i][0] = READ_REGISTER_ULONG(DREG(d, ea->dart_error));
            Dev->DartErrorAtInit[i][1] = READ_REGISTER_ULONG(DREG(d, ea->dart_addr_lo));
            Dev->DartErrorAtInit[i][2] = READ_REGISTER_ULONG(DREG(d, ea->dart_addr_hi));
            WRITE_REGISTER_ULONG(DREG(d, ea->dart_error), 0xffffffffu);
        }
        if (f->gen == AISP_DART_GEN2)
            WRITE_REGISTER_ULONG(DREG(d, f->streams_reg + 4 * (sid >> 5)), 1u << (sid & 31));
        else
            WRITE_REGISTER_ULONG(DREG(d, f->streams_reg),
                                 READ_REGISTER_ULONG(DREG(d, f->streams_reg)) | (1u << (sid & 31)));
        WRITE_REGISTER_ULONG(DREG(d, aisp_dart_ttbr_reg(f, sid, 0)), aisp_dart_ttbr(f, Dev->L1Pa));
        for (ULONG t = 1; t < f->ttbr_count; t++)
            WRITE_REGISTER_ULONG(DREG(d, aisp_dart_ttbr_reg(f, sid, t)), 0);
        WRITE_REGISTER_ULONG(DREG(d, aisp_dart_tcr_reg(f, sid)), f->tcr_enable);
    }
    return DartInvalidate(Dev) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT; /* boot fails closed */
}

/* Check-then-commit (core aisp_dart_map_precheck): every page is validated
 * and every L2 table allocated before the first PTE is written, so a refused
 * mapping never leaves PTEs behind for pages the caller then frees. */
static NTSTATUS DartMap(PAISP_DEVICE Dev, UINT64 Iova, UINT64 Pa, UINT64 Size)
{
    const uint64_t *l2[AISP_MAX_L2];
    uint32_t need = 0;
    for (ULONG i = 0; i < AISP_MAX_L2; i++)
        l2[i] = (const uint64_t *)Dev->L2Va[i];
    switch (aisp_dart_map_precheck(l2, AISP_MAX_L2, Iova, Size, Dev->Soc->dart_vm_size, &need)) {
    case AISP_OK:
        break;
    case AISP_E_STATE:
        return STATUS_CONFLICTING_ADDRESSES;
    case AISP_E_RANGE:
        return STATUS_INSUFFICIENT_RESOURCES;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    for (ULONG i = 0; i < AISP_MAX_L2; i++) {
        if (!((need >> i) & 1u) || Dev->L2Va[i] != NULL)
            continue;
        PVOID base;
        NTSTATUS status = AllocPage16k(Dev, AISP_PAGE, &Dev->L2Va[i], &base, &Dev->L2Pa[i]);
        if (!NT_SUCCESS(status))
            return status; /* no PTE written yet; empty tables stay for the device lifetime */
        ((volatile UINT64 *)Dev->L1Va)[i] = aisp_dart_l1_entry(aisp_dart_format(Dev->Soc->dart_gen), Dev->L2Pa[i]);
    }
    for (UINT64 o = 0; o < Size; o += AISP_PAGE) {
        UINT32 l1 = aisp_dart_l1_index(Iova + o), l2i = aisp_dart_l2_index(Iova + o);
        ((volatile UINT64 *)Dev->L2Va[l1])[l2i] = aisp_dart_pte(aisp_dart_format(Dev->Soc->dart_gen), Pa + o);
    }
    return DartInvalidate(Dev) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* ------------------------------------------- service model (core aisp_svc) */
static VOID SvcQueue(PAISP_DEVICE Dev, uint32_t Act)
{
    if (Act & AISP_SVC_QUEUE)
        IoQueueWorkItem(Dev->ServiceWork, AispServiceWork, DelayedWorkQueue, Dev);
}

static BOOLEAN SvcEnter(PAISP_DEVICE Dev, uint32_t Role)
{
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    int rc = aisp_svc_enter(&Dev->Svc, Role);
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    return rc == AISP_OK;
}

static VOID SvcExit(PAISP_DEVICE Dev, uint32_t Role)
{
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    uint32_t act = aisp_svc_exit(&Dev->Svc, Role);
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    SvcQueue(Dev, act); /* a request skipped or posted during this pass */
}

static UCHAR SvcPhase(PAISP_DEVICE Dev)
{
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    UCHAR phase = Dev->Svc.phase;
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    return phase;
}

/* HOST role (boot maps, AllocSurface): waits for the token, never serves.
 * Passes are short (one ring drain); the holder never waits on the caller. */
static BOOLEAN SvcEnterHost(PAISP_DEVICE Dev)
{
    ULONG64 t0 = KeQueryInterruptTime();
    for (;;) {
        if (SvcEnter(Dev, AISP_SVC_HOST))
            return TRUE;
        if (Elapsed(t0, 2000000))
            break;
        LARGE_INTEGER t;
        t.QuadPart = -10000; /* 1 ms */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    return FALSE;
}

/* Token held by the caller (a serving pass or a HOST pass). */
static int MapNewLocked(PAISP_DEVICE Dev, uint64_t iova, uint64_t size)
{
    if (Dev->RegionCount >= AISP_MAX_REGIONS)
        return -1;
    AISP_DMA_REGION *r = &Dev->Region[Dev->RegionCount];
    UINT64 pa;
    if (!NT_SUCCESS(AllocPage16k(Dev, (SIZE_T)size, &r->Va, &r->AllocBase, &pa)))
        return -1;
    if (!NT_SUCCESS(DartMap(Dev, iova, pa, size))) {
        MmFreeContiguousMemory(r->AllocBase);
        return -1;
    }
    r->Iova = iova;
    r->Size = size;
    KeMemoryBarrier(); /* append-only: the DPC's IovaVa sees a complete entry */
    Dev->RegionCount++;
    return 0;
}

/* ops->map_new (core boot): a HOST pass. */
static int OpMapNew(void *ctx, uint64_t iova, uint64_t size)
{
    PAISP_DEVICE Dev = ctx;
    if (!SvcEnterHost(Dev))
        return -1;
    int rc = MapNewLocked(Dev, iova, size);
    SvcExit(Dev, AISP_SVC_HOST);
    return rc;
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
                         OpMapNew, OpBarrier, OpStall, Dev, Dev->Soc, OpNowUs};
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
    OpWrite32(Dev, Dev->Soc->reg.doorbell, aisp_ring_doorbell(r));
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

/* SHAREDMALLOC needs contiguous allocations: at most APC_LEVEL (called with
 * the command fast mutex held or from the PASSIVE work item). */
/* One serving pass (core aisp_svc: CMD or WORK role) over every host-served
 * firmware ring: TERMINAL and SHAREDMALLOC, under the one token.  A refused
 * enter means another pass holds it: skip; the core keeps "pending" and the
 * holder's exit re-queues the work item, so no request is lost.  A request
 * that cannot be served exits through aisp_svc_exit_failed (pending kept,
 * bounded re-queue, then an explicit fault in the receipt). */
static VOID ServiceRingsPass(PAISP_DEVICE Dev, uint32_t Role)
{
    struct aisp_ring *r = &Dev->Boot.chans.ring[AISP_CHAN_SHAREDMALLOC];
    struct aisp_msg req, rsp;
    BOOLEAN failed = FALSE;
    NT_ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    if (!SvcEnter(Dev, Role))
        return;
    ServiceTerminal(Dev);
    while (ReadSlot(Dev, r, r->cursor, &req) && aisp_t2h_pending(&req)) {
        struct aisp_sm_request sm;
        if (aisp_sm_decode(&req, &sm) != AISP_OK) {
            failed = TRUE;
            break;
        }
        if (!sm.is_free) {
            UINT64 iova, size = (sm.size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
            if (aisp_iova_alloc(&Dev->Dyn, size, 0, &iova) != AISP_OK || MapNewLocked(Dev, iova, size)) {
                failed = TRUE; /* no reply yet: the request stays in the ring */
                break;
            }
            aisp_sm_malloc_reply(iova, 0, &rsp);
            InterlockedIncrement(&Dev->SmMallocs);
        } else {
            /* Asahi: the firmware keeps using "freed" surfaces; they stay
             * mapped until shutdown.  Only the reply is sent. */
            aisp_sm_free_reply(sm.iova, &rsp);
            InterlockedIncrement(&Dev->SmFrees);
        }
        WriteSlotAndRing(Dev, r, &rsp);
        aisp_ring_advance(r);
    }
    if (!failed) {
        SvcExit(Dev, Role);
        return;
    }
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    uint32_t act = aisp_svc_exit_failed(&Dev->Svc, Role);
    if (aisp_svc_faulted(&Dev->Svc))
        Dev->SvcFaulted = TRUE; /* receipt AispSvcFaulted */
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    SvcQueue(Dev, act);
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
    /* Privacy gate (core): CH_START only in CONFIGURED with a client on the
     * pin.  A refusal is recorded like a timeout and never reaches the ISP. */
    if (!aisp_cmd_allowed(Dev->Stream, Dev->ClientAcquired != FALSE, Cmd->opcode)) {
        Dev->LastCmdOpcode = Cmd->opcode;
        Dev->LastCmdStatus = STATUS_ACCESS_DENIED;
        return STATUS_ACCESS_DENIED;
    }
    ExAcquireFastMutex(&Dev->CommandLock);
    (void)OpIoWrite(Dev, Dev->Boot.plan.cmd_iova, Cmd->buf, Cmd->len);
    aisp_cmd_request(Cmd, Dev->Boot.plan.cmd_iova, &req);
    WriteSlotAndRing(Dev, io, &req);
    for (ULONG64 t0 = KeQueryInterruptTime();;) {
        KeMemoryBarrier();
        if (ReadSlot(Dev, io, io->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        if (Elapsed(t0, AISP_CMD_TIMEOUT_US))
            break;
        ServiceRingsPass(Dev, AISP_SVC_CMD);
        OpStall(Dev, 1000);
    }
    if (!NT_SUCCESS(status)) {
        Dev->LastCmdOpcode = Cmd->opcode;
        Dev->LastCmdStatus = status;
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
static VOID ReleaseDma(PAISP_DEVICE Dev, BOOLEAN Free)
{
    /* Round 2, R4: every region goes back to Windows zeroed - firmware heap
     * (SHAREDMALLOC), metadata, data/setfile, frames, IPC - after the ASC halt
     * and the DART invalidation (AispHwShutdown runs both before this). */
    for (ULONG i = 0; i < Dev->RegionCount; i++)
        if (Dev->Region[i].AllocBase != NULL) {
            if (Dev->Region[i].Va != NULL)
                RtlZeroMemory(Dev->Region[i].Va, (SIZE_T)Dev->Region[i].Size);
            if (Free)
                MmFreeContiguousMemory(Dev->Region[i].AllocBase);
            else
                Dev->DmaLeakedRegions++;
        }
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
    if (!SvcEnterHost(Dev))
        return STATUS_DEVICE_BUSY;
    BOOLEAN ok = aisp_iova_alloc(&Dev->Dyn, Size, 0, Iova) == AISP_OK && MapNewLocked(Dev, *Iova, Size) == 0;
    SvcExit(Dev, AISP_SVC_HOST);
    if (!ok)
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

/* DAPF (DAPF.md option A).  Called with ps_isp_sys on (Mu _PS0) and the
 * ISP-local domains on, before DartInit and before the ASC leaves reset, on
 * every boot: a _PS3 in between may have cleared the filter.  Writes the
 * core plan (m1n1 dapf_init_t8020 order, r0 last per slot), then reads every
 * slot back; a mismatch fails the boot before any firmware runs. */
static NTSTATUS DapfProgram(PAISP_DEVICE Dev)
{
    struct aisp_dapf_write *w = Dev->Scratch->Dapf;
    uint32_t n = 0;
    if (aisp_dapf_plan(&Dev->Dapf, w, RTL_NUMBER_OF(Dev->Scratch->Dapf), &n) != AISP_OK) {
        Dev->DapfError = 0xfe;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (w[i].width == 64)
            WRITE_REGISTER_ULONG64(Reg64(Dev, w[i].offset), w[i].value);
        else
            WRITE_REGISTER_ULONG(Reg(Dev, w[i].offset), (ULONG)w[i].value);
    }
    KeMemoryBarrier();
    /* Every slot is read back and recorded before the verdict, so a mismatch
     * shows what the hardware stores (cross-review F1). */
    RtlZeroMemory(Dev->DapfReadback, sizeof(Dev->DapfReadback));
    ULONG bad = 0;
    for (ULONG i = 0; i < Dev->Dapf.count; i++) {
        UINT64 slot = Dev->Dapf.base + (UINT64)AISP_DAPF_SLOT * i;
        ULONG r0 = READ_REGISTER_ULONG(Reg(Dev, slot)), r4 = READ_REGISTER_ULONG(Reg(Dev, slot + 4));
        ULONG64 start = READ_REGISTER_ULONG64(Reg64(Dev, slot + 8)), end = READ_REGISTER_ULONG64(Reg64(Dev, slot + 0x10));
        ULONG *r = Dev->DapfReadback[i];
        r[0] = r0, r[1] = r4, r[2] = (ULONG)start, r[3] = (ULONG)(start >> 32), r[4] = (ULONG)end,
        r[5] = (ULONG)(end >> 32);
        if (bad == 0 && !aisp_dapf_slot_ok(&Dev->Dapf.entry[i], r0, r4, start, end))
            bad = 0x100 + i;
    }
    if (bad != 0) {
        Dev->DapfError = bad;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Dev->DapfError = 0;
    Dev->DapfProgrammed++;
    return STATUS_SUCCESS;
}

#if AISP_DIAG
/* Called by aisp_diag_snapshot at the failing step, ASC still running.
 * Reads only (AISP_DIAG in appleisp.h). */
static VOID DiagExtra(void *Ctx)
{
    PAISP_DEVICE Dev = Ctx;
    const struct aisp_dart_format *f = aisp_dart_format(Dev->Soc->dart_gen);
    const struct aisp_diag_addrs *a = aisp_diag_addrs_lookup(Dev->Soc->soc_id);
    const UINT32 sid = Dev->Soc->dart_sid;
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *va;

    Dev->DiagElapsedUs = (ULONG)((KeQueryInterruptTime() - Dev->DiagBootStart) / 10);
    if (a == NULL || f == NULL)
        return;
    for (ULONG i = 0; i < Dev->Soc->dart_count && i < AISP_DIAG_DARTS; i++) {
        volatile UCHAR *d = Dev->WindowVa[WIN_DART(i)];
        Dev->DiagDart[i][0] = READ_REGISTER_ULONG(DREG(d, a->dart_error));
        Dev->DiagDart[i][1] = READ_REGISTER_ULONG(DREG(d, a->dart_addr_lo));
        Dev->DiagDart[i][2] = READ_REGISTER_ULONG(DREG(d, a->dart_addr_hi));
        Dev->DiagDart[i][3] = READ_REGISTER_ULONG(DREG(d, aisp_dart_tcr_reg(f, sid)));
        Dev->DiagDart[i][4] = READ_REGISTER_ULONG(DREG(d, aisp_dart_ttbr_reg(f, sid, 0)));
    }
    if (a->dapf_pa != 0) {
        pa.QuadPart = (LONGLONG)a->dapf_pa;
        va = MmMapIoSpaceEx(pa, AISP_PAGE, PAGE_READONLY | PAGE_NOCACHE);
        if (va != NULL) {
            for (ULONG s = 0; s < AISP_DIAG_DAPF_SLOTS; s++)
                for (ULONG w = 0; w < AISP_DIAG_DAPF_WORDS; w++)
                    Dev->DiagDapf[s * AISP_DIAG_DAPF_WORDS + w] =
                        READ_REGISTER_ULONG(DREG(va, 0x40u * s + 4u * w));
            Dev->DiagDapfMapped = 1;
            MmUnmapIoSpace((PVOID)va, AISP_PAGE);
        }
    }
    if (a->pmgr_pa != 0) {
        pa.QuadPart = (LONGLONG)a->pmgr_pa;
        va = MmMapIoSpaceEx(pa, AISP_PAGE, PAGE_READONLY | PAGE_NOCACHE);
        if (va != NULL) {
            Dev->DiagPsIspSys = READ_REGISTER_ULONG(DREG(va, a->ps_isp_sys));
            Dev->DiagPsRmx = READ_REGISTER_ULONG(DREG(va, a->ps_rmx));
            Dev->DiagPmgrMapped = 1;
            MmUnmapIoSpace((PVOID)va, AISP_PAGE);
        }
    }
}
#endif

/* Session step FW_BOOT: everything after the service model entered RUN.
 * Any failure returns; the core sequencer then runs AispHwShutdown. */
static NTSTATUS FwBootSession(PAISP_DEVICE Dev)
{
    NTSTATUS status;
    struct aisp_cmd *plan = Dev->Scratch->BootPlan;
    uint32_t n;
    status = DapfProgram(Dev);
    if (!NT_SUCCESS(status))
        goto fail;
    status = DartInit(Dev);
    if (!NT_SUCCESS(status))
        goto fail;
    /* DartInit cleared every latched ERROR: a fault of an earlier boot no
     * longer applies (DartFault/DartFaults keep the receipt). */
    InterlockedExchange(&Dev->DartFaulted, 0);
    for (ULONG i = 0; i < 2; i++) {
        UINT64 size = ((UINT64)Dev->Machine.seg[i].size + AISP_PAGE - 1) & ~(UINT64)(AISP_PAGE - 1);
        if (!aisp_dma_segment_page(Dev->Machine.seg[i].phys, size, Dev->Machine.seg)) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto fail;
        }
        status = DartMap(Dev, Dev->Machine.seg[i].iova, Dev->Machine.seg[i].phys, size);
        if (!NT_SUCCESS(status))
            goto fail;
    }
#if AISP_DIAG
    RtlZeroMemory(&Dev->Diag, sizeof(Dev->Diag));
    Dev->Diag.extra = DiagExtra;
    if (aisp_boot_firmware_diag(&Dev->Ops, Dev->Machine.seg, Dev->HeapTop, Dev->Machine.platform_id, &Dev->Boot,
                                &Dev->Diag) != AISP_OK) {
#else
    if (aisp_boot_firmware(&Dev->Ops, Dev->Machine.seg, Dev->HeapTop, Dev->Machine.platform_id, &Dev->Boot) !=
        AISP_OK) {
#endif
        status = STATUS_DEVICE_NOT_READY;
        goto fail;
    }
    Dev->FirmwareBoots++;
    if (!SvcEnterHost(Dev)) {
        status = STATUS_DEVICE_BUSY;
        goto fail;
    }
    aisp_iova_init(&Dev->Dyn, Dev->Boot.plan.dyn_base, AISP_MAX_L2 * 0x2000000ull);
    SvcExit(Dev, AISP_SVC_HOST);
    if (aisp_plan_session_start(&Dev->Soc->fw, plan, AISP_PLAN_MAX, &n) != AISP_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto fail;
    }
    status = SendPlan(Dev, plan, n);
    if (NT_SUCCESS(status))
        return STATUS_SUCCESS;
fail:
    return status; /* the sequencer shuts down (aisp_session_power_up) */
}

/* Core device policy (round 2, R1): snapshot the platform fields, decide,
 * write back.  Called with StateLock held (client_acquired, in_d0). */
static VOID PolicyLoad(PAISP_DEVICE Dev, struct aisp_dev_state *P)
{
    P->stream = Dev->Stream;
    P->client_acquired = Dev->ClientAcquired != FALSE;
    P->device_fault = InterlockedCompareExchange(&Dev->DeviceFault, 0, 0) != 0;
    P->dart_faulted = InterlockedCompareExchange(&Dev->DartFaulted, 0, 0) != 0;
    P->in_d0 = Dev->InD0 != FALSE;
    P->gen = Dev->StreamGen;
}

/* Round 3 H2: the fault flags are never written back blindly.  DeviceFault
 * is only ever set here (cleared only by AispHwAcquire); a latch the policy
 * consumed is cleared only if it is still the one that was loaded. */
static VOID PolicyStore(PAISP_DEVICE Dev, const struct aisp_dev_state *Loaded, const struct aisp_dev_state *P)
{
    Dev->Stream = P->stream;
    Dev->ClientAcquired = P->client_acquired ? TRUE : FALSE;
    if (P->device_fault)
        InterlockedExchange(&Dev->DeviceFault, 1);
    if (Loaded->dart_faulted && !P->dart_faulted)
        (void)InterlockedCompareExchange(&Dev->DartFaulted, 0, 1);
}

/* Fault work item (round 3 G2): true if the item's generation is still the
 * current stream and a channel is held. */
BOOLEAN AispHwFaultWorkApplies(PAISP_DEVICE Dev)
{
    struct aisp_dev_state p;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    PolicyLoad(Dev, &p);
    BOOLEAN applies = aisp_policy_fault_work(&p, Dev->FaultGen) ? TRUE : FALSE;
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return applies;
}

BOOLEAN AispHwResumeShouldRestart(PAISP_DEVICE Dev)
{
    struct aisp_dev_state p;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    PolicyLoad(Dev, &p);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return aisp_policy_resume_restart(&p) ? TRUE : FALSE;
}

VOID AispHwAcquire(PAISP_DEVICE Dev)
{
    struct aisp_dev_state p;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    PolicyLoad(Dev, &p);
    aisp_policy_acquire(&p);
    Dev->Stream = p.stream;
    Dev->ClientAcquired = TRUE;
    Dev->StreamGen = p.gen;
    /* The one place a fault is forgotten: a new user action, ISP off. */
    InterlockedExchange(&Dev->DeviceFault, 0);
    InterlockedExchange(&Dev->DartFaulted, 0);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
}

/* Session op `faulted` (round 3 H3): a fault seen since the start began. */
static bool SsFaulted(void *Ctx)
{
    PAISP_DEVICE Dev = Ctx;
    return InterlockedCompareExchange(&Dev->DeviceFault, 0, 0) != 0 ||
           InterlockedCompareExchange(&Dev->DartFaulted, 0, 0) != 0;
}

static VOID SsPowerOff(void *Ctx)
{
    PAISP_DEVICE Dev = Ctx;
    aisp_power_off(&Dev->Ops); /* nothing booted: the domains only */
}

static VOID SsShutdown(void *Ctx)
{
    AispHwShutdown((PAISP_DEVICE)Ctx);
}

/* CH_STOP + BUFFER_RETURN (Asahi stop_capture / detect: accepted on a channel
 * that never started, EXP2740), stream back to IDLE. */
static VOID SsStopChannel(void *Ctx)
{
    PAISP_DEVICE Dev = Ctx;
    struct aisp_cmd stop[2];
    uint32_t n;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    if (Dev->Stream == AISP_STREAM_STREAMING || Dev->Stream == AISP_STREAM_CONFIGURED)
        (void)aisp_stream_next(Dev->Stream, AISP_EV_STOP, &Dev->Stream);
    Dev->ReadyFrame = -1;
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    if (Dev->Boot.phase == AISP_PHASE_READY && aisp_plan_capture_stop(0, stop, 2, &n) == AISP_OK)
        (void)SendPlan(Dev, stop, n);
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_teardown_done(Dev->Stream, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
}

/* Review P6: no host copy of a frame outlives its stream. */
static VOID SsScrub(void *Ctx)
{
    PAISP_DEVICE Dev = Ctx;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    Dev->ReadyFrame = -1; /* the stream is IDLE here (stop_channel ran): no DPC copies into Staging */
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    /* Round 2, R8: about 2.8 MB at 720p, zeroed at PASSIVE outside the lock. */
    for (ULONG i = 0; i < 2; i++)
        if (Dev->Staging[i] != NULL)
            RtlZeroMemory(Dev->Staging[i], Dev->StagingBytes);
}

static int SsStep(void *Ctx, enum aisp_session_step Step);

static const struct aisp_session_ops *SsOps(PAISP_DEVICE Dev)
{
    Dev->SsOps.step = SsStep;
    Dev->SsOps.power_off = SsPowerOff;
    Dev->SsOps.shutdown = SsShutdown;
    Dev->SsOps.stop_channel = SsStopChannel;
    Dev->SsOps.scrub = SsScrub;
    Dev->SsOps.faulted = SsFaulted;
    Dev->SsOps.ctx = Dev;
    return &Dev->SsOps;
}

static NTSTATUS SsResult(PAISP_DEVICE Dev, int Rc)
{
    if (Rc == AISP_OK)
        return STATUS_SUCCESS;
    return NT_SUCCESS(Dev->SsStatus) ? STATUS_UNSUCCESSFUL : Dev->SsStatus;
}

/* Every power-up goes through the core sequencer: a failure after power-on
 * powers off, a failure after the service model entered RUN shuts down
 * (review P2; test_session_sequencer). */
NTSTATUS AispHwPowerUpAndBoot(PAISP_DEVICE Dev)
{
    Dev->SsStatus = STATUS_SUCCESS;
    return SsResult(Dev, aisp_session_power_up(SsOps(Dev)));
}

static BOOLEAN SyncNop(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return TRUE;
}

/* PASSIVE.  Core: RUN -> QUIESCING (no new DPC work, no queue, no WORK
 * pass), then the ISR is synced and the DPC flushed, then aisp_svc_drain
 * until nothing can run (DRAINED) or the bound expires (WEDGED: the caller
 * leaks everything).  Third review N1/N2: one model, test_svc_model. */
static BOOLEAN HwQuiesce(PAISP_DEVICE Dev)
{
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    (void)aisp_svc_stop(&Dev->Svc);
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    InterlockedExchange(&Dev->Halting, 1);
    if (Dev->Boot.phase != AISP_PHASE_OFF)
        OpWrite32(Dev, Dev->Soc->reg.mbox_irq_enable, 0);
    if (Dev->IspInterrupt != NULL)
        (void)KeSynchronizeExecution(Dev->IspInterrupt, SyncNop, NULL); /* a running ISR has finished */
    (void)KeRemoveQueueDpc(&Dev->Dpc);
    KeFlushQueuedDpcs();
    /* Nothing can queue the work item any more; wait for a queued or running
     * one and for any pass (bounded: SubmitBuffers waits at most 1.5 s). */
    for (ULONG64 t0 = KeQueryInterruptTime();;) {
        KeAcquireSpinLock(&Dev->SvcLock, &irql);
        int rc = aisp_svc_drain(&Dev->Svc);
        KeReleaseSpinLock(&Dev->SvcLock, irql);
        if (rc == AISP_OK)
            return TRUE;
        if (Elapsed(t0, 5000000))
            break;
        LARGE_INTEGER t;
        t.QuadPart = -10000; /* 1 ms */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    aisp_svc_timeout(&Dev->Svc); /* -> WEDGED: no free, no unmap, no context free, no boot */
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    return FALSE;
}

/* Review P6: the firmware-written NV12 pages keep no pixels after a stream.
 * Only after the ASC is halted (CONTROL = 0). */
static VOID ScrubFrameDma(PAISP_DEVICE Dev)
{
    for (ULONG f = 0; f < AISP_RING_FRAMES; f++)
        if (Dev->Frame[f].Va != NULL && Dev->FrameBytes != 0)
            RtlZeroMemory(Dev->Frame[f].Va, Dev->FrameBytes);
}

VOID AispHwShutdown(PAISP_DEVICE Dev)
{
    if (SvcPhase(Dev) != AISP_SVC_RUN)
        return; /* OFF: nothing booted; WEDGED/GONE: everything stays leaked */
    if (!HwQuiesce(Dev)) {
        /* A service work item is still live.  Never free its DMA, power the
         * ISP off or rewrite the DART under it: halt the coprocessor (no
         * firmware, no sensor stream) and leak.  AispStop/AispRemove follow
         * the same WEDGED phase (no unmap, context leaked if still live). */
        Dev->Ops.write32(Dev, Dev->Soc->reg.control, 0);
        ScrubFrameDma(Dev); /* ASC halted: no DMA writes any more */
        Dev->QuiesceTimeouts++;
        return;
    }
    if (Dev->Boot.phase == AISP_PHASE_READY) {
        /* Asahi isp_stop_command_processor: GPIO0 kick, SUSPEND, wait GPIO0
         * magic.  A failure here still continues to the hard halt. */
        struct aisp_cmd suspend;
        OpWrite32(Dev, aisp_reg_gpio(Dev->Soc, 0), AISP_SUSPEND_KICK);
        if (aisp_cmd_suspend(&suspend) == AISP_OK && NT_SUCCESS(AispHwSendCommand(Dev, &suspend)))
            (void)aisp_wait_suspended(&Dev->Ops);
    }
    /* Halt the ASC (no more DMA), drop every translation before the pages go
     * back to Windows, then power the ISP-local domains off.  The DART stays
     * reachable: it sits in ps_isp_sys, which Mu owns. */
    Dev->Ops.write32(Dev, Dev->Soc->reg.mbox_irq_enable, 0);
    Dev->Ops.write32(Dev, Dev->Soc->reg.control, 0);
    for (ULONG i = 0; i < AISP_MAX_L2; i++)
        if (Dev->L2Va[i] != NULL)
            RtlZeroMemory(Dev->L2Va[i], AISP_PAGE);
    BOOLEAN unmapped = Dev->L1Va == NULL || DartInvalidate(Dev);
    ScrubFrameDma(Dev); /* round 2, R3: ASC halted and the DART mapping gone, then the frame pages */
    /* EXP2800: leave no DART status bit for a later instance or boot. */
    (void)aisp_dart_quiesce(aisp_dart_format(Dev->Soc->dart_gen), Dev->Soc->dart_count, IsrDartRead, IsrDartWrite,
                            Dev);
    aisp_shutdown(&Dev->Ops, &Dev->Boot);
    {
        KIRQL irql;
        KeAcquireSpinLock(&Dev->SvcLock, &irql);
        int rc = aisp_svc_release(&Dev->Svc); /* DRAINED -> OFF */
        KeReleaseSpinLock(&Dev->SvcLock, irql);
        /* An invalidation not proven complete: the pages are zeroed but never
         * returned to Windows (leaked), since a stale translation could still
         * reach them (round-3 minor). */
        if (rc == AISP_OK)
            ReleaseDma(Dev, unmapped);
    }
}

/* Stage 1 checkpoint (Asahi apple_isp_detect_camera). */
NTSTATUS AispHwDetect(PAISP_DEVICE Dev)
{
    struct aisp_cmd c, stop[2];
    uint32_t n;
    NTSTATUS status = AispHwPowerUpAndBoot(Dev);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (aisp_cmd_config_get(&c) == AISP_OK && NT_SUCCESS(AispHwSendCommand(Dev, &c)) &&
        aisp_config_decode(c.buf, c.outsize, &Dev->Config) == AISP_OK && aisp_cmd_ch_info_get(0, &c) == AISP_OK &&
        NT_SUCCESS(AispHwSendCommand(Dev, &c)) && aisp_ch_info_decode(c.buf, c.outsize, &Dev->Sensor) == AISP_OK &&
        (Dev->SensorTable = aisp_sensor_lookup(Dev->Sensor.version)) != NULL)
        status = STATUS_SUCCESS; /* an unknown sensor has no presets: fail closed */
    if (aisp_plan_capture_stop(0, stop, 2, &n) == AISP_OK)
        (void)SendPlan(Dev, stop, n);
    AispHwShutdown(Dev);
    return status;
}

/* ------------------------------------------------------------- setfile ---- */
/* Optional calibration (Asahi isp_ch_load_setfile): the user's own file,
 * extracted from their macOS, named by the sensor table and installed under
 * AISP_SETFILE_DIR.  Missing or malformed -> stream uncalibrated, exactly
 * like Asahi. */
static VOID LoadSetfile(PAISP_DEVICE Dev)
{
    WCHAR path[128];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    uint32_t size;
    Dev->SetfileSize = 0;
    Dev->SetfileState = AISP_SETFILE_ABSENT;
    if (Dev->DataVa == NULL || Dev->SensorTable == NULL || Dev->SensorTable->setfile_name == NULL)
        return;
    if (!NT_SUCCESS(RtlStringCbPrintfW(path, sizeof(path), L"%ws%hs", AISP_SETFILE_DIR,
                                       Dev->SensorTable->setfile_name)))
        return;
    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)))
        return;
    if (!NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &iosb, Dev->DataVa, AISP_DATA_SURFACE_SIZE, NULL, NULL)))
        Dev->SetfileState = AISP_SETFILE_READ_ERR;
    else if (aisp_setfile_check(Dev->SensorTable, Dev->DataVa, iosb.Information, &size) == AISP_OK) {
        Dev->SetfileSize = size;
        Dev->SetfileState = AISP_SETFILE_LOADED;
    } else {
        Dev->SetfileState = AISP_SETFILE_MALFORMED; /* stream uncalibrated (review P7) */
        RtlZeroMemory(Dev->DataVa, AISP_DATA_SURFACE_SIZE);
    }
    ZwClose(h);
}

/* --------------------------------------------------------------- IRQ ---- */
static uint32_t IsrDartRead(void *Ctx, uint32_t Inst, uint32_t Off)
{
    PAISP_DEVICE Dev = Ctx;
    return READ_REGISTER_ULONG(DREG(Dev->WindowVa[WIN_DART(Inst)], Off));
}

static void IsrDartWrite(void *Ctx, uint32_t Inst, uint32_t Off, uint32_t V)
{
    PAISP_DEVICE Dev = Ctx;
    WRITE_REGISTER_ULONG(DREG(Dev->WindowVa[WIN_DART(Inst)], Off), V);
}

/* Both lines (ISP AIC 246, ISP-DART AIC 251; level) reach this routine.
 * DART part (U10): a latched ERROR is recorded and cleared, which drops the
 * DART line; the device is marked faulted and no DPC is queued for it.
 * Mailbox part (Asahi apple_isp_isr): acknowledge, count, and in stage 2
 * queue the DPC.  Register access is gated: the DART part on RegsLive (D0,
 * windows mapped), the mailbox part on the READY phase. */
/* PASSIVE, DART windows mapped and ps_isp_sys on: clear every DART status
 * bit before the fault line is connected (EXP2800; Asahi apple_dart_hw_reset). */
VOID AispHwQuiesceDart(PAISP_DEVICE Dev)
{
    Dev->DartStatusAtStart = aisp_dart_quiesce(aisp_dart_format(Dev->Soc->dart_gen), Dev->Soc->dart_count,
                                               IsrDartRead, IsrDartWrite, Dev);
}

BOOLEAN AispIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    PAISP_DEVICE Dev = Context;
    BOOLEAN claimed = FALSE;
    UNREFERENCED_PARAMETER(Interrupt);
    if (Dev == NULL)
        return FALSE;
    if (Dev->Storm.tripped)
        return TRUE; /* the disconnect is on its way (StormWork); claim and leave */
    if (InterlockedCompareExchange(&Dev->RegsLive, 0, 0) != 0) {
        uint32_t n = aisp_dart_service_errors(aisp_dart_format(Dev->Soc->dart_gen), Dev->Soc->dart_count,
                                              IsrDartRead, IsrDartWrite, Dev, &Dev->DartFault);
        if (n != 0) {
            InterlockedExchangeAdd(&Dev->DartFaults, (LONG)n);
            /* core aisp_policy_isr_fault: latch + sticky, at DIRQL, so no
             * later step can lose the fact (round 3 H1). */
            InterlockedExchange(&Dev->DartFaulted, 1);
            InterlockedExchange(&Dev->DeviceFault, 1);
            claimed = TRUE;
        }
    }
    if (Dev->Boot.phase == AISP_PHASE_READY) {
        ULONG pending = OpRead32(Dev, Dev->Soc->reg.mbox_irq_status);
        if (pending != 0) {
            OpWrite32(Dev, Dev->Soc->reg.ack, pending); /* Asahi apple_isp_isr */
            InterlockedIncrement(&Dev->IspIrqs);
            claimed = TRUE;
        }
    }
    /* EXP2800: a status bit without FLAG can hold the level line; clear
     * everything.  Anything still unproductive feeds the storm guard. */
    if (!claimed && InterlockedCompareExchange(&Dev->RegsLive, 0, 0) != 0 &&
        aisp_dart_quiesce(aisp_dart_format(Dev->Soc->dart_gen), Dev->Soc->dart_count, IsrDartRead, IsrDartWrite,
                          Dev) != 0)
        claimed = TRUE;
    if (aisp_storm_note(&Dev->Storm, KeQueryInterruptTime() / 10u, claimed != FALSE)) {
        PROCESSOR_NUMBER pn;
        KeGetCurrentProcessorNumberEx(&pn);
        InterlockedExchange(&Dev->DeviceFault, 1);
        /* the DPC must run on a processor this storm is not holding */
        KeInsertQueueDpc(&Dev->StormDpc[pn.Group == 0 && pn.Number == 0 ? 1 : 0], NULL, NULL);
        return TRUE;
    }
#if AISP_STAGE >= 2
    /* Mailbox work or a DART fault: the DPC serves the rings, or after a
     * fault only moves the stream to FAULT.  While halting: acknowledge only. */
    if (claimed && !Dev->Halting)
        KeInsertQueueDpc(&Dev->Dpc, NULL, NULL);
#endif
    return claimed;
}

/* PASSIVE, StateLock held: open or close the ISR's DART gate.  Closing waits
 * for a running ISR (KeSynchronizeExecution), so after it returns no DART
 * register is touched until the gate opens again. */
VOID AispHwSetRegsLive(PAISP_DEVICE Dev, BOOLEAN Live)
{
    InterlockedExchange(&Dev->RegsLive, Live ? 1 : 0);
    if (!Live && Dev->IspInterrupt != NULL)
        (void)KeSynchronizeExecution(Dev->IspInterrupt, SyncNop, NULL);
}

VOID AispDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    PAISP_DEVICE Dev = Context;
    if (Dev == NULL || Dev->Halting)
        return;
    if (Dev->DartFaulted) {
        /* U10: a DART fault ends delivery at once (FAULT never delivers, the
         * staged frame is dropped) and queues the fault teardown; without a
         * channel the latch is cleared (core aisp_policy_dart_fault). */
        struct aisp_dev_state p;
        uint32_t gen = 0;
        KIRQL irql;
        KeAcquireSpinLock(&Dev->StreamLock, &irql);
        RtlZeroMemory(&p, sizeof(p));
        p.stream = Dev->Stream;
        p.dart_faulted = true;
        p.gen = Dev->StreamGen;
        BOOLEAN held = aisp_policy_dart_fault(&p, &gen) ? TRUE : FALSE;
        Dev->Stream = p.stream;
        InterlockedExchange(&Dev->DeviceFault, 1); /* sticky (also set by the ISR) */
        if (!p.dart_faulted)
            (void)InterlockedCompareExchange(&Dev->DartFaulted, 0, 1);
        if (held)
            Dev->FaultGen = gen; /* round 3 G2: the item belongs to this generation */
        Dev->ReadyFrame = -1;
        KeReleaseSpinLock(&Dev->StreamLock, irql);
        /* P3: tear the channel down without waiting for the client. */
        if (held && InterlockedCompareExchange(&Dev->FaultOutstanding, 1, 0) == 0)
            IoQueueWorkItem(Dev->FaultWork, AispFaultWork, DelayedWorkQueue, Dev);
        return;
    }
    AispHwServiceRings(Dev);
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

    /* TERMINAL is served by the token-holding passes only (one owner, core
     * aisp_svc); this DPC marks the service pending below. */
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
                /* Privacy (core): pixels are read only while STREAMING and
                 * only for buffers the firmware marks rendered. */
                if (aisp_frame_disposition(Dev->Stream, rendered) == AISP_FRAME_DELIVER) {
                    LONG w = Dev->StagingWrite;
                    RtlCopyMemory(Dev->Staging[w], Dev->Frame[f].Va, Dev->FrameBytes);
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
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    uint32_t act = aisp_svc_dpc(&Dev->Svc); /* pending + single-flight queue, RUN only */
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    SvcQueue(Dev, act);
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
        e[n].iova[1] = Dev->Frame[f].Iova + Dev->LumaBytes;
        e[n].planes = 2, e[n].pool = aisp_soc_frame_pool(Dev->Soc);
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
    for (ULONG64 t0 = KeQueryInterruptTime();;) {
        if (ReadSlot(Dev, h2t, h2t->cursor, &slot) && aisp_h2t_acked(req.arg[0], &slot)) {
            status = STATUS_SUCCESS;
            break;
        }
        if (Elapsed(t0, AISP_BUF_TIMEOUT_US))
            break;
        ServiceRingsPass(Dev, AISP_SVC_CMD);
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
    if (Dev == NULL)
        return;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    int rc = aisp_svc_work_start(&Dev->Svc);
    KeReleaseSpinLock(&Dev->SvcLock, irql);
    if (rc == AISP_OK) {
        /* WORK pass: skipped when another pass holds the token (pending stays,
         * that pass's exit re-queues); never waits, so it cannot deadlock. */
        ServiceRingsPass(Dev, AISP_SVC_WORK);
        if (aisp_stream_may_deliver(Dev->Stream))
            (void)SubmitBuffers(Dev);
    }
    KeAcquireSpinLock(&Dev->SvcLock, &irql);
    aisp_svc_work_end(&Dev->Svc); /* last access to Dev: drain/remove may proceed after this */
    KeReleaseSpinLock(&Dev->SvcLock, irql);
}

/* Session step CONFIGURE: DMA surfaces, optional setfile, the capture plan,
 * CONFIGURED, metadata buffers (frames wait for STREAMING). */
static NTSTATUS StreamConfigure(PAISP_DEVICE Dev)
{
    struct aisp_stream_cfg cfg = {0};
    struct aisp_cmd *plan = Dev->Scratch->StreamPlan;
    uint32_t n;
    KIRQL irql;
    NTSTATUS status = AllocSurface(Dev, AISP_DATA_SURFACE_SIZE, &Dev->DataIova, &Dev->DataVa);
    for (ULONG m = 0; NT_SUCCESS(status) && m < AISP_MAX_BUFFERS; m++)
        status = AllocSurface(Dev, Dev->Soc->meta_size, &Dev->Meta[m].Iova, &Dev->Meta[m].Va);
    for (ULONG f = 0; NT_SUCCESS(status) && f < AISP_RING_FRAMES; f++)
        status = AllocSurface(Dev, Dev->FrameBytes, &Dev->Frame[f].Iova, &Dev->Frame[f].Va);
    if (!NT_SUCCESS(status))
        return status;
    LoadSetfile(Dev);

    cfg.chan = 0;
    cfg.temporal_filter = Dev->Machine.temporal_filter;
    cfg.soc = Dev->Soc;
    cfg.preset = Dev->Preset;
    cfg.fps_max_q8 = AISP_FPS_MAX_Q8;
    cfg.fps_min_q8 = AISP_FPS_MIN_Q8;
    cfg.fw = Dev->Machine.fw;
    cfg.setfile_iova = Dev->SetfileSize ? Dev->DataIova : 0;
    cfg.setfile_size = Dev->SetfileSize;
    if (aisp_plan_capture(&cfg, plan, AISP_PLAN_MAX, &n) != AISP_OK)
        return STATUS_INVALID_PARAMETER;
    status = SendPlan(Dev, plan, n);
    if (!NT_SUCCESS(status))
        return status;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CONFIGURE, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return SubmitBuffers(Dev); /* metadata only: frames wait for STREAMING */
}

/* Session step CH_START.  The S2a build (AISP_NO_CH_START) cannot build it. */
static NTSTATUS StreamChStart(PAISP_DEVICE Dev)
{
#if AISP_NO_CH_START
    UNREFERENCED_PARAMETER(Dev);
    return STATUS_ACCESS_DENIED;
#else
    struct aisp_cmd *start = &Dev->Scratch->StreamStart;
    KIRQL irql;
    aisp_cmd_ch_start(0, start);
    NTSTATUS status = AispHwSendCommand(Dev, start); /* core privacy gate inside */
    if (!NT_SUCCESS(status))
        return status;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    (void)aisp_stream_next(Dev->Stream, AISP_EV_CH_START_ACK, &Dev->Stream);
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return STATUS_SUCCESS;
#endif
}

/* Session step HOLD (S2a): CONFIGURED for AISP_S2A_HOLD_MS while interrupts
 * serve SHAREDMALLOC/TERMINAL; the sequencer then refuses and tears down. */
static NTSTATUS StreamHold(PAISP_DEVICE Dev)
{
    for (ULONG ms = 0; ms < AISP_S2A_HOLD_MS; ms += 100) {
        LARGE_INTEGER t;
        t.QuadPart = -1000000; /* 100 ms */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    Dev->S2aHeld++;
    return STATUS_SUCCESS;
}

static int SsStep(void *Ctx, enum aisp_session_step Step)
{
    PAISP_DEVICE Dev = Ctx;
    NTSTATUS status = STATUS_SUCCESS;
    switch (Step) {
    case AISP_SS_PARENT: {
        UCHAR phase = SvcPhase(Dev);
        if (phase == AISP_SVC_WEDGED)
            status = STATUS_DEVICE_HARDWARE_ERROR; /* DMA leaked after a drain timeout: never boot again */
        else if (phase != AISP_SVC_OFF)
            status = STATUS_INVALID_DEVICE_STATE;
        /* Every power-up: ps_isp_sys must be on (Mu _PS0 leaves it off when
         * the fabric is off) before the first ISP-domain access (F3). */
        else if (!NT_SUCCESS(AispParentPowered(Dev))) {
            Dev->ParentPowerRefusals++;
            status = STATUS_DEVICE_POWER_FAILURE;
        }
#if AISP_DIAG
        Dev->DiagBootStart = KeQueryInterruptTime();
#endif
        break;
    }
    case AISP_SS_POWER_ON:
        if (aisp_power_on(&Dev->Ops) != AISP_OK)
            status = STATUS_DEVICE_POWER_FAILURE;
        break;
    case AISP_SS_SVC_BOOT: {
        KIRQL irql;
        KeAcquireSpinLock(&Dev->SvcLock, &irql);
        int rc = aisp_svc_boot(&Dev->Svc); /* OFF -> RUN */
        KeReleaseSpinLock(&Dev->SvcLock, irql);
        if (rc != AISP_OK)
            status = STATUS_INVALID_DEVICE_STATE;
        else
            InterlockedExchange(&Dev->Halting, 0);
        break;
    }
    case AISP_SS_FW_BOOT:
        status = FwBootSession(Dev);
        break;
    case AISP_SS_CONFIGURE:
        status = StreamConfigure(Dev);
        break;
    case AISP_SS_HOLD:
        status = StreamHold(Dev);
        Dev->SsStatus = STATUS_DEVICE_NOT_READY; /* a hold never becomes a stream */
        break;
    case AISP_SS_CH_START:
        status = StreamChStart(Dev);
        break;
    case AISP_SS_SUBMIT_FRAMES:
        status = SubmitBuffers(Dev);
        break;
    default:
        status = STATUS_INVALID_PARAMETER;
        break;
    }
    if (!NT_SUCCESS(status)) {
        Dev->SsStatus = status;
        return AISP_E_STATE;
    }
    return AISP_OK;
}

/* PASSIVE, StateLock held.  Staging is allocated before anything is
 * powered; then the core sequencer: power-up, CONFIGURE, CH_START (or the S2a
 * HOLD), frames.  Every failure after the firmware booted ends with
 * CH_STOP + BUFFER_RETURN, scrub and shutdown (review P1). */
NTSTATUS AispHwStartStream(PAISP_DEVICE Dev)
{
    if (Dev->Preset == NULL || Dev->SensorTable == NULL)
        return STATUS_INVALID_DEVICE_STATE; /* SetDataFormat chooses the preset */
    Dev->LumaBytes = aisp_nv12_luma_size(Dev->Preset->out_w, Dev->Preset->out_h);
    Dev->FrameBytes = Dev->LumaBytes + aisp_nv12_chroma_size(Dev->Preset->out_w, Dev->Preset->out_h);
    for (ULONG i = 0; i < 2; i++) {
        if (Dev->Staging[i] != NULL && Dev->StagingBytes < Dev->FrameBytes) {
            ExFreePoolWithTag(Dev->Staging[i], AISP_POOL_TAG);
            Dev->Staging[i] = NULL;
        }
        if (Dev->Staging[i] == NULL)
            Dev->Staging[i] = ExAllocatePool2(POOL_FLAG_NON_PAGED, Dev->FrameBytes, AISP_POOL_TAG);
        if (Dev->Staging[i] == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    Dev->StagingBytes = Dev->FrameBytes;
    Dev->SsStatus = STATUS_SUCCESS; /* DeviceFault is cleared only by a new acquisition (policy) */
    /* Asahi boots the firmware for every stream (apple_isp_start_camera). */
    return SsResult(Dev, aisp_session_start(SsOps(Dev), AISP_NO_CH_START != 0));
}

/* PASSIVE, StateLock held: pin stop, D3, PnP stop, DART fault (P3).  Every
 * state that may hold a configured or running channel gets CH_STOP +
 * BUFFER_RETURN, scrub and shutdown (core aisp_session_stop). */
VOID AispHwStopStream(PAISP_DEVICE Dev)
{
    struct aisp_dev_state p, loaded;
    KIRQL irql;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    PolicyLoad(Dev, &p);
    loaded = p;
    /* Round 2, R1: a teardown that starts from FAULT (or with a DART fault
     * latched) ends the acquisition and records the device fault, whichever
     * path runs it first: fault work, D3, PnP stop, pin stop. */
    BOOLEAN active = aisp_policy_teardown(&p) ? TRUE : FALSE;
    PolicyStore(Dev, &loaded, &p);
    Dev->ReadyFrame = -1; /* nothing more leaves the driver */
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    if (p.device_fault)
        Dev->FaultTeardowns += active ? 1u : 0u;
    if (active)
        aisp_session_stop(SsOps(Dev));
}
