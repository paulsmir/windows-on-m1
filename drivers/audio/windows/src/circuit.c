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
 * the same headers.  The default build has no speaker circuit, so no Windows
 * component can open a stream towards MCA ports 0/1; the speaker build (track B)
 * adds the render circuit "Speakers" (48 kHz, no jack, volume + mute elements),
 * joined to the device only when the speaker model is enabled.  Its stream
 * callbacks submit each event to the device model (memory, DART, DMA grant) and
 * to the speaker model (link, amps, SDZ) in the order that keeps the grant
 * ahead of the data: up = device first, down = speaker first.  Capture pins follow the ACX sample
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
#ifdef AA_SPEAKER_PROTECTION
static const GUID g_KsNodeSpeaker = {STATIC_KSNODETYPE_SPEAKER};
static const GUID g_AaSpeakerComponent = {0x5b3f1d27, 0x8a64, 0x4c1e, {0x9b, 0x0d, 0x4e, 0x72, 0x13, 0xa6, 0xc5, 0x81}};
#endif
/* Circuit component ids (AcxCircuitInitSetComponentId, as the ACX AudioCodec sample sets them). */
static const GUID g_AaRenderComponent = {0xc69eb5a4, 0x7d16, 0x417c, {0xb4, 0xff, 0xc0, 0x31, 0x71, 0x0f, 0x70, 0x3a}};
static const GUID g_AaCaptureComponent = {0x091a7cd0, 0x1724, 0x4bfc, {0x83, 0xfc, 0x01, 0x16, 0x87, 0x72, 0xdd, 0xe0}};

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
    ULONG Id;          /* the model's stream object id (ownership and packet token live in the model) */
    BOOLEAN OwnsSlot;  /* this object was created through the model (CLEANUP owed) */
} AA_STREAM_CONTEXT, *PAA_STREAM_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_STREAM_CONTEXT, AaGetStreamContext)

static AA_STREAM_STATE *StrmOf(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    return &sc->Dev->Strm[sc->Dir];
}

static VOID Snap(ACXSTREAM Stream, ULONGLONG *Completed, ULONGLONG *Qpc);

typedef struct _AA_JACK_CONTEXT {
    PAA_DEVICE_CONTEXT Dev;
} AA_JACK_CONTEXT, *PAA_JACK_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AA_JACK_CONTEXT, AaGetJackContext)

static EVT_ACX_JACK_RETRIEVE_PRESENCE_STATE AaEvtJackPresence;

