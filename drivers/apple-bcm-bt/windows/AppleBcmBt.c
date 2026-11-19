/* SPDX-License-Identifier: MIT */
/*
 * AppleBcmBt - Bluetooth transport bus driver for the Broadcom BCM4377-family Bluetooth
 * PCIe function of Apple machines (J313: BCM4378, PCI 14e4:5f69).
 *
 * Windows architecture (docs/drivers/wifi-bt/BT1_DESIGN.md): this driver is the FDO on
 * the PCI function and the bus driver of one child PDO whose compatible ID is
 * MS_BTHX_BTHMINI; in-box bth.inf loads BthMini on the child and BthPort talks to us
 * through the BthX IOCTLs (bthxddi.h), forwarded from the child to this FDO.
 *
 * Hardware protocol from Asahi hci_bcm4377.c (MIT option), in ../common.
 *
 * The function's INTx cannot be acknowledged (its status/mask registers are unknown;
 * Linux uses MSI only) and the J313 platform has no MSI: the line is kept disabled
 * (PCI Command bit 10) and the rings are polled.  See BT1_DESIGN.md "Interrupts".
 *
 * Bring-up stages (service Parameters\Stage, one hardware checkpoint each):
 *   1 B1  receipts only: config header, resources; no BAR access
 *   2 B2  + FLR, vendor config windows, BAR map, OTP and boot-register read
 *   3 B3  + firmware DMA boot, RTI 1/2 with the IPC context
 *   4 B4  + rings, then ONE HCI command (Read_Local_Version_Information) and its event
 *   5 B4b + vendor setup: calibration, PTB, Read_BD_ADDR, BD address
 *   6 B5  + BthX child PDO (Windows Bluetooth stack), poll timer
 * No stage below 6 starts the Windows Bluetooth stack; no stage sends a command that
 * makes the radio transmit.
 * Receipts: REG_DWORD under the devnode's Device Parameters; never an address or blob.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>
#include <bcrypt.h>
#include <bthxddi.h>
#include <ntstrsafe.h>

#include "bcmbt_boot.h"
#include "bcmbt_policy.h"
#include "bcmbt_cmdlog.h"
#include "bcmbt_caps.h"
#include "bcmbt_lescan.h"
#include "bcmbt_start.h"
#include "bcmbt_timing.h"
C_ASSERT(RTL_FIELD_SIZE(bcmbt_policy, diag) == 14 * sizeof(ULONG));   /* = dgName[] in BtWriteCmdLog */

#define BT_TAG 'tBcA'
#define BT_VERSION_STR L"0.0.23.0"

/* GUID_CONTAINERID_INTERNALLY_CONNECTED_DEVICE (serialhcibus sample pdo.c); the value is
 * not in the local 26100 headers - BT1_DESIGN.md lists it under NOT VERIFIED. */
#define BT_CONTAINERID_INTERNAL L"{00000000-0000-0000-ffff-ffffffffffff}"

#define PCI_CFG_COMMAND        0x04u
#define PCI_CFG_STATUS         0x06u
#define PCI_STS_INT_STATUS     0x0008u
#define PCI_CMD_MEMORY         0x0002u
#define PCI_CMD_BUS_MASTER     0x0004u
#define PCI_CMD_INTX_DISABLE   0x0400u
#define PCI_CFG_CAP_PTR        0x34u
#define PCI_CFG_INT_PIN        0x3du
#define PCI_CAP_ID_EXP         0x10u

/* BtStatus receipt: last step reached or the step that failed (first failure wins) */
enum {
    BTS_START = 1, BTS_RESOURCES = 2, BTS_FLR = 3, BTS_CFG = 4, BTS_MAP = 5, BTS_OTP = 6,
    BTS_PRECHECK = 7, BTS_PARAMS = 8, BTS_FILES = 9, BTS_DMA = 10, BTS_BOOT = 11,
    BTS_RTI1 = 12, BTS_RTI2 = 13, BTS_RINGS = 14, BTS_SETUP = 15, BTS_BDADDR = 16,
    BTS_VERSION = 17, BTS_READY = 18, BTS_CHILD = 19, BTS_RUNNING = 20, BTS_RESUME = 21,
    BTS_ARM = 22,
    BTS_QUARANTINE = 23, BTS_SKIPPED = 24, BTS_PERSIST = 25,   /* persistent start (0.0.17.0) */
    BTS_SHUTDOWN = 26,         /* no chip start: the system shutdown notification came first (0.0.23.0) */
};

#define FIFO_N 64u
typedef struct BT_PKT {
    ULONG Len;
    UCHAR Data[BCMBT_HCI_MAX_ACL];
} BT_PKT;
typedef struct BT_FIFO {
    ULONG Head, Count;
    BT_PKT Pkt[FIFO_N];
} BT_FIFO;

typedef struct BT_DEV {
    WDFDEVICE Device;
    ULONG Stage, PollMs, FlrMode;
    ULONG BootPoll;            /* 0: poll BAR2 at once (0.0.2.0); 1: wait for config
                                * Status.InterruptStatus first, as Linux waits for the IRQ */
    BUS_INTERFACE_STANDARD Bus;
    BOOLEAN HaveBus;
    DEVICE_RESET_INTERFACE_STANDARD Reset;
    BOOLEAN HaveReset;
    const bcmbt_chip *Chip;
    bcmbt_otp Otp;
    PUCHAR Bar0, Bar2;
    SIZE_T Bar0Len, Bar2Len;
    ULONG Failed;              /* first failing BTS_* */

    WDFDMAENABLER Dma;
    WDFCOMMONBUFFER Cb, FwCb;
    PUCHAR CbVa;
    ULONGLONG CbLa;
    bcmbt_mem_plan Plan;
    bcmbt_rings Rings;
    BOOLEAN RingsOpen, Booted, MasterOn;
    BOOLEAN BarWritesAllowed;  /* posted-write gate passed (bcmbt_bar_posted_ok) */
    bcmbt_policy Policy;       /* radio policy for host commands (under Lock) */
    ULONG FirstRefusedOpcode;
    volatile LONG RefusalDropped;
    volatile LONG AclReadsDone, EvReadsDone;   /* packets handed to BthMini reads (0.0.15.0) */
    ULONG ReceiptNowSeen;          /* live receipt trigger (Parameters\\ReceiptNow, 0.0.15.0) */
    volatile LONG AclRxOversize;   /* D2H ACL packet > MaxAclTransferInSize: dropped (0.0.12.0) */
    volatile LONG CmdSendFailed;   /* admitted command, BtSend failed: credit given back (0.0.11.0) */  /* refusal decided but EvFifo full: WRITE_HCI failed, not logged */
    ULONG LogHash, LogRuns, LogWrites, LogSkips, LogAclTx, LogAclRx;   /* receipt writer: change detection (work item) */
    bcmbt_cmdlog CmdLog;       /* stack command log (under Lock) */
    bcmbt_caps Caps;           /* controller capability replies the stack saw (under Lock) */
    bcmbt_lescan LeScan;       /* LE scan / reconnection counts (under Lock, 0.0.16.0) */
    bcmbt_timing Timing;       /* ACL inter-arrival and poll-period counts (under Lock, 0.0.22.0) */
    ULONG ReceiptGen;          /* per-start generation: stamps every receipt group (0.0.16.0) */
    BOOLEAN Persistent;        /* the last chip start was decided in persistent mode (0.0.17.0) */
    bcmbt_start_state StartSt; /* persisted start state, mirrored (PASSIVE paths only) */
    bcmbt_start_boot StartBoot;/* this instance's persistent start (0.0.18.0, cross-review B1-B3) */
    ULONG ClearAtShutdown;     /* Parameters\ClearAtShutdown 1: the shutdown notification stops the
                                * chip and ends the live period (B4 fallback, one flag) */
    BOOLEAN ShutdownRegistered;
    /* 0.0.23.0 (c2): StartLock serialises the chip start (D0Entry), the shutdown notification
     * and D0Exit's stop and exit write; ShutdownSeen (under it) stops any later chip start.
     * A wait lock, not a fast mutex: the start path calls the registry (PASSIVE_LEVEL). */
    WDFWAITLOCK StartLock;
    BOOLEAN ShutdownSeen;
    ULONGLONG StackT0;         /* child (stack) creation time */
    ULONG StackFirstCmdMs, StackLastCmdMs, ScanOnFirstMs;   /* ms after StackT0; ~0 = never (under Lock) */
    UCHAR SetupBdAddr[6];      /* address left in the controller at setup (memory only, never a receipt) */
    BOOLEAN HaveSetupBdAddr;
    WDFWORKITEM LogWork;       /* PASSIVE writer of the log receipts */
    BOOLEAN Live;              /* in D0 with firmware running: the only state in which the
                                * rings may be touched (written under Lock) */

    WDFSPINLOCK Lock;          /* rings, FIFOs, counters */
    WDFTIMER Timer;
    BOOLEAN TimerOn;
    WDFQUEUE BthxQ, EventQ, AclQ;
    BT_FIFO *EvFifo, *AclFifo;
    WDFDEVICE Child;

    LONG CmdTx, AclTx, EvRx, AclRx, Bad, TxFull, Ticks, NotReady, Backpressure, ReadTooSmall;
    LONG ReadEvMax, ReadAclMax;   /* largest READ_HCI output buffers seen (BthX sizing) */
} BT_DEV, *PBT_DEV;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BT_DEV, BtGet)

typedef struct BT_CHILD {
    WDFDEVICE Parent;
} BT_CHILD, *PBT_CHILD;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BT_CHILD, BtChildGet)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD BtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE BtPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE BtRelease;
static EVT_WDF_DEVICE_D0_ENTRY BtD0Entry;
static EVT_WDF_DEVICE_D0_EXIT BtD0Exit;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT BtSelfIoInit;
static EVT_WDF_TIMER BtTick;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL BtBthxIoctl;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL BtChildIoctl;
static EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE BtReadCanceled;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS BtWdmShutdown;

/* ---------------------------------------------------------------- receipts / params */
static VOID BtReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignULong(key, &name, Value);
    WdfRegistryClose(key);
}

/* Device-key DWORD read (receipt generation). */
static BOOLEAN BtReceiptRead(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _Out_ PULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS st;
    *Value = 0;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    RtlInitUnicodeString(&name, Name);
    st = WdfRegistryQueryULong(key, &name, Value);
    WdfRegistryClose(key);
    return NT_SUCCESS(st);
}

/* REG_BINARY receipt (capability bitmaps; no address, key or name). */
static VOID BtReceiptBin(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) const VOID *Data,
                         _In_ ULONG Len)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignValue(key, &name, REG_BINARY, Len, (PVOID)Data);
    WdfRegistryClose(key);
}

/* Breadcrumb receipt that survives a hang and a forced guest restart: the value is
 * written and the hive flushed to disk (ZwFlushKey) before this returns, i.e. before the
 * access it announces.  Costly; used only on the B3 path. */
static VOID BtCrumb(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfRegistryAssignULong(key, &name, Value)))
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
}

/* ---------------------------------------------------------------- start decision */
/* 0.0.17.0 (BT_PERSISTENT_START.md, review R1-R3).  The decision is the pure
 * bcmbt_start_decide; this layer reads its inputs from the service Parameters key and
 * writes its outputs back, flushed and read back, BEFORE the first BAR write.  Any failed
 * write or read-back means no start.  Mode 0 is the former one-shot Arm exactly. */
/* A DWORD of the Parameters key; absent = 0.  B6: present but unreadable or of another
 * type sets *Unknown (when given) - never silently 0 for the start state. */
static ULONG BtKeyU(_In_ WDFKEY Key, _In_ PCWSTR Name, _Inout_opt_ PBOOLEAN Unknown)
{
    UNICODE_STRING n;
    ULONG v = 0;
    NTSTATUS st;
    RtlInitUnicodeString(&n, Name);
    st = WdfRegistryQueryULong(Key, &n, &v);
    if (!NT_SUCCESS(st)) {
        v = 0;
        if (st != STATUS_OBJECT_NAME_NOT_FOUND && Unknown)
            *Unknown = TRUE;
    }
    return v;
}

static BOOLEAN BtKeyStrIsVersion(_In_ WDFKEY Key, _In_ PCWSTR Name)
{
    UNICODE_STRING n, v, want;
    WCHAR buf[32];
    USHORT len = 0;
    RtlInitUnicodeString(&n, Name);
    RtlInitUnicodeString(&want, BT_VERSION_STR);
    v.Buffer = buf;
    v.Length = 0;
    v.MaximumLength = sizeof(buf);
    if (!NT_SUCCESS(WdfRegistryQueryUnicodeString(Key, &n, &len, &v)))
        return FALSE;
    while (v.Length >= sizeof(WCHAR) && buf[v.Length / sizeof(WCHAR) - 1] == 0)
        v.Length -= sizeof(WCHAR);   /* a stored terminating NUL is not part of the version */
    return RtlEqualUnicodeString(&v, &want, FALSE);
}

/* Write, then (after one flush) read back; *Ok cleared on any failure. */
static VOID BtKeyPut(_In_ WDFKEY Key, _In_ PCWSTR Name, _In_ ULONG Value, _Inout_ PBOOLEAN Ok)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    if (!NT_SUCCESS(WdfRegistryAssignULong(Key, &n, Value)))
        *Ok = FALSE;
}

static VOID BtKeyCheck(_In_ WDFKEY Key, _In_ PCWSTR Name, _In_ ULONG Value, _Inout_ PBOOLEAN Ok)
{
    UNICODE_STRING n;
    ULONG v = ~Value;
    RtlInitUnicodeString(&n, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(Key, &n, &v)) || v != Value)
        *Ok = FALSE;
}

/* persisted start state (0.0.18.0 names; 0.0.17.0's StartPending/LiveUnclean/FailedStarts/
 * UncleanExits are no longer read) */
static BOOLEAN BtStatePut(_In_ WDFKEY Key, _In_ const bcmbt_start_state *St)
{
    BOOLEAN ok = TRUE;
    BtKeyPut(Key, L"StartLive", St->live, &ok);
    BtKeyPut(Key, L"BadBoots", St->bad, &ok);
    BtKeyPut(Key, L"LiveSeq", St->seq, &ok);
    BtKeyPut(Key, L"ShutdownSeq", St->shut, &ok);
    BtKeyPut(Key, L"ExitClearSeq", St->exit, &ok);
    return ok;
}

static VOID BtStateCheck(_In_ WDFKEY Key, _In_ const bcmbt_start_state *St, _Inout_ PBOOLEAN Ok)
{
    BtKeyCheck(Key, L"StartLive", St->live, Ok);
    BtKeyCheck(Key, L"BadBoots", St->bad, Ok);
    BtKeyCheck(Key, L"LiveSeq", St->seq, Ok);
    BtKeyCheck(Key, L"ShutdownSeq", St->shut, Ok);
    BtKeyCheck(Key, L"ExitClearSeq", St->exit, Ok);
}

/* Decide one chip start.  Returns the decision; *Start = TRUE only when the start was
 * decided AND every write it needs is durable.  Receipts: StartDecision (+Gen),
 * StartWriteOk, StartBadBoots, StartPrevExit, StartLiveSeq. */
