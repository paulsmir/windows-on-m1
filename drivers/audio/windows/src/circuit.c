/*
 * AppleAudio: ACX render circuit "Headphones" (stage 1).
 *
 * Identifiers confirmed against learn.microsoft.com ACX reference
 * (acxcircuit/acxpin/acxstreams/acxdevice): AcxCircuitInitAllocate,
 * AcxCircuitInitSetCircuitType, AcxCircuitCreate, AcxDeviceAddCircuit,
 * AcxPinCreate, AcxJackCreate, AcxRtStreamCreate, ACX_RT_STREAM_CALLBACKS
 * members, EVT_ACX_STREAM_PREPARE_HARDWARE/RUN/PAUSE/RELEASE_HARDWARE,
 * AcxRtStreamNotifyPacketComplete.  Lines marked VERIFY(acx) use field or
 * helper names that were not confirmed offline; the first builder compile
 * against the pinned WDK headers is the gate (DESIGN.md 7, step B1).
 *
 * Exactly one circuit exists: there is no speaker circuit in stage 1, so
 * no Windows component can open a stream towards MCA ports 0/1.
 */
#include "apple_audio_device.h"
#include <ksmedia.h>

static EVT_ACX_CIRCUIT_CREATE_STREAM AaEvtCreateStream;              /* VERIFY(acx) typedef name */
static EVT_ACX_STREAM_PREPARE_HARDWARE AaEvtStreamPrepareHardware;
static EVT_ACX_STREAM_RELEASE_HARDWARE AaEvtStreamReleaseHardware;
static EVT_ACX_STREAM_RUN AaEvtStreamRun;
static EVT_ACX_STREAM_PAUSE AaEvtStreamPause;
static EVT_ACX_STREAM_GET_HW_LATENCY AaEvtGetHwLatency;
static EVT_ACX_STREAM_ALLOCATE_RTPACKETS AaEvtAllocateRtPackets;
static EVT_ACX_STREAM_FREE_RTPACKETS AaEvtFreeRtPackets;
static EVT_ACX_STREAM_SET_RENDER_PACKET AaEvtSetRenderPacket;
static EVT_ACX_STREAM_GET_CURRENT_PACKET AaEvtGetCurrentPacket;
static EVT_ACX_STREAM_GET_PRESENTATION_POSITION AaEvtGetPresentationPosition;

typedef struct _AA_STREAM_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
} AA_STREAM_CONTEXT, *PAA_STREAM_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_STREAM_CONTEXT, AaGetStreamContext)

typedef struct _AA_CIRCUIT_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
} AA_CIRCUIT_CONTEXT, *PAA_CIRCUIT_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_CIRCUIT_CONTEXT, AaGetCircuitContext)

