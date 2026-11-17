/*
 * AppleAudio: ACX circuits on the headphone link: render "Headphones" and
 * capture "Headset Microphone" (the 4-pole headset mic through the codec ADC).
 *
 * Identifiers confirmed against learn.microsoft.com ACX reference
 * (acxcircuit/acxpin/acxstreams/acxdevice): AcxCircuitInitAllocate,
 * AcxCircuitInitSetCircuitType, AcxCircuitCreate, AcxDeviceAddCircuit,
 * AcxPinCreate, AcxJackCreate, AcxRtStreamCreate, ACX_RT_STREAM_CALLBACKS
 * members, EVT_ACX_STREAM_PREPARE_HARDWARE/RUN/PAUSE/RELEASE_HARDWARE,
 * AcxRtStreamNotifyPacketComplete.  All names and struct fields checked
 * against the WDK 10.0.26100 ACX 1.1 headers (km/acx/km/1.1) on 2026-11-17.
 *
 * AcxCircuitTypeCapture, EVT_ACX_STREAM_GET_CAPTURE_PACKET checked against
 * the same headers.  There is no speaker circuit, so no Windows component can
 * open a stream towards MCA ports 0/1.  Capture pins follow the ACX sample
 * layout: host pin = AcxPinTypeSource/CommunicationSink, bridge pin =
 * AcxPinTypeSink (KSNODETYPE_MICROPHONE).
 */
#include "apple_audio_device.h"

/* Local GUID objects from the ksmedia STATIC_ initializers (no ksguid.lib). */
static const GUID g_KsTypeAudio = {STATIC_KSDATAFORMAT_TYPE_AUDIO};
static const GUID g_KsSubtypePcm = {STATIC_KSDATAFORMAT_SUBTYPE_PCM};
static const GUID g_KsSpecifierWfx = {STATIC_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX};
static const GUID g_KsCategoryAudio = {STATIC_KSCATEGORY_AUDIO};
static const GUID g_KsNodeHeadphones = {STATIC_KSNODETYPE_HEADPHONES};
static const GUID g_KsNodeMicrophone = {STATIC_KSNODETYPE_MICROPHONE};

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
static EVT_ACX_STREAM_GET_CAPTURE_PACKET AaEvtGetCapturePacket;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP AaEvtStreamCleanup;

typedef struct _AA_STREAM_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
    enum aa_rt_dir Dir;
    ULONG Rate;
    /* Owner tokens (review N3): this ACXSTREAM holds the direction slot (FSM owned)
     * and/or the slot's packet buffers.  Whichever of FreeRtPackets / cleanup runs
     * first frees the buffers; the other finds the token clear. */
    BOOLEAN OwnsSlot;
    BOOLEAN OwnsPackets;
} AA_STREAM_CONTEXT, *PAA_STREAM_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_STREAM_CONTEXT, AaGetStreamContext)

static AA_STREAM_STATE *StrmOf(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    return &sc->Dev->Strm[sc->Dir];
}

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

static EVT_ACX_JACK_RETRIEVE_PRESENCE_STATE AaEvtMicJackPresence;

/* The headset-mic endpoint is present only with a detected CTIA/OMTP headset. */
static NTSTATUS AaEvtMicJackPresence(ACXJACK Jack, PBOOLEAN IsConnected)
{
    PAA_DEVICE_CONTEXT dev = AaGetJackContext(Jack)->Dev;
    *IsConnected = dev->JackInserted && dev->HeadsetMic;
    return STATUS_SUCCESS;
}

typedef struct _AA_CIRCUIT_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
    enum aa_rt_dir Dir;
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
        f.WaveFormatExt.Format.nChannels = AA_HP_CHANNELS;
        f.WaveFormatExt.Format.nSamplesPerSec = rates[i];
        f.WaveFormatExt.Format.wBitsPerSample = AA_HP_CONTAINER_BYTES * 8u;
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
    AaGetCircuitContext(circuit)->Dir = AA_RT_RENDER;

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