static ULONG BtStartDecide(_In_ PBT_DEV Ctx, _In_ BOOLEAN Gates, _Out_ PBOOLEAN Start)
{
    WDFKEY key = NULL;
    bcmbt_start_in in;
    bcmbt_start_out o;
    BOOLEAN ok = TRUE, unk = FALSE;
    *Start = FALSE;
    Ctx->Persistent = FALSE;
    RtlZeroMemory(&in, sizeof(in));
    RtlZeroMemory(&o, sizeof(o));
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Ctx->Device), KEY_READ | KEY_WRITE,
                                                       WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        BtReceipt(Ctx->Device, L"StartWriteOk", 0);
        return 0;
    }
    {   /* an unreadable StartMode is one-shot: it can never start the chip by itself */
        BOOLEAN mu = FALSE;
        in.mode = (uint8_t)(BtKeyU(key, L"StartMode", &mu) == 1);
        BtReceipt(Ctx->Device, L"StartModeUnreadable", mu ? 1u : 0u);
    }
    in.proven = (uint8_t)(BtKeyStrIsVersion(key, L"PersistentForVersion") != FALSE);
    in.gates = (uint8_t)(Gates != FALSE);
    in.arm = (uint8_t)(BtKeyU(key, L"Arm", &unk) == 1);
    in.skip = (uint8_t)(BtKeyU(key, L"SkipNextStart", &unk) == 1);
    in.reset = (uint8_t)(BtKeyU(key, L"ResetFailures", &unk) == 1);
    in.vmatch = (uint8_t)(BtKeyStrIsVersion(key, L"StartsVersion") != FALSE);
    /* a resume that re-boots the chip decides again; StartLive is then this boot's own */
    in.same_boot = Ctx->StartBoot.started;
    in.st.live = (uint8_t)(BtKeyU(key, L"StartLive", &unk) == 1);
    in.st.bad = BtKeyU(key, L"BadBoots", &unk);
    in.st.seq = BtKeyU(key, L"LiveSeq", &unk);
    in.st.shut = BtKeyU(key, L"ShutdownSeq", &unk);
    in.st.exit = BtKeyU(key, L"ExitClearSeq", &unk);
    in.unreadable = (uint8_t)(unk != FALSE);   /* B6: matters in persistent mode only */
    bcmbt_start_decide(&in, &o);
    if (o.arm_w)
        BtKeyPut(key, L"Arm", 0, &ok);
    if (o.skip_w)
        BtKeyPut(key, L"SkipNextStart", 0, &ok);
    if (o.reset_w)
        BtKeyPut(key, L"ResetFailures", 0, &ok);
    if (o.version_w) {
        UNICODE_STRING n, v;
        RtlInitUnicodeString(&n, L"StartsVersion");
        RtlInitUnicodeString(&v, BT_VERSION_STR);
        if (!NT_SUCCESS(WdfRegistryAssignUnicodeString(key, &n, &v)))
            ok = FALSE;
    }
    if (o.state_w && !BtStatePut(key, &o.st))
        ok = FALSE;
    {   /* review point 3: the start that entered quarantine stays named until a start
         * happens again (never overwritten by a later quarantined boot) */
        ULONG qg = BtKeyU(key, L"QuarantinedSinceGen", NULL);
        if ((o.decision & 0xffu) == BCMBT_SD_QUARANTINE && qg == 0)
            BtKeyPut(key, L"QuarantinedSinceGen", Ctx->ReceiptGen ? Ctx->ReceiptGen : 1u, &ok);
        else if (o.start && qg != 0)
            BtKeyPut(key, L"QuarantinedSinceGen", 0, &ok);
    }
    if (o.arm_w || o.skip_w || o.reset_w || o.version_w || o.state_w) {
        if (!NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(key))))
            ok = FALSE;
        if (o.arm_w)
            BtKeyCheck(key, L"Arm", 0, &ok);
        if (o.skip_w)
            BtKeyCheck(key, L"SkipNextStart", 0, &ok);
        if (o.reset_w)
            BtKeyCheck(key, L"ResetFailures", 0, &ok);
        if (o.version_w && !BtKeyStrIsVersion(key, L"StartsVersion"))
            ok = FALSE;
        if (o.state_w)
            BtStateCheck(key, &o.st, &ok);
    }
    WdfRegistryClose(key);
    BtReceipt(Ctx->Device, L"StartDecision", o.decision);
    BtReceipt(Ctx->Device, L"StartDecisionGen", Ctx->ReceiptGen);
    BtReceipt(Ctx->Device, L"StartWriteOk", ok ? 1u : 0u);
    BtReceipt(Ctx->Device, L"StartBadBoots", o.st.bad);
    BtReceipt(Ctx->Device, L"StartLiveSeq", o.st.seq);
    BtReceipt(Ctx->Device, L"StartPrevExit", o.decision >> BCMBT_SD_PREV_SHIFT);   /* B4 measurement */
    if (o.start && ok) {
        *Start = TRUE;
        Ctx->Persistent = (o.decision & BCMBT_SD_F_PERSISTENT) != 0;
        Ctx->StartSt = o.st;
        if (Ctx->Persistent) {
            bcmbt_start_began(&Ctx->StartBoot);
            /* B4: IRP_MJ_SHUTDOWN reaches BtWdmShutdown before the registry is closed;
             * registered only for persistent starts (one-shot mode never sees it) */
            if (!Ctx->ShutdownRegistered &&
                NT_SUCCESS(IoRegisterShutdownNotification(WdfDeviceWdmGetDeviceObject(Ctx->Device))))
                Ctx->ShutdownRegistered = TRUE;
            BtReceipt(Ctx->Device, L"ShutdownRegistered", Ctx->ShutdownRegistered ? 1u : 0u);
        }
    }
    return o.decision;
}

/* A point of the boot (bcmbt_start_point; no-op without a persistent start).  Returns
 * FALSE when the changed state could not be made durable.  Receipt StartLastPoint:
 * point | 0x100 on a failed write | ReceiptGen << 16. */
static BOOLEAN BtStartPoint(_In_ PBT_DEV Ctx, _In_ bcmbt_start_pt Pt)
{
    WDFKEY key = NULL;
    bcmbt_start_state st = Ctx->StartSt;
    BOOLEAN ok = TRUE;
    if (!bcmbt_start_point(&st, &Ctx->StartBoot, Pt, Ctx->ClearAtShutdown == 1))
        return TRUE;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Ctx->Device), KEY_READ | KEY_WRITE,
                                                       WDF_NO_OBJECT_ATTRIBUTES, &key)))
        ok = FALSE;
    if (ok) {
        if (!BtStatePut(key, &st) || !NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(key))))
            ok = FALSE;
        BtStateCheck(key, &st, &ok);
        WdfRegistryClose(key);
    }
    Ctx->StartSt = st;
    BtReceipt(Ctx->Device, L"StartLastPoint", (ULONG)Pt | (ok ? 0u : 0x100u) | (Ctx->ReceiptGen << 16));
    return ok;
}

static VOID BtFail(_In_ PBT_DEV Ctx, _In_ ULONG Step, _In_ LONG Code)
{
    if (!Ctx->Failed) {
        Ctx->Failed = Step;
        BtReceipt(Ctx->Device, L"BtFailStep", Step);
        BtReceipt(Ctx->Device, L"BtFailCode", (ULONG)Code);
        BtReceipt(Ctx->Device, L"FailGen", Ctx->ReceiptGen);   /* 0.0.16.0 stamp */
    }
}

static VOID BtReached(_In_ PBT_DEV Ctx, _In_ ULONG Step)
{
    BtReceipt(Ctx->Device, L"BtStatus", Step);
}

static ULONG BtMsSince(_In_ ULONGLONG T0)
{
    return (ULONG)((KeQueryInterruptTime() - T0) / 10000ull);
}

static VOID BtSleepMs(_In_ ULONG Ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)Ms * 10000;
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static BOOLEAN BtParamUlong(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _Out_ PULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS st;
    *Value = 0;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device), KEY_READ,
                                                       WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    RtlInitUnicodeString(&name, Name);
    st = WdfRegistryQueryULong(key, &name, Value);
    WdfRegistryClose(key);
    return NT_SUCCESS(st);
}

/* REG_BINARY / REG_SZ into a pool buffer (caller frees); *Len in bytes */
static NTSTATUS BtParamBlob(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG MaxLen,
                            _Outptr_result_bytebuffer_(*Len) PUCHAR *Out, _Out_ PULONG Len)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS st;
    ULONG type = 0, need = 0;
    PUCHAR buf;

    *Out = NULL;
    *Len = 0;
    st = WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device), KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(st))
        return st;
    RtlInitUnicodeString(&name, Name);
    st = WdfRegistryQueryValue(key, &name, 0, NULL, &need, &type);
    if (st != STATUS_BUFFER_OVERFLOW && !NT_SUCCESS(st)) {
        WdfRegistryClose(key);
        return st;
    }
    if (need == 0 || need > MaxLen) {
        WdfRegistryClose(key);
        return STATUS_INVALID_PARAMETER;
    }
    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, need + sizeof(WCHAR), BT_TAG);
    if (!buf) {
        WdfRegistryClose(key);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    st = WdfRegistryQueryValue(key, &name, need, buf, &need, &type);
    WdfRegistryClose(key);
    if (!NT_SUCCESS(st)) {
        ExFreePoolWithTag(buf, BT_TAG);
        return st;
    }
    buf[need] = 0;
    buf[need + 1] = 0;
    *Out = buf;
    *Len = need;
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- config space */
static ULONG BtCfgRead(_In_ PBT_DEV Ctx, _In_ ULONG Off, _In_ ULONG Len)
{
    ULONG v = 0;
    if (Ctx->HaveBus)
        (VOID)Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &v, Off, Len);
    return v;
}

static BOOLEAN BtCfgWrite32(_In_ PBT_DEV Ctx, _In_ ULONG Off, _In_ ULONG V)
{
    return Ctx->HaveBus &&
           Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &V, Off, 4) == 4;
}

static BOOLEAN BtCfgWrite16(_In_ PBT_DEV Ctx, _In_ ULONG Off, _In_ USHORT V)
{
    return Ctx->HaveBus &&
           Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &V, Off, 2) == 2;
}

static ULONG BtFindCap(_In_ PBT_DEV Ctx, _In_ UCHAR Id)
{
    ULONG p = BtCfgRead(Ctx, PCI_CFG_CAP_PTR, 1) & 0xfcu, n = 0;
    while (p >= 0x40u && n++ < 48u) {
        ULONG h = BtCfgRead(Ctx, p, 2);
        if ((h & 0xffu) == Id)
            return p;
        p = (h >> 8) & 0xfcu;
    }
    return 0;
}

/* Memory decode + bus master + INTx disabled: the line is never used (see header). */
static VOID BtCommand(_In_ PBT_DEV Ctx, _In_ BOOLEAN Master)
{
    USHORT cmd = (USHORT)BtCfgRead(Ctx, PCI_CFG_COMMAND, 2);
    cmd = (USHORT)(cmd | PCI_CMD_MEMORY | PCI_CMD_INTX_DISABLE);
    if (Master)
        cmd = (USHORT)(cmd | PCI_CMD_BUS_MASTER);
    else
        cmd = (USHORT)(cmd & ~PCI_CMD_BUS_MASTER);
    (VOID)BtCfgWrite16(Ctx, PCI_CFG_COMMAND, cmd);
    if (Master)
        Ctx->MasterOn = TRUE;   /* cleared only by teardown, after FLR */
    BtReceipt(Ctx->Device, L"PciCommand", BtCfgRead(Ctx, PCI_CFG_COMMAND, 2));
}

/* ---------------------------------------------------------------- MMIO */
static ULONG BtRd(_In_ PBT_DEV Ctx, _In_ UCHAR Bar, _In_ ULONG Off)
{
    PUCHAR b = Bar ? Ctx->Bar2 : Ctx->Bar0;
    SIZE_T n = Bar ? Ctx->Bar2Len : Ctx->Bar0Len;
    if (!b || (SIZE_T)Off + 4u > n)
        return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(b + Off));
}

static VOID BtWr(_In_ PBT_DEV Ctx, _In_ UCHAR Bar, _In_ ULONG Off, _In_ ULONG V)
{
    PUCHAR b = Bar ? Ctx->Bar2 : Ctx->Bar0;
    SIZE_T n = Bar ? Ctx->Bar2Len : Ctx->Bar0Len;
    if (!b || (SIZE_T)Off + 4u > n || !Ctx->BarWritesAllowed)
        return;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + Off), V);
}

static VOID BtApply(_In_ PBT_DEV Ctx, _In_reads_(N) const bcmbt_mmio_write *W, _In_ int N)
{
    int i;
    for (i = 0; i < N; i++)
        BtWr(Ctx, W[i].bar ? 2 : 0, W[i].offset, W[i].value);
}

/* Diagnostic twin of BtApply for the firmware-load list (EXP2579 stalled somewhere between
 * the PCI Command write and the first boot-register read): a receipt before every access
 * names the access that never returned. */
static VOID BtApplyTraced(_In_ PBT_DEV Ctx, _In_reads_(N) const bcmbt_mmio_write *W, _In_ int N)
{
    int i;
    for (i = 0; i < N; i++) {
        BtCrumb(Ctx->Device, L"FwLoadAccess", (ULONG)((i + 1) | (W[i].bar << 8) | (W[i].offset << 12)));
        BtWr(Ctx, W[i].bar ? 2 : 0, W[i].offset, W[i].value);
    }
    BtCrumb(Ctx->Device, L"FwLoadAccess", 0xff);   /* all writes returned */
}

static ULONG BtBootstage(_In_ PBT_DEV Ctx)
{
    return BtRd(Ctx, 2, Ctx->Chip->bar2_offset + BCMBT_BAR2_BOOTSTAGE);
}

static ULONG BtRti(_In_ PBT_DEV Ctx)
{
    return BtRd(Ctx, 2, Ctx->Chip->bar2_offset + BCMBT_BAR2_RTI_STATUS);
}

static VOID BtKick(_In_ PBT_DEV Ctx, _In_ const bcmbt_kick *K)
{
    if (K->ring_doorbell)
        BtWr(Ctx, 0, BCMBT_BAR0_DOORBELL, K->doorbell_reg);
}

/* ---------------------------------------------------------------- files */
static NTSTATUS BtReadFile(_In_ PCWSTR Path, _In_ ULONG MaxLen,
                           _Outptr_result_bytebuffer_(*Len) PUCHAR *Data, _Out_ PULONG Len)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h = NULL;
    NTSTATUS st;

    *Data = NULL;
    *Len = 0;
    RtlInitUnicodeString(&us, Path);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL, 0);
    if (!NT_SUCCESS(st))
        return st;
    st = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(st) && (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > MaxLen))
        st = STATUS_FILE_TOO_LARGE;
    if (NT_SUCCESS(st)) {
        *Data = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)info.EndOfFile.QuadPart, BT_TAG);
        if (!*Data)
            st = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (NT_SUCCESS(st)) {
        st = ZwReadFile(h, NULL, NULL, NULL, &io, *Data, (ULONG)info.EndOfFile.QuadPart, NULL, NULL);
        if (NT_SUCCESS(st) && io.Information != (ULONG_PTR)info.EndOfFile.QuadPart)
            st = STATUS_END_OF_FILE;
    }
    if (NT_SUCCESS(st))
        *Len = (ULONG)info.EndOfFile.QuadPart;
    else if (*Data) {
        ExFreePoolWithTag(*Data, BT_TAG);
        *Data = NULL;
    }
    ZwClose(h);
    return st;
}

static BOOLEAN BtSha256Equal(_In_reads_bytes_(Len) PUCHAR Data, _In_ ULONG Len,
                             _In_reads_bytes_(32) PUCHAR Want)
{
    UCHAR got[32];
    BCRYPT_HASH_HANDLE h = NULL;
    NTSTATUS st = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &h, NULL, 0, NULL, 0, 0);
    if (NT_SUCCESS(st))
        st = BCryptHashData(h, Data, Len, 0);
    if (NT_SUCCESS(st))
        st = BCryptFinishHash(h, got, sizeof(got), 0);
    if (h)
        (VOID)BCryptDestroyHash(h);
    return NT_SUCCESS(st) && RtlCompareMemory(got, Want, 32) == 32;
}

/* Loads a parameter-named file and checks its name against the OTP and its SHA-256
 * against the staged manifest value.  Fail closed. */
