/*
 * AppleIsp: AVStream (KS) minidriver for the J313 FaceTime HD camera.
 * Offline skeleton; never built or run on hardware (see ../README.md).
 *
 * Stage gate (compile time, AISP_STAGE):
 *   0  enumerate, validate ACPI resources and boot values, touch no MMIO
 *   1  + power the ISP, boot its firmware in StartDevice, start the command
 *        processor, detect the sensor (CONFIG_GET, CH_INFO_GET = 0x248),
 *        suspend and power down again (no sensor channel, no frames)
 *   2  + one NV12 1280x720@30 capture pin streaming through AVStream
 */
#ifndef APPLEISP_H
#define APPLEISP_H

#include <ntddk.h>
#include <windef.h>
#include <ks.h>
#include <ksmedia.h>

#include "apple_isp.h"
#include "apple_isp_acpi.generated.h"

#ifndef AISP_STAGE
#define AISP_STAGE 0
#endif

#define AISP_POOL_TAG 'pIsA'
#define AISP_WIDTH 1280u
#define AISP_HEIGHT 720u
#define AISP_FPS 30u
#define AISP_FRAME_BYTES (AISP_WIDTH * AISP_HEIGHT * 3u / 2u)
#define AISP_RING_FRAMES 4u /* NV12 buffers owned by the driver (Asahi allows up to 16) */
#define AISP_SETFILE_PATH L"\\SystemRoot\\System32\\drivers\\AppleIsp\\isp_1820_01XX.dat"

typedef struct _AISP_DMA_REGION {
    UINT64 Iova, Size;
    PVOID Va;           /* NULL for firmware segments (not Windows memory) */
    PVOID AllocBase;    /* MmFreeContiguousMemory target */
} AISP_DMA_REGION;

#define AISP_MAX_REGIONS 64u
#define AISP_MAX_L2 8u /* 8 * 32 MiB = 256 MiB of IOVA, enough for stage 2 */

typedef struct _AISP_DEVICE {
    PKSDEVICE KsDevice;
    PDEVICE_OBJECT Pdo;

    /* ACPI resources in _CRS order (config/j313-isp.json). */
    PHYSICAL_ADDRESS WindowPa[AISP_ACPI_WINDOW_COUNT];
    SIZE_T WindowSize[AISP_ACPI_WINDOW_COUNT];
    volatile UCHAR *WindowVa[AISP_ACPI_WINDOW_COUNT];
    ULONG InterruptCount;
    CM_PARTIAL_RESOURCE_DESCRIPTOR Interrupt[2];
    PKINTERRUPT IspInterrupt;
    KDPC Dpc;

    /* Boot values patched by Mu. */
    struct aisp_segment Segment[2];
    enum aisp_os_fw OsFirmware;
    UINT64 HeapTop;

    /* DART: one L1 table shared by the three instances, L2 on demand. */
    PVOID L1Va;
    UINT64 L1Pa;
    PVOID L2Va[AISP_MAX_L2];
    UINT64 L2Pa[AISP_MAX_L2];
    AISP_DMA_REGION Region[AISP_MAX_REGIONS];
    ULONG RegionCount;
    struct aisp_iova_alloc Dyn;

    struct aisp_ops Ops;
    struct aisp_boot Boot;
    FAST_MUTEX CommandLock;

    /* Stream (stage 2). */
    KSPIN_LOCK StreamLock;
    enum aisp_stream_state Stream;
    PKSPIN Pin;
    struct { UINT64 Iova; PUCHAR Va; BOOLEAN Submitted; } Meta[AISP_MAX_BUFFERS], Frame[AISP_RING_FRAMES];
    UINT64 DataIova;          /* setfile surface (ISP_FIRMWARE_DATA_SIZE) */
    PUCHAR DataVa;
    UINT32 SetfileSize;       /* 0: no calibration loaded */
    struct aisp_ch_info Sensor;
    PIO_WORKITEM ServiceWork; /* PASSIVE: SHAREDMALLOC + buffer resubmission */
    LONG ServiceQueued;
    PUCHAR Staging[2];        /* NV12 copies taken before the buffer is returned */
    LONG StagingWrite;
    LONG ReadyFrame;          /* staging index of the newest frame, -1 none */
    ULONG FirmwareBoots;      /* telemetry: Asahi boots per stream */
    ULONG FramesDelivered, FramesDropped;
} AISP_DEVICE, *PAISP_DEVICE;

/* driver.c */
extern const KSDEVICE_DESCRIPTOR AispDeviceDescriptor;
NTSTATUS AispReadBootValues(PAISP_DEVICE Dev);

/* hw.c */
NTSTATUS AispHwMapWindows(PAISP_DEVICE Dev);
VOID AispHwUnmapWindows(PAISP_DEVICE Dev);
VOID AispHwInitOps(PAISP_DEVICE Dev);
NTSTATUS AispHwPowerUpAndBoot(PAISP_DEVICE Dev);
VOID AispHwShutdown(PAISP_DEVICE Dev);
NTSTATUS AispHwSendCommand(PAISP_DEVICE Dev, struct aisp_cmd *Cmd);
NTSTATUS AispHwStartStream(PAISP_DEVICE Dev);
VOID AispHwStopStream(PAISP_DEVICE Dev);
NTSTATUS AispHwDetect(PAISP_DEVICE Dev);
VOID AispHwServiceRings(PAISP_DEVICE Dev);
IO_WORKITEM_ROUTINE AispServiceWork;
KSERVICE_ROUTINE AispIsr;
KDEFERRED_ROUTINE AispDpc;

/* pin.c */
extern const KSFILTER_DESCRIPTOR AispFilterDescriptor;
BOOLEAN AispCopyReadyFrame(PAISP_DEVICE Dev, PUCHAR Dst, ULONG DstSize);

#endif