static NTSTATUS AaEvtJackPresence(ACXJACK Jack, PBOOLEAN IsConnected)
{
    PAA_DEVICE_CONTEXT dev = AaGetJackContext(Jack)->Dev;
    *IsConnected = dev->ForceJackPlugged || dev->JackInserted; /* ForceJackPlugged: diagnostic, default off */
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

/* 48 kHz / 44.1 kHz (the first RateCount of them), stereo, 32-bit container with 24 valid bits. */
static NTSTATUS AaAddFormats(WDFDEVICE Device, ACXPIN Pin, ULONG StepBase, ULONG RateCount)
{
    static const ULONG rates[] = {48000, 44100};
    ACXDATAFORMATLIST list = AcxPinGetRawDataFormatList(Pin);
    ULONG i;

    if (!list) {
        AaAddReceipt(StepBase, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (i = 0; i < ARRAYSIZE(rates) && i < RateCount; i++) {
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
        AA_ADD_STEP(StepBase + 2 * i, AcxDataFormatCreate(Device, &attr, &cfg, &fmt));
        AA_ADD_STEP(StepBase + 2 * i + 1, AcxDataFormatListAddDataFormat(list, fmt));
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
    WDF_OBJECT_ATTRIBUTES pinAttr;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"Headphones");

    AaAddReceipt(101, STATUS_SUCCESS);
    init = AcxCircuitInitAllocate(Device);
    if (!init) {
        AaAddReceipt(101, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    AcxCircuitInitSetComponentId(init, &g_AaRenderComponent);
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeRender);
    AA_ADD_STEP(102, AcxCircuitInitAssignName(init, &name));
    AA_ADD_STEP(103, AcxCircuitInitAssignAcxCreateStreamCallback(init, AaEvtCreateStream));

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_CIRCUIT_CONTEXT);
    AA_ADD_STEP(104, AcxCircuitCreate(Device, &attr, &init, &circuit));
    /* ACX object creators take non-optional attributes (acxpin.h AcxPinCreate: _In_ PWDF_OBJECT_ATTRIBUTES;
     * EXP2677/2678: WDF_NO_OBJECT_ATTRIBUTES -> 0xC000000D at the first pin).  Parent = circuit, as the ACX
     * AudioCodec sample (Common/RenderCircuit.cpp) does. */
    WDF_OBJECT_ATTRIBUTES_INIT(&pinAttr);
    pinAttr.ParentObject = circuit;
    AaGetCircuitContext(circuit)->Dev = Ctx;
    AaGetCircuitContext(circuit)->Dir = AA_RT_RENDER;

    /* Host (sink) pin: the streaming pin. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &g_KsCategoryAudio;
    AA_ADD_STEP(105, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[0]));
    status = AaAddFormats(Device, pins[0], 110, 2u); /* steps 110-113 */
    if (!NT_SUCCESS(status))
        return status;

    /* Bridge (source) pin: the physical headphone jack. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = &g_KsNodeHeadphones;
    AA_ADD_STEP(106, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[1]));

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
    jackAttr.ParentObject = pins[1]; /* the bridge pin, as the ACX AudioCodec sample */
    AA_ADD_STEP(107, AcxJackCreate(pins[1], &jackAttr, &jackCfg, &Ctx->Jack));
    AaGetJackContext(Ctx->Jack)->Dev = Ctx;
    AA_ADD_STEP(108, AcxPinAddJacks(pins[1], &Ctx->Jack, 1));
    /* The pins belong to the circuit only once added (ACX AudioCodec sample: AcxCircuitAddPins). */
    AA_ADD_STEP(109, AcxCircuitAddPins(circuit, pins, ARRAYSIZE(pins)));

    Ctx->RenderCircuit = circuit;
    /* Added to the device in PrepareHardware, removed in ReleaseHardware (ACX AudioCodec sample). */
    return STATUS_SUCCESS;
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
    WDF_OBJECT_ATTRIBUTES pinAttr;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"HeadsetMicrophone");

    AaAddReceipt(201, STATUS_SUCCESS);
    init = AcxCircuitInitAllocate(Device);
    if (!init) {
        AaAddReceipt(201, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    AcxCircuitInitSetComponentId(init, &g_AaCaptureComponent);
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeCapture);
    AA_ADD_STEP(202, AcxCircuitInitAssignName(init, &name));
    AA_ADD_STEP(203, AcxCircuitInitAssignAcxCreateStreamCallback(init, AaEvtCreateStream));

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_CIRCUIT_CONTEXT);
    AA_ADD_STEP(204, AcxCircuitCreate(Device, &attr, &init, &circuit));
    /* ACX object creators take non-optional attributes (acxpin.h AcxPinCreate: _In_ PWDF_OBJECT_ATTRIBUTES;
     * EXP2677/2678: WDF_NO_OBJECT_ATTRIBUTES -> 0xC000000D at the first pin).  Parent = circuit, as the ACX
     * AudioCodec sample (Common/RenderCircuit.cpp) does. */
    WDF_OBJECT_ATTRIBUTES_INIT(&pinAttr);
    pinAttr.ParentObject = circuit;
    AaGetCircuitContext(circuit)->Dev = Ctx;
    AaGetCircuitContext(circuit)->Dir = AA_RT_CAPTURE;

    /* Host pin: the capture streaming pin. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &g_KsCategoryAudio;
    AA_ADD_STEP(205, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[0]));
    status = AaAddFormats(Device, pins[0], 210, 2u); /* steps 210-213 */
    if (!NT_SUCCESS(status))
        return status;

    /* Bridge pin: the microphone ring of the same 3.5 mm jack. */
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = &g_KsNodeMicrophone;
    AA_ADD_STEP(206, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[1]));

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
    jackAttr.ParentObject = pins[1]; /* the bridge pin, as the ACX AudioCodec sample */
    AA_ADD_STEP(207, AcxJackCreate(pins[1], &jackAttr, &jackCfg, &Ctx->MicJack));
    AaGetJackContext(Ctx->MicJack)->Dev = Ctx;
    AA_ADD_STEP(208, AcxPinAddJacks(pins[1], &Ctx->MicJack, 1));
    /* The pins belong to the circuit only once added (ACX AudioCodec sample: AcxCircuitAddPins). */
    AA_ADD_STEP(209, AcxCircuitAddPins(circuit, pins, ARRAYSIZE(pins)));

    Ctx->CaptureCircuit = circuit;
    /* Added to the device in PrepareHardware, removed in ReleaseHardware (ACX AudioCodec sample). */
    return STATUS_SUCCESS;
}

#ifdef AA_SPEAKER_PROTECTION
/*
 * Track B: the speaker render circuit "Speakers" (the INF interface reference string is this name).
 * Host pin + bridge pin (KSNODETYPE_SPEAKER, no jack: built-in), 48 kHz only (the rate the protection
 * model's alphas are computed for), volume + mute elements (speaker_stream.c).  Steps 500-522.
 */
NTSTATUS AaCreateSpeakerCircuit(_In_ WDFDEVICE Device, _In_ PAA_DEVICE_CONTEXT Ctx)
{
    PACXCIRCUIT_INIT init;
    ACXCIRCUIT circuit;
    WDF_OBJECT_ATTRIBUTES attr;
    ACX_PIN_CONFIG pinCfg;
    ACXPIN pins[2];
    WDF_OBJECT_ATTRIBUTES pinAttr;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"Speakers");

    AaAddReceipt(501, STATUS_SUCCESS);
    init = AcxCircuitInitAllocate(Device);
    if (!init) {
        AaAddReceipt(501, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    AcxCircuitInitSetComponentId(init, &g_AaSpeakerComponent);
    AcxCircuitInitSetCircuitType(init, AcxCircuitTypeRender);
    AA_ADD_STEP(502, AcxCircuitInitAssignName(init, &name));
    AA_ADD_STEP(503, AcxCircuitInitAssignAcxCreateStreamCallback(init, AaEvtCreateStream));
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AA_CIRCUIT_CONTEXT);
    AA_ADD_STEP(504, AcxCircuitCreate(Device, &attr, &init, &circuit));
    WDF_OBJECT_ATTRIBUTES_INIT(&pinAttr);
    pinAttr.ParentObject = circuit;
    AaGetCircuitContext(circuit)->Dev = Ctx;
    AaGetCircuitContext(circuit)->Dir = AA_RT_SPEAKER;

    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSink;
    pinCfg.Communication = AcxPinCommunicationSink;
    pinCfg.Category = &g_KsCategoryAudio;
    AA_ADD_STEP(505, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[0]));
    status = AaAddFormats(Device, pins[0], 510, 1u); /* steps 510-511: 48 kHz only */
    if (!NT_SUCCESS(status))
        return status;
    ACX_PIN_CONFIG_INIT(&pinCfg);
    pinCfg.Type = AcxPinTypeSource;
    pinCfg.Communication = AcxPinCommunicationNone;
    pinCfg.Category = &g_KsNodeSpeaker;
    AA_ADD_STEP(506, AcxPinCreate(circuit, &pinAttr, &pinCfg, &pins[1]));
    AA_ADD_STEP(509, AcxCircuitAddPins(circuit, pins, ARRAYSIZE(pins)));
    status = AaSpeakerAddElements(circuit, Ctx); /* steps 520-522 */
    if (!NT_SUCCESS(status))
        return status;
    Ctx->SpeakerCircuit = circuit;
    /* Added to the device in PrepareHardware only when the speaker model is enabled. */
    return STATUS_SUCCESS;
}
#endif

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
    ULONG id;
    BOOLEAN spk = FALSE; /* the speaker model holds this object (CLEANUP owed on undo) */

    UNREFERENCED_PARAMETER(Pin);
    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    /* Receipt: the format ACX hands us (EXP2739). */
    {
        AA_STREAM_RECEIPT *r = &dev->Strm[dir].Rcpt;
        r->Rate = rate;
        r->Channels = (ULONG)AcxDataFormatGetChannelsCount(Format);
        r->BitsPerSample = (ULONG)AcxDataFormatGetBitsPerSample(Format);
        r->ValidBits = (ULONG)AcxDataFormatGetValidBitsPerSample(Format);
        r->BlockAlign = (ULONG)AcxDataFormatGetBlockAlign(Format);
        r->SubFormat = AcxDataFormatGetSubFormat(Format);
    }
    /* One ACXSTREAM per direction until the previous one is deleted (model ownership). */
    id = dev->Strm[dir].NextId;
    status = AaModelSubmit(dev, AA_ME_CREATE, dir, id);
    if (!NT_SUCCESS(status)) {
        AaStreamNote(dev, dir, AA_SS_CREATE, status);
        return status;
    }
