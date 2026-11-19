/*
 * AppleIsp: AVStream (KS) minidriver for the Apple ISP built-in camera.
 * Offline skeleton; never built or run on hardware (see ../README.md).
 *
 * Portability: the driver compiles in no SoC or machine values.  It reads
 * the machine contract (ACPI ICFG + _CRS), looks up the SoC table by the
 * contract's SoC id, and the sensor table by the sensor id the firmware
 * reports.  Formats are built from the sensor's presets at StartDevice.
 *
 * Stage gate (compile time, AISP_STAGE):
 *   0  enumerate, validate the machine contract and resources, no MMIO
 *   1  + power the ISP, boot its firmware in StartDevice, start the command
 *        processor, detect the sensor (CONFIG_GET, CH_INFO_GET) and require a
 *        sensor table entry, suspend and power down (no sensor channel)
 *   2  + one capture pin with an NV12 range per sensor preset
 *
 * AISP_IRQ = 1 (stage 1 only; stage 2 always has it): connect the ISP and
 * ISP-DART interrupt lines before detection (S1b, STAGE2-PLAN.md section 3).
 * The ISR serves DART faults and acknowledges/counts mailbox interrupts; in
 * stage 1 it queues no DPC, so command replies are still taken by polling.
 */
#ifndef APPLEISP_H
#define APPLEISP_H

#include <ntddk.h>
#include <windef.h>
#include <ks.h>
#include <ksmedia.h>

#include "apple_isp.h"
#include "apple_isp_diag.h"

#ifndef AISP_STAGE
#define AISP_STAGE 0
#endif

/* AISP_DIAG = 1: receipts-only boot-failure diagnostics (CAM-E2 follow-up,
 * docs/drivers/webcam/E2-ANALYSIS.md).  At the failing boot step, before the
 * ASC is halted, the driver additionally READS the core registers
 * (aisp_diag_snapshot), the ISP DARTs' error/translation registers, the ISP
 * DART address filter (DAPF) and the two parent power states, and writes them
 * to the receipt.  No write is added and no step changes.
 *
 * The DAPF and parent power-state pages are outside _CRS: a diagnostic-only,
 * read-only exception, mapped for the snapshot and unmapped again.  Their
 * addresses come from the SoC table aisp_diag_tables.c. */
#ifndef AISP_DIAG
#define AISP_DIAG 0
#endif
#ifndef AISP_IRQ
#define AISP_IRQ 0
#endif
#define AISP_CONNECT_IRQ (AISP_STAGE >= 2 || (AISP_STAGE >= 1 && AISP_IRQ))
/* AISP_NO_CH_START = 1 (stage 2, S2a, STAGE2-PLAN.md section 4): a pin start
 * runs the session start, the capture plan and the metadata buffers, holds
 * the CONFIGURED channel for AISP_S2A_HOLD_MS while firmware requests are
 * served, then fails the start and tears down (CH_STOP + BUFFER_RETURN as
 * Asahi apple_isp_detect_camera, SUSPEND, power down).  CH_START is never
 * built, so the sensor channel never starts and no frame can exist. */
#ifndef AISP_NO_CH_START
#define AISP_NO_CH_START 0
#endif
#define AISP_S2A_HOLD_MS 2000u
/* EXP2800 process fix: the firmware boots at device start only after the
 * bench armed it (Device Parameters AispArm = 1, consumed by that start).  A
 * camera package left installed across a reboot then starts inert. */
#ifndef AISP_ARM_GATE
#define AISP_ARM_GATE 1
#endif
/* Receipt AispSetfileState (privacy review P7): the stream is uncalibrated in
 * every state except LOADED. */
#define AISP_SETFILE_ABSENT    0u
#define AISP_SETFILE_LOADED    1u
#define AISP_SETFILE_MALFORMED 2u /* present but refused by aisp_setfile_check */
#define AISP_SETFILE_READ_ERR  3u
#if AISP_DIAG
#define AISP_DIAG_DAPF_SLOTS 2u                /* entries 0 (fw __TEXT) and 1 (remap window) */
#define AISP_DIAG_DAPF_WORDS 6u                /* +0x00 r0, +0x04 r4, +0x08/0x0c start, +0x10/0x14 end */
#define AISP_DIAG_DARTS 3u
#endif

/* First bring-up exposes one format: the sensor preset with the largest
 * output (aisp_formats_select).  0 offers every sensor preset. */
#ifndef AISP_FIXED_FORMAT
#define AISP_FIXED_FORMAT 1
#endif

