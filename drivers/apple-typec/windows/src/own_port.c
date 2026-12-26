/* SPDX-License-Identifier: MIT */
#include "own_port.h"

#include <UrsCx.h>
#include <aux_klib.h>
#include <ntstrsafe.h>
#include <TraceLoggingProvider.h>

#include "atcphy_compat.h"

#define OWN_TAG 'CTPA'
#define PAGE16 0x4000u
#define FOUR_GIB 0x100000000ull
#define MILLISECOND 1000ull   /* the core counts microseconds */
#define SLEEP_LIMIT (5000ull * MILLISECOND)
#define WAKE_LIMIT (5000ull * MILLISECOND)

/* {E0493AF8-1911-4E76-B2AC-C08EC324F6F0} */
TRACELOGGING_DEFINE_PROVIDER(Trace, "AppleTypeCPort",
    (0xe0493af8, 0x1911, 0x4e76, 0xb2, 0xac, 0xc0, 0x8e, 0xc3, 0x24, 0xf6, 0xf0));

/* What all ports have in common. */
static struct {
    PVOID TableMemory;
    ATC_TABLE Table;
    BOOLEAN Broken; /* a table exists, but it is not usable */
    ULONG PortOwner, UsbDartOwner, DpAltMode;
    struct {
        KSPIN_LOCK Lock; /* taken at the interrupt's IRQL */
        KIRQL Irql;
        ATC_LINE State;
        OWN_PORT *Member[ATC_TABLE_MAX_PORTS];
    } Line[ATC_TABLE_MAX_PORTS];
    FAST_MUTEX Bus[ATC_TABLE_MAX_PORTS];
} G;

/* ---- table and switches ---------------------------------------------------- */

static VOID ReadTable(VOID)
{
    const ULONG provider = 'ACPI';
    ATC_TABLE_STATUS result;
    ULONG size = 0, got;
    NTSTATUS status;

    status = AuxKlibGetSystemFirmwareTable(provider, ATC_TABLE_SIGNATURE, NULL, 0, &size);
    TraceLoggingWrite(Trace, "FindTable", TraceLoggingNTStatus(status, "Status"),
                      TraceLoggingUInt32(size, "Size"));
    if (size == 0)
        return; /* no such table: the ports are the hypervisor's */
    G.Broken = TRUE;
    G.TableMemory = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, OWN_TAG);
    if (!G.TableMemory)
        return;
    status = AuxKlibGetSystemFirmwareTable(provider, ATC_TABLE_SIGNATURE, G.TableMemory, size,
                                           &got);
    if (!NT_SUCCESS(status))
        return;
    result = AtcTableOpen(&G.Table, G.TableMemory, size);
    TraceLoggingWrite(Trace, "Table", TraceLoggingUInt32(result, "Result"),
                      TraceLoggingUInt32(size, "Size"));
    G.Broken = result != AtcTableOk;
}

static ULONG ReadSwitch(WDFKEY Key, PCUNICODE_STRING Name)
{
    ULONG value = 0;

    return NT_SUCCESS(WdfRegistryQueryULong(Key, Name, &value)) ? value : 0;
}

NTSTATUS OwnDriverLoad(WDFDRIVER Driver)
{
    DECLARE_CONST_UNICODE_STRING(portOwner, L"PortOwner");
    DECLARE_CONST_UNICODE_STRING(dartOwner, L"UsbDartOwner");
    DECLARE_CONST_UNICODE_STRING(dpAltMode, L"DpAltMode");
    NTSTATUS status;
    WDFKEY key;
    ULONG i;

    TraceLoggingRegister(Trace);
    for (i = 0; i < ATC_TABLE_MAX_PORTS; i++) {
        KeInitializeSpinLock(&G.Line[i].Lock);
        ExInitializeFastMutex(&G.Bus[i]);
    }
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES,
                                                      &key))) {
        G.PortOwner = ReadSwitch(key, &portOwner);
        G.UsbDartOwner = ReadSwitch(key, &dartOwner);
        G.DpAltMode = ReadSwitch(key, &dpAltMode);
        WdfRegistryClose(key);
    }
    status = AuxKlibInitialize();
    if (!NT_SUCCESS(status)) {
        TraceLoggingUnregister(Trace);
        return status;
    }
    ReadTable();
    return STATUS_SUCCESS;
}

VOID OwnDriverUnload(VOID)
{
    if (G.TableMemory)
        ExFreePoolWithTag(G.TableMemory, OWN_TAG);
    G.TableMemory = NULL;
    TraceLoggingUnregister(Trace);
}

atc_mode OwnChooseMode(ULONG64 XhciBase, const ATC_TABLE_PORT **Row)
{
    atc_mode mode;

    *Row = G.Table.Header ? AtcTableFindUsb(&G.Table, XhciBase) : NULL;
    mode = atc_choose_mode(G.Broken, *Row ? (*Row)->Owner : 0, G.PortOwner, G.UsbDartOwner);
    TraceLoggingWrite(Trace, "Mode", TraceLoggingHexUInt64(XhciBase, "Xhci"),
                      TraceLoggingUInt32(*Row ? (*Row)->Owner : 0, "Owner"),
                      TraceLoggingUInt32(mode, "Mode"));
    return mode;
}