#ifdef AA_SPEAKER_PROTECTION
    if (dir == AA_RT_SPEAKER) {
        status = rate == AA_SPK_RATE ? AaSpeakerStreamEvent(dev, AA_SE_CREATE) : STATUS_NOT_SUPPORTED;
        if (!NT_SUCCESS(status))
            goto undo;
        spk = TRUE;
    }
#endif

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
    if (dir != AA_RT_CAPTURE)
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
    AaStreamNote(dev, dir, AA_SS_RTCREATE, status);
    if (!NT_SUCCESS(status))
        goto undo;
    AaGetStreamContext(stream)->Dev = dev;
    AaGetStreamContext(stream)->Dir = dir;
    AaGetStreamContext(stream)->Rate = rate;
    AaGetStreamContext(stream)->Id = id;
    AaGetStreamContext(stream)->OwnsSlot = TRUE;
    dev->Strm[dir].Rate = rate;
    dev->Strm[dir].NextId = (id + 1u) % AA_MODEL_STREAM_IDS;
    WdfSpinLockAcquire(dev->StreamLock);
    dev->Strm[dir].Stream = stream;
    WdfSpinLockRelease(dev->StreamLock);
    AaStreamNote(dev, dir, AA_SS_CREATE, STATUS_SUCCESS);
    return STATUS_SUCCESS;
