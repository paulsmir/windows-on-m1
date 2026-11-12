/*
 * AppleAudio (J313) - KMDF + ACX audio driver, stage 1: headphone render.
 *
 * Ownership (DESIGN.md section 3): this driver owns the MCA frontend cluster 0
 * and backend port 2, NCO channel 0, ADMAC channel 0 and the I2C3 controller
 * (CS42L83 @0x48 and, later, the right amp @0x34).  It never touches PMGR,
 * DART, GPIO or MCA ports 0/1: m1n1 powers the domains, programs the clock
 * muxes, holds the speaker SDZ line low and owns the SIO DART.
 */
#pragma once

#define AA_KERNEL_MODE 1
#include <ntddk.h>
#include <wdf.h>
#include <acx.h>

#include "apple_audio_hw.h"
#include "apple_audio_codecs.h"
#include "j313_audio.generated.h"

#define AA_POOL_TAG 'oduA'

/* Resource order fixed by tools/generate_j313_audio_contract.py. */
enum aa_mem_index {
    AA_MEM_MCA_CLUSTER = 0,
    AA_MEM_MCA_SWITCH = 1,
    AA_MEM_ADMAC = 2,
    AA_MEM_NCO = 3,
    AA_MEM_I2C3 = 4,
    AA_MEM_COUNT = 5
};

enum aa_irq_index {
    AA_IRQ_ADMAC = 0,
    AA_IRQ_I2C3 = 1,
    AA_IRQ_COUNT = 2
};

typedef struct _AA_MMIO {
    PHYSICAL_ADDRESS Physical;
    SIZE_T Length;
    volatile UCHAR *Virtual;
} AA_MMIO;

/* One RT packet buffer pair handed to ACX (ping-pong). */
#define AA_RT_PACKETS 2u
#define AA_PERIOD_FRAMES 480u /* 10 ms at 48 kHz */
#define AA_FRAME_BYTES 8u     /* 2 x 32-bit container */

typedef struct _AA_RT_BUFFER {
    PVOID Va;
    PHYSICAL_ADDRESS Pa;
    PMDL Mdl;
    SIZE_T Bytes;
    ULONGLONG Iova;   /* SIO DART address returned by the m1n1 broker */
    BOOLEAN Mapped;
} AA_RT_BUFFER;

typedef struct _AA_DEVICE_CONTEXT {
    WDFDEVICE Device;
    AA_MMIO Mem[AA_MEM_COUNT];
    WDFINTERRUPT Interrupt[AA_IRQ_COUNT];
    BOOLEAN ResourcesValid;

    /* Codec state. */
    WDFWAITLOCK I2cLock;
    UCHAR CodecPage;          /* last page written, 0xff = unknown */
    BOOLEAN CodecPresent;
    BOOLEAN JackInserted;
    WDFTIMER JackTimer;
    ACXJACK Jack;
    ACXCIRCUIT RenderCircuit;
    ACXVOLUME Volume;
    ACXMUTE Mute;
    LONG VolumeDbX100;        /* user volume (centi-dB, <= 0) */
    BOOLEAN Muted;

    /* Stream state (one render stream at a time). */
    WDFSPINLOCK StreamLock;
    BOOLEAN StreamPrepared;
    BOOLEAN StreamRunning;
    ULONG SampleRate;
    AA_RT_BUFFER Packets[AA_RT_PACKETS];
    ULONG CompletedPackets;
    ULONGLONG LastCompletionQpc;
    const struct cs42l83_pll_row *PllRow;
    ACXSTREAM Stream;
} AA_DEVICE_CONTEXT, *PAA_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_DEVICE_CONTEXT, AaGetDeviceContext)

/* driver.c */
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AaEvtDeviceAdd;

/* device.c */
EVT_WDF_DEVICE_PREPARE_HARDWARE AaEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AaEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AaEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AaEvtD0Exit;

/* hw_exec.c */
NTSTATUS AaRunPlan(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_plan *Plan);
NTSTATUS AaCodecRead(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _Out_ PUCHAR Value);
NTSTATUS AaCodecWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _In_ UCHAR Value);

/* i2c.c */
NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len);
NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len);

/* admac.c */
NTSTATUS AaAdmacStart(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaAdmacStop(_In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_INTERRUPT_ISR AaAdmacIsr;
EVT_WDF_INTERRUPT_DPC AaAdmacDpc;

/* dma_broker.c */
NTSTATUS AaDmaBrokerMap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer);
VOID AaDmaBrokerUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer);

/* headphone.c */
NTSTATUS AaHeadphoneProbe(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaHeadphoneStreamPrepare(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG SampleRate);
NTSTATUS AaHeadphoneStreamRun(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaHeadphoneStreamPause(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaHeadphoneStreamRelease(_In_ PAA_DEVICE_CONTEXT Ctx);
VOID AaHeadphoneQuiesce(_In_ PAA_DEVICE_CONTEXT Ctx);
NTSTATUS AaHeadphoneApplyVolume(_In_ PAA_DEVICE_CONTEXT Ctx);
EVT_WDF_TIMER AaJackPollTimer;

/* circuit.c */
NTSTATUS AaCreateRenderCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx);