/* ---- registers, time -------------------------------------------------------- */

static VOID Pause(ULONG Microseconds)
{
    if (Microseconds > 100 && KeGetCurrentIrql() <= APC_LEVEL) {
        LARGE_INTEGER time;

        time.QuadPart = -10ll * Microseconds;
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &time);
        return;
    }
    while (Microseconds > 50) {
        KeStallExecutionProcessor(50);
        Microseconds -= 50;
    }
    KeStallExecutionProcessor(Microseconds);
}

static ULONG64 Now(VOID)
{
    ULONG64 counter;

    return KeQueryInterruptTimePrecise(&counter) / 10;
}

static uint32_t IoRead(void *context, ATC_BLOCK block, uint32_t offset)
{
    const OWN_PORT *own = context;

    return READ_REGISTER_ULONG((volatile ULONG *)(own->Mapped[block] + offset));
}
static void IoWrite(void *context, ATC_BLOCK block, uint32_t offset, uint32_t value)
{
    const OWN_PORT *own = context;

    WRITE_REGISTER_ULONG((volatile ULONG *)(own->Mapped[block] + offset), value);
}
static void IoDelay(void *context, uint32_t microseconds)
{
    UNREFERENCED_PARAMETER(context);
    Pause(microseconds);
}
static uint32_t DartRead(void *context, DCP_BLOCK_KIND block, uint32_t offset)
{
    UNREFERENCED_PARAMETER(block);
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)context + offset));
}
static void DartWrite(void *context, DCP_BLOCK_KIND block, uint32_t offset, uint32_t value)
{
    UNREFERENCED_PARAMETER(block);
    __dsb(_ARM64_BARRIER_SY); /* the page tables are in memory */
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)context + offset), value);
}

u32 atcphy_read32(const volatile u8 *address)
{
    return READ_REGISTER_ULONG((volatile ULONG *)address);
}
void atcphy_write32(volatile u8 *address, u32 value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)address, value);
}
void atcphy_delay(u32 us)
{
    Pause(us);
}
void *atcphy_allocate(size_t size)
{
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, OWN_TAG);
}
void atcphy_free(void *memory)
{
    if (memory)
        ExFreePoolWithTag(memory, OWN_TAG);
}
void atcphy_log(const char *format, ...)
{
    CHAR text[160];
    va_list arguments;

    va_start(arguments, format);
    if (NT_SUCCESS(RtlStringCbVPrintfA(text, sizeof(text), format, arguments)))
        TraceLoggingWrite(Trace, "Phy", TraceLoggingString(text, "Text"));
    va_end(arguments);
}

/* ---- page tables of the DARTs ----------------------------------------------- */

/* Memory above 4 GiB has the same address for Windows and for a device. */
static BOOLEAN DeviceAddress(ULONG64 guest, ULONG64 *physical)
{
    uint64_t translated;

    if (guest >= FOUR_GIB) {
        *physical = guest;
        return TRUE;
    }
    if (AtcTableTranslate(&G.Table, guest, PAGE16, &translated) < PAGE16)
        return FALSE;
    *physical = translated;
    return TRUE;
}

static OWN_CHUNK *NewChunk(OWN_PORT *own)
{
    const SIZE_T size = (OWN_CHUNK_PAGES + 1) * (SIZE_T)PAGE16;
    PHYSICAL_ADDRESS lowest, highest, boundary, physical;
    OWN_CHUNK *chunk;
    ULONG skip;

    lowest.QuadPart = boundary.QuadPart = 0;
    highest.QuadPart = MAXLONGLONG;
    chunk = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*chunk), OWN_TAG);
    if (!chunk)
        return NULL;
    /* Write-combined: not cached, and ordinary memory for the compiler's
     * block instructions. */
    chunk->Memory = MmAllocateContiguousNodeMemory(size, lowest, highest, boundary,
                                                   PAGE_READWRITE | PAGE_WRITECOMBINE,
                                                   MM_ANY_NODE_OK);
    if (!chunk->Memory) {
        ExFreePoolWithTag(chunk, OWN_TAG);
        return NULL;
    }
    physical = MmGetPhysicalAddress(chunk->Memory);
    skip = (ULONG)(0u - (ULONG)physical.QuadPart) & (PAGE16 - 1u);
    chunk->Aligned = (PUCHAR)chunk->Memory + skip;
    chunk->Guest = (ULONG64)physical.QuadPart + skip;
    chunk->Next = own->Chunks;
    own->Chunks = chunk;
    return chunk;
}

