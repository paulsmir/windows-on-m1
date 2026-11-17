/*
 * AppleAudio: ACX render circuit "Headphones" (stage 1).
 *
 * Identifiers confirmed against learn.microsoft.com ACX reference
 * (acxcircuit/acxpin/acxstreams/acxdevice): AcxCircuitInitAllocate,
 * AcxCircuitInitSetCircuitType, AcxCircuitCreate, AcxDeviceAddCircuit,
 * AcxPinCreate, AcxJackCreate, AcxRtStreamCreate, ACX_RT_STREAM_CALLBACKS
 * members, EVT_ACX_STREAM_PREPARE_HARDWARE/RUN/PAUSE/RELEASE_HARDWARE,
 * AcxRtStreamNotifyPacketComplete.  All names and struct fields checked
 * against the WDK 10.0.26100 ACX 1.1 headers (km/acx/km/1.1) on 2026-11-17.
 *
 * Exactly one circuit exists: there is no speaker circuit in stage 1, so
 * no Windows component can open a stream towards MCA ports 0/1.
 */
#include "apple_audio_device.h"

/* Local GUID objects from the ksmedia STATIC_ initializers (no ksguid.lib). */
static const GUID g_KsTypeAudio = {STATIC_KSDATAFORMAT_TYPE_AUDIO};
static const GUID g_KsSubtypePcm = {STATIC_KSDATAFORMAT_SUBTYPE_PCM};
static const GUID g_KsSpecifierWfx = {STATIC_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX};
static const GUID g_KsCategoryAudio = {STATIC_KSCATEGORY_AUDIO};
static const GUID g_KsNodeHeadphones = {STATIC_KSNODETYPE_HEADPHONES};

static EVT_ACX_CIRCUIT_CREATE_STREAM AaEvtCreateStream;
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

typedef struct _AA_JACK_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
} AA_JACK_CONTEXT, *PAA_JACK_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_JACK_CONTEXT, AaGetJackContext)

static EVT_ACX_JACK_RETRIEVE_PRESENCE_STATE AaEvtJackPresence;