static NTSTATUS BtLoadVerified(_In_ PBT_DEV Ctx, _In_ PCWSTR PathParam, _In_ PCWSTR HashParam,
                               _In_ const char *Ext, _In_ ULONG MaxLen, _In_ PCWSTR ReceiptName,
                               _Outptr_result_bytebuffer_(*Len) PUCHAR *Data, _Out_ PULONG Len)
{
    PUCHAR path = NULL, hash = NULL, board = NULL;
    ULONG pathLen = 0, hashLen = 0, boardLen = 0, i;
    char base[160], brd[32];
    PCWSTR w;
    NTSTATUS st;
    ULONG verdict = 0;   /* 1 name, 2 hash: bits that passed */

    *Data = NULL;
    *Len = 0;
    st = BtParamBlob(Ctx->Device, PathParam, 1024, &path, &pathLen);
    if (NT_SUCCESS(st))
        st = BtParamBlob(Ctx->Device, HashParam, 32, &hash, &hashLen);
    if (NT_SUCCESS(st))
        st = BtParamBlob(Ctx->Device, L"Board", 64, &board, &boardLen);
    if (NT_SUCCESS(st) && hashLen != 32)
        st = STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(st))
        goto out;

    /* base name and board as ASCII for the common name check */
    {
        ULONG wn = pathLen / sizeof(WCHAR), start = 0, j;
        PCWSTR bw = (PCWSTR)board;
        w = (PCWSTR)path;
        for (i = 0; i < wn && w[i]; i++)
            if (w[i] == L'\\')
                start = i + 1;
        for (j = 0, i = start; i < wn && w[i] && j + 1 < sizeof(base); i++, j++)
            base[j] = (w[i] < 0x80) ? (char)w[i] : '?';
        base[j] = 0;
        wn = boardLen / sizeof(WCHAR);
        for (j = 0; j < wn && bw[j] && j + 1 < sizeof(brd); j++)
            brd[j] = (bw[j] < 0x80) ? (char)bw[j] : '?';
        brd[j] = 0;
    }
    if (bcmbt_fw_name_matches(base, Ctx->Chip->id, Ctx->Otp.stepping, brd, Ctx->Otp.vendor, Ext) != BCMBT_OK) {
        st = STATUS_OBJECT_NAME_NOT_FOUND;
        goto out;
    }
    verdict |= 1;
    st = BtReadFile((PCWSTR)path, MaxLen, Data, Len);
    if (!NT_SUCCESS(st))
        goto out;
    if (!BtSha256Equal(*Data, *Len, hash)) {
        st = STATUS_INVALID_IMAGE_HASH;
        ExFreePoolWithTag(*Data, BT_TAG);
        *Data = NULL;
        *Len = 0;
        goto out;
    }
    verdict |= 2;
out:
    BtReceipt(Ctx->Device, ReceiptName, verdict);
    if (path) ExFreePoolWithTag(path, BT_TAG);
    if (hash) ExFreePoolWithTag(hash, BT_TAG);
    if (board) ExFreePoolWithTag(board, BT_TAG);
    return st;
}

/* ---------------------------------------------------------------- B1 / B2 */
static NTSTATUS BtResources(_In_ PBT_DEV Ctx, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Xlat)
{
    ULONG i, n = WdfCmResourceListGetCount(Xlat), mem = 0;
    PHYSICAL_ADDRESS bar[2] = { { 0 }, { 0 } };
    SIZE_T len[2] = { 0, 0 };
    UNREFERENCED_PARAMETER(Raw);

    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Xlat, i);
        if (!d)
            continue;
        if (d->Type == CmResourceTypeMemory && mem < 2) {
            bar[mem] = d->u.Memory.Start;
            len[mem] = d->u.Memory.Length;
            mem++;
        } else if (d->Type == CmResourceTypeInterrupt) {
            BtReceipt(Ctx->Device, L"IntVector", d->u.Interrupt.Vector);
            BtReceipt(Ctx->Device, L"IntFlags", d->Flags);
            BtReceipt(Ctx->Device, L"IntShare", d->ShareDisposition);
        }
    }
    BtReceipt(Ctx->Device, L"MemResources", mem);
    /* BAR0 is the small window (32 KiB on J313), BAR2 the large one (4 MiB); Windows
     * lists them in BAR order. */
    BtReceipt(Ctx->Device, L"Bar0Length", (ULONG)len[0]);
    BtReceipt(Ctx->Device, L"Bar2Length", (ULONG)len[1]);
    /* guest addresses: must lie inside the m1n1 BAR trap window (0xC0000000 + 16 MiB) */
    BtReceipt(Ctx->Device, L"Bar0Start", bar[0].LowPart);
    BtReceipt(Ctx->Device, L"Bar0StartHigh", (ULONG)bar[0].HighPart);
    BtReceipt(Ctx->Device, L"Bar2Start", bar[1].LowPart);
    BtReceipt(Ctx->Device, L"Bar2StartHigh", (ULONG)bar[1].HighPart);
    if (mem != 2 || len[0] < 0x1000u || len[1] < Ctx->Chip->bar2_offset + BCMBT_BAR2_RTI_WINDOW_SIZE + 4u)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    {   /* posted-write gate: BAR writes only inside the platform's posted window */
        ULONG wb = 0, wl = 0;
        int g;
        (VOID)BtParamUlong(Ctx->Device, L"PostedBarWindowBase", &wb);
        (VOID)BtParamUlong(Ctx->Device, L"PostedBarWindowLength", &wl);
        g = bcmbt_bar_posted_ok(wb, wl, (ULONGLONG)bar[0].QuadPart, len[0], (ULONGLONG)bar[1].QuadPart, len[1]);
        Ctx->BarWritesAllowed = g == BCMBT_OK;
        BtReceipt(Ctx->Device, L"PostedBarGate", (ULONG)g);
    }
    if (Ctx->Stage < 2)
        return STATUS_SUCCESS;
    Ctx->Bar0 = (PUCHAR)MmMapIoSpaceEx(bar[0], len[0], PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->Bar0)
        Ctx->Bar0Len = len[0];
    Ctx->Bar2 = (PUCHAR)MmMapIoSpaceEx(bar[1], len[1], PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->Bar2)
        Ctx->Bar2Len = len[1];
    return (Ctx->Bar0 && Ctx->Bar2) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static VOID BtConfigReceipts(_In_ PBT_DEV Ctx)
{
    ULONG exp = BtFindCap(Ctx, PCI_CAP_ID_EXP);
    BtReceipt(Ctx->Device, L"PciVenDev", BtCfgRead(Ctx, 0x00, 4));
    BtReceipt(Ctx->Device, L"PciClassRev", BtCfgRead(Ctx, 0x08, 4));
    BtReceipt(Ctx->Device, L"PciCommandStatus", BtCfgRead(Ctx, 0x04, 4));
    BtReceipt(Ctx->Device, L"PciIntPin", BtCfgRead(Ctx, PCI_CFG_INT_PIN, 1));
    BtReceipt(Ctx->Device, L"PcieCap", exp);
    if (exp) {
        BtReceipt(Ctx->Device, L"PcieDevCap", BtCfgRead(Ctx, exp + 4, 4));
        BtReceipt(Ctx->Device, L"PcieDevCtlSts", BtCfgRead(Ctx, exp + 8, 4));
        BtReceipt(Ctx->Device, L"PcieLinkCtlSts", BtCfgRead(Ctx, exp + 0x10, 4));
    }
}

static NTSTATUS BtFlr(_In_ PBT_DEV Ctx)
{
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    if (Ctx->FlrMode == 0)
        return STATUS_SUCCESS;
    if (Ctx->HaveReset && Ctx->Reset.DeviceReset &&
        (Ctx->Reset.SupportedResetTypes & (1u << FunctionLevelDeviceReset)))
        st = Ctx->Reset.DeviceReset(Ctx->Reset.Context, FunctionLevelDeviceReset, 0, NULL);
    BtReceipt(Ctx->Device, L"FlrSupported", Ctx->HaveReset ? Ctx->Reset.SupportedResetTypes : 0xffffffffu);
    BtReceipt(Ctx->Device, L"FlrStatus", (ULONG)st);
    BtSleepMs(BCMBT_FLR_SETTLE_MS);   /* BAR access sooner than ~50 ms crashes the chip */
    return st;
}