static bool OsAllocatePage(void *context, uint64_t **page, uint64_t *physical)
{
    OWN_PORT *own = context;
    OWN_CHUNK *chunk = own->Chunks;
    ULONG64 address;

    if (!chunk || chunk->Used == OWN_CHUNK_PAGES)
        chunk = NewChunk(own);
    if (!chunk || !DeviceAddress(chunk->Guest + (ULONG64)chunk->Used * PAGE16, &address))
        return false;
    *physical = address;
    *page = (uint64_t *)(chunk->Aligned + (SIZE_T)chunk->Used * PAGE16);
    RtlZeroMemory(*page, PAGE16);
    chunk->Used++;
    chunk->Live++;
    return true;
}

static VOID FreeChunks(OWN_PORT *own)
{
    while (own->Chunks) {
        OWN_CHUNK *chunk = own->Chunks;

        own->Chunks = chunk->Next;
        if (!chunk->Live) /* else a DART may still read it: it stays for ever */
            MmFreeContiguousMemory(chunk->Memory);
        ExFreePoolWithTag(chunk, OWN_TAG);
    }
}

static void OsFreePage(void *context, uint64_t *page, uint64_t physical)
{
    OWN_PORT *own = context;
    OWN_CHUNK *chunk;

    UNREFERENCED_PARAMETER(physical);
    for (chunk = own->Chunks; chunk; chunk = chunk->Next)
        if ((PUCHAR)page >= chunk->Aligned &&
            (PUCHAR)page < chunk->Aligned + OWN_CHUNK_PAGES * (SIZE_T)PAGE16)
            chunk->Live--;
}
static const ATC_OS_OPS OsOps = {OsAllocatePage, OsFreePage};

/* ---- the shared interrupt pin ------------------------------------------------- */

/* The pair changes the IRQL on purpose: a spin lock at the level of a device. */
#pragma warning(push)
#pragma warning(disable : 28167)
static KIRQL LineLock(ULONG line)
{
    KIRQL old = KeGetCurrentIrql();

    if (old < G.Line[line].Irql)
        KeRaiseIrql(G.Line[line].Irql, &old);
    KeAcquireSpinLockAtDpcLevel(&G.Line[line].Lock);
    return old;
}
static VOID LineUnlock(ULONG line, KIRQL old)
{
    KeReleaseSpinLockFromDpcLevel(&G.Line[line].Lock);
    if (KeGetCurrentIrql() != old)
        KeLowerIrql(old);
}
#pragma warning(pop)

static VOID LineApply(OWN_PORT *own, ATC_LINE_ACTION action)
{
    const ATC_IO *io = &own->Backend.Config.Io;

    if (action == AtcLineNothing)
        return;
    if (action == AtcLineUnmask)
        AtcPinClear(io, own->Row->Pin, own->Row->PinGroup);
    AtcPinSet(io, own->Row->Pin, own->Row->PinGroup, action == AtcLineUnmask);
    if (action == AtcLineMask)
        AtcPinClear(io, own->Row->Pin, own->Row->PinGroup);
}

BOOLEAN OwnIsr(OWN_PORT *Own)
{
    const ULONG index = Own->LineIndex;
    KIRQL old = LineLock(index);
    BOOLEAN ours = FALSE;

    if (G.Line[index].State.Members) {
        ATC_LINE_ACTION action;
        ULONG i;

        ours = AtcPinFired(&Own->Backend.Config.Io, Own->Row->Pin, Own->Row->PinGroup);
        action = AtcLineFired(&G.Line[index].State, ours);
        LineApply(Own, action);
        if (action == AtcLineMask) {
            for (i = 0; i < ATC_TABLE_MAX_PORTS; i++) {
                OWN_PORT *member = G.Line[index].Member[i];

                if (member) {
                    AtcPortControllerEvent(&member->Port);
                    if (!ours) { /* this processor may never get out of the interrupt */
                        PROCESSOR_NUMBER other;

                        if (NT_SUCCESS(KeGetProcessorNumberFromIndex(
                                (KeGetCurrentProcessorNumberEx(NULL) + 1) %
                                    KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS),
                                &other)))
                            (VOID)KeSetTargetProcessorDpcEx(&member->GiveUpDpc, &other);
                        KeInsertQueueDpc(&member->GiveUpDpc, NULL, NULL);
                    }
                    KeInsertQueueDpc(&member->WakeDpc, NULL, NULL);
                }
            }
        }
    }
    LineUnlock(index, old);
    return ours;
}

/* Around the time in which the port's controller may use the pin.  Every device of the
 * pin can serve it for all, so this does not depend on the own interrupt. */
static VOID LineMember(OWN_PORT *own, BOOLEAN member)
{
    const ULONG index = own->LineIndex, bit = 1u << own->Index;
    const KIRQL old = LineLock(index);

    if (member) {
        G.Line[index].Member[own->Index] = own;
        LineApply(own, AtcLineJoin(&G.Line[index].State, bit));
    } else if (G.Line[index].Member[own->Index]) {
        G.Line[index].Member[own->Index] = NULL;
        LineApply(own, AtcLineLeave(&G.Line[index].State, bit));
    }
    LineUnlock(index, old);
}