undo:
#ifdef AA_SPEAKER_PROTECTION
    if (spk)
        AaSpeakerEvent(dev, AA_SE_CLEANUP);
#endif
    UNREFERENCED_PARAMETER(spk);
    (VOID)AaModelSubmit(dev, AA_ME_CLEANUP, dir, id); /* give the slot back */
    AaStreamNote(dev, dir, AA_SS_CREATE, status);
    return status;
}

/* Model action PK_FREE: the direction's buffers and their ACX array (memory only). */
VOID AaPacketsFree(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *st = &Ctx->Strm[Dir];
    ULONG i;

    for (i = 0; i < AA_RT_PACKETS; i++) {
        AA_RT_BUFFER *b = &st->Packets[i];
        AaDmaUnmap(Ctx, b, FALSE); /* already unmapped by the model's UNMAP; bookkeeping only */
        if (b->Mdl) {
            IoFreeMdl(b->Mdl);
            b->Mdl = NULL;
        }
        AaDmaFree(b);
    }
    if (st->RtArray)
        ExFreePoolWithTag(st->RtArray, AA_POOL_TAG);
    st->RtArray = NULL;
}

/* Model action PK_ALLOC: buffers for st->PacketBytes (system memory, non-cached
 * because _CCA = 0, identity-RAM range, 16 KiB aligned for the DART) + the array. */