#define AISP_POOL_TAG 'pIsA'
#define AISP_FPS 30u
#define AISP_RING_FRAMES 4u /* NV12 buffers owned by the driver (Asahi allows up to 16) */
#define AISP_MAX_WINDOWS 16u
#define AISP_MAX_PRESETS 16u
#define AISP_SETFILE_DIR L"\\SystemRoot\\System32\\drivers\\AppleIsp\\"

typedef struct _AISP_DMA_REGION {
    UINT64 Iova, Size;
    PVOID Va;           /* NULL for firmware segments (not Windows memory) */
    PVOID AllocBase;    /* MmFreeContiguousMemory target */
} AISP_DMA_REGION;

#define AISP_MAX_REGIONS 64u
#define AISP_MAX_L2 8u /* 8 * 32 MiB = 256 MiB of IOVA */

/* Large per-boot tables, kept off the 24 KiB kernel stack (cross-review F2;
 * AppleIsp.ruleset makes any frame above 4 KiB a build error).  Every user
 * runs under StateLock, which serializes start/stop/power, and the members
 * do not overlap in time: PowerUpAndBoot (BootPlan, Dapf) is called inside
 * StartStream (StreamPlan, StreamStart). */
typedef struct _AISP_SCRATCH {
    struct aisp_cmd BootPlan[AISP_PLAN_MAX];
    struct aisp_cmd StreamPlan[AISP_PLAN_MAX];
    struct aisp_cmd StreamStart;
    struct aisp_dapf_write Dapf[AISP_IDAP_CAPACITY * AISP_DAPF_WRITES_PER_ENTRY];
} AISP_SCRATCH;