/* After the interrupt was connected, before it is disconnected. */
VOID OwnInterruptConnected(OWN_PORT *Own, BOOLEAN Connected)
{
    WdfWaitLockAcquire(Own->Lock, NULL);
    Own->Connected = Connected;
    WdfWaitLockRelease(Own->Lock);
    KeSetEvent(&Own->Wake, IO_NO_INCREMENT, FALSE);
}

/* After a run of the core: may the pin be unmasked?  Result: read by time. */
static BOOLEAN LineAfterRun(OWN_PORT *own)
{
    const ULONG index = own->LineIndex;
    KIRQL old = LineLock(index);
    BOOLEAN poll = TRUE, useless = !own->PinUsable;

    if (G.Line[index].Member[own->Index] == own) {
        /* If the pin fired after the read, it fires again at once. */
        if (own->ReadDone)
            LineApply(own, AtcLineAsked(&G.Line[index].State, 1u << own->Index, own->ReadEvent));
        poll = AtcLinePoll(&G.Line[index].State);
        useless = G.Line[index].State.Broken;
    }
    LineUnlock(index, old);
    if (own->ReadDone)
        own->ReadDone = own->ReadEvent = FALSE;
    if (useless && own->Connected) {
        /* Whoever holds it: nobody would ever lower it again. */
        own->Connected = FALSE;
        WdfInterruptReportInactive(own->Interrupt);
        TraceLoggingWrite(Trace, "InterruptOff", TraceLoggingUInt32(own->Row->Port, "Port"));
    }
    return poll;
}

/* ---- operations of the core ---------------------------------------------------- */

static uint64_t OpNow(void *context)
{
    UNREFERENCED_PARAMETER(context);
    return Now();
}
static bool OpReadController(void *context, ATC_CONTROLLER *controller)
{
    OWN_PORT *own = context;
    bool ok = false;

    ExAcquireFastMutex(&G.Bus[own->BusIndex]);
    if (!own->ControllerStarted)
        own->ControllerStarted =
            AtcControllerStart(&own->Backend.Config.Io, (uint8_t)own->Row->Address,
                               own->Backend.Rows.Controller);
    if (own->ControllerStarted)
        ok = AtcBackendReadController(&own->Backend, controller);
    ExReleaseFastMutex(&G.Bus[own->BusIndex]);
    if (controller->AnyEvent)
        own->ReadEvent = TRUE;
    own->ReadDone = ok;
    TraceLoggingWrite(Trace, "Controller", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingBoolean(ok, "Ok"),
                      TraceLoggingHexUInt32(controller->Status, "Status"),
                      TraceLoggingHexUInt32(controller->DataStatus, "Data"),
                      TraceLoggingBoolean(controller->PlugEvent, "PlugEvent"),
                      TraceLoggingBoolean(controller->DataEvent, "DataEvent"));
    return ok;
}
static bool OpPhySet(void *context, AXD_PHY_MODE mode, bool flipped)
{
    OWN_PORT *own = context;
    bool ok = AtcBackendPhySet(&own->Backend, mode, flipped);

    TraceLoggingWrite(Trace, "PhySet", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingUInt32(mode, "Mode"), TraceLoggingBoolean(flipped, "Flipped"),
                      TraceLoggingBoolean(ok, "Ok"));
    return ok;
}
static bool OpUsbUp(void *context, bool superSpeed)
{
    OWN_PORT *own = context;
    bool ok = AtcBackendUsbUp(&own->Backend, superSpeed);

    TraceLoggingWrite(Trace, "UsbUp", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingBoolean(superSpeed, "SuperSpeed"),
                      TraceLoggingBoolean(ok, "Ok"));
    return ok;
}
static void OpUsbDown(void *context)
{
    OWN_PORT *own = context;

    AtcBackendUsbDown(&own->Backend);
    TraceLoggingWrite(Trace, "UsbDown", TraceLoggingUInt32(own->Row->Port, "Port"));
}
static bool OpXhciHalted(void *context)
{
    return AtcBackendXhciHalted(&((OWN_PORT *)context)->Backend);
}
static void OpXhciStop(void *context)
{
    OWN_PORT *own = context;

    TraceLoggingWrite(Trace, "XhciStop", TraceLoggingUInt32(own->Row->Port, "Port"));
    AtcBackendXhciStop(&own->Backend);
}
static bool OpDartReady(void *context)
{
    return AtcBackendDartReady(&((OWN_PORT *)context)->Backend);
}
static void OpReport(void *context, bool host)
{
    OWN_PORT *own = context;

    TraceLoggingWrite(Trace, "Report", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingBoolean(host, "Host"));
    UrsReportHardwareEvent(own->Device,
                           host ? UrsHardwareEventPortTypeDfp : UrsHardwareEventDetach);
}
static bool OpRoute(void *context, uint32_t pipe)
{
    return AtcBackendRoute(&((OWN_PORT *)context)->Backend, pipe);
}
static void OpUnroute(void *context)
{
    AtcBackendUnroute(&((OWN_PORT *)context)->Backend);
}
static bool OpLinkRate(void *context, uint32_t mbps)
{
    return AtcBackendLinkRate(&((OWN_PORT *)context)->Backend, mbps);
}
static void OpEvent(void *context, const ATC_EVENT *event)
{
    OWN_PORT *own = context;
    APPLE_PORT_EVENT out = {0};

    TraceLoggingWrite(Trace, "Display", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingUInt32(event->Kind, "Kind"),
                      TraceLoggingUInt32(event->Epoch, "Epoch"),
                      TraceLoggingUInt32(event->Value, "Value"));
    if (event->Kind == AtcEventAnswer) {
        own->Answer = event->Value != 0;
        return;
    }
    if (!own->Callback)
        return;
    switch (event->Kind) {
    case AtcEventAvailable: out.Kind = ApplePortEventAvailable; break;
    case AtcEventHpd: out.Kind = ApplePortEventHpd; break;
    case AtcEventHpdPulse: out.Kind = ApplePortEventHpdPulse; break;
    default: out.Kind = ApplePortEventGoing; break;
    }
    out.Epoch = event->Epoch;
    out.Value = event->Value;
    out.Port = own->Row->Port;
    out.Deadline = event->Deadline;
    own->Callback(own->ListenerContext, &out);
}
static const ATC_PORT_OPS PortOps = {
    OpNow, OpReadController, OpPhySet, OpUsbUp, OpUsbDown, OpXhciHalted, OpXhciStop, OpDartReady,
    OpReport, OpRoute, OpUnroute, OpLinkRate, OpEvent};