NTSTATUS AaPacketsAllocate(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    AA_STREAM_STATE *st = &Ctx->Strm[Dir];
    PACX_RTPACKET packets;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    /* One driver buffer per ACX packet (AaRtChunkBytes): 2 for event-driven, 1 for timer-driven (EXP2739). */
    if (st->AcxPackets != 1u && st->AcxPackets != AA_RT_PACKETS)
        return STATUS_INVALID_PARAMETER;
    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(ACX_RTPACKET) * AA_RT_PACKETS, AA_POOL_TAG);
    if (!packets)
        return STATUS_INSUFFICIENT_RESOURCES;
    st->RtArray = packets;
    st->Rcpt.MdlBytes[0] = st->Rcpt.MdlBytes[1] = 0;
    st->Rcpt.RtOffset[0] = st->Rcpt.RtOffset[1] = 0;
    st->Rcpt.AllocStatus = 0;
    st->Rcpt.BufferFlags = 1u; /* AllocAligned: PAGE_NOCACHE contiguous memory */
    for (i = 0; i < st->AcxPackets && NT_SUCCESS(status); i++) {
        AA_RT_BUFFER *b = &st->Packets[i];
        ULONG mdl;
        status = AaDmaAllocate(Ctx, st->PacketBytes, b);
        if (!NT_SUCCESS(status))
            break;
        /* A single (timer-driven) packet is the client's whole cyclic buffer: describe exactly the page-rounded
         * packet, as the ACX AudioCodec sample does (its MDL length = PacketSize rounded to PAGE_SIZE).  The DART
         * still maps the 16 KiB-rounded allocation underneath.  Two-packet streams keep the whole allocation
         * (EXP2742 run A: proven). */
        mdl = (st->AcxPackets == 1u) ? (ULONG)ROUND_TO_PAGES(st->PacketBytes) : (ULONG)b->Bytes;
        if (mdl > b->Bytes) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (st->AcxPackets == 1u)
            st->Rcpt.BufferFlags |= 2u;
        b->Mdl = IoAllocateMdl(b->Va, mdl, FALSE, FALSE, NULL);
        if (!b->Mdl) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        MmBuildMdlForNonPagedPool(b->Mdl);
        ACX_RTPACKET_INIT(&packets[i]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[i].RtPacketBuffer, b->Mdl, mdl);
        packets[i].RtPacketOffset = 0;
        packets[i].RtPacketSize = st->PacketBytes;
        st->Rcpt.MdlBytes[i] = mdl;
        st->Rcpt.RtOffset[i] = 0;
    }
    if (!NT_SUCCESS(status)) {
        st->Rcpt.AllocStatus = status;
        AaPacketsFree(Ctx, Dir); /* the model drops the token on failure */
    }
    return status;
}

/* Model ALLOC: token + PK_ALLOC, MAP now if the DART is available (else at D0Entry). */
static NTSTATUS AaEvtAllocateRtPackets(ACXSTREAM Stream, ULONG PacketCount, ULONG PacketSize,
                                       PACX_RTPACKET *Packets)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    AA_STREAM_STATE *st = StrmOf(Stream);
    NTSTATUS status;

    ULONG buffers = 0, chunk;

    /* MS Learn EVT_ACX_STREAM_ALLOCATE_RTPACKETS: PacketCount 1 (timer-driven) or 2 (event-driven).  0.1.12.5
     * accepted only 2 (EXP2739: 55 stream creates, none reached allocation). */
    st->Rcpt.AcxPackets = PacketCount;
    st->Rcpt.PacketSize = PacketSize;
    chunk = AaRtChunkBytes(PacketCount, PacketSize, AA_FRAME_BYTES, sc->Dev->Machine->dma_window_bytes, &buffers);
    st->Rcpt.ChunkBytes = chunk;
    if (!chunk) {
        AaStreamNote(sc->Dev, sc->Dir, AA_SS_ALLOC, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    if (st->RtArray || st->Packets[0].Raw || st->Packets[1].Raw) {
        AaStreamNote(sc->Dev, sc->Dir, AA_SS_ALLOC, STATUS_DEVICE_BUSY);
        return STATUS_DEVICE_BUSY; /* the model refuses too; keeps PacketBytes untouched */
    }
    st->PacketBytes = PacketSize;
    st->AcxPackets = PacketCount;
    st->ChunkBytes = chunk;
    status = AaModelSubmit(sc->Dev, AA_ME_ALLOC, sc->Dir, sc->Id);
    if (!NT_SUCCESS(status)) {
        (VOID)AaModelSubmit(sc->Dev, AA_ME_FREE, sc->Dir, sc->Id); /* undo: unmap + free */
        AaStreamNote(sc->Dev, sc->Dir, AA_SS_ALLOC, status);
        return status;
    }
    *Packets = (PACX_RTPACKET)st->RtArray;
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_ALLOC, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

/* Model FREE: drop the token (STOP, UNMAP, PK_FREE follow).  Legal in any order
 * with cleanup and with device ReleaseHardware (memory-only then). */
static VOID AaEvtFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets, ULONG PacketCount)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);

    UNREFERENCED_PARAMETER(Packets);
    UNREFERENCED_PARAMETER(PacketCount);
    (VOID)AaModelSubmit(sc->Dev, AA_ME_FREE, sc->Dir, sc->Id);
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_FREE, STATUS_SUCCESS);
}