typedef struct _AISP_DEVICE {
    PKSDEVICE KsDevice;
    PDEVICE_OBJECT Pdo;

    /* Machine contract (ACPI ICFG) and the tables it selects. */
    struct aisp_machine Machine;
    const struct aisp_soc *Soc;
    const struct aisp_sensor *SensorTable; /* after detection */
    struct aisp_ch_info Sensor;
    UINT64 HeapTop;

    /* _CRS memory windows in role order: coproc, dart x Soc->dart_count,
     * power-states, further register pages. */
    ULONG WindowCount;
    PHYSICAL_ADDRESS WindowPa[AISP_MAX_WINDOWS];
    SIZE_T WindowSize[AISP_MAX_WINDOWS];
    volatile UCHAR *WindowVa[AISP_MAX_WINDOWS];
    ULONG InterruptCount;
    CM_PARTIAL_RESOURCE_DESCRIPTOR Interrupt[2];
    PKINTERRUPT IspInterrupt;
    KDPC Dpc;

    /* DART: one L1 table shared by all instances, L2 on demand. */
    PVOID L1Va;
    UINT64 L1Pa;
    PVOID L2Va[AISP_MAX_L2];
    UINT64 L2Pa[AISP_MAX_L2];
    AISP_DMA_REGION Region[AISP_MAX_REGIONS];
    ULONG RegionCount;
    struct aisp_iova_alloc Dyn;

    struct aisp_ops Ops;
    struct aisp_boot Boot;
    AISP_SCRATCH *Scratch;    /* AispAdd .. context free; StateLock */
    FAST_MUTEX CommandLock;

    /* Formats (stage 2), built from the sensor table. */
    KS_DATARANGE_VIDEO *Ranges;
    PKSDATARANGE RangePtr[AISP_MAX_PRESETS];
    const struct aisp_preset *RangePreset[AISP_MAX_PRESETS]; /* preset behind each range */
    ULONG RangeCount;
    KSPIN_DESCRIPTOR_EX PinDesc;
    KSFILTER_DESCRIPTOR FilterDesc;
    KSALLOCATOR_FRAMING_EX Framing;
    PKSFILTERFACTORY Factory;

    /* Stream (stage 2). */
    KSPIN_LOCK StreamLock;
    enum aisp_stream_state Stream;
    BOOLEAN ClientAcquired;   /* a KS client holds the pin at ACQUIRE or above (privacy gate) */
    PKSPIN Pin;
    const struct aisp_preset *Preset; /* chosen by SetDataFormat */
    ULONG FrameBytes, LumaBytes;
    struct { UINT64 Iova; PUCHAR Va; BOOLEAN Submitted; } Meta[AISP_MAX_BUFFERS], Frame[AISP_RING_FRAMES];
    UINT64 DataIova;          /* setfile surface (ISP_FIRMWARE_DATA_SIZE) */
    PUCHAR DataVa;
    UINT32 SetfileSize;       /* 0: no calibration loaded */
    PIO_WORKITEM ServiceWork; /* PASSIVE: SHAREDMALLOC + buffer resubmission */
    struct aisp_svc Svc;      /* core service/teardown model: ring+map token, work item, phase */
    KSPIN_LOCK SvcLock;       /* guards Svc; every aisp_svc_* call is made under it */
    BOOLEAN SvcFaulted;       /* receipt: a ring request stayed unserved after the retries */
    volatile LONG Halting;    /* mirror of "not RUN" for the ISR (no lock at DIRQL): acks only */
    KMUTEX StateLock;         /* serializes start/stop/power/PnP paths (PASSIVE) */
    PIO_WORKITEM ResumeWork;  /* D0 restart off the power IRP (second review R2) */
    LONG ResumeOutstanding;
    PIO_WORKITEM FaultWork;   /* DART fault -> teardown at PASSIVE (privacy review P3) */
    LONG FaultOutstanding;
    volatile LONG DeviceFault; /* sticky "fault seen" (core device_fault): set by the ISR, cleared only by a new acquisition */
    ULONG StreamGen;          /* core gen: incremented by every acquisition (StreamLock) */
    ULONG FaultGen;           /* generation the queued fault work belongs to (round 3 G2) */
    ULONG DartInvalTimeouts;  /* receipt: DART invalidations not confirmed */
    /* EXP2800 storm guard: the ISR counts unproductive invocations (core
     * aisp_storm); a trip queues a DPC on another processor, which queues
     * StormWork, which disconnects the interrupt (Windows then masks the line). */
    struct aisp_storm Storm;
    KDPC StormDpc[2];         /* targeted at processors 0 and 1: queue the one not running the ISR */
    PIO_WORKITEM StormWork;
    LONG StormOutstanding;
    ULONG IrqStorms;          /* receipt: guard trips (line disconnected) */
    ULONG DartStatusAtStart;  /* receipt: DART instances that held status bits at start (cleared) */
    ULONG Armed;              /* receipt: this start consumed the one-shot arm */
    ULONG DmaLeakedRegions;   /* receipt: regions zeroed but kept (invalidation unconfirmed) */
    ULONG FaultTeardowns;     /* receipt */
    struct aisp_session_ops SsOps; /* core sequencer callbacks (hw.c SsOps) */
    NTSTATUS SsStatus;        /* status of the step that failed in the last sequence */
    ULONG SetfileState;       /* receipt: AISP_SETFILE_* */
    BOOLEAN InD0;             /* StateLock: last SetPower target was D0 */
    ULONG QuiesceTimeouts;    /* receipt */
    PUCHAR Staging[2];        /* frame copies taken before the buffer is returned */
    ULONG StagingBytes;
    LONG StagingWrite;
    LONG ReadyFrame;          /* staging index of the newest frame, -1 none */
    ULONG FirmwareBoots;      /* telemetry: Asahi boots per stream */
    ULONG FramesDelivered, FramesDropped;

    /* Receipt (Device Parameters, written at PASSIVE_LEVEL): what the last
     * start/stream reached, for the hardware run sheets. */
    LONG IspIrqs;
    LONG SmMallocs, SmFrees;       /* receipt: SHAREDMALLOC requests served */
    ULONG S2aHeld;                 /* receipt: configured-and-held passes (AISP_NO_CH_START) */
    /* DART fault line (U10, core aisp_dart_service_errors).  RegsLive gates
     * every register access of the ISR's DART part: TRUE only between "D0 and
     * windows mapped" and the next power-down/unmap, which clears it and then
     * synchronises with the ISR before the power or the mapping goes. */
    volatile LONG RegsLive;
    volatile LONG DartFaulted;     /* set at DIRQL; the stream path refuses to continue */
    LONG DartFaults;               /* receipt: instances found latched by the ISR */
    struct aisp_dart_fault DartFault; /* receipt: the first fault of the device lifetime */
    NTSTATUS IrqConnectStatus;     /* receipt: IoConnectInterruptEx result, 0 if never tried */
    ULONG LastCmdOpcode;      /* last command that timed out or was refused, 0 none */
    NTSTATUS LastCmdStatus;
    struct aisp_config_info Config;

    /* ISP DART address filter (DAPF.md option A): this boot's entries (IDAP),
     * programmed after every power-up, before the DART and the ASC. */
    struct aisp_dapf Dapf;
    ULONG DapfError;          /* receipt: decode rc / status; 0x200 - rc for the ICFG cross-check;
                               * 0x100 + first slot whose read-back differs */
    ULONG DapfProgrammed;     /* receipt: boots that programmed and verified the filter */
    ULONG DapfReadback[AISP_IDAP_CAPACITY][6]; /* receipt: every slot after programming: r0, r4,
                                                * start lo/hi, end lo/hi (cross-review F1) */
    ULONG ParentPowerRefusals; /* receipt: power-ups refused because ps_isp_sys was off (F3) */
#define AISP_DART_ERR_SLOTS 3u
    ULONG DartErrorAtInit[AISP_DART_ERR_SLOTS][3]; /* receipt: ERROR, ADDR_LO, ADDR_HI before the clear */
#if AISP_DIAG
    struct aisp_diag Diag;    /* core snapshot at the failing boot step */
    ULONG64 DiagBootStart;    /* KeQueryInterruptTime at the boot start (100 ns) */
    ULONG DiagElapsedUs;      /* boot start -> snapshot */
    ULONG DiagDart[AISP_DIAG_DARTS][5]; /* ERROR, ADDR_LO, ADDR_HI, TCR(sid), TTBR0(sid) */
    ULONG DiagDapfMapped;     /* 1 = the DAPF page was mapped and read */
    ULONG DiagDapf[AISP_DIAG_DAPF_SLOTS * AISP_DIAG_DAPF_WORDS];
    ULONG DiagPmgrMapped;
    ULONG DiagPsIspSys, DiagPsRmx;
#endif
} AISP_DEVICE, *PAISP_DEVICE;