/* ---- worker ---------------------------------------------------------------------- */

static VOID Lock(OWN_PORT *own)
{
    WdfWaitLockAcquire(own->Lock, NULL);
    own->Holder = KeGetCurrentThread();
}
static VOID Unlock(OWN_PORT *own)
{
    own->Holder = NULL;
    WdfWaitLockRelease(own->Lock);
}

static VOID TraceState(OWN_PORT *own)
{
    const ATC_PORT *p = &own->Port;
    ULONG state[3];

    state[0] = (ULONG)p->Seen.Mode | (ULONG)p->Now.Mode << 8 | (ULONG)p->Wait << 16;
    state[1] = (ULONG)p->UsbUp | (ULONG)p->Reported << 1 | (ULONG)p->HostRole << 2 |
               (ULONG)p->ReadFailed << 3 | (ULONG)p->Offered << 4 | (ULONG)p->Claimed << 5 |
               (ULONG)p->Hpd << 6 | (ULONG)p->Asleep << 7 |
               (ULONG)(p->Config.PollPeriod != 0) << 8;
    state[2] = p->Failures;
    if (RtlEqualMemory(state, own->Traced, sizeof(state)))
        return;
    RtlCopyMemory(own->Traced, state, sizeof(state));
    TraceLoggingWrite(Trace, "State", TraceLoggingUInt32(own->Row->Port, "Port"),
                      TraceLoggingUInt32(p->Seen.Mode, "Seen"),
                      TraceLoggingUInt32(p->Now.Mode, "Now"),
                      TraceLoggingUInt32(p->Wait, "Wait"),
                      TraceLoggingHexUInt32(state[1], "Flags"),
                      TraceLoggingUInt32(p->Failures, "Failures"));
}

/* Locked.  Returns the time of the next run, 0 = after an event. */
static ULONG64 Run(OWN_PORT *own)
{
    ULONG64 next = 0;
    ULONG i;

    for (i = 0; i < 4; i++) {
        ULONG64 period;

        next = AtcPortRun(&own->Port);
        period = LineAfterRun(own) ? ATC_LINE_POLL : 0;
        if (own->Port.Config.PollPeriod == period)
            break;
        AtcPortPoll(&own->Port, period);
        next = Now(); /* in case this was the last time */
    }
    TraceState(own);
    return next;
}