static NTSTATUS AaEvtJackPresence(ACXJACK Jack, PBOOLEAN IsConnected)
{
    *IsConnected = AaGetJackContext(Jack)->Dev->JackInserted;
    return STATUS_SUCCESS;
}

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
        ACX_DATAFORMAT_CONFIG cfg;
        WDF_OBJECT_ATTRIBUTES attr;
        NTSTATUS status;

        RtlZeroMemory(&f, sizeof(f));
        f.DataFormat.FormatSize = sizeof(f);
        f.DataFormat.MajorFormat = g_KsTypeAudio;
        f.DataFormat.SubFormat = g_KsSubtypePcm;
        f.DataFormat.Specifier = g_KsSpecifierWfx;
        f.WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        f.WaveFormatExt.Format.nChannels = 2;
        f.WaveFormatExt.Format.nSamplesPerSec = rates[i];
        f.WaveFormatExt.Format.wBitsPerSample = 32;
        f.WaveFormatExt.Format.nBlockAlign = AA_FRAME_BYTES;
        f.WaveFormatExt.Format.nAvgBytesPerSec = rates[i] * AA_FRAME_BYTES;
        f.WaveFormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        f.WaveFormatExt.Samples.wValidBitsPerSample = 24;
        f.WaveFormatExt.dwChannelMask = KSAUDIO_SPEAKER_STEREO;
        f.WaveFormatExt.SubFormat = g_KsSubtypePcm;
        f.DataFormat.SampleSize = AA_FRAME_BYTES;

        ACX_DATAFORMAT_CONFIG_INIT_KS(&cfg, &f);
        WDF_OBJECT_ATTRIBUTES_INIT(&attr);
        attr.ParentObject = Pin;
        status = AcxDataFormatCreate(Device, &attr, &cfg, &fmt);
        if (!NT_SUCCESS(status))
            return status;
        status = AcxDataFormatListAddDataFormat(list, fmt);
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
    ACX_JACK_CALLBACKS jackCb;
    WDF_OBJECT_ATTRIBUTES jackAttr;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"Headphones");

    init = AcxCircuitInitAllocate(Device);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeRender);
    status = AcxCircuitInitAssignName(init, &name);
    if (!NT_SUCCESS(status))
        return status;
    status = AcxCircuitInitAssignAcxCreateStreamCallback(init, AaEvtCreateStream);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_CIRCUIT_CONTEXT);
    status = AcxCircuitCreate(Device, &attr, &init, &circuit);
    if (!NT_SUCCESS(status))
        return status;
    AaGetCircuitContext(circuit)->Dev = Ctx;

    /* Host (sink) pin: the streaming pin. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &g_KsCategoryAudio;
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
    pinCfg.Category = &g_KsNodeHeadphones;
    status = AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, &pinCfg, &pins[1]);
    if (!NT_SUCCESS(status))
        return status;

    ACX_JACK_CALLBACKS_INIT(&jackCb);
    jackCb.EvtAcxJackRetrievePresenceState = AaEvtJackPresence;
    ACX_JACK_CONFIG_INIT(&jackCfg);
    jackCfg.Flags = AcxJackConfigJackDetection; /* presence from the codec tip sense */
    jackCfg.Callbacks = &jackCb;
    jackCfg.Description.ChannelMapping = KSAUDIO_SPEAKER_STEREO;
    jackCfg.Description.Color = 0;
    jackCfg.Description.ConnectionType = AcxConnType3Point5mm;
    jackCfg.Description.GeoLocation = AcxGeoLocLeft;
    jackCfg.Description.GenLocation = AcxGenLocPrimaryBox;
    jackCfg.Description.PortConnection = AcxPortConnJack;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&jackAttr, AA_JACK_CONTEXT);
    status = AcxJackCreate(pins[1], &jackAttr, &jackCfg, &Ctx->Jack);
    if (!NT_SUCCESS(status))
        return status;
    AaGetJackContext(Ctx->Jack)->Dev = Ctx;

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

    ACX_STREAM_CALLBACKS_INIT(&sc);
    sc.EvtAcxStreamPrepareHardware = AaEvtStreamPrepareHardware;
    sc.EvtAcxStreamReleaseHardware = AaEvtStreamReleaseHardware;
    sc.EvtAcxStreamRun = AaEvtStreamRun;
    sc.EvtAcxStreamPause = AaEvtStreamPause;
    status = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &sc);
    if (!NT_SUCCESS(status))
        return status;

    ACX_RT_STREAM_CALLBACKS_INIT(&rc);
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
    dev->SampleRate = AcxDataFormatGetSampleRate(Format);
    dev->Stream = stream;
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtAllocateRtPackets(ACXSTREAM Stream, ULONG PacketCount, ULONG PacketSize,
                                       PACX_RTPACKET *Packets)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    PACX_RTPACKET packets;
    ULONG i;
    NTSTATUS status = STATUS_SUCCESS;

    if (PacketCount != AA_RT_PACKETS || PacketSize == 0 || PacketSize > dev->Machine->dma_window_bytes / 2)
        return STATUS_INVALID_PARAMETER;
    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(ACX_RTPACKET) * PacketCount, AA_POOL_TAG);
    if (!packets)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; i < PacketCount && NT_SUCCESS(status); i++) {
        AA_RT_BUFFER *b = &dev->Packets[i];
        /* System memory (ACX rebalance rule), non-cached because _CCA = 0, in
         * the identity-RAM range, 16 KiB aligned for the DART (dart.c). */
        status = AaDmaAllocate(dev, PacketSize, b);
        if (!NT_SUCCESS(status))
            break;
        b->Mdl = IoAllocateMdl(b->Va, (ULONG)b->Bytes, FALSE, FALSE, NULL);
        if (!b->Mdl) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        MmBuildMdlForNonPagedPool(b->Mdl);
        status = AaDmaMap(dev, b, i);
        ACX_RTPACKET_INIT(&packets[i]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[i].RtPacketBuffer, b->Mdl, (ULONG)b->Bytes);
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
        AaDmaUnmap(dev, b);
        if (b->Mdl) {
            IoFreeMdl(b->Mdl);
            b->Mdl = NULL;
        }
        AaDmaFree(b);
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

static NTSTATUS AaEvtGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize, ULONG *Delay)
{
    UNREFERENCED_PARAMETER(Stream);
    /* ADMAC FIFO limit 0x30 words of 4 bytes (apple_audio_hw.c). */
    *FifoSize = 0x30u * 4u;
    *Delay = 0;
    return STATUS_SUCCESS;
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