static NTSTATUS BtStage2(_In_ PBT_DEV Ctx)
{
    bcmbt_cfg_write w[5];
    unsigned n, i;
    UCHAR otp[BCMBT_OTP_SIZE];
    ULONG ok = 1, bs, rti;
    int rc;
    NTSTATUS st;

    BtReached(Ctx, BTS_FLR);
    st = BtFlr(Ctx);
    if (!NT_SUCCESS(st)) {
        BtFail(Ctx, BTS_FLR, st);
        return st;
    }
    BtReached(Ctx, BTS_CFG);
    n = bcmbt_cfg_windows(Ctx->Chip, w);
    for (i = 0; i < n; i++)
        ok &= BtCfgWrite32(Ctx, w[i].offset, w[i].value) ? 1u : 0u;
    ok &= BtCfgWrite32(Ctx, BCMBT_PCIECFG_SUBSYSTEM_CTRL,
                       bcmbt_subsys_ctrl(Ctx->Chip, BtCfgRead(Ctx, BCMBT_PCIECFG_SUBSYSTEM_CTRL, 4))) ? 1u : 0u;
    BtReceipt(Ctx->Device, L"CfgWindowWrites", ok);
    BtReceipt(Ctx->Device, L"CfgBar0Window1", BtCfgRead(Ctx, BCMBT_PCIECFG_BAR0_WINDOW1, 4));
    BtReceipt(Ctx->Device, L"CfgSubsysCtrl", BtCfgRead(Ctx, BCMBT_PCIECFG_SUBSYSTEM_CTRL, 4));
    BtCommand(Ctx, FALSE);
    if (!ok) {
        BtFail(Ctx, BTS_CFG, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    BtReached(Ctx, BTS_OTP);
    if ((SIZE_T)Ctx->Chip->otp_offset + BCMBT_OTP_SIZE > Ctx->Bar0Len) {
        BtFail(Ctx, BTS_OTP, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    for (i = 0; i < BCMBT_OTP_SIZE; i++)
        otp[i] = READ_REGISTER_UCHAR(Ctx->Bar0 + Ctx->Chip->otp_offset + i);
    rc = bcmbt_otp_parse(otp, sizeof(otp), &Ctx->Otp);
    BtReceipt(Ctx->Device, L"OtpStatus", (ULONG)rc);
    BtReceipt(Ctx->Device, L"OtpHeadWord", ((ULONG)otp[0]) | ((ULONG)otp[1] << 8));
    if (rc == BCMBT_OK) {
        BtReceipt(Ctx->Device, L"OtpStepping", ((ULONG)(UCHAR)Ctx->Otp.stepping[0]) |
                                                ((ULONG)(UCHAR)Ctx->Otp.stepping[1] << 8));
        BtReceipt(Ctx->Device, L"OtpVendor", (ULONG)(UCHAR)Ctx->Otp.vendor[0]);
    }
    bs = BtBootstage(Ctx);
    rti = BtRti(Ctx);
    BtReceipt(Ctx->Device, L"Bootstage0", bs);
    BtReceipt(Ctx->Device, L"Rti0", rti);
    if (rc != BCMBT_OK) {
        BtFail(Ctx, BTS_OTP, rc);
        return STATUS_DEVICE_DATA_ERROR;
    }
    BtReached(Ctx, BTS_PRECHECK);
    if (bcmbt_boot_precheck(bs, rti) != BCMBT_OK) {
        BtFail(Ctx, BTS_PRECHECK, (LONG)bs);
        return STATUS_DEVICE_NOT_READY;
    }
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- B3 */
static NTSTATUS BtWindowCheck(_In_ PBT_DEV Ctx, _In_ ULONGLONG La, _In_ SIZE_T Len)
{
    ULONG wb = 0, wl = 0;
    if (!BtParamUlong(Ctx->Device, L"DmaWindowBase", &wb) ||
        !BtParamUlong(Ctx->Device, L"DmaWindowLength", &wl) || !wl)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (La < wb || La + Len > (ULONGLONG)wb + wl || !bcmbt_dma_ok(La, Len))
        return STATUS_CONFLICTING_ADDRESSES;
    return STATUS_SUCCESS;
}

static NTSTATUS BtBindRings(_In_ PBT_DEV Ctx);

static NTSTATUS BtDmaSetup(_In_ PBT_DEV Ctx)
{
    WDF_DMA_ENABLER_CONFIG cfg;
    NTSTATUS st;

    if (bcmbt_mem_plan_make(bcmbt_layout_v1(), &Ctx->Plan) != BCMBT_OK)
        return STATUS_INTERNAL_ERROR;
    WdfDeviceSetAlignmentRequirement(Ctx->Device, BCMBT_MEM_ALIGN - 1);
    /* 32-bit packet profile, as AppleBcmWlan (hardware-proven common buffers in the window) */
    WDF_DMA_ENABLER_CONFIG_INIT(&cfg, WdfDmaProfilePacket, Ctx->Plan.total);
    st = WdfDmaEnablerCreate(Ctx->Device, &cfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Dma);
    if (NT_SUCCESS(st))
        st = WdfCommonBufferCreate(Ctx->Dma, Ctx->Plan.total, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Cb);
    BtReceipt(Ctx->Device, L"CommonBufferStatus", (ULONG)st);
    if (!NT_SUCCESS(st))
        return st;
    Ctx->CbVa = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(Ctx->Cb);
    Ctx->CbLa = (ULONGLONG)WdfCommonBufferGetAlignedLogicalAddress(Ctx->Cb).QuadPart;
    BtReceipt(Ctx->Device, L"CommonBufferLa", (ULONG)Ctx->CbLa);
    BtReceipt(Ctx->Device, L"CommonBufferLaHigh", (ULONG)(Ctx->CbLa >> 32));
    BtReceipt(Ctx->Device, L"CommonBufferLength", (ULONG)Ctx->Plan.total);
    st = BtWindowCheck(Ctx, Ctx->CbLa, Ctx->Plan.total);
    if (!NT_SUCCESS(st))
        return st;
    return BtBindRings(Ctx);
}

/* Fresh ring memory and IPC context (first boot and every re-boot).  Caller guarantees
 * the device is not bus-mastering (BME off or before the first boot). */
static NTSTATUS BtBindRings(_In_ PBT_DEV Ctx)
{
    NTSTATUS st;
    WdfSpinLockAcquire(Ctx->Lock);
    st = bcmbt_mem_plan_bind(&Ctx->Rings, bcmbt_layout_v1(), &Ctx->Plan, Ctx->CbVa, Ctx->CbLa) == BCMBT_OK
             ? STATUS_SUCCESS : STATUS_CONFLICTING_ADDRESSES;
    WdfSpinLockRelease(Ctx->Lock);
    if (!NT_SUCCESS(st))
        return st;
    /* poison the peripheral-info page: a change proves a device DMA write (B3 receipt) */
    RtlFillMemory(Ctx->CbVa + Ctx->Plan.periph, BCMBT_PERIPHERAL_INFO_SIZE, 0xa5);
    return bcmbt_context_build(&Ctx->Rings, Ctx->CbLa + Ctx->Plan.periph, Ctx->CbVa + Ctx->Plan.ctx) == BCMBT_OK
               ? STATUS_SUCCESS : STATUS_INTERNAL_ERROR;
}

typedef int (*BT_VERDICT)(PBT_DEV Ctx, ULONG Ms, ULONG Want);
static int BtVBoot(PBT_DEV Ctx, ULONG Ms, ULONG Want)
{
    UNREFERENCED_PARAMETER(Want);
    return bcmbt_wait_bootstage(BtBootstage(Ctx), Ms);
}
static int BtVRti(PBT_DEV Ctx, ULONG Ms, ULONG Want)
{
    return bcmbt_wait_rti(BtRti(Ctx), Want, Ms);
}

static int BtWait(_In_ PBT_DEV Ctx, _In_ BT_VERDICT V, _In_ ULONG Want, _Out_ PULONG Ms)
{
    ULONGLONG t0 = KeQueryInterruptTime();
    int rc;
    for (;;) {
        *Ms = BtMsSince(t0);
        rc = V(Ctx, *Ms, Want);
        if (rc != BCMBT_WAIT_MORE)
            return rc;
        BtSleepMs(1);
    }
}

static NTSTATUS BtStage3(_In_ PBT_DEV Ctx)
{
    PUCHAR fw = NULL;
    ULONG fwLen = 0, ms = 0, i, changed = 0;
    bcmbt_mmio_write w[BCMBT_MAX_WRITES];
    PUCHAR fva = NULL;
    ULONGLONG fla = 0;
    int n = 0, rc;
    NTSTATUS st;

    RtlZeroMemory(w, sizeof(w));
    BtReached(Ctx, BTS_FILES);
    {   /* 0.0.17.0: one decision before the first BAR write (bcmbt_start.h) */
        BOOLEAN start = FALSE;
        /* 0.0.23.0 (c2): no chip start once the shutdown notification was seen */
        ULONG d = BtStartDecide(Ctx, (BOOLEAN)(Ctx->BarWritesAllowed && !Ctx->ShutdownSeen), &start);
        switch (d & 0xffu) {
        case BCMBT_SD_GATES:
            if (Ctx->ShutdownSeen) {
                BtFail(Ctx, BTS_SHUTDOWN, STATUS_SYSTEM_SHUTDOWN);
                return STATUS_SYSTEM_SHUTDOWN;
            }
            /* EXP2579: a non-posted BAR write can stall the CPU beyond any timeout */
            BtFail(Ctx, BTS_MAP, STATUS_DEVICE_CONFIGURATION_ERROR);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        case BCMBT_SD_SKIPPED:
            BtReached(Ctx, BTS_SKIPPED);
            BtFail(Ctx, BTS_SKIPPED, STATUS_DEVICE_NOT_READY);
            return STATUS_DEVICE_NOT_READY;
        case BCMBT_SD_UNREADABLE:   /* B6: the start state cannot be trusted: no start */
            BtFail(Ctx, BTS_PERSIST, STATUS_REGISTRY_CORRUPT);
            return STATUS_DEVICE_NOT_READY;
        case BCMBT_SD_QUARANTINE:
            BtReached(Ctx, BTS_QUARANTINE);
            BtFail(Ctx, BTS_QUARANTINE, STATUS_DEVICE_NOT_READY);
            return STATUS_DEVICE_NOT_READY;
        case BCMBT_SD_START:
            if (!start) {   /* decided, but a write or read-back failed: no start */
                BtCrumb(Ctx->Device, L"ArmConsumed", 0);
                BtFail(Ctx, BTS_PERSIST, STATUS_DEVICE_NOT_READY);
                return STATUS_DEVICE_NOT_READY;
            }
            break;
        default:
            /* not armed (or the decision could not be read): no chip write */
            BtCrumb(Ctx->Device, L"ArmConsumed", 0);
            BtFail(Ctx, BTS_ARM, STATUS_DEVICE_NOT_READY);
            return STATUS_DEVICE_NOT_READY;
        }
        BtCrumb(Ctx->Device, L"ArmConsumed", Ctx->Persistent ? 2u : 1u);   /* 2 = persistent start */
    }
    st = BtLoadVerified(Ctx, L"FirmwarePath", L"FirmwareSha256", ".bin", 4u << 20, L"FirmwareVerdict", &fw, &fwLen);
    if (!NT_SUCCESS(st)) {
        BtFail(Ctx, BTS_FILES, st);
        return st;
    }
    BtReached(Ctx, BTS_DMA);
    st = Ctx->Cb ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;   /* BtDmaSetup ran in PrepareHardware */
    if (NT_SUCCESS(st))
        st = WdfCommonBufferCreate(Ctx->Dma, fwLen, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->FwCb);
    if (NT_SUCCESS(st)) {
        fva = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(Ctx->FwCb);
        fla = (ULONGLONG)WdfCommonBufferGetAlignedLogicalAddress(Ctx->FwCb).QuadPart;
        st = BtWindowCheck(Ctx, fla, fwLen);
        if (NT_SUCCESS(st)) {
            RtlCopyMemory(fva, fw, fwLen);
            n = bcmbt_fw_load_writes(Ctx->Chip, fla, fwLen, w);
            st = n > 0 ? STATUS_SUCCESS : STATUS_CONFLICTING_ADDRESSES;
        }
    }
    ExFreePoolWithTag(fw, BT_TAG);
    if (!NT_SUCCESS(st)) {
        BtFail(Ctx, BTS_DMA, st);
        return st;
    }

    BtCrumb(Ctx->Device, L"BtStatus", BTS_BOOT);
    BtCrumb(Ctx->Device, L"BootPollMode", Ctx->BootPoll);
    BtCrumb(Ctx->Device, L"StatusBeforeDoorbell", BtCfgRead(Ctx, PCI_CFG_STATUS, 2));
    {   /* 0.0.20.0: time of this start's chip boot (bus master on, then the firmware-load
         * writes), so the order of the Bluetooth and Wi-Fi starts is readable without
         * Windows logs.  System time (UTC, 100 ns since 1601) and interrupt time (100 ns
         * since boot), stamped with this start's ReceiptGen. */
        LARGE_INTEGER sys;
        ULONGLONG it = KeQueryInterruptTime();
        KeQuerySystemTimePrecise(&sys);
        BtReceipt(Ctx->Device, L"ChipStartSysTimeLo", (ULONG)sys.LowPart);
        BtReceipt(Ctx->Device, L"ChipStartSysTimeHi", (ULONG)sys.HighPart);
        BtReceipt(Ctx->Device, L"ChipStartIntTimeLo", (ULONG)(it & 0xffffffffu));
        BtReceipt(Ctx->Device, L"ChipStartIntTimeHi", (ULONG)(it >> 32));
        BtReceipt(Ctx->Device, L"ChipStartGen", Ctx->ReceiptGen);
    }
    BtCommand(Ctx, TRUE);   /* bus master only once memory is in place */
    BtApplyTraced(Ctx, w, n);
    if (Ctx->BootPoll == 1) {
        /* Linux reads BAR2 only in its IRQ handler after the doorbell.  Without MSI the
         * chip's interrupt still shows in config Status bit 3 (set even with INTx
         * disabled).  Config reads go through the ECAM filter, not the BAR window. */
        ULONGLONG t0 = KeQueryInterruptTime();
        ULONG st16 = 0;
        for (;;) {
            st16 = BtCfgRead(Ctx, PCI_CFG_STATUS, 2);
            if ((st16 & PCI_STS_INT_STATUS) || BtMsSince(t0) >= BCMBT_BOOT_TIMEOUT_MS)
                break;
            BtSleepMs(1);
        }
        BtReceipt(Ctx->Device, L"BootIrqStatusMs", BtMsSince(t0));
        BtReceipt(Ctx->Device, L"StatusAfterDoorbell", st16);
        if (!(st16 & PCI_STS_INT_STATUS)) {
            BtFail(Ctx, BTS_BOOT, BCMBT_E_TIMEOUT);
            return STATUS_IO_TIMEOUT;   /* no BAR read was issued */
        }
    }
    BtCrumb(Ctx->Device, L"FwLoadAccess", 0x100);  /* first BAR2 boot-register read next */
    rc = BtWait(Ctx, BtVBoot, 0, &ms);
    BtCrumb(Ctx->Device, L"FwLoadAccess", 0x101);  /* boot-register reads returned */
    BtReceipt(Ctx->Device, L"BootMs", ms);
    BtReceipt(Ctx->Device, L"Bootstage1", BtBootstage(Ctx));
    /* the firmware image is copied by the chip; the buffer is no longer needed */
    WdfObjectDelete(Ctx->FwCb);
    Ctx->FwCb = NULL;
    if (rc != BCMBT_WAIT_REACHED) {
        BtFail(Ctx, BTS_BOOT, rc);
        return STATUS_IO_TIMEOUT;
    }

    BtReached(Ctx, BTS_RTI1);
    n = bcmbt_rti1_writes(w);
    BtCrumb(Ctx->Device, L"FwLoadAccess", 0x200);  /* RTI 1 write next */
    BtApply(Ctx, w, n);
    rc = BtWait(Ctx, BtVRti, 1, &ms);
    BtReceipt(Ctx->Device, L"Rti1Ms", ms);
    if (rc != BCMBT_WAIT_REACHED) {
        BtFail(Ctx, BTS_RTI1, rc);
        return STATUS_IO_TIMEOUT;
    }
    BtReached(Ctx, BTS_RTI2);
    n = bcmbt_rti2_writes(Ctx->Chip, Ctx->CbLa + Ctx->Plan.ctx, w);
    BtCrumb(Ctx->Device, L"FwLoadAccess", 0x300);  /* RTI 2 writes next */
    BtApply(Ctx, w, n);
    rc = BtWait(Ctx, BtVRti, 2, &ms);
    BtReceipt(Ctx->Device, L"Rti2Ms", ms);
    for (i = 0; i < BCMBT_PERIPHERAL_INFO_SIZE; i++)
        changed += Ctx->CbVa[Ctx->Plan.periph + i] != 0xa5 ? 1u : 0u;
    BtReceipt(Ctx->Device, L"PeripheralInfoBytesWritten", changed);
    if (rc != BCMBT_WAIT_REACHED) {
        BtFail(Ctx, BTS_RTI2, rc);
        return STATUS_IO_TIMEOUT;
    }
    WdfSpinLockAcquire(Ctx->Lock);
    bcmbt_control_ready(&Ctx->Rings);
    Ctx->Booted = TRUE;
    Ctx->Live = TRUE;
    WdfSpinLockRelease(Ctx->Lock);
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- B4: rings, setup */
/* Drains every completion ring once.  Events are handed to Deliver (or dropped when
 * NULL); returns the number of entries consumed.  Caller holds Lock. */
/* Returns FALSE when the packet cannot be taken now: the entry stays on the ring and
 * the device gets no credit back (backpressure instead of a silent drop). */
typedef BOOLEAN (*BT_DELIVER)(PBT_DEV Ctx, UCHAR Type, const UCHAR *Data, ULONG Len, PVOID Arg);

static ULONG BtService(_In_ PBT_DEV Ctx, _In_opt_ BT_DELIVER Deliver, _In_opt_ PVOID Arg,
                       _Out_opt_ PUCHAR LastAckRing)
{
    static const UCHAR order[5] = { BCMBT_COMP_ACK_CONTROL, BCMBT_COMP_EVENT_HCI_ACL,
                                    BCMBT_COMP_ACK_HCI_ACL, BCMBT_COMP_ACK_SCO, BCMBT_COMP_EVENT_SCO };
    ULONG i, n = 0, guard;
    if (LastAckRing)
        *LastAckRing = 0xff;
    for (i = 0; i < 5; i++) {
        bcmbt_comp_ring *c = bcmbt_comp_by_id(&Ctx->Rings, order[i]);
        for (guard = 0; guard < 512; guard++) {
            bcmbt_event ev;
            bcmbt_kick k;
            int rc = bcmbt_comp_next(&Ctx->Rings, c, &ev);
            if (rc == 0)
                break;
            if (rc < 0) {
                InterlockedIncrement(&Ctx->Bad);
                c->enabled = 0;     /* corrupt shared index: stop touching the ring */
                break;
            }
            if (ev.kind == BCMBT_EV_DATA && Deliver) {
                UCHAR t = (UCHAR)(ev.xfer_ring == BCMBT_XFER_ACL_D2H ? BTHX_TYPE_ACL :
                                  ev.xfer_ring == BCMBT_XFER_HCI_D2H ? BTHX_TYPE_EVENT : 0u);
                if (t && bcmbt_d2h_validate(t, ev.data, ev.len) == BCMBT_OK) {
                    /* a DATA entry is decoded without side effects, so leaving it on
                     * the ring and decoding it again next time is safe */
                    if (!Deliver(Ctx, t, ev.data, ev.len, Arg)) {
                        InterlockedIncrement(&Ctx->Backpressure);
                        break;
                    }
                } else if (t) {
                    InterlockedIncrement(&Ctx->Bad);
                    /* 0.0.12.0: an ACL packet longer than the reader can take is dropped
                     * here (it would otherwise block the ACL FIFO for good) */
                    if (t == BTHX_TYPE_ACL && ev.len > BCMBT_MAX_ACL_IN)
                        InterlockedIncrement(&Ctx->AclRxOversize);
                }
            } else if (ev.kind == BCMBT_EV_BAD) {
                InterlockedIncrement(&Ctx->Bad);
            } else if (ev.kind == BCMBT_EV_ACK && LastAckRing) {
                *LastAckRing = ev.xfer_ring;
            }
            n++;
            bcmbt_event_done(&Ctx->Rings, c, &ev, &k);
            BtKick(Ctx, &k);
        }
    }
    return n;
}

/* Bthx: a request from the Windows stack, allowed only with the rings open. */
static NTSTATUS BtSend(_In_ PBT_DEV Ctx, _In_ UCHAR XferRing, _In_reads_bytes_(Len) const UCHAR *Data,
                       _In_ ULONG Len, _In_ BOOLEAN Bthx)
{
    bcmbt_kick k;
    int rc;
    WdfSpinLockAcquire(Ctx->Lock);
    if (!Ctx->Live || (Bthx && !Ctx->RingsOpen)) {
        WdfSpinLockRelease(Ctx->Lock);
        InterlockedIncrement(&Ctx->NotReady);
        return STATUS_DEVICE_NOT_READY;
    }
    rc = bcmbt_xfer_enqueue(&Ctx->Rings, bcmbt_xfer_by_id(&Ctx->Rings, XferRing), Data, Len, &k);
    if (rc == BCMBT_OK) {
        BtWr(Ctx, 0, BCMBT_BAR0_SLEEP_CONTROL, BCMBT_SLEEP_AWAKE);
        BtKick(Ctx, &k);
    }
    WdfSpinLockRelease(Ctx->Lock);
    return rc == BCMBT_OK ? STATUS_SUCCESS : rc == BCMBT_E_FULL ? STATUS_INSUFFICIENT_RESOURCES
                                                                : STATUS_INVALID_PARAMETER;
}

/* control message -> wait for its ack (polled, PASSIVE) */
static NTSTATUS BtControl(_In_ PBT_DEV Ctx, _In_reads_bytes_(BCMBT_CONTROL_MSG_SIZE) const UCHAR *Msg)
{
    ULONGLONG t0;
    UCHAR last = 0xff;
    NTSTATUS st = BtSend(Ctx, BCMBT_XFER_CONTROL, Msg, BCMBT_CONTROL_MSG_SIZE, FALSE);
    if (!NT_SUCCESS(st))
        return st;
    t0 = KeQueryInterruptTime();
    while (BtMsSince(t0) < BCMBT_TIMEOUT_MS) {
        WdfSpinLockAcquire(Ctx->Lock);
        (VOID)BtService(Ctx, NULL, NULL, &last);
        WdfSpinLockRelease(Ctx->Lock);
        if (bcmbt_xfer_in_flight(bcmbt_xfer_by_id(&Ctx->Rings, BCMBT_XFER_CONTROL)) == 0)
            return STATUS_SUCCESS;
        BtSleepMs(1);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS BtOpenRings(_In_ PBT_DEV Ctx)
{
    const bcmbt_ring_ref *o = bcmbt_open_order();
    UCHAR msg[BCMBT_CONTROL_MSG_SIZE];
    ULONG i;
    NTSTATUS st = STATUS_SUCCESS;

    for (i = 0; i < BCMBT_OPEN_STEPS && NT_SUCCESS(st); i++) {
        if (o[i].is_comp) {
            bcmbt_comp_ring *c = bcmbt_comp_by_id(&Ctx->Rings, o[i].ring_id);
            bcmbt_msg_create_comp(c, msg);
            st = BtControl(Ctx, msg);
            if (NT_SUCCESS(st))
                c->enabled = 1;
        } else {
            bcmbt_xfer_ring *x = bcmbt_xfer_by_id(&Ctx->Rings, o[i].ring_id);
            bcmbt_kick k;
            WdfSpinLockAcquire(Ctx->Lock);
            bcmbt_msg_create_xfer(&Ctx->Rings, x, msg);
            WdfSpinLockRelease(Ctx->Lock);
            st = BtControl(Ctx, msg);
            if (NT_SUCCESS(st)) {
                WdfSpinLockAcquire(Ctx->Lock);
                bcmbt_xfer_created(&Ctx->Rings, x, &k);
                BtKick(Ctx, &k);
                WdfSpinLockRelease(Ctx->Lock);
            }
        }
        BtReceipt(Ctx->Device, L"RingsOpened", i + (NT_SUCCESS(st) ? 1u : 0u));
    }
    WdfSpinLockAcquire(Ctx->Lock);
    Ctx->RingsOpen = NT_SUCCESS(st);
    WdfSpinLockRelease(Ctx->Lock);
    return st;
}

typedef struct BT_CMD_WAIT {
    USHORT Opcode;
    BOOLEAN Done;
    UCHAR Status;
    UCHAR Ret[64];
    UCHAR RetLen;
    ULONG Other;
} BT_CMD_WAIT;

static BOOLEAN BtDeliverSetup(PBT_DEV Ctx, UCHAR Type, const UCHAR *Data, ULONG Len, PVOID Arg)
{
    BT_CMD_WAIT *w = (BT_CMD_WAIT *)Arg;
    bcmbt_cmd_status s;
    UNREFERENCED_PARAMETER(Ctx);
    if (Type == BTHX_TYPE_EVENT && bcmbt_hci_parse_cmd_event(Data, Len, &s) == 1 && s.opcode == w->Opcode) {
        w->Done = TRUE;
        w->Status = s.status;
        w->RetLen = (UCHAR)min(s.ret_len, sizeof(w->Ret));
        if (w->RetLen)
            RtlCopyMemory(w->Ret, s.ret, w->RetLen);
        return TRUE;
    }
    w->Other++;
    return TRUE;
}

/* one HCI command during setup, synchronous (before the Windows stack exists) */
static NTSTATUS BtHciSync(_In_ PBT_DEV Ctx, _In_reads_bytes_(Len) const UCHAR *Cmd, _In_ ULONG Len,
                          _In_ USHORT Opcode, _Out_ BT_CMD_WAIT *W)
{
    ULONGLONG t0;
    NTSTATUS st;
    RtlZeroMemory(W, sizeof(*W));
    W->Opcode = Opcode;
    st = BtSend(Ctx, BCMBT_XFER_HCI_H2D, Cmd, Len, FALSE);
    if (!NT_SUCCESS(st))
        return st;
    InterlockedIncrement(&Ctx->CmdTx);
    t0 = KeQueryInterruptTime();
    while (BtMsSince(t0) < BCMBT_BOOT_TIMEOUT_MS) {
        WdfSpinLockAcquire(Ctx->Lock);
        (VOID)BtService(Ctx, BtDeliverSetup, W, NULL);
        WdfSpinLockRelease(Ctx->Lock);
        if (W->Done)
            return STATUS_SUCCESS;
        BtSleepMs(1);
    }
    return STATUS_IO_TIMEOUT;
}

/* B4: rings, then exactly one HCI command and its Command Complete. */
static NTSTATUS BtStage4(_In_ PBT_DEV Ctx)
{
    UCHAR cmd[8];
    BT_CMD_WAIT w;
    NTSTATUS st;
    int n;

    RtlZeroMemory(&w, sizeof(w));
    BtReached(Ctx, BTS_RINGS);
    st = BtOpenRings(Ctx);
    if (!NT_SUCCESS(st)) {
        BtFail(Ctx, BTS_RINGS, st);
        return st;
    }
    BtReached(Ctx, BTS_VERSION);
    n = bcmbt_hci_cmd(cmd, sizeof(cmd), 0x1001, NULL, 0);   /* Read_Local_Version_Information */
    st = n > 0 ? BtHciSync(Ctx, cmd, (ULONG)n, 0x1001, &w) : STATUS_INTERNAL_ERROR;
    BtReceipt(Ctx->Device, L"HciCommandsSent", (ULONG)Ctx->CmdTx);
    BtReceipt(Ctx->Device, L"VersionHciStatus", NT_SUCCESS(st) ? w.Status : 0xffu);
    BtReceipt(Ctx->Device, L"UnexpectedEventsB4", w.Other);
    if (NT_SUCCESS(st) && w.Status == 0 && w.RetLen >= 8) {
        BtReceipt(Ctx->Device, L"HciVersion", w.Ret[0] | ((ULONG)w.Ret[1] << 8) | ((ULONG)w.Ret[2] << 16));
        BtReceipt(Ctx->Device, L"LmpVersion", w.Ret[3]);
        BtReceipt(Ctx->Device, L"Manufacturer", w.Ret[4] | ((ULONG)w.Ret[5] << 8));
        BtReceipt(Ctx->Device, L"LmpSubversion", w.Ret[6] | ((ULONG)w.Ret[7] << 8));
        return STATUS_SUCCESS;
    }
    if (NT_SUCCESS(st))
        st = STATUS_DEVICE_PROTOCOL_ERROR;
    BtFail(Ctx, BTS_VERSION, st);
    return st;
}

/* B4b: vendor setup (calibration, PTB, Read_BD_ADDR, BD address). */
static NTSTATUS BtStage5(_In_ PBT_DEV Ctx)
{
    PUCHAR ptb = NULL, cal = NULL, calBf = NULL, bdaddr = NULL;
    ULONG ptbLen = 0, calLen = 0, calBfLen = 0, bdLen = 0;
    bcmbt_setup_plan plan;
    UCHAR cmd[300];
    BT_CMD_WAIT w;
    SIZE_T i, steps;
    NTSTATUS st;
    int n, rc, fatal = 1, cmdLen = 0;
    USHORT op = 0;
    WdfSpinLockAcquire(Ctx->Lock);  /* the runtime event path reads it under Lock */
    Ctx->HaveSetupBdAddr = FALSE;   /* re-established below on every setup (resume included) */
    RtlSecureZeroMemory(Ctx->SetupBdAddr, sizeof(Ctx->SetupBdAddr));
    WdfSpinLockRelease(Ctx->Lock);

    RtlZeroMemory(&w, sizeof(w));
    RtlZeroMemory(&plan, sizeof(plan));
    steps = 0;

    BtReached(Ctx, BTS_SETUP);
    /* 0.0.16.0: the setup group's conditional receipts start as "not reached" in every
     * setup; SetupGen marks the group as this start's */
    BtReceipt(Ctx->Device, L"SetupGen", Ctx->ReceiptGen);
    BtReceipt(Ctx->Device, L"BdAddrMatchesPlatform", 0xffffffffu);
    BtReceipt(Ctx->Device, L"BdAddrSetHciStatus", 0xffffffffu);
    BtReceipt(Ctx->Device, L"SetupToleratedFailures", 0);
    st = BtLoadVerified(Ctx, L"PtbPath", L"PtbSha256", ".ptb", 64u * 1024u, L"PtbVerdict", &ptb, &ptbLen);
    (VOID)BtParamBlob(Ctx->Device, L"CalBlob", 64u * 1024u, &cal, &calLen);
    (VOID)BtParamBlob(Ctx->Device, L"CalBfBlob", 64u * 1024u, &calBf, &calBfLen);
    (VOID)BtParamBlob(Ctx->Device, L"BdAddr", 6, &bdaddr, &bdLen);
    BtReceipt(Ctx->Device, L"CalBlobLength", calLen);
    BtReceipt(Ctx->Device, L"CalBfBlobLength", calBfLen);
    if (NT_SUCCESS(st)) {
        rc = bcmbt_setup_plan_init(&plan, Ctx->Chip, Ctx->Otp.stepping, cal, calLen, calBf, calBfLen, ptb, ptbLen);
        BtReceipt(Ctx->Device, L"SetupPlanStatus", (ULONG)rc);
        BtReceipt(Ctx->Device, L"SetupCalBf", (ULONG)bcmbt_cal_select(Ctx->Chip, Ctx->Otp.stepping));
        if (rc != BCMBT_OK)
            st = STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (NT_SUCCESS(st)) {
        steps = bcmbt_setup_steps(&plan);
        BtReceipt(Ctx->Device, L"SetupSteps", (ULONG)steps);
        for (i = 0; i < steps && NT_SUCCESS(st); i++) {
            n = bcmbt_setup_cmd(&plan, i, cmd, sizeof(cmd), &op, &fatal);
            if (n < 0) {
                st = STATUS_INTERNAL_ERROR;
                break;
            }
            st = BtHciSync(Ctx, cmd, (ULONG)n, op, &w);
            BtReceipt(Ctx->Device, L"SetupStep", (ULONG)i);
            BtReceipt(Ctx->Device, L"SetupLastOpcode", op);
            BtReceipt(Ctx->Device, L"SetupLastHciStatus", NT_SUCCESS(st) ? w.Status : 0xffu);
            if (NT_SUCCESS(st) && w.Status != 0 && fatal)
                st = STATUS_DEVICE_PROTOCOL_ERROR;
            else if (NT_SUCCESS(st) && w.Status != 0)
                BtReceipt(Ctx->Device, L"SetupToleratedFailures", 1);
        }
    }
    if (NT_SUCCESS(st)) {
        BtReached(Ctx, BTS_BDADDR);
        rc = bcmbt_bdaddr_decide(Ctx->Chip, w.Ret, w.RetLen, bdLen == 6 ? bdaddr : NULL, cmd, sizeof(cmd), &cmdLen);
        BtReceipt(Ctx->Device, L"BdAddrDecision", (ULONG)rc);   /* 0 kept, 1 set, <0 refused */
        if (bdLen == 6 && w.RetLen == 6) {
            UCHAR wire[6];
            bcmbt_bdaddr_from_adt(bdaddr, wire);
            BtReceipt(Ctx->Device, L"BdAddrMatchesPlatform", RtlCompareMemory(wire, w.Ret, 6) == 6 ? 1u : 0u);
            RtlSecureZeroMemory(wire, sizeof(wire));
        }
        if (rc == 1) {
            st = BtHciSync(Ctx, cmd, (ULONG)cmdLen, BCMBT_HCI_OP_VS_SET_BDADDR, &w);
            BtReceipt(Ctx->Device, L"BdAddrSetHciStatus", NT_SUCCESS(st) ? w.Status : 0xffu);
            if (NT_SUCCESS(st) && w.Status)
                st = STATUS_DEVICE_PROTOCOL_ERROR;
            if (NT_SUCCESS(st)) {   /* the stack should read back exactly this address */
                WdfSpinLockAcquire(Ctx->Lock);
                bcmbt_bdaddr_from_adt(bdaddr, Ctx->SetupBdAddr);
                Ctx->HaveSetupBdAddr = TRUE;
                WdfSpinLockRelease(Ctx->Lock);
            }
        } else if (rc == 0 && w.RetLen == 6) {
            WdfSpinLockAcquire(Ctx->Lock);
            RtlCopyMemory(Ctx->SetupBdAddr, w.Ret, 6);   /* controller address kept */
            Ctx->HaveSetupBdAddr = TRUE;
            WdfSpinLockRelease(Ctx->Lock);
        } else if (rc < 0) {
            st = STATUS_INVALID_DEVICE_STATE;
        }
        if (!NT_SUCCESS(st))
            BtFail(Ctx, BTS_BDADDR, st);
    } else {
        BtFail(Ctx, BTS_SETUP, st);
    }
    BtReceipt(Ctx->Device, L"UnexpectedEventsDuringSetup", w.Other);
    BtReceipt(Ctx->Device, L"HciCommandsSent", (ULONG)Ctx->CmdTx);
    RtlSecureZeroMemory(cmd, sizeof(cmd));
    if (ptb) ExFreePoolWithTag(ptb, BT_TAG);
    if (cal) ExFreePoolWithTag(cal, BT_TAG);
    if (calBf) ExFreePoolWithTag(calBf, BT_TAG);
    if (bdaddr) {
        RtlSecureZeroMemory(bdaddr, bdLen);
        ExFreePoolWithTag(bdaddr, BT_TAG);
    }
    if (NT_SUCCESS(st))
        BtReached(Ctx, BTS_READY);
    return st;
}

/* ---------------------------------------------------------------- runtime (B5) */
static BOOLEAN BtFifoPut(_Inout_ BT_FIFO *F, _In_reads_bytes_(Len) const UCHAR *Data, _In_ ULONG Len)
{
    BT_PKT *p;
    if (F->Count == FIFO_N || Len > sizeof(p->Data))
        return FALSE;
    p = &F->Pkt[(F->Head + F->Count) % FIFO_N];
    p->Len = Len;
    RtlCopyMemory(p->Data, Data, Len);
    F->Count++;
    return TRUE;
}

/* Output buffer of a pended READ_HCI (METHOD_NEITHER from a kernel-mode caller). */
static BOOLEAN BtReadBuffer(_In_ WDFREQUEST Req, _Out_ PUCHAR *Out, _Out_ PULONG Cap)
{
    WDF_REQUEST_PARAMETERS prm;
    WDF_REQUEST_PARAMETERS_INIT(&prm);
    WdfRequestGetParameters(Req, &prm);
    *Out = (PUCHAR)WdfRequestWdmGetIrp(Req)->UserBuffer;
    *Cap = (ULONG)prm.Parameters.DeviceIoControl.OutputBufferLength;
    return WdfRequestGetRequestorMode(Req) == KernelMode && *Out != NULL;
}

/* Runtime delivery: every packet goes through the FIFO (no request is completed under
 * the lock).  A full FIFO refuses the packet -> backpressure on the ring. */
static BOOLEAN BtDeliverRuntime(PBT_DEV Ctx, UCHAR Type, const UCHAR *Data, ULONG Len, PVOID Arg)
{
    UNREFERENCED_PARAMETER(Arg);
    if (!BtFifoPut(Type == BTHX_TYPE_EVENT ? Ctx->EvFifo : Ctx->AclFifo, Data, Len))
        return FALSE;
    if (Type == BTHX_TYPE_EVENT) {
        bcmbt_cmdlog_event(&Ctx->CmdLog, Data, Len);
        /* LE scan type is recorded only from the controller's Command Complete (0.0.7.0) */
        bcmbt_policy_event(&Ctx->Policy, Data, Len);
        /* BthMini 18 lead: what the controller reported to the stack (0.0.8.0) */
        (VOID)bcmbt_caps_event(&Ctx->Caps, Data, Len);
        (VOID)bcmbt_caps_bdaddr_event(&Ctx->Caps, Ctx->HaveSetupBdAddr ? Ctx->SetupBdAddr : NULL, Data, Len);
        bcmbt_lescan_event(&Ctx->LeScan, Data, Len);   /* LE reports / connections, counts (0.0.16.0) */
    }
    if (Type == BTHX_TYPE_ACL) {
        bcmbt_cmdlog_acl(&Ctx->CmdLog, 0, Data, Len);   /* by L2CAP channel, header only */
        bcmbt_timing_acl(&Ctx->Timing, KeQueryInterruptTime());   /* 0.0.22.0: gap localisation */
    }
    InterlockedIncrement(Type == BTHX_TYPE_EVENT ? &Ctx->EvRx : &Ctx->AclRx);
    return TRUE;
}

#define BT_DONE_MAX 32u
typedef struct BT_DONE {
    WDFREQUEST Req;
    NTSTATUS Status;
    ULONG_PTR Info;
} BT_DONE;

/* Under Lock: pair FIFO packets with pending reads; the requests are completed by the
 * caller after the lock is released. */
static ULONG BtPairFifo(_In_ PBT_DEV Ctx, _Inout_ BT_FIFO *F, _In_ WDFQUEUE Q, _In_ UCHAR Type,
                        _Out_writes_to_(Max, return) BT_DONE *Done, _In_ ULONG Max)
{
    ULONG n = 0;
    while (F->Count && n < Max) {
        BT_PKT *p = &F->Pkt[F->Head];
        WDFREQUEST req;
        PUCHAR out;
        ULONG cap;
        int len;
        if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Q, &req)))
            break;
        Done[n].Req = req;
        if (!BtReadBuffer(req, &out, &cap) || (len = bthx_read_fill(out, cap, Type, p->Data, p->Len)) < 0) {
            /* the packet stays queued for a correctly sized read */
            InterlockedIncrement(&Ctx->ReadTooSmall);
            Done[n].Status = STATUS_BUFFER_TOO_SMALL;
            Done[n].Info = 0;
            n++;
            continue;
        }
        Done[n].Status = STATUS_SUCCESS;
        Done[n].Info = (ULONG_PTR)len;
        InterlockedIncrement(Type == BTHX_TYPE_ACL ? &Ctx->AclReadsDone : &Ctx->EvReadsDone);
        n++;
        F->Head = (F->Head + 1) % FIFO_N;
        F->Count--;
    }
    return n;
}

static VOID BtTick(_In_ WDFTIMER Timer)
{
    PBT_DEV ctx = BtGet(WdfTimerGetParentObject(Timer));
    BT_DONE done[BT_DONE_MAX];
    ULONG n = 0, i;

    if ((InterlockedIncrement(&ctx->Ticks) % 1000) == 0 && ctx->LogWork)
        WdfWorkItemEnqueue(ctx->LogWork);   /* receipts readable while the stack runs */
    WdfSpinLockAcquire(ctx->Lock);
    bcmbt_timing_tick(&ctx->Timing, KeQueryInterruptTime());   /* 0.0.22.0: poll periods */
    if (ctx->Live && ctx->RingsOpen) {
        (VOID)BtService(ctx, BtDeliverRuntime, NULL, NULL);
        n = BtPairFifo(ctx, ctx->EvFifo, ctx->EventQ, BTHX_TYPE_EVENT, done, BT_DONE_MAX);
        n += BtPairFifo(ctx, ctx->AclFifo, ctx->AclQ, BTHX_TYPE_ACL, done + n, BT_DONE_MAX - n);
    }
    WdfSpinLockRelease(ctx->Lock);
    for (i = 0; i < n; i++)
        WdfRequestCompleteWithInformation(done[i].Req, done[i].Status, done[i].Info);
}

static VOID BtReadCanceled(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request)
{
    UNREFERENCED_PARAMETER(Queue);
    WdfRequestCompleteWithInformation(Request, STATUS_CANCELLED, 0);
}

static VOID BtBthxIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutLen,
                        _In_ size_t InLen, _In_ ULONG Code)
{
    PBT_DEV ctx = BtGet(WdfIoQueueGetDevice(Queue));
    WDF_REQUEST_PARAMETERS prm;
    PUCHAR in, out;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    WDF_REQUEST_PARAMETERS_INIT(&prm);
    WdfRequestGetParameters(Request, &prm);
    /* METHOD_NEITHER from a kernel-mode caller: raw system addresses */
    in = (PUCHAR)prm.Parameters.DeviceIoControl.Type3InputBuffer;
    out = (PUCHAR)WdfRequestWdmGetIrp(Request)->UserBuffer;
    if (WdfRequestGetRequestorMode(Request) != KernelMode) {   /* BthX is kernel-to-kernel only */
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }
    switch (Code) {
    case IOCTL_BTHX_GET_VERSION:
        if (out && OutLen >= sizeof(BTHX_VERSION)) {
            ((PBTHX_VERSION)out)->Version = BTHX_DDI_VERSION_1;
            info = sizeof(BTHX_VERSION);
            st = STATUS_SUCCESS;
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        break;
    case IOCTL_BTHX_SET_VERSION:
        st = (in && InLen >= sizeof(BTHX_VERSION) && ((PBTHX_VERSION)in)->Version == BTHX_DDI_VERSION_1)
                 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        if (out && OutLen >= sizeof(BTHX_CAPABILITIES)) {
            PBTHX_CAPABILITIES c = (PBTHX_CAPABILITIES)out;
            RtlZeroMemory(c, sizeof(*c));
            c->MaxAclTransferInSize = BCMBT_MAX_ACL_IN;
            c->ScoSupport = ScoSupportHCIBypass;   /* required value; no SCO over this transport */
            c->MaxScoChannels = 1;
            c->IsDeviceIdleCapable = FALSE;        /* polled transport: no wake source yet */
            c->IsDeviceWakeCapable = FALSE;
            info = sizeof(*c);
            st = STATUS_SUCCESS;
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        break;
    case IOCTL_BTHX_WRITE_HCI: {
        UCHAR cmdCopy[3 + 255];   /* largest HCI command: header + 255 parameter bytes */
        UCHAR type = 0;
        uint32_t epoch = 0;       /* credit epoch of an admitted command (0.0.11.0) */
        const uint8_t *pkt = NULL;
        uint32_t len = 0;
        if (!in || !out || OutLen < sizeof(ULONG) ||
            bthx_write_parse(in, InLen, &type, &pkt, &len) != BCMBT_OK) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        if (type == BTHX_TYPE_COMMAND) {
            /* radio policy: in receive-only mode a command that would transmit or answer
             * over the air never reaches the chip; the stack gets Command Disallowed.
             * 0.0.10.0 (review finding 2): the caller's METHOD_NEITHER buffer is read once
             * into cmdCopy; the policy checks and BtSend sends that copy, never the
             * caller's memory again. */
            UCHAR resp[BCMBT_POLICY_RESP_MAX];   /* full-length refusal (0.0.15.0) */
            size_t rl = 0;
            int pc;
            BOOLEAN queued = FALSE;
            if (len > sizeof(cmdCopy)) {
                st = STATUS_INVALID_PARAMETER;
                break;
            }
            RtlCopyMemory(cmdCopy, pkt, len);
            pkt = cmdCopy;
            WdfSpinLockAcquire(ctx->Lock);
            {   /* 0.0.16.0: what the stack asked for, whatever the verdict; timing after StackT0 */
                ULONG ms = BtMsSince(ctx->StackT0), on = ctx->LeScan.scan_on;
                bcmbt_lescan_command(&ctx->LeScan, pkt, len);
                if (ctx->StackFirstCmdMs == MAXULONG)
                    ctx->StackFirstCmdMs = ms;
                ctx->StackLastCmdMs = ms;
                if (on == 0 && ctx->LeScan.scan_on != 0)
                    ctx->ScanOnFirstMs = ms;
            }
            pc = bcmbt_policy_check(&ctx->Policy, pkt, len, resp, sizeof(resp), &rl);
            if (pc == 0) {
                queued = BtFifoPut(ctx->EvFifo, resp, (ULONG)rl);
                if (queued) {   /* 0.0.10.0 (finding 5): logged only when the stack gets it */
                    if (!ctx->FirstRefusedOpcode)
                        ctx->FirstRefusedOpcode = bcmbt_get16(pkt);
                    bcmbt_cmdlog_refused(&ctx->CmdLog, bcmbt_get16(pkt));
                } else {
                    InterlockedIncrement(&ctx->RefusalDropped);
                }
            } else if (pc == 1) {
                epoch = bcmbt_policy_credit_epoch(&ctx->Policy);
                (VOID)bcmbt_caps_command(&ctx->Caps, pkt, len);   /* Host_Buffer_Size sizes */
                bcmbt_cmdlog_sent(&ctx->CmdLog, bcmbt_get16(pkt));
            }
            WdfSpinLockRelease(ctx->Lock);
            if (pc == 0) {
                st = queued ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
                if (queued) {
                    *(PULONG)out = len;
                    info = sizeof(ULONG);
                }
                break;
            }
            if (pc < 0) {
                st = STATUS_INVALID_PARAMETER;
                break;
            }
        }
        {   /* 0.0.15.0: ACL header copied once for the per-channel count (no payload kept) */
            UCHAR hdr[8] = { 0 };
            ULONG hl = len < sizeof(hdr) ? len : (ULONG)sizeof(hdr);
            if (type == BTHX_TYPE_ACL)
                RtlCopyMemory(hdr, pkt, hl);
        st = BtSend(ctx, (UCHAR)(type == BTHX_TYPE_COMMAND ? BCMBT_XFER_HCI_H2D : BCMBT_XFER_ACL_H2D), pkt, len, TRUE);
            if (NT_SUCCESS(st) && type == BTHX_TYPE_ACL) {
                WdfSpinLockAcquire(ctx->Lock);
                bcmbt_cmdlog_acl(&ctx->CmdLog, 1, hdr, hl);
                WdfSpinLockRelease(ctx->Lock);
            }
        }
        if (NT_SUCCESS(st)) {
            InterlockedIncrement(type == BTHX_TYPE_COMMAND ? &ctx->CmdTx : &ctx->AclTx);
            *(PULONG)out = len;
            info = sizeof(ULONG);
        } else {
            InterlockedIncrement(&ctx->TxFull);
            if (type == BTHX_TYPE_COMMAND) {
                /* 0.0.11.0 (re-review 1a): the controller never got it, so it holds no
                 * credit; without this the next refusal would report 0 and stall the stack */
                WdfSpinLockAcquire(ctx->Lock);
                bcmbt_policy_send_failed(&ctx->Policy, epoch);
                WdfSpinLockRelease(ctx->Lock);
                InterlockedIncrement(&ctx->CmdSendFailed);
            }
        }
        break;
    }
    case IOCTL_BTHX_READ_HCI: {
        ULONG t = 0;
        if (!in || !out || (InLen != sizeof(UCHAR) && InLen != sizeof(ULONG))) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        t = InLen == sizeof(UCHAR) ? *in : *(PULONG)in;
        if (t != BTHX_TYPE_EVENT && t != BTHX_TYPE_ACL) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        {   /* receipt: the read sizes BthMini really uses (MaxAclTransferInSize check) */
            LONG *mx = t == BTHX_TYPE_EVENT ? &ctx->ReadEvMax : &ctx->ReadAclMax;
            LONG cur = *mx;
            while ((LONG)OutLen > cur) {
                LONG prev = InterlockedCompareExchange(mx, (LONG)OutLen, cur);
                if (prev == cur)
                    break;
                cur = prev;
            }
        }
        st = WdfRequestForwardToIoQueue(Request, t == BTHX_TYPE_EVENT ? ctx->EventQ : ctx->AclQ);
        if (NT_SUCCESS(st))
            return;   /* completed by the poll timer, or cancelled */
        break;
    }
    default:
        break;
    }
    WdfRequestCompleteWithInformation(Request, st, info);
}

/* child PDO: forward every BthX request to the parent's BthX queue */
static VOID BtChildIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutLen,
                         _In_ size_t InLen, _In_ ULONG Code)
{
    PBT_CHILD c = BtChildGet(WdfIoQueueGetDevice(Queue));
    PBT_DEV p = BtGet(c->Parent);
    WDF_REQUEST_FORWARD_OPTIONS fo;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(OutLen);
    UNREFERENCED_PARAMETER(InLen);
    UNREFERENCED_PARAMETER(Code);
    WDF_REQUEST_FORWARD_OPTIONS_INIT(&fo);
    st = WdfRequestForwardToParentDeviceIoQueue(Request, p->BthxQ, &fo);
    if (!NT_SUCCESS(st))
        WdfRequestComplete(Request, st);
}

static NTSTATUS BtCreateChild(_In_ PBT_DEV Ctx)
{
    DECLARE_CONST_UNICODE_STRING(hwId, L"AppleBcmBt\\BthxTransport");
    DECLARE_CONST_UNICODE_STRING(compatId, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(instId, L"0");
    DECLARE_CONST_UNICODE_STRING(desc, L"Apple Broadcom Bluetooth radio");
    DECLARE_CONST_UNICODE_STRING(containerId, BT_CONTAINERID_INTERNAL);
    PWDFDEVICE_INIT init;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_DEVICE_PNP_CAPABILITIES pnp;
    WDFDEVICE child = NULL;
    NTSTATUS st;

    init = WdfPdoInitAllocate(Ctx->Device);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    st = WdfPdoInitAssignDeviceID(init, &hwId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(init, &hwId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(init, &compatId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(init, &instId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(init, &desc, &desc, 0x409);
    if (NT_SUCCESS(st)) {
        WdfPdoInitSetDefaultLocale(init, 0x409);
        WdfPdoInitAllowForwardingRequestToParent(init);
        st = WdfPdoInitAssignContainerID(init, &containerId);
    }
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(init);
        return st;
    }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, BT_CHILD);
    st = WdfDeviceCreate(&init, &attr, &child);
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(init);
        return st;
    }
    BtChildGet(child)->Parent = Ctx->Device;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnp);
    pnp.Removable = WdfFalse;
    pnp.SurpriseRemovalOK = WdfFalse;
    pnp.UniqueID = WdfTrue;
    WdfDeviceSetPnpCapabilities(child, &pnp);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = BtChildIoctl;
    qc.EvtIoInternalDeviceControl = BtChildIoctl;
    qc.PowerManaged = WdfFalse;   /* version/capability IOCTLs arrive before D0 */
    st = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (NT_SUCCESS(st))
        st = WdfFdoAddStaticChild(Ctx->Device, child);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }
    Ctx->Child = child;
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- PnP / power */
static NTSTATUS BtPrepare(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Xlat)
{
    PBT_DEV ctx = BtGet(Device);
    USHORT devId;
    NTSTATUS st;

    ctx->Failed = 0;
    {   /* 0.0.16.0: per-start generation, written before any other receipt of this start.
         * Every receipt group ends with its own stamp (LogGen, CountersGen, SetupGen,
         * FailGen, ResumeGen); a group whose stamp differs from ReceiptGen is left over from
         * an earlier start (kept on purpose: a hung start's evidence survives the reboot). */
        ULONG g = 0;
        (VOID)BtReceiptRead(Device, L"ReceiptGen", &g);
        ctx->ReceiptGen = g + 1u != 0 ? g + 1u : 1u;
        BtReceipt(Device, L"ReceiptGen", ctx->ReceiptGen);
    }
    BtReceipt(Device, L"BtFailStep", 0);
    BtReceipt(Device, L"BtStage", ctx->Stage);
    BtReached(ctx, BTS_START);
    st = WdfFdoQueryForInterface(Device, &GUID_BUS_INTERFACE_STANDARD, (PINTERFACE)&ctx->Bus,
                                 sizeof(ctx->Bus), 1, NULL);
    ctx->HaveBus = NT_SUCCESS(st);
    BtReceipt(Device, L"BusInterfaceStatus", (ULONG)st);
    if (!ctx->HaveBus)
        return st;
    devId = (USHORT)(BtCfgRead(ctx, 0x00, 4) >> 16);
    ctx->Chip = bcmbt_chip_by_pci(devId);
    if (!ctx->Chip) {
        BtFail(ctx, BTS_START, devId);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    st = WdfFdoQueryForInterface(Device, &GUID_DEVICE_RESET_INTERFACE_STANDARD, (PINTERFACE)&ctx->Reset,
                                 sizeof(ctx->Reset), DEVICE_RESET_INTERFACE_VERSION, NULL);
    ctx->HaveReset = NT_SUCCESS(st);
    BtReceipt(Device, L"ResetInterfaceStatus", (ULONG)st);
    BtConfigReceipts(ctx);

    BtReached(ctx, BTS_RESOURCES);
    st = BtResources(ctx, Raw, Xlat);
    if (!NT_SUCCESS(st)) {
        BtFail(ctx, BTS_RESOURCES, st);
        return st;
    }
    /* From here on the line stays disabled whatever the stage (B1 included). */
    BtCommand(ctx, FALSE);
    if (ctx->Stage >= 2)
        st = BtStage2(ctx);
    if (NT_SUCCESS(st) && ctx->Stage >= 3 && !ctx->Failed) {
        /* PrepareHardware, as AppleBcmWlan: enabler + common buffer + window check */
        st = BtDmaSetup(ctx);
        if (!NT_SUCCESS(st))
            BtFail(ctx, BTS_DMA, st);
    }
    /* A failed bring-up step leaves the devnode started with receipts readable: the
     * checkpoint is the receipt, not a Code 10. */
    return STATUS_SUCCESS;
}

/* Host side off: nothing touches the rings after this returns (BthX writes get
 * STATUS_DEVICE_NOT_READY, the poll does nothing). */
static VOID BtHostStop(_In_ PBT_DEV Ctx)
{
    if (Ctx->TimerOn) {
        WdfTimerStop(Ctx->Timer, TRUE);
        Ctx->TimerOn = FALSE;
    }
    WdfSpinLockAcquire(Ctx->Lock);
    Ctx->Live = FALSE;
    Ctx->RingsOpen = FALSE;
    WdfSpinLockRelease(Ctx->Lock);
}

/* Whenever bus mastering was ever enabled (boot may have failed half way and the
 * firmware may still run): no DMA after this point, then FLR.  Only after this may DMA
 * memory be freed or rebound.  Called in D0 when possible (D0Exit to D3Final, resume). */
static VOID BtDeviceStop(_In_ PBT_DEV Ctx)
{
    BtHostStop(Ctx);
    if (Ctx->MasterOn && Ctx->HaveBus) {
        BtCommand(Ctx, FALSE);
        Ctx->Booted = FALSE;
        if (Ctx->FlrMode)
            (VOID)BtFlr(Ctx);    /* leave the chip in ROM state for the next start */
        Ctx->MasterOn = FALSE;
    }
    Ctx->Booted = FALSE;
}

static VOID BtTeardown(_In_ PBT_DEV Ctx)
{
    BtDeviceStop(Ctx);           /* normally already done in D0Exit(D3Final) */
    WdfSpinLockAcquire(Ctx->Lock);
    RtlZeroMemory(&Ctx->Rings, sizeof(Ctx->Rings));   /* no pointer into memory about to be freed */
    WdfSpinLockRelease(Ctx->Lock);
}

static NTSTATUS BtRelease(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Xlat)
{
    PBT_DEV ctx = BtGet(Device);
    UNREFERENCED_PARAMETER(Xlat);
    if (ctx->ShutdownRegistered) {
        IoUnregisterShutdownNotification(WdfDeviceWdmGetDeviceObject(Device));
        ctx->ShutdownRegistered = FALSE;
    }
    BtTeardown(ctx);
    if (ctx->FwCb) { WdfObjectDelete(ctx->FwCb); ctx->FwCb = NULL; }
    if (ctx->Cb) { WdfObjectDelete(ctx->Cb); ctx->Cb = NULL; }
    if (ctx->Dma) { WdfObjectDelete(ctx->Dma); ctx->Dma = NULL; }
    if (ctx->Bar0) { MmUnmapIoSpace(ctx->Bar0, ctx->Bar0Len); ctx->Bar0 = NULL; }
    if (ctx->Bar2) { MmUnmapIoSpace(ctx->Bar2, ctx->Bar2Len); ctx->Bar2 = NULL; }
    if (ctx->HaveReset && ctx->Reset.InterfaceDereference)
        ctx->Reset.InterfaceDereference(ctx->Reset.Context);
    if (ctx->HaveBus && ctx->Bus.InterfaceDereference)
        ctx->Bus.InterfaceDereference(ctx->Bus.Context);
    ctx->HaveReset = ctx->HaveBus = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS BtD0EntryLocked(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE Prev);

/* 0.0.23.0 (c2): the whole chip start runs under StartLock, so the shutdown notification
 * can neither stop the chip in the middle of its boot nor slip in before the decision
 * without being seen by it. */
static NTSTATUS BtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE Prev)
{
    PBT_DEV ctx = BtGet(Device);
    NTSTATUS st;
    WdfWaitLockAcquire(ctx->StartLock, NULL);
    st = BtD0EntryLocked(Device, Prev);
    WdfWaitLockRelease(ctx->StartLock);
    return st;
}

static NTSTATUS BtD0EntryLocked(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE Prev)
{
    PBT_DEV ctx = BtGet(Device);
    NTSTATUS st = STATUS_SUCCESS;

    if (ctx->Failed || ctx->Stage < 3 || !ctx->Bar0)
        return STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(Prev);
    if (ctx->Booted) {   /* return from a low-power state */
        ULONG bs = BtBootstage(ctx), rti = BtRti(ctx);
        if (bs == BCMBT_BOOTSTAGE_RUNNING && rti == 2) {
            BtWr(ctx, 0, BCMBT_BAR0_SLEEP_CONTROL, BCMBT_SLEEP_UNQUIESCE);
            WdfSpinLockAcquire(ctx->Lock);
            ctx->Live = TRUE;
            ctx->RingsOpen = ctx->Stage >= 4;
            WdfSpinLockRelease(ctx->Lock);
            if (ctx->TimerOn == FALSE && ctx->Stage >= 6) {
                ctx->TimerOn = TRUE;
                WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PollMs));
            }
            return STATUS_SUCCESS;
        }
        /* power was lost: firmware back in ROM, ring indices stale -> full re-boot */
        BtReceipt(Device, L"ResumeLostFirmware", (bs << 8) | rti);
        BtReceipt(Device, L"ResumeGen", ctx->ReceiptGen);
        BtDeviceStop(ctx);       /* BME off, FLR */
        st = BtStage2(ctx);      /* FLR resets the vendor config windows: program them again */
        if (NT_SUCCESS(st))
            st = BtBindRings(ctx);
        if (!NT_SUCCESS(st)) {
            BtFail(ctx, BTS_RESUME, st);
            return STATUS_SUCCESS;
        }
    }
    st = BtStage3(ctx);
    if (NT_SUCCESS(st) && ctx->Stage >= 4)
        st = BtStage4(ctx);
    if (NT_SUCCESS(st) && ctx->Stage >= 5)
        st = BtStage5(ctx);
    /* the chip bring-up of the staged stages finished (BTS_READY at stage >= 5), or a step
     * failed and returned: volatile only (StartLive was flushed with the decision, B1).
     * No-op without a persistent start. */
    (VOID)BtStartPoint(ctx, NT_SUCCESS(st) ? BCMBT_PT_READY : BCMBT_PT_CLEAN_FAIL);
    if (NT_SUCCESS(st) && ctx->Stage >= 6) {
        ctx->TimerOn = TRUE;
        WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PollMs));
    }
    /* failures are receipts (see BtPrepare); the devnode stays up for collection */
    return STATUS_SUCCESS;
}

/* FNV-1a over the receipt sources: change detection only */
static ULONG BtHashBytes(_In_ ULONG H, _In_reads_bytes_(Len) const VOID *Data, _In_ SIZE_T Len)
{
    const UCHAR *b = (const UCHAR *)Data;
    SIZE_T i;
    for (i = 0; i < Len; i++)
        H = (H ^ b[i]) * 16777619u;
    return H;
}

/* PASSIVE: write the stack command log as DWORD receipts (opcodes and status only).
 * 0.0.10.0 (review finding 4): from the ~2 s work item only when the log, capabilities or
 * refusal counters changed since the last write, plus a heartbeat every 30 runs (~60 s);
 * Force (D0Exit) always writes. */
static VOID BtWriteCmdLog(_In_ PBT_DEV Ctx, _In_ BOOLEAN Force)
{
    bcmbt_cmdlog snap;
    bcmbt_caps caps;
    WCHAR name[24];
    unsigned i;
    ULONG h, refused, dropped, scanEn[4], les[BCMBT_LES_WORDS], tim[3], tmg[BCMBT_TIMING_WORDS];
    ULONG dg[sizeof(Ctx->Policy.diag) / sizeof(ULONG)];
    static const PCWSTR dgName[sizeof(Ctx->Policy.diag) / sizeof(ULONG)] = {
        L"ConnReqSco", L"ConnReqAcl", L"ConnReqEsco", L"ConnReqOther", L"ConnCompleteOk",
        L"LeConnCompleteOk", L"AcceptAdmitted", L"ModeActive", L"ModeHold", L"ModeSniff",
        L"ModeOther", L"LeCodedAsked", L"LeExtCmds", L"LeExtAdvReports" };
    WdfSpinLockAcquire(Ctx->Lock);
    snap = Ctx->CmdLog;
    caps = Ctx->Caps;
    refused = Ctx->Policy.refused;
    for (i = 0; i < 4; i++)
        scanEn[i] = Ctx->Policy.scan_en_req[i];
    RtlCopyMemory(dg, &Ctx->Policy.diag, sizeof(dg));
    for (i = 0; i < BCMBT_LES_WORDS; i++)
        les[i] = bcmbt_lescan_word(&Ctx->LeScan, i);
    for (i = 0; i < BCMBT_TIMING_WORDS; i++)
        tmg[i] = bcmbt_timing_word(&Ctx->Timing, i);
    tim[0] = Ctx->StackFirstCmdMs;
    tim[1] = Ctx->StackLastCmdMs;
    tim[2] = Ctx->ScanOnFirstMs;
    WdfSpinLockRelease(Ctx->Lock);
    dropped = (ULONG)InterlockedCompareExchange(&Ctx->RefusalDropped, 0, 0);
    h = BtHashBytes(2166136261u, &snap, sizeof(snap));
    h = BtHashBytes(h, &caps, sizeof(caps));
    h = BtHashBytes(h, &refused, sizeof(refused));
    h = BtHashBytes(h, &dropped, sizeof(dropped));
    h = BtHashBytes(h, scanEn, sizeof(scanEn));
    h = BtHashBytes(h, dg, sizeof(dg));
    h = BtHashBytes(h, les, sizeof(les));
    h = BtHashBytes(h, tim, sizeof(tim));
    h = BtHashBytes(h, tmg, sizeof(tmg));
    {
        LONG rd[2] = { Ctx->AclReadsDone, Ctx->EvReadsDone };
        h = BtHashBytes(h, rd, sizeof(rd));
    }
    {   /* 0.0.12.0: ACL packet counters readable while a link is up (counts only, two
         * values, written only when they moved) */
        ULONG tx = (ULONG)Ctx->AclTx, rx = (ULONG)Ctx->AclRx;
        if (Force || tx != Ctx->LogAclTx || rx != Ctx->LogAclRx) {
            Ctx->LogAclTx = tx;
            Ctx->LogAclRx = rx;
            BtReceipt(Ctx->Device, L"AclTx", tx);
            BtReceipt(Ctx->Device, L"AclRx", rx);
        }
    }
    Ctx->LogRuns++;
    if (!Force && h == Ctx->LogHash && (Ctx->LogRuns % 30u) != 0) {
        Ctx->LogSkips++;
        return;
    }
    Ctx->LogHash = h;
    Ctx->LogWrites++;
    BtReceipt(Ctx->Device, L"LogWrites", Ctx->LogWrites);
    BtReceipt(Ctx->Device, L"LogSkips", Ctx->LogSkips);
    BtReceipt(Ctx->Device, L"PolicyRefusalDropped", dropped);
    /* 0.0.12.0: Write_Scan_Enable values the stack asked for (0 none, 1 inquiry scan,
     * 2 page scan, 3 both), admitted or refused; buffer sizes for the ACL path */
    BtReceipt(Ctx->Device, L"ScanEnableReq0", scanEn[0]);
    BtReceipt(Ctx->Device, L"ScanEnableReq1", scanEn[1]);
    BtReceipt(Ctx->Device, L"ScanEnableReq2", scanEn[2]);
    BtReceipt(Ctx->Device, L"ScanEnableReq3", scanEn[3]);
    /* 0.0.14.0: reconnection and LE PHY receipts (counts only, bcmbt_policy diag) */
    for (i = 0; i < sizeof(dg) / sizeof(dg[0]); i++)
        BtReceipt(Ctx->Device, dgName[i], dg[i]);
    if (caps.have_ctl_buf) {
        BtReceipt(Ctx->Device, L"CtlAclLen", caps.ctl_acl_len);
        BtReceipt(Ctx->Device, L"CtlAclPkts", caps.ctl_acl_pkts);
    }
    if (caps.have_le_buf) {
        BtReceipt(Ctx->Device, L"CtlLeAclLen", caps.le_acl_len);
        BtReceipt(Ctx->Device, L"CtlLeAclPkts", caps.le_acl_pkts);
    }
    if (caps.have_host_buf) {
        BtReceipt(Ctx->Device, L"HostAclLen", caps.host_acl_len);
        BtReceipt(Ctx->Device, L"HostAclPkts", caps.host_acl_pkts);
    }
    BtReceipt(Ctx->Device, L"CapsUpdates", caps.updates);
    /* BthMini 18 lead: does the stack read back the address set at setup (same fixed
     * platform address every start)?  Counts only. */
    BtReceipt(Ctx->Device, L"StackBdAddrReads", caps.bdaddr_reads);
    BtReceipt(Ctx->Device, L"StackBdAddrSame", caps.bdaddr_same);
    BtReceipt(Ctx->Device, L"StackBdAddrDiff", caps.bdaddr_diff);
    if (caps.have_commands)
        BtReceiptBin(Ctx->Device, L"CapsLocalCommands", caps.commands, sizeof(caps.commands));
    if (caps.have_features)
        BtReceiptBin(Ctx->Device, L"CapsLocalFeatures", caps.features, sizeof(caps.features));
    if (caps.have_le)
        BtReceiptBin(Ctx->Device, L"CapsLeFeatures", caps.le_features, sizeof(caps.le_features));
    BtReceipt(Ctx->Device, L"CapsExtValid", caps.ext_valid);
    BtReceipt(Ctx->Device, L"CapsExtMaxPage", caps.ext_max_page);
    for (i = 0; i < BCMBT_CAPS_EXT_PAGES; i++) {
        if (!(caps.ext_valid & (1u << i)) ||
            !NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"CapsExtFeatures%u", i)))
            continue;
        BtReceiptBin(Ctx->Device, name, caps.ext[i], sizeof(caps.ext[i]));
    }
    BtReceipt(Ctx->Device, L"PolicyRefusedTotal", snap.refused_total);
    BtReceipt(Ctx->Device, L"PolicyRefusedDistinct", snap.refused_distinct);
    BtReceipt(Ctx->Device, L"PolicyRefusedLast", snap.refused_last);
    for (i = 0; i < BCMBT_LOG_REFUSED; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"PolicyRefused%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, bcmbt_cmdlog_refused_word(&snap, i));
    }
    BtReceipt(Ctx->Device, L"StackCmdCount", snap.seq_n);
    for (i = 0; i < BCMBT_LOG_SEQ; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"StackCmd%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, bcmbt_cmdlog_seq_word(&snap, i));
    }
    BtReceipt(Ctx->Device, L"StackFailTotal", snap.fail_total);
    for (i = 0; i < BCMBT_LOG_FAIL; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"StackFail%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, bcmbt_cmdlog_fail_word(&snap, i));
    }
    /* 0.0.15.0: last 16 commands, disconnection reasons, LE meta subevents, ACL by channel */
    BtReceipt(Ctx->Device, L"StackTailCount", snap.tail_n);
    for (i = 0; i < BCMBT_LOG_TAIL; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"StackTail%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, bcmbt_cmdlog_tail_word(&snap, i));
    }
    BtReceipt(Ctx->Device, L"DiscTotal", snap.disc_total);
    for (i = 0; i < BCMBT_LOG_DISC; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"DiscReason%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, bcmbt_cmdlog_disc_word(&snap, i));
    }
    /* 0.0.16.0: all 16 written, zeros included (no value of an earlier start survives) */
    for (i = 0; i < 16; i++) {
        if (!NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"LeMeta%02u", i)))
            continue;
        BtReceipt(Ctx->Device, name, snap.le_meta[i]);
    }
    for (i = 0; i < 6; i++) {
        if (NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"AclRxCh%u", i)))
            BtReceipt(Ctx->Device, name, snap.acl_rx[i]);
        if (NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"AclTxCh%u", i)))
            BtReceipt(Ctx->Device, name, snap.acl_tx[i]);
    }
    BtReceipt(Ctx->Device, L"AclReadsDone", (ULONG)Ctx->AclReadsDone);
    BtReceipt(Ctx->Device, L"EvReadsDone", (ULONG)Ctx->EvReadsDone);
    /* 0.0.20.0: controller failure events (counts and the last code only) */
    BtReceipt(Ctx->Device, L"EvHwError", snap.hw_error);
    BtReceipt(Ctx->Device, L"EvHwErrorLastCode", snap.hw_error_last);
    BtReceipt(Ctx->Device, L"EvBufOverflow", snap.buf_overflow);
    BtReceipt(Ctx->Device, L"EvBufOverflowLastType", snap.buf_overflow_last);
    /* 0.0.21.0 (EXP2750 soak): failures that are not the tier-4 advertising-cycle pattern
     * (0x200A answered 0x0C); the tier-4 gate is StackFailOther == 0 for any run length */
    BtReceipt(Ctx->Device, L"StackFailOther", snap.fail_other);
    BtReceipt(Ctx->Device, L"StackFailOtherLastOp", snap.fail_other_op);
    BtReceipt(Ctx->Device, L"StackFailOtherLastStat", snap.fail_other_status);
    BtReceipt(Ctx->Device, L"StackFailOtherLastSeq", snap.fail_other_seq);
    /* 0.0.16.0: LE scan / reconnection counts (bcmbt_lescan.h), stack command timing, and
     * which conditional capability receipts are this start's (bit 0 CapsLocalCommands,
     * 1 CapsLocalFeatures, 2 CapsLeFeatures, 3 CtlAcl*, 4 CtlLeAcl*, 5 HostAcl*) */
    for (i = 0; i < BCMBT_LES_WORDS; i++) {
        if (NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"Les%hs", bcmbt_lescan_name(i))))
            BtReceipt(Ctx->Device, name, les[i]);
    }
    /* 0.0.22.0: receive-path timing (bcmbt_timing.h): ACL gaps inside an active stream and
     * late poll ticks, to place a pointer stutter below or above this driver */
    for (i = 0; i < BCMBT_TIMING_WORDS; i++) {
        if (NT_SUCCESS(RtlStringCchPrintfW(name, 24, L"%hs", bcmbt_timing_name(i))))
            BtReceipt(Ctx->Device, name, tmg[i]);
    }
    BtReceipt(Ctx->Device, L"StackFirstCmdMs", tim[0]);
    BtReceipt(Ctx->Device, L"StackLastCmdMs", tim[1]);
    BtReceipt(Ctx->Device, L"ScanOnFirstMs", tim[2]);
    BtReceipt(Ctx->Device, L"CapsValid", (ULONG)(caps.have_commands | caps.have_features << 1 | caps.have_le << 2 |
                                                 caps.have_ctl_buf << 3 | caps.have_le_buf << 4 |
                                                 caps.have_host_buf << 5));
    BtReceipt(Ctx->Device, L"LogGen", Ctx->ReceiptGen);   /* written last */
}