/*
 * Model CLEANUP (order-independent: releases if ACX did not, drops the packet
 * token if FreeRtPackets has not come).  Needs PASSIVE_LEVEL for LinkLock; if
 * ACX deletes the object above it, the model event is deferred to
 * AaCleanupWork and the slot stays BUSY until then.  The DPC stops notifying
 * this object at once.
 */
static VOID AaEvtStreamCleanup(WDFOBJECT Object)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext((ACXSTREAM)Object);
    PAA_DEVICE_CONTEXT dev = sc->Dev;
    AA_STREAM_STATE *st;

    if (!dev || !sc->OwnsSlot)
        return; /* create failed before the context was filled */
    sc->OwnsSlot = FALSE;
    st = &dev->Strm[sc->Dir];
    WdfSpinLockAcquire(dev->StreamLock);
    if (st->Stream == (ACXSTREAM)Object)
        st->Stream = NULL;
    WdfSpinLockRelease(dev->StreamLock);
    AaStreamNote(dev, sc->Dir, AA_SS_CLEANUP, STATUS_SUCCESS); /* written only at PASSIVE_LEVEL */
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
#ifdef AA_SPEAKER_PROTECTION
        if (sc->Dir == AA_RT_SPEAKER)
            AaSpeakerEvent(dev, AA_SE_CLEANUP); /* down: speaker model first */
#endif
        (VOID)AaModelSubmit(dev, AA_ME_CLEANUP, sc->Dir, sc->Id);
    } else {
        WdfSpinLockAcquire(dev->StreamLock);
        st->CleanupId = sc->Id;
        st->CleanupPending = TRUE;
        InterlockedIncrement(&dev->CleanupDeferred); /* receipt: H3 settles the cleanup IRQL */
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
        ULONG id;
        WdfSpinLockAcquire(dev->StreamLock);
        pending = dev->Strm[d].CleanupPending;
        id = dev->Strm[d].CleanupId;
        dev->Strm[d].CleanupPending = FALSE;
        WdfSpinLockRelease(dev->StreamLock);
        if (pending) {
#ifdef AA_SPEAKER_PROTECTION
            if (d == AA_RT_SPEAKER)
                AaSpeakerEvent(dev, AA_SE_CLEANUP);
#endif
            (VOID)AaModelSubmit(dev, AA_ME_CLEANUP, (enum aa_rt_dir)d, id);
        }
    }
}

static NTSTATUS AaEvtStreamPrepareHardware(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    NTSTATUS status = AaModelSubmit(sc->Dev, AA_ME_PREPARE, sc->Dir, sc->Id);
#ifdef AA_SPEAKER_PROTECTION
    if (NT_SUCCESS(status) && sc->Dir == AA_RT_SPEAKER) {
        status = AaSpeakerStreamEvent(sc->Dev, AA_SE_PREPARE); /* up: device first, then the speaker link */
        if (!NT_SUCCESS(status))
            (VOID)AaModelSubmit(sc->Dev, AA_ME_RELEASE, sc->Dir, sc->Id);
    }
#endif
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_PREPARE, status);
    return status;
}

static NTSTATUS AaEvtStreamReleaseHardware(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
#ifdef AA_SPEAKER_PROTECTION
    if (sc->Dir == AA_RT_SPEAKER)
        (VOID)AaSpeakerStreamEvent(sc->Dev, AA_SE_RELEASE); /* down: amps, SDZ, link first */
#endif
    (VOID)AaModelSubmit(sc->Dev, AA_ME_RELEASE, sc->Dir, sc->Id);
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_RELEASE, STATUS_SUCCESS);
    return STATUS_SUCCESS; /* the slot stays owned until AaEvtStreamCleanup */
}