static KSTART_ROUTINE Worker;
static VOID Worker(PVOID Context)
{
    OWN_PORT *own = Context;

    for (;;) {
        ULONG64 next = 0, now;
        LARGE_INTEGER time;
        BOOLEAN stop;

        Lock(own);
        stop = own->Stop;
        if (!stop && own->Running)
            next = Run(own);
        Unlock(own);
        if (stop)
            break;
        now = Now();
        time.QuadPart = next > now ? -10ll * (LONGLONG)(next - now) : 0;
        (VOID)KeWaitForSingleObject(&own->Wake, Executive, KernelMode, FALSE,
                                    next != 0 ? &time : NULL);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static KDEFERRED_ROUTINE WakeWorker;
static VOID WakeWorker(PKDPC Dpc, PVOID Context, PVOID Argument1, PVOID Argument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);
    if (Context)
        KeSetEvent(&((OWN_PORT *)Context)->Wake, IO_NO_INCREMENT, FALSE);
}

VOID OwnSetRole(OWN_PORT *Own, BOOLEAN Host)
{
    AtcPortRole(&Own->Port, Host != FALSE);
    KeSetEvent(&Own->Wake, IO_NO_INCREMENT, FALSE);
    TraceLoggingWrite(Trace, "Role", TraceLoggingUInt32(Own->Row->Port, "Port"),
                      TraceLoggingBoolean(Host, "Host"));
}

/* ---- power ------------------------------------------------------------------------ */

/* The worker does the work; the display driver may have to release the port. */
static BOOLEAN WaitUntil(OWN_PORT *own, bool (*done)(const ATC_PORT *), ULONG64 limit)
{
    const ULONG64 end = Now() + limit;

    KeSetEvent(&own->Wake, IO_NO_INCREMENT, FALSE);
    for (;;) {
        BOOLEAN ready;

        Lock(own);
        ready = done(&own->Port);
        Unlock(own);
        if (ready || Now() >= end)
            return ready;
        Pause((ULONG)MILLISECOND);
    }
}

/* Locked.  The hardware is not used any more; it may lose its power. */
static VOID LetGo(OWN_PORT *own)
{
    own->Running = FALSE;
    /* Also if the start of the controller failed: it may have got half of it. */
    ExAcquireFastMutex(&G.Bus[own->BusIndex]);
    (VOID)AtcControllerStop(&own->Backend.Config.Io, (uint8_t)own->Row->Address,
                            own->Backend.Rows.Controller);
    ExReleaseFastMutex(&G.Bus[own->BusIndex]);
    LineMember(own, FALSE);
    if (!AtcBackendDartClose(&own->Backend))
        TraceLoggingWrite(Trace, "DartNotClosed", TraceLoggingUInt32(own->Row->Port, "Port"));
}

NTSTATUS OwnD0Entry(OWN_PORT *Own)
{
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN ok;

    Lock(Own);
    ok = AtcBackendTakeOver(&Own->Backend);
    if (ok) {
        Own->PinUsable = AtcPinGroupFree(&Own->Backend.Config.Io, Own->Row->PinCount,
                                         Own->Row->Pin, Own->Row->PinGroup);
        Own->ControllerStarted = FALSE;
        if (Own->PinUsable)
            LineMember(Own, TRUE);
        AtcPortWake(&Own->Port); /* reads the controller too */
        Own->Running = TRUE;
    }
    Unlock(Own);
    TraceLoggingWrite(Trace, "TakeOver", TraceLoggingUInt32(Own->Row->Port, "Port"),
                      TraceLoggingBoolean(ok, "Ok"),
                      TraceLoggingBoolean(Own->PinUsable, "PinUsable"));
    if (!ok)
        return STATUS_DEVICE_HARDWARE_ERROR;
    ok = WaitUntil(Own, AtcPortIsRestored, WAKE_LIMIT);
    TraceLoggingWrite(Trace, "Awake", TraceLoggingUInt32(Own->Row->Port, "Port"),
                      TraceLoggingBoolean(ok, "Ok"));
    Lock(Own);
    /* A USB child would now read registers of a controller in reset. */
    if ((Own->Port.HostRole || Own->Port.Reported) && !Own->Port.UsbUp) {
        LetGo(Own); /* there will be no D0 exit */
        status = STATUS_DEVICE_HARDWARE_ERROR;
    }
    Unlock(Own);
    return status;
}

VOID OwnD0Exit(OWN_PORT *Own)
{
    BOOLEAN off;

    Lock(Own);
    AtcPortSleep(&Own->Port);
    Unlock(Own);
    /* If it does not end, the next start takes over whatever is left. */
    off = WaitUntil(Own, AtcPortIsOff, SLEEP_LIMIT);
    TraceLoggingWrite(Trace, "Asleep", TraceLoggingUInt32(Own->Row->Port, "Port"),
                      TraceLoggingBoolean(off, "Ok"));
    Lock(Own);
    LetGo(Own);
    Unlock(Own);
}

/* ---- resources -------------------------------------------------------------------- */

static NTSTATUS CheckAreas(OWN_PORT *own, WDFCMRESLIST translated)
{
    atc_area areas[OWN_MAX_AREAS];
    ULONG count = 1, interrupts = 0, i, n = WdfCmResourceListGetCount(translated);

    areas[0] = own->Host;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(translated, i);

        if (!d)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (d->Type == CmResourceTypeInterrupt) {
            KIRQL irql = (KIRQL)d->u.Interrupt.Level;

            interrupts++;
            /* All ports of a line have the same interrupt. */
            if (G.Line[own->LineIndex].Irql && G.Line[own->LineIndex].Irql != irql)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            G.Line[own->LineIndex].Irql = irql;
        } else if (d->Type == CmResourceTypeMemory) {
            if (count == OWN_MAX_AREAS)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            areas[count].base = (ULONG64)d->u.Memory.Start.QuadPart;
            areas[count++].size = d->u.Memory.Length;
        }
    }
    if (interrupts != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (i = 0; i < AtcTableBlockCount; i++) {
        /* Bus and pins belong to several devices: only the table names them. */
        if (i == AtcTableI2c || i == AtcTablePins)
            continue;
        if (!atc_area_covered(areas, count, own->Row->Block[i].Base, own->Row->Block[i].Size))
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS AddMemory(OWN_PORT *own)
{
    PPHYSICAL_MEMORY_RANGE ranges = MmGetPhysicalMemoryRanges();
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    if (!ranges)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; ranges[i].BaseAddress.QuadPart || ranges[i].NumberOfBytes.QuadPart; i++)
        if (!AtcBackendAddMemory(&own->Backend, (ULONG64)ranges[i].BaseAddress.QuadPart,
                                 (ULONG64)ranges[i].NumberOfBytes.QuadPart)) {
            TraceLoggingWrite(Trace, "MemoryNotInTable",
                              TraceLoggingHexUInt64(ranges[i].BaseAddress.QuadPart, "Base"),
                              TraceLoggingHexUInt64(ranges[i].NumberOfBytes.QuadPart, "Size"));
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            break;
        }
    ExFreePool(ranges);
    return status;
}

NTSTATUS OwnPrepare(OWN_PORT *Own, WDFCMRESLIST Translated)
{
    ATC_BACKEND_CONFIG config = {0};
    ATC_PORT_CONFIG port = {0};
    OBJECT_ATTRIBUTES attributes;
    HANDLE thread;
    NTSTATUS status;
    ULONG i;

    Own->Index = (ULONG)(Own->Row - G.Table.Ports);
    Own->LineIndex = Own->BusIndex = Own->Index;
    for (i = Own->Index; i-- > 0;) {
        const ATC_TABLE_PORT *other = &G.Table.Ports[i];

        if (other->Owner != AtcOwnerWindows)
            continue;
        if (other->Pin == Own->Row->Pin &&
            other->Block[AtcTablePins].Base == Own->Row->Block[AtcTablePins].Base)
            Own->LineIndex = i;
        if (other->Block[AtcTableI2c].Base == Own->Row->Block[AtcTableI2c].Base)
            Own->BusIndex = i;
    }
    status = CheckAreas(Own, Translated);
    if (!NT_SUCCESS(status))
        return status;
    for (i = 0; i < AtcTableBlockCount; i++) {
        PHYSICAL_ADDRESS base;

        base.QuadPart = (LONGLONG)Own->Row->Block[i].Base;
        Own->Mapped[i] = MmMapIoSpaceEx(base, (SIZE_T)Own->Row->Block[i].Size,
                                        PAGE_READWRITE | PAGE_NOCACHE);
        if (!Own->Mapped[i])
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    config.Table = &G.Table;
    config.Port = Own->Row;
    config.Io.Context = Own;
    config.Io.Read32 = IoRead;
    config.Io.Write32 = IoWrite;
    config.Io.Delay = IoDelay;
    for (i = 0; i < ATC_DARTS; i++) {
        config.DartIo[i].Context = (PVOID)Own->Mapped[AtcTableDart0 + i];
        config.DartIo[i].Read32 = DartRead;
        config.DartIo[i].Write32 = DartWrite;
        config.DartIo[i].Delay = IoDelay;
    }
    config.Phy.core = (ULONG64)Own->Mapped[AtcTablePhyCore];
    config.Phy.axi2af = (ULONG64)Own->Mapped[AtcTablePhyAxi];
    config.Phy.usb2phy = (ULONG64)Own->Mapped[AtcTablePhyUsb2];
    config.Phy.pipehandler = (ULONG64)Own->Mapped[AtcTablePipe];
    config.Phy.lpdptx = (ULONG64)Own->Mapped[AtcTablePhyDp];
    config.Os = &OsOps;
    config.OsContext = Own;
    if (!AtcBackendInit(&Own->Backend, &config))
        return STATUS_INSUFFICIENT_RESOURCES;
    port.Controller = Own->Backend.Rows.Controller;
    port.DisplayAllowed = G.DpAltMode == 1;
    Lock(Own);
    AtcPortInit(&Own->Port, &port, &PortOps, Own);
    AtcPortListen(&Own->Port, Own->Callback != NULL);
    Own->Stop = FALSE;
    Unlock(Own);
    status = AddMemory(Own);
    if (!NT_SUCCESS(status))
        return status;

    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attributes, NULL, NULL, Worker, Own);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceObjectByHandle(thread, SYNCHRONIZE, *PsThreadType, KernelMode,
                                       (PVOID *)&Own->Thread, NULL);
    NT_ASSERT(NT_SUCCESS(status)); /* a handle that was just created */
    ZwClose(thread);
    return status;
}

VOID OwnRelease(OWN_PORT *Own)
{
    ULONG i;

    Lock(Own);
    Own->Stop = TRUE;
    Unlock(Own);
    if (Own->Thread) {
        KeSetEvent(&Own->Wake, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(Own->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Own->Thread);
        Own->Thread = NULL;
    }
    KeFlushQueuedDpcs();
    (VOID)AtcBackendFree(&Own->Backend); /* the chunks know what must stay */
    FreeChunks(Own);
    for (i = 0; i < AtcTableBlockCount; i++)
        if (Own->Mapped[i]) {
            MmUnmapIoSpace((PVOID)Own->Mapped[i], (SIZE_T)Own->Row->Block[i].Size);
            Own->Mapped[i] = NULL;
        }
}

/* ---- interface to the display driver ------------------------------------------------ */

static VOID InterfaceReference(PVOID Context)
{
    WdfObjectReference(((OWN_PORT *)Context)->Device);
}
static VOID InterfaceDereference(PVOID Context)
{
    WdfObjectDereference(((OWN_PORT *)Context)->Device);
}

static NTSTATUS Enter(OWN_PORT *own)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (own->Holder == KeGetCurrentThread())
        return STATUS_POSSIBLE_DEADLOCK;
    Lock(own);
    return STATUS_SUCCESS;
}

static NTSTATUS Listen(PVOID Context, APPLE_PORT_CALLBACK Callback, PVOID ListenerContext)
{
    OWN_PORT *own = Context;
    NTSTATUS status = Enter(own);

    if (!NT_SUCCESS(status))
        return status;
    if (Callback && !own->Row)
        status = STATUS_NOT_SUPPORTED;
    else if (Callback && own->Callback)
        status = STATUS_SHARING_VIOLATION;
    else {
        own->Callback = Callback;
        own->ListenerContext = ListenerContext;
        AtcPortListen(&own->Port, Callback != NULL);
    }
    Unlock(own);
    KeSetEvent(&own->Wake, IO_NO_INCREMENT, FALSE);
    return status;
}

static NTSTATUS Request(OWN_PORT *own, const ATC_REQUEST *request)
{
    NTSTATUS status = Enter(own);

    if (!NT_SUCCESS(status))
        return status;
    if (!own->Running) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        own->Answer = FALSE;
        AtcPortRequest(&own->Port, request);
        if (!own->Answer)
            status = STATUS_REQUEST_NOT_ACCEPTED;
    }
    Unlock(own);
    KeSetEvent(&own->Wake, IO_NO_INCREMENT, FALSE);
    return status;
}

static NTSTATUS Acquire(PVOID Context, ULONG Epoch, ULONG Pipe)
{
    ATC_REQUEST request = {0};

    request.Kind = AtcRequestAcquire;
    request.Epoch = Epoch;
    request.Value = Pipe;
    return Request(Context, &request);
}
static NTSTATUS Link(PVOID Context, ULONG Epoch, ULONG Kind, ULONG Value, ULONG Value2)
{
    ATC_REQUEST request = {0};

    request.Kind = AtcRequestLink;
    request.Epoch = Epoch;
    request.Link.Kind = (AXD_PHY_OP_KIND)Kind;
    request.Link.Value = Value;
    request.Link.Value2 = Value2;
    return Request(Context, &request);
}
static NTSTATUS Release(PVOID Context, ULONG Epoch)
{
    ATC_REQUEST request = {0};

    request.Kind = AtcRequestRelease;
    request.Epoch = Epoch;
    return Request(Context, &request);
}

NTSTATUS OwnPortCreate(WDFDEVICE Device, OWN_PORT *Own)
{
    APPLE_PORT_INTERFACE table = {0};
    WDF_QUERY_INTERFACE_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    Own->Device = Device;
    KeInitializeEvent(&Own->Wake, SynchronizationEvent, FALSE);
    KeInitializeDpc(&Own->WakeDpc, WakeWorker, Own);
    KeInitializeDpc(&Own->GiveUpDpc, WakeWorker, Own);
    KeSetImportanceDpc(&Own->GiveUpDpc, HighImportance);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Device;
    status = WdfWaitLockCreate(&attributes, &Own->Lock);
    if (!NT_SUCCESS(status))
        return status;

    table.Header.Size = sizeof(table);
    table.Header.Version = APPLE_PORT_INTERFACE_VERSION;
    table.Header.Context = Own;
    table.Header.InterfaceReference = InterfaceReference;
    table.Header.InterfaceDereference = InterfaceDereference;
    table.Listen = Listen;
    table.Acquire = Acquire;
    table.Link = Link;
    table.Release = Release;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&config, &table.Header, &GUID_APPLE_PORT_INTERFACE, NULL);
    status = WdfDeviceAddQueryInterface(Device, &config);
    if (!NT_SUCCESS(status))
        return status;
    return WdfDeviceCreateDeviceInterface(Device, &GUID_APPLE_PORT_INTERFACE, NULL);
}