NTSTATUS AaCreateCaptureCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx)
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
    DECLARE_CONST_UNICODE_STRING(name, L"HeadsetMicrophone");

    init = AcxCircuitInitAllocate(Device);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeCapture);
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
    AaGetCircuitContext(circuit)->Dir = AA_RT_CAPTURE;

    /* Host pin: the capture streaming pin. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &g_KsCategoryAudio;
    status = AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, &pinCfg, &pins[0]);
    if (!NT_SUCCESS(status))
        return status;
    status = AaAddFormats(Device, pins[0]);
    if (!NT_SUCCESS(status))
        return status;

    /* Bridge pin: the microphone ring of the same 3.5 mm jack. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = &g_KsNodeMicrophone;
    status = AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, &pinCfg, &pins[1]);
    if (!NT_SUCCESS(status))
        return status;

    ACX_JACK_CALLBACKS_INIT(&jackCb);
    jackCb.EvtAcxJackRetrievePresenceState = AaEvtMicJackPresence;
    ACX_JACK_CONFIG_INIT(&jackCfg);
    jackCfg.Flags = AcxJackConfigJackDetection; /* tip sense + headset type detection */
    jackCfg.Callbacks = &jackCb;
    jackCfg.Description.ChannelMapping = KSAUDIO_SPEAKER_MONO;
    jackCfg.Description.Color = 0;
    jackCfg.Description.ConnectionType = AcxConnType3Point5mm;
    jackCfg.Description.GeoLocation = AcxGeoLocLeft;
    jackCfg.Description.GenLocation = AcxGenLocPrimaryBox;
    jackCfg.Description.PortConnection = AcxPortConnJack;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&jackAttr, AA_JACK_CONTEXT);
    status = AcxJackCreate(pins[1], &jackAttr, &jackCfg, &Ctx->MicJack);
    if (!NT_SUCCESS(status))
        return status;
    AaGetJackContext(Ctx->MicJack)->Dev = Ctx;

    Ctx->CaptureCircuit = circuit;
    return AcxDeviceAddCircuit(Device, circuit);
}

static NTSTATUS AaEvtCreateStream(WDFDEVICE Device, ACXCIRCUIT Circuit, ACXPIN Pin,
                                  PACXSTREAM_INIT StreamInit, ACXDATAFORMAT Format,
                                  const GUID *SignalProcessingMode, ACXOBJECTBAG VarArguments)
{
    PAA_DEVICE_CONTEXT dev = AaGetCircuitContext(Circuit)->Dev;
    enum aa_rt_dir dir = AaGetCircuitContext(Circuit)->Dir;
    ULONG rate = AcxDataFormatGetSampleRate(Format);
    ACX_STREAM_CALLBACKS sc;
    ACX_RT_STREAM_CALLBACKS rc;
    WDF_OBJECT_ATTRIBUTES attr;
    ACXSTREAM stream;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Pin);
    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    /* One ACXSTREAM per direction until the previous one is deleted (FSM ownership). */
    status = AaStreamEvent(dev, dir, AA_EV_CREATE);
    if (!NT_SUCCESS(status))
        return status;

    ACX_STREAM_CALLBACKS_INIT(&sc);
    sc.EvtAcxStreamPrepareHardware = AaEvtStreamPrepareHardware;
    sc.EvtAcxStreamReleaseHardware = AaEvtStreamReleaseHardware;
    sc.EvtAcxStreamRun = AaEvtStreamRun;
    sc.EvtAcxStreamPause = AaEvtStreamPause;
    status = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &sc);
    if (!NT_SUCCESS(status))
        goto undo;

    ACX_RT_STREAM_CALLBACKS_INIT(&rc);
    rc.EvtAcxStreamGetHwLatency = AaEvtGetHwLatency;
    rc.EvtAcxStreamAllocateRtPackets = AaEvtAllocateRtPackets;
    rc.EvtAcxStreamFreeRtPackets = AaEvtFreeRtPackets;
    if (dir == AA_RT_RENDER)
        rc.EvtAcxStreamSetRenderPacket = AaEvtSetRenderPacket;
    else
        rc.EvtAcxStreamGetCapturePacket = AaEvtGetCapturePacket;
    rc.EvtAcxStreamGetCurrentPacket = AaEvtGetCurrentPacket;
    rc.EvtAcxStreamGetPresentationPosition = AaEvtGetPresentationPosition;
    status = AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &rc);
    if (!NT_SUCCESS(status))
        goto undo;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_STREAM_CONTEXT);
    /* The direction slot (buffers, DART slots, counters) belongs to this ACXSTREAM
     * until its cleanup callback (MS Learn acx-streaming: cleanup on handle close,
     * not EvtDestroyCallback); ReleaseHardware does not end the ownership. */
    attr.EvtCleanupCallback = AaEvtStreamCleanup;
    status = AcxRtStreamCreate(Device, Circuit, &attr, &StreamInit, &stream);
    if (!NT_SUCCESS(status))
        goto undo;
    AaGetStreamContext(stream)->Dev = dev;
    AaGetStreamContext(stream)->Dir = dir;
    AaGetStreamContext(stream)->Rate = rate;
    AaGetStreamContext(stream)->OwnsSlot = TRUE;
    dev->Strm[dir].Rate = rate;
    WdfSpinLockAcquire(dev->StreamLock);
    dev->Strm[dir].Stream = stream;
    WdfSpinLockRelease(dev->StreamLock);
    return STATUS_SUCCESS;