/* StateLock: start/stop/power/PnP paths run one at a time (PASSIVE; a KMUTEX
 * keeps the IRQL at PASSIVE for ZwReadFile and KeFlushQueuedDpcs). */
static __inline VOID AispStateLock(PAISP_DEVICE Dev)
{
    (void)KeWaitForSingleObject(&Dev->StateLock, Executive, KernelMode, FALSE, NULL);
}
static __inline VOID AispStateUnlock(PAISP_DEVICE Dev)
{
    (void)KeReleaseMutex(&Dev->StateLock, FALSE);
}

/* driver.c */
extern const KSDEVICE_DESCRIPTOR AispDeviceDescriptor;
VOID AispWriteReceipt(PAISP_DEVICE Dev, PCWSTR Step, NTSTATUS Status);

/* hw.c */
NTSTATUS AispHwCheckWindows(PAISP_DEVICE Dev);
NTSTATUS AispHwMapWindows(PAISP_DEVICE Dev);
VOID AispHwUnmapWindows(PAISP_DEVICE Dev);
VOID AispHwInitOps(PAISP_DEVICE Dev);
NTSTATUS AispHwPowerUpAndBoot(PAISP_DEVICE Dev);
/* PASSIVE.  STATUS_SUCCESS when Mu's PSTA reports ps_isp_sys active.  A
 * synchronous ACPI IRP: never call it with CommandLock (FAST_MUTEX) held or
 * at APC_LEVEL, where the completing special APC is blocked (re-check (a)). */
NTSTATUS AispParentPowered(PAISP_DEVICE Dev);
VOID AispHwShutdown(PAISP_DEVICE Dev);
VOID AispHwSetRegsLive(PAISP_DEVICE Dev, BOOLEAN Live);
BOOLEAN AispHwResumeShouldRestart(PAISP_DEVICE Dev); /* StateLock held; core aisp_policy_resume_restart */
BOOLEAN AispHwFaultWorkApplies(PAISP_DEVICE Dev);    /* StateLock held; core aisp_policy_fault_work */
VOID AispHwAcquire(PAISP_DEVICE Dev);                /* StateLock held; core aisp_policy_acquire */
IO_WORKITEM_ROUTINE AispFaultWork;
IO_WORKITEM_ROUTINE AispStormWork;
KDEFERRED_ROUTINE AispStormDpc;
VOID AispHwQuiesceDart(PAISP_DEVICE Dev);
NTSTATUS AispHwSendCommand(PAISP_DEVICE Dev, struct aisp_cmd *Cmd);
NTSTATUS AispHwStartStream(PAISP_DEVICE Dev);
VOID AispHwStopStream(PAISP_DEVICE Dev);
NTSTATUS AispHwDetect(PAISP_DEVICE Dev);
VOID AispHwServiceRings(PAISP_DEVICE Dev);
IO_WORKITEM_ROUTINE AispServiceWork;
KSERVICE_ROUTINE AispIsr;
KDEFERRED_ROUTINE AispDpc;

/* pin.c */
NTSTATUS AispCreateFilter(PAISP_DEVICE Dev);
VOID AispFreeFilter(PAISP_DEVICE Dev);
BOOLEAN AispCopyReadyFrame(PAISP_DEVICE Dev, PUCHAR Dst, ULONG DstSize);

#endif