/* 48 kHz / 44.1 kHz, stereo, 32-bit container with 24 valid bits. */
static NTSTATUS AaAddFormats(WDFDEVICE Device, ACXPIN Pin)
{
    static const ULONG rates[] = {48000, 44100};
    ACXDATAFORMATLIST list = AcxPinGetRawDataFormatList(Pin);
    ULONG i;

    if (!list)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; i < ARRAYSIZE(rates); i++) {
        KSDATAFORMAT_WAVEFORMATEXTENSIBLE f;
        ACXDATAFORMAT fmt;
        NTSTATUS status;

        RtlZeroMemory(&f, sizeof(f));
        f.DataFormat.FormatSize = sizeof(f);
        f.DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        f.DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        f.DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        f.WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        f.WaveFormatExt.Format.nChannels = 2;
        f.WaveFormatExt.Format.nSamplesPerSec = rates[i];
        f.WaveFormatExt.Format.wBitsPerSample = 32;
        f.WaveFormatExt.Format.nBlockAlign = AA_FRAME_BYTES;
        f.WaveFormatExt.Format.nAvgBytesPerSec = rates[i] * AA_FRAME_BYTES;
        f.WaveFormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        f.WaveFormatExt.Samples.wValidBitsPerSample = 24;
        f.WaveFormatExt.dwChannelMask = KSAUDIO_SPEAKER_STEREO;
        f.WaveFormatExt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
        f.DataFormat.SampleSize = AA_FRAME_BYTES;

        status = AcxDataFormatCreate(Device, WDF_NO_OBJECT_ATTRIBUTES,
                                     (PKSDATAFORMAT)&f, AcxDataFormatWaveFormatExtensible, &fmt); /* VERIFY(acx) */
        if (!NT_SUCCESS(status))
            return status;
        status = AcxDataFormatListAddDataFormat(list, fmt); /* VERIFY(acx) */
        if (!NT_SUCCESS(status))
            return status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AaCreateRenderCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx)
{
    PACXCIRCUIT_INIT init;
    ACXCIRCUIT circuit;
    WDF_OBJECT_ATTRIBUTES attr;
    ACX_PIN_CONFIG pinCfg;
    ACXPIN pins[2];
    ACX_JACK_CONFIG jackCfg;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"Headphones");

    init = AcxCircuitInitAllocate(Device);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeRender);
    status = AcxCircuitInitAssignName(init, &name);                       /* VERIFY(acx) */
    if (!NT_SUCCESS(status))
        return status;
    status = AcxCircuitInitAssignAcxCreateStreamCallback(init, AaEvtCreateStream); /* VERIFY(acx) */
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_CIRCUIT_CONTEXT);
    status = AcxCircuitCreate(Device, &attr, &init, &circuit);
    if (!NT_SUCCESS(status))
        return status;
    AaGetCircuitContext(circuit)->Dev = Ctx;

    /* Host (sink) pin: the streaming pin. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;                                         /* VERIFY(acx) field names */
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &KSCATEGORY_AUDIO;
    status = AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, &pinCfg, &pins[0]);
    if (!NT_SUCCESS(status))
        return status;
    status = AaAddFormats(Device, pins[0]);
    if (!NT_SUCCESS(status))
        return status;

    /* Bridge (source) pin: the physical headphone jack. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = &KSNODETYPE_HEADPHONES;
    status = AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, &pinCfg, &pins[1]);
    if (!NT_SUCCESS(status))
        return status;

    ACX_JACK_CONFIG_INIT(&jackCfg);                                       /* VERIFY(acx) */
    jackCfg.Description.ChannelMapping = KSAUDIO_SPEAKER_STEREO;
    jackCfg.Description.Color = 0;
    jackCfg.Description.ConnectionType = AcxConnTypeAtapiInternal;        /* VERIFY: 3.5 mm jack type */
    jackCfg.Description.GeoLocation = AcxGeoLocLeft;
    jackCfg.Description.GenLocation = AcxGenLocPrimaryBox;
    jackCfg.Description.PortConnection = AcxPortConnJack;
    status = AcxJackCreate(pins[1], WDF_NO_OBJECT_ATTRIBUTES, &jackCfg, &Ctx->Jack);
    if (!NT_SUCCESS(status))
        return status;

    Ctx->RenderCircuit = circuit;
    return AcxDeviceAddCircuit(Device, circuit);
}

static NTSTATUS AaEvtCreateStream(WDFDEVICE Device, ACXCIRCUIT Circuit, ACXPIN Pin,
                                  PACXSTREAM_INIT StreamInit, ACXDATAFORMAT Format,
                                  const GUID *SignalProcessingMode, ACXOBJECTBAG VarArguments)
{
    PAA_DEVICE_CONTEXT dev = AaGetCircuitContext(Circuit)->Dev;
    ACX_STREAM_CALLBACKS sc;
    ACX_RT_STREAM_CALLBACKS rc;
    WDF_OBJECT_ATTRIBUTES attr;
    ACXSTREAM stream;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Pin);
    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    if (dev->Stream)
        return STATUS_DEVICE_BUSY; /* one render stream; the audio engine mixes */

    ACX_STREAM_CALLBACKS_INIT(&sc);                                       /* VERIFY(acx) */
    sc.EvtAcxStreamPrepareHardware = AaEvtStreamPrepareHardware;
    sc.EvtAcxStreamReleaseHardware = AaEvtStreamReleaseHardware;
    sc.EvtAcxStreamRun = AaEvtStreamRun;
    sc.EvtAcxStreamPause = AaEvtStreamPause;
    status = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &sc);
    if (!NT_SUCCESS(status))
        return status;

    ACX_RT_STREAM_CALLBACKS_INIT(&rc);                                    /* VERIFY(acx) */
    rc.EvtAcxStreamGetHwLatency = AaEvtGetHwLatency;
    rc.EvtAcxStreamAllocateRtPackets = AaEvtAllocateRtPackets;
    rc.EvtAcxStreamFreeRtPackets = AaEvtFreeRtPackets;
    rc.EvtAcxStreamSetRenderPacket = AaEvtSetRenderPacket;
    rc.EvtAcxStreamGetCurrentPacket = AaEvtGetCurrentPacket;
    rc.EvtAcxStreamGetPresentationPosition = AaEvtGetPresentationPosition;
    status = AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &rc);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_STREAM_CONTEXT);
    status = AcxRtStreamCreate(Device, Circuit, &attr, &StreamInit, &stream);
    if (!NT_SUCCESS(status))
        return status;
    AaGetStreamContext(stream)->Dev = dev;
    dev->SampleRate = AcxDataFormatGetSampleRate(Format);                 /* VERIFY(acx) */
    dev->Stream = stream;
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtAllocateRtPackets(ACXSTREAM Stream, ULONG PacketCount, ULONG PacketSize,
                                       PACX_RTPACKET *Packets)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    PHYSICAL_ADDRESS low, high, boundary;
    PACX_RTPACKET packets;
    ULONG i;
    SIZE_T bytes = ROUND_TO_PAGES(PacketSize);
    NTSTATUS status = STATUS_SUCCESS;

    if (PacketCount != AA_RT_PACKETS || PacketSize == 0 || PacketSize > (ULONG)J313_AUDIO_DMA_WINDOW_BYTES / 2)
        return STATUS_INVALID_PARAMETER;
    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(ACX_RTPACKET) * PacketCount, AA_POOL_TAG);
    if (!packets)
        return STATUS_INSUFFICIENT_RESOURCES;
    low.QuadPart = 0;
    high.QuadPart = -1;
    boundary.QuadPart = 0;
    for (i = 0; i < PacketCount && NT_SUCCESS(status); i++) {
        AA_RT_BUFFER *b = &dev->Packets[i];
        /* System memory (ACX rebalance rule), non-cached because _CCA = 0. */
        b->Va = MmAllocateContiguousNodeMemory(bytes, low, high, boundary, PAGE_READWRITE | PAGE_NOCACHE,
                                               MM_ANY_NODE_OK);
        if (!b->Va) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        RtlZeroMemory(b->Va, bytes);
        b->Bytes = bytes;
        b->Pa = MmGetPhysicalAddress(b->Va);
        b->Mdl = IoAllocateMdl(b->Va, (ULONG)bytes, FALSE, FALSE, NULL);
        if (!b->Mdl) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        MmBuildMdlForNonPagedPool(b->Mdl);
        status = AaDmaBrokerMap(dev, b); /* fails closed until the m1n1 broker exists */
        ACX_RTPACKET_INIT(&packets[i]);                                   /* VERIFY(acx) */
        packets[i].RtPacketBuffer = b->Mdl;
        packets[i].RtPacketOffset = 0;
        packets[i].RtPacketSize = PacketSize;
    }
    if (!NT_SUCCESS(status)) {
        AaEvtFreeRtPackets(Stream, packets, PacketCount);
        return status;
    }
    *Packets = packets;
    return STATUS_SUCCESS;
}