undo:
    (VOID)AaStreamEvent(dev, dir, AA_EV_CLEANUP); /* give the slot back */
    return status;
}

static NTSTATUS AaEvtAllocateRtPackets(ACXSTREAM Stream, ULONG PacketCount, ULONG PacketSize,
                                       PACX_RTPACKET *Packets)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    AA_STREAM_STATE *st = StrmOf(Stream);
    PACX_RTPACKET packets;
    ULONG i;
    NTSTATUS status = STATUS_SUCCESS;

    if (PacketCount != AA_RT_PACKETS || !AaRtPacketValid(PacketSize, AA_FRAME_BYTES, dev->Machine->dma_window_bytes))
        return STATUS_INVALID_PARAMETER;
    if (!AaGetStreamContext(Stream)->OwnsSlot || AaGetStreamContext(Stream)->OwnsPackets ||
        st->Packets[0].Raw || st->Packets[1].Raw)
        return STATUS_DEVICE_BUSY; /* only the owning stream, only once */
    st->PacketBytes = PacketSize;
    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(ACX_RTPACKET) * PacketCount, AA_POOL_TAG);
    if (!packets)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; i < PacketCount && NT_SUCCESS(status); i++) {
        AA_RT_BUFFER *b = &st->Packets[i];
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
        status = AaDmaMap(dev, b, st->Dir, i);
        ACX_RTPACKET_INIT(&packets[i]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[i].RtPacketBuffer, b->Mdl, (ULONG)b->Bytes);
        packets[i].RtPacketOffset = 0;
        packets[i].RtPacketSize = PacketSize;
    }
    AaGetStreamContext(Stream)->OwnsPackets = TRUE;
    st->RtArray = packets;
    if (!NT_SUCCESS(status)) {
        AaEvtFreeRtPackets(Stream, packets, PacketCount);
        return status;
    }
    *Packets = packets;
    return STATUS_SUCCESS;
}

/* Frees a direction's buffers and their ACX array; idempotent.  PASSIVE_LEVEL. */
static VOID FreeSlotPackets(PAA_DEVICE_CONTEXT Dev, AA_STREAM_STATE *St)
{
    ULONG i;

    for (i = 0; i < AA_RT_PACKETS; i++) {
        AA_RT_BUFFER *b = &St->Packets[i];
        AaDmaUnmap(Dev, b);
        if (b->Mdl) {
            IoFreeMdl(b->Mdl);
            b->Mdl = NULL;
        }
        AaDmaFree(b);
    }
    St->PacketBytes = 0;
    if (St->RtArray)
        ExFreePoolWithTag(St->RtArray, AA_POOL_TAG);
    St->RtArray = NULL;
}

/* Only the token holder frees, exactly once; a call after cleanup already took
 * the token (or for another stream) touches nothing (review N3). */
static VOID AaEvtFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets, ULONG PacketCount)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);

    UNREFERENCED_PARAMETER(Packets);
    UNREFERENCED_PARAMETER(PacketCount);
    if (!sc->OwnsPackets)
        return;
    sc->OwnsPackets = FALSE;
    FreeSlotPackets(sc->Dev, StrmOf(Stream));
}

/* Stop/unprepare through the FSM if ACX did not release, free buffers still
 * held, give the slot back.  LinkLock inside AaStreamEvent; PASSIVE_LEVEL. */
static VOID SlotTeardown(PAA_DEVICE_CONTEXT Dev, enum aa_rt_dir Dir, BOOLEAN FreePackets)
{
    (VOID)AaStreamEvent(Dev, Dir, AA_EV_RELEASE);
    if (FreePackets)
        FreeSlotPackets(Dev, &Dev->Strm[Dir]);
    (VOID)AaStreamEvent(Dev, Dir, AA_EV_CLEANUP);
}

/*
 * Order-independent end of ownership (review N3): whichever of FreeRtPackets
 * and this callback runs first frees the buffers; the tokens live in the
 * stream context.  The DPC stops notifying this object at once; the rest needs
 * PASSIVE_LEVEL and is deferred to AaCleanupWork if this runs above it (the
 * slot stays owned - CreateStream BUSY - until the work item has run).
 */