/* PASSIVE: the counters otherwise written only at D0Exit, plus the command log (forced).
 * 0.0.15.0: also callable on a live device through the ReceiptNow trigger. */
static VOID BtWriteCounters(_In_ PBT_DEV ctx)
{
    WDFDEVICE Device = ctx->Device;
    BtReceipt(Device, L"CmdSendFailed", (ULONG)ctx->CmdSendFailed);
    BtReceipt(Device, L"AclRxOversize", (ULONG)ctx->AclRxOversize);
    BtReceipt(Device, L"PollTicks", (ULONG)ctx->Ticks);
    BtReceipt(Device, L"NotReadyWrites", (ULONG)ctx->NotReady);
    BtReceipt(Device, L"RxBackpressure", (ULONG)ctx->Backpressure);
    BtReceipt(Device, L"ReadTooSmall", (ULONG)ctx->ReadTooSmall);
    BtReceipt(Device, L"ReadEventMaxLength", (ULONG)ctx->ReadEvMax);
    BtReceipt(Device, L"ReadAclMaxLength", (ULONG)ctx->ReadAclMax);
    BtReceipt(Device, L"RadioPolicy", (ULONG)ctx->Policy.mode);
    BtReceipt(Device, L"PassiveScanAllowed", ctx->Policy.passive_scan_allowed);
    BtReceipt(Device, L"PolicyRefused", ctx->Policy.refused);
    BtReceipt(Device, L"PolicyFirstRefusedOpcode", ctx->FirstRefusedOpcode);
    BtWriteCmdLog(ctx, TRUE);
    BtReceipt(Device, L"CmdTx", (ULONG)ctx->CmdTx);
    BtReceipt(Device, L"AclTx", (ULONG)ctx->AclTx);
    BtReceipt(Device, L"EventsRx", (ULONG)ctx->EvRx);
    BtReceipt(Device, L"AclRx", (ULONG)ctx->AclRx);
    BtReceipt(Device, L"BadEntries", (ULONG)ctx->Bad);
    BtReceipt(Device, L"TxRingFull", (ULONG)ctx->TxFull);
    BtReceipt(Device, L"CountersGen", ctx->ReceiptGen);   /* 0.0.16.0: written last */
}