static VOID AaEvtFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets, ULONG PacketCount)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    ULONG i;

    UNREFERENCED_PARAMETER(PacketCount);
    for (i = 0; i < AA_RT_PACKETS; i++) {
        AA_RT_BUFFER *b = &dev->Packets[i];
        AaDmaBrokerUnmap(dev, b);
        if (b->Mdl) {
            IoFreeMdl(b->Mdl);
            b->Mdl = NULL;
        }
        if (b->Va) {
            MmFreeContiguousMemory(b->Va);
            b->Va = NULL;
        }
    }
    if (Packets)
        ExFreePoolWithTag(Packets, AA_POOL_TAG);
}

static NTSTATUS AaEvtStreamPrepareHardware(ACXSTREAM Stream)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    return AaHeadphoneStreamPrepare(dev, dev->SampleRate);
}

static NTSTATUS AaEvtStreamReleaseHardware(ACXSTREAM Stream)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    AaHeadphoneStreamRelease(dev);
    dev->Stream = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtStreamRun(ACXSTREAM Stream)
{
    return AaHeadphoneStreamRun(AaGetStreamContext(Stream)->Dev);
}

static NTSTATUS AaEvtStreamPause(ACXSTREAM Stream)
{
    AaHeadphoneStreamPause(AaGetStreamContext(Stream)->Dev);
    return STATUS_SUCCESS;
}

static VOID AaEvtGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize, ULONG *Delay)
{
    UNREFERENCED_PARAMETER(Stream);
    /* ADMAC FIFO limit 0x30 words of 4 bytes (apple_audio_hw.c). */
    *FifoSize = 0x30u * 4u;
    *Delay = 0;
}

static NTSTATUS AaEvtSetRenderPacket(ACXSTREAM Stream, ULONG Packet, ULONG Flags, ULONG EosPacketLength)
{
    UNREFERENCED_PARAMETER(Stream);
    UNREFERENCED_PARAMETER(Packet);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(EosPacketLength);
    /* The cyclic ADMAC ring re-queues both packets; nothing to do per packet. */
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetCurrentPacket(ACXSTREAM Stream, PULONG CurrentPacket)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    *CurrentPacket = dev->CompletedPackets;
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetPresentationPosition(ACXSTREAM Stream, PULONGLONG PositionInBlocks,
                                             PULONGLONG QpcPosition)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    ULONG frames = dev->Packets[0].Bytes ? (ULONG)(dev->Packets[0].Bytes / AA_FRAME_BYTES) : 0;

    *PositionInBlocks = (ULONGLONG)dev->CompletedPackets * frames;
    *QpcPosition = dev->LastCompletionQpc;
    return STATUS_SUCCESS;
}