static NTSTATUS AaEvtStreamRun(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    NTSTATUS status = AaModelSubmit(sc->Dev, AA_ME_RUN, sc->Dir, sc->Id); /* idempotent; starts with IRQ + mapped DMA */
#ifdef AA_SPEAKER_PROTECTION
    if (NT_SUCCESS(status) && sc->Dir == AA_RT_SPEAKER) {
        status = AaSpeakerStreamEvent(sc->Dev, AA_SE_RUN); /* the grant is in place: data, ACTIVE, ceiling */
        if (!NT_SUCCESS(status)) {
            (VOID)AaSpeakerStreamEvent(sc->Dev, AA_SE_PAUSE); /* ACX keeps the stream paused */
            (VOID)AaModelSubmit(sc->Dev, AA_ME_PAUSE, sc->Dir, sc->Id);
        }
    }
#endif
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_RUN, status);
    return status;
}

static NTSTATUS AaEvtStreamPause(ACXSTREAM Stream)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    AA_STREAM_STATE *st = StrmOf(Stream);
    ULONGLONG done, qpc;

#ifdef AA_SPEAKER_PROTECTION
    if (sc->Dir == AA_RT_SPEAKER)
        (VOID)AaSpeakerStreamEvent(sc->Dev, AA_SE_PAUSE); /* down: floor, shutdown, data stop first */
#endif
    (VOID)AaModelSubmit(sc->Dev, AA_ME_PAUSE, sc->Dir, sc->Id);
    Snap(Stream, &done, &qpc);
    st->Rcpt.CompletedAtPause = done;
    st->Rcpt.AdmacErrors = st->AdmacErrors;
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_PAUSE, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize, ULONG *Delay)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    /* The FIFO limit programmed by AaAdmacPlanChannelSetup (same derivation). */
    *FifoSize = AaAdmacFifoBytes(AA_HP_CONTAINER_BYTES);
    *Delay = 0;
    AaStreamNote(sc->Dev, sc->Dir, AA_SS_HWLAT, STATUS_SUCCESS);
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

    AA_STREAM_STATE *st = StrmOf(Stream);
    ULONG per = (st->ChunkBytes && st->ChunkBytes < st->PacketBytes) ? st->PacketBytes / st->ChunkBytes : 1u;

    Snap(Stream, &done, &qpc);
    *CurrentPacket = (ULONG)(done / per); /* ACX packets: one packet may be two DMA chunks (timer-driven) */
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetPresentationPosition(ACXSTREAM Stream, PULONGLONG PositionInBlocks,
                                             PULONGLONG QpcPosition)
{
    PAA_DEVICE_CONTEXT dev = AaGetStreamContext(Stream)->Dev;

    /* 0.1.12.10: the DMA's own progress (channel residue, Linux method), not whole chunks (EXP2743 browser
     * stutter: 26.67 ms steps against the engine's 10 ms period).  Fallback to the chunk step is counted. */
    WdfSpinLockAcquire(dev->StreamLock);
    AaAdmacPosition(dev, StrmOf(Stream), PositionInBlocks, QpcPosition);
    WdfSpinLockRelease(dev->StreamLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AaEvtGetCapturePacket(ACXSTREAM Stream, PULONG LastCapturePacket, PULONGLONG QPCPacketStart,
                                      PBOOLEAN MoreData)
{
    PAA_STREAM_CONTEXT sc = AaGetStreamContext(Stream);
    ULONGLONG done, qpc;
    LARGE_INTEGER freq;
    uint32_t last;

    AA_STREAM_STATE *st = StrmOf(Stream);
    ULONG per = (st->ChunkBytes && st->ChunkBytes < st->PacketBytes) ? st->PacketBytes / st->ChunkBytes : 1u;

    Snap(Stream, &done, &qpc);
    *MoreData = FALSE;
    if (AaRtLastCapturePacket(done / per, &last)) /* ACX packets, not DMA chunks */
        return STATUS_DEVICE_NOT_READY; /* nothing captured yet */
    (VOID)KeQueryPerformanceCounter(&freq);
    *LastCapturePacket = last;
    *QPCPacketStart = AaRtPacketStartQpc(qpc, StrmOf(Stream)->PacketBytes, AA_FRAME_BYTES, sc->Rate,
                                         (uint64_t)freq.QuadPart);
    return STATUS_SUCCESS;
}