/* ~2 s work item: change-detected log receipts; a new value of Parameters\ReceiptNow
 * (bench: reg add ... /v ReceiptNow /d <n>) writes every counter now, without a device
 * stop, and is echoed as ReceiptNowSeen. */
static VOID BtLogWork(_In_ WDFWORKITEM Item)
{
    PBT_DEV ctx = BtGet(WdfWorkItemGetParentObject(Item));
    ULONG now = 0;
    if (BtParamUlong(ctx->Device, L"ReceiptNow", &now) && now != 0 && now != ctx->ReceiptNowSeen) {
        ctx->ReceiptNowSeen = now;
        BtWriteCounters(ctx);
        BtReceipt(ctx->Device, L"ReceiptNowSeen", now);
        return;
    }
    BtWriteCmdLog(ctx, FALSE);
}

/* IRP_MJ_SHUTDOWN (B4).  Runs before the registry is shut down.  Records that the
 * notification was seen for this live period (ShutdownSeq); with ClearAtShutdown = 1 it
 * first stops the chip (host off, bus master off, FLR - the same as D0Exit to D3Final, so
 * the chip does nothing after this point) and then ends the live period here, because the
 * later D0Exit write may not reach the disk.  Completed here: nothing below needs it. */
_Use_decl_annotations_
static NTSTATUS BtWdmShutdown(WDFDEVICE Device, PIRP Irp)
{
    PBT_DEV ctx = BtGet(Device);
    WdfWaitLockAcquire(ctx->StartLock, NULL);   /* c2: after an in-flight start, never during it */
    ctx->ShutdownSeen = TRUE;
    if (ctx->ClearAtShutdown == 1 && ctx->StartBoot.started && ctx->StartSt.live)
        BtDeviceStop(ctx);
    (VOID)BtStartPoint(ctx, BCMBT_PT_SHUTDOWN);
    WdfWaitLockRelease(ctx->StartLock);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS BtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE Target)
{
    PBT_DEV ctx = BtGet(Device);
    WdfWaitLockAcquire(ctx->StartLock, NULL);   /* c2: the stop and the exit write as one step */
    if (ctx->TimerOn) {
        WdfTimerStop(ctx->Timer, TRUE);
        ctx->TimerOn = FALSE;
    }
    if (Target == WdfPowerDeviceD3Final) {
        BtDeviceStop(ctx);       /* still in D0: BME off and FLR before pci.sys powers down */
    } else {
        BtHostStop(ctx);
        if (ctx->Booted)
            BtWr(ctx, 0, BCMBT_BAR0_SLEEP_CONTROL, BCMBT_SLEEP_QUIESCE);
    }
    /* 0.0.18.0 (cross-review B3): only a D0Exit that ends the boot's live period is the
     * orderly exit - device removal/stop/restart (D3Final) or system shutdown/restart.
     * Sleep, hibernate and radio off change nothing: the boot is not over (a crash later
     * in it is counted at the next boot).
     * 0.0.19.0 (cross-review N1): written only AFTER the chip stop above, so a stop that
     * stalls (EXP2579 class) leaves StartLive set and is counted at the next boot. */
    {
        POWER_ACTION a = WdfDeviceGetSystemPowerAction(Device);
        if (Target == WdfPowerDeviceD3Final || a == PowerActionShutdown || a == PowerActionShutdownReset ||
            a == PowerActionShutdownOff)
            (VOID)BtStartPoint(ctx, BCMBT_PT_EXIT);
    }
    WdfWaitLockRelease(ctx->StartLock);
    /* 0.0.11.0: no request is pending across a power transition; credit back to post-setup */
    WdfSpinLockAcquire(ctx->Lock);
    bcmbt_policy_power_reset(&ctx->Policy);
    WdfSpinLockRelease(ctx->Lock);
    BtWriteCounters(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS BtSelfIoInit(_In_ WDFDEVICE Device)
{
    PBT_DEV ctx = BtGet(Device);
    NTSTATUS st;
    if (ctx->Stage < 6 || ctx->Failed || !ctx->RingsOpen)
        return STATUS_SUCCESS;
    BtReached(ctx, BTS_CHILD);
    ctx->StackT0 = KeQueryInterruptTime();   /* the stack's command timing starts here */
    st = BtCreateChild(ctx);
    BtReceipt(Device, L"ChildStatus", (ULONG)st);
    if (NT_SUCCESS(st))
        BtReached(ctx, BTS_RUNNING);
    else
        BtFail(ctx, BTS_CHILD, st);
    return STATUS_SUCCESS;
}

static NTSTATUS BtAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    PBT_DEV ctx;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = BtPrepare;
    pnp.EvtDeviceReleaseHardware = BtRelease;
    pnp.EvtDeviceD0Entry = BtD0Entry;
    pnp.EvtDeviceD0Exit = BtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit = BtSelfIoInit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    /* 0.0.18.0 (B4): IRP_MJ_SHUTDOWN, delivered only after IoRegisterShutdownNotification,
     * which happens only for a persistent start */
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, BtWdmShutdown, IRP_MJ_SHUTDOWN, NULL, 0);
    if (!NT_SUCCESS(st))
        return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, BT_DEV);
    st = WdfDeviceCreate(&Init, &attr, &dev);
    if (!NT_SUCCESS(st))
        return st;
    ctx = BtGet(dev);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = dev;
    if (!BtParamUlong(dev, L"Stage", &ctx->Stage) || ctx->Stage == 0 || ctx->Stage > 6)
        ctx->Stage = 1;
    if (!BtParamUlong(dev, L"PollMs", &ctx->PollMs) || ctx->PollMs == 0 || ctx->PollMs > 100)
        ctx->PollMs = 2;
    if (!BtParamUlong(dev, L"FlrMode", &ctx->FlrMode) || ctx->FlrMode > 1)
        ctx->FlrMode = 1;
    if (!BtParamUlong(dev, L"BootPoll", &ctx->BootPoll) || ctx->BootPoll > 1)
        ctx->BootPoll = 0;
    {   /* radio off by default: RadioPolicy 1 receive-only, 2 discovery, 3 pairing, 0 open;
         * a missing or unknown value is receive-only (bcmbt_policy_mode_from_reg) */
        ULONG rp = 1, ps = 0;
        if (!BtParamUlong(dev, L"RadioPolicy", &rp))
            rp = 1;
        /* B6a: passive LE scan only with the user's yes staged */
        if (!BtParamUlong(dev, L"PassiveScanAllowed", &ps) || ps != 1)
            ps = 0;
        bcmbt_policy_init(&ctx->Policy, bcmbt_policy_mode_from_reg(rp), (int)ps);
    }
    /* 0.0.20.0: default 1 - on this platform the D0Exit registry write at system shutdown is
     * lost (EXP2712) and the shutdown-notification write is kept (EXP2714).  An explicit 0
     * selects the D0Exit clear; any other value is the default.  Persistent mode only. */
    if (!BtParamUlong(dev, L"ClearAtShutdown", &ctx->ClearAtShutdown) || ctx->ClearAtShutdown != 0)
        ctx->ClearAtShutdown = 1;
    BtReceipt(dev, L"ClearAtShutdownUsed", ctx->ClearAtShutdown);

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    st = WdfSpinLockCreate(&attr, &ctx->Lock);
    if (!NT_SUCCESS(st))
        return st;
    st = WdfWaitLockCreate(&attr, &ctx->StartLock);   /* 0.0.23.0 (c2) */
    if (!NT_SUCCESS(st))
        return st;
    {   /* FIFOs live as long as the device (WDF memory parented to it) */
        WDFMEMORY m;
        WDF_OBJECT_ATTRIBUTES_INIT(&attr);
        attr.ParentObject = dev;
        st = WdfMemoryCreate(&attr, NonPagedPoolNx, BT_TAG, sizeof(BT_FIFO), &m, (PVOID *)&ctx->EvFifo);
        if (!NT_SUCCESS(st))
            return st;
        st = WdfMemoryCreate(&attr, NonPagedPoolNx, BT_TAG, sizeof(BT_FIFO), &m, (PVOID *)&ctx->AclFifo);
        if (!NT_SUCCESS(st))
            return st;
        RtlZeroMemory(ctx->EvFifo, sizeof(BT_FIFO));
        RtlZeroMemory(ctx->AclFifo, sizeof(BT_FIFO));
    }

    {
        WDF_WORKITEM_CONFIG wc;
        WDF_WORKITEM_CONFIG_INIT(&wc, BtLogWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&attr);
        attr.ParentObject = dev;
        st = WdfWorkItemCreate(&wc, &attr, &ctx->LogWork);
        if (!NT_SUCCESS(st))
            return st;
    }
    bcmbt_cmdlog_init(&ctx->CmdLog);
    bcmbt_caps_init(&ctx->Caps);
    /* salt of the in-memory address hashes: per instance, never written */
    bcmbt_lescan_init(&ctx->LeScan, (uint32_t)KeQueryInterruptTime() ^ (uint32_t)(ULONG_PTR)ctx);
    bcmbt_timing_init(&ctx->Timing);
    ctx->StackFirstCmdMs = ctx->StackLastCmdMs = ctx->ScanOnFirstMs = MAXULONG;
    ctx->StackT0 = KeQueryInterruptTime();
    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, BtTick, ctx->PollMs);
    tc.UseHighResolutionTimer = WdfTrue;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    st = WdfTimerCreate(&tc, &attr, &ctx->Timer);
    if (!NT_SUCCESS(st))
        return st;

    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = BtBthxIoctl;
    qc.EvtIoInternalDeviceControl = BtBthxIoctl;
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &ctx->BthxQ);
    if (!NT_SUCCESS(st))
        return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.EvtIoCanceledOnQueue = BtReadCanceled;
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &ctx->EventQ);
    if (NT_SUCCESS(st))
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &ctx->AclQ);
    return st;
}

static VOID BtUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, BtAdd);
    cfg.EvtDriverUnload = BtUnload;
    cfg.DriverPoolTag = BT_TAG;
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