static VOID AaEvtStreamCleanup(WDFOBJECT Object)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext((ACXSTREAM)Object);
    PAA_DEVICE_CONTEXT dev = sc->Dev;
    AA_STREAM_STATE *st;
    BOOLEAN packets;

    if (!dev || !sc->OwnsSlot)
        return; /* create failed before the context was filled */
    st = &dev->Strm[sc->Dir];
    packets = sc->OwnsPackets;
    sc->OwnsSlot = FALSE;
    sc->OwnsPackets = FALSE;
    WdfSpinLockAcquire(dev->StreamLock);
    if (st->Stream == (ACXSTREAM)Object)
        st->Stream = NULL;
    WdfSpinLockRelease(dev->StreamLock);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        SlotTeardown(dev, sc->Dir, packets);
    } else {
        WdfSpinLockAcquire(dev->StreamLock);
        st->CleanupPending = TRUE; /* buffers (if any) belong to the slot now */
        WdfSpinLockRelease(dev->StreamLock);
        WdfWorkItemEnqueue(dev->CleanupWork);
    }
}

VOID AaCleanupWork(_In_ WDFWORKITEM WorkItem)
{
    PAA_DEVICE_CONTEXT dev = AaGetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    ULONG d;

    for (d = 0; d < AA_RT_DIRS; d++) {
        BOOLEAN pending;
        WdfSpinLockAcquire(dev->StreamLock);
        pending = dev->Strm[d].CleanupPending;
        dev->Strm[d].CleanupPending = FALSE;
        WdfSpinLockRelease(dev->StreamLock);
        if (pending)
            SlotTeardown(dev, (enum aa_rt_dir)d, TRUE); /* no owner left: free whatever the slot holds */
    }
}

static NTSTATUS AaEvtStreamPrepareHardware(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    return AaStreamEvent(sc->Dev, sc->Dir, AA_EV_PREPARE);
}

static NTSTATUS AaEvtStreamReleaseHardware(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    (VOID)AaStreamEvent(sc->Dev, sc->Dir, AA_EV_RELEASE);
    return STATUS_SUCCESS; /* the slot stays owned until AaEvtStreamCleanup */
}

static NTSTATUS AaEvtStreamRun(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    return AaStreamEvent(sc->Dev, sc->Dir, AA_EV_RUN); /* idempotent; starts once the IRQ is enabled */
}

static NTSTATUS AaEvtStreamPause(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    (VOID)AaStreamEvent(sc->Dev, sc->Dir, AA_EV_PAUSE);
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize, ULONG *Delay)
{
    UNREFERENCED_PARAMETER(Stream);
    /* The FIFO limit programmed by AaAdmacPlanChannelSetup (same derivation). */
    *FifoSize = AaAdmacFifoBytes(AA_HP_CONTAINER_BYTES);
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

/* Snapshot of the DPC-updated counters (StreamLock). */
static VOID Snap(ACXSTREAM Stream, ULONGLONG *Completed, ULONGLONG *Qpc)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;
    AA_STREAM_STATE *st = StrmOf(Stream);

    WdfSpinLockAcquire(dev->StreamLock);
    *Completed = st->CompletedPackets;
    *Qpc = st->LastCompletionQpc;
    WdfSpinLockRelease(dev->StreamLock);
}

static NTSTATUS AaEvtGetCurrentPacket(ACXSTREAM Stream, PULONG CurrentPacket)
{
    ULONGLONG done, qpc;

    Snap(Stream, &done, &qpc);
    *CurrentPacket = (ULONG)done; /* the packet the DMA is working on */
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetPresentationPosition(ACXSTREAM Stream, PULONGLONG PositionInBlocks,
                                             PULONGLONG QpcPosition)
{
    ULONGLONG done, qpc;

    Snap(Stream, &done, &qpc);
    /* Frames of the ACX packet size, not of the 16 KiB-rounded buffer. */
    *PositionInBlocks = AaRtPositionFrames(done, StrmOf(Stream)->PacketBytes, AA_FRAME_BYTES);
    *QpcPosition = qpc;
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetCapturePacket(ACXSTREAM Stream, PULONG LastCapturePacket, PULONGLONG QPCPacketStart,
                                      PBOOLEAN MoreData)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    ULONGLONG done, qpc;
    LARGE_INTEGER freq;
    uint32_t last;

    Snap(Stream, &done, &qpc);
    *MoreData = FALSE;
    if (AaRtLastCapturePacket(done, &last))
        return STATUS_DEVICE_NOT_READY; /* nothing captured yet */
    (VOID)KeQueryPerformanceCounter(&freq);
    *LastCapturePacket = last;
    *QPCPacketStart = AaRtPacketStartQpc(qpc, StrmOf(Stream)->PacketBytes, AA_FRAME_BYTES, sc->Rate,
                                         (uint64_t)freq.QuadPart);
    return STATUS_SUCCESS;
}
