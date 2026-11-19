/* AppleIsp AVStream filter: one video capture pin with NV12 ranges chosen by
 * the core from the detected sensor's presets (one fixed format while
 * AISP_FIXED_FORMAT, else every preset), 30 fps.  Structures follow
 * the pinned SDK 10.0.26100 ks.h / ksmedia.h.  The filter factory is created
 * in StartDevice after sensor detection (stage 2 only). */
#include "appleisp.h"

#define NV12_FOURCC 0x3231564Eu /* 'NV12' */
#define FRAME_100NS (10000000ll / AISP_FPS)

static const GUID Nv12Subtype = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

static ULONG PresetFrameBytes(const struct aisp_preset *p)
{
    return aisp_nv12_luma_size(p->out_w, p->out_h) + aisp_nv12_chroma_size(p->out_w, p->out_h);
}

static VOID FillRange(KS_DATARANGE_VIDEO *r, const struct aisp_preset *p)
{
    const ULONG bytes = PresetFrameBytes(p);
    const GUID video = {STATIC_KSDATAFORMAT_TYPE_VIDEO};
    const GUID vinfo = {STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO};
    RtlZeroMemory(r, sizeof(*r));
    r->DataRange.FormatSize = sizeof(KS_DATARANGE_VIDEO);
    r->DataRange.SampleSize = bytes;
    r->DataRange.MajorFormat = video;
    r->DataRange.SubFormat = Nv12Subtype;
    r->DataRange.Specifier = vinfo;
    r->bFixedSizeSamples = TRUE;
    r->bTemporalCompression = FALSE;
    r->StreamDescriptionFlags = KS_VIDEOSTREAM_CAPTURE;
    r->ConfigCaps.guid = vinfo;
    r->ConfigCaps.VideoStandard = KS_AnalogVideo_None;
    r->ConfigCaps.InputSize.cx = (LONG)p->out_w;
    r->ConfigCaps.InputSize.cy = (LONG)p->out_h;
    r->ConfigCaps.MinCroppingSize = r->ConfigCaps.InputSize;
    r->ConfigCaps.MaxCroppingSize = r->ConfigCaps.InputSize;
    r->ConfigCaps.MinOutputSize = r->ConfigCaps.InputSize;
    r->ConfigCaps.MaxOutputSize = r->ConfigCaps.InputSize;
    r->ConfigCaps.CropGranularityX = r->ConfigCaps.CropGranularityY = 1;
    r->ConfigCaps.CropAlignX = r->ConfigCaps.CropAlignY = 1;
    r->ConfigCaps.OutputGranularityX = r->ConfigCaps.OutputGranularityY = 1;
    r->ConfigCaps.MinFrameInterval = r->ConfigCaps.MaxFrameInterval = FRAME_100NS;
    r->ConfigCaps.MinBitsPerSecond = r->ConfigCaps.MaxBitsPerSecond = (LONG)(8u * bytes * AISP_FPS);
    r->VideoInfoHeader.dwBitRate = 8u * bytes * AISP_FPS;
    r->VideoInfoHeader.AvgTimePerFrame = FRAME_100NS;
    r->VideoInfoHeader.bmiHeader.biSize = sizeof(KS_BITMAPINFOHEADER);
    r->VideoInfoHeader.bmiHeader.biWidth = (LONG)p->out_w;
    r->VideoInfoHeader.bmiHeader.biHeight = (LONG)p->out_h;
    r->VideoInfoHeader.bmiHeader.biPlanes = 1;
    r->VideoInfoHeader.bmiHeader.biBitCount = 12;
    r->VideoInfoHeader.bmiHeader.biCompression = NV12_FOURCC;
    r->VideoInfoHeader.bmiHeader.biSizeImage = bytes;
}

BOOLEAN AispCopyReadyFrame(PAISP_DEVICE Dev, PUCHAR Dst, ULONG DstSize)
{
    KIRQL irql;
    BOOLEAN copied = FALSE;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    /* Privacy: frames leave the driver only while the sensor channel runs. */
    if (aisp_stream_may_deliver(Dev->Stream) && Dev->ReadyFrame >= 0 && DstSize >= Dev->FrameBytes) {
        RtlCopyMemory(Dst, Dev->Staging[Dev->ReadyFrame], Dev->FrameBytes);
        Dev->ReadyFrame = -1;
        Dev->FramesDelivered++;
        copied = TRUE;
    }
    KeReleaseSpinLock(&Dev->StreamLock, irql);
    return copied;
}

static PAISP_DEVICE PinDevice(PKSPIN Pin)
{
    return KsPinGetDevice(Pin)->Context;
}

static NTSTATUS PinCreate(PKSPIN Pin, PIRP Irp)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    NTSTATUS status = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(Irp);
    /* Review P8: KS serializes pin creation per filter instance (the filter
     * control mutex), but every open of the filter interface is a separate
     * filter instance, so two pins of this one device can be created
     * concurrently.  dev->Pin is device state: StateLock (order KS control
     * mutex -> StateLock, as PinSetDeviceState). */
    AispStateLock(dev);
    if (dev->Pin != NULL)
        status = STATUS_DEVICE_BUSY;
    else
        dev->Pin = Pin;
    AispStateUnlock(dev);
    return status;
}

static NTSTATUS PinClose(PKSPIN Pin, PIRP Irp)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    UNREFERENCED_PARAMETER(Irp);
    AispStateLock(dev);
    dev->ClientAcquired = FALSE;
    AispHwStopStream(dev); /* quiesces the DPC before Pin goes away */
    dev->Pin = NULL;
    AispStateUnlock(dev);
    return STATUS_SUCCESS;
}

static NTSTATUS PinSetDeviceState(PKSPIN Pin, KSSTATE To, KSSTATE From)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    /* The sensor channel runs only from ACQUIRE to STOP; leaving it powers
     * the ISP down (firmware, sensor clock, ISP power domains). */
    if (From == KSSTATE_STOP && To == KSSTATE_ACQUIRE) {
        AispStateLock(dev);
        AispHwAcquire(dev); /* core aisp_policy_acquire: the only place that admits CH_START, clears a past fault */
        NTSTATUS status = AispHwStartStream(dev);
        if (!NT_SUCCESS(status))
            dev->ClientAcquired = FALSE;
        AispStateUnlock(dev);
        AispWriteReceipt(dev, NT_SUCCESS(status) ? L"stream-started" : L"stream-start", status);
        return status;
    }
    if (To == KSSTATE_STOP) {
        AispStateLock(dev);
        dev->ClientAcquired = FALSE;
        AispHwStopStream(dev);
        AispStateUnlock(dev);
        AispWriteReceipt(dev, L"stream-stopped", STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

/* Picks the sensor preset whose range the connection format came from. */
static NTSTATUS PinSetDataFormat(PKSPIN Pin, PKSDATAFORMAT OldFormat, PKSMULTIPLE_ITEM OldAttributeList,
                                 const KSDATARANGE *DataRange, const KSATTRIBUTE_LIST *AttributeRange)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributeList);
    UNREFERENCED_PARAMETER(AttributeRange);
    NTSTATUS status = STATUS_NO_MATCH;
    /* Round 2, R6: the preset is device state.  A second filter instance's
     * pin (refused later in PinCreate) must not change it, and no format
     * changes while a channel is held: check and set under StateLock. */
    AispStateLock(dev);
    if ((dev->Pin != NULL && dev->Pin != Pin) || dev->Stream != AISP_STREAM_IDLE) {
        AispStateUnlock(dev);
        return STATUS_DEVICE_BUSY;
    }
    if (Pin->ConnectionFormat->FormatSize < sizeof(KS_DATAFORMAT_VIDEOINFOHEADER)) {
        AispStateUnlock(dev);
        return STATUS_NO_MATCH;
    }
    const KS_DATAFORMAT_VIDEOINFOHEADER *f = (const KS_DATAFORMAT_VIDEOINFOHEADER *)Pin->ConnectionFormat;
    const KS_BITMAPINFOHEADER *b = &f->VideoInfoHeader.bmiHeader;
    for (ULONG i = 0; i < dev->RangeCount; i++) {
        const struct aisp_preset *p = dev->RangePreset[i];
        if (DataRange != dev->RangePtr[i] || p == NULL)
            continue;
        if (b->biWidth == (LONG)p->out_w && (b->biHeight == (LONG)p->out_h || b->biHeight == -(LONG)p->out_h) &&
            b->biCompression == NV12_FOURCC && b->biSizeImage >= PresetFrameBytes(p)) {
            dev->Preset = p;
            status = STATUS_SUCCESS;
        }
        break;
    }
    AispStateUnlock(dev);
    return status;
}

static NTSTATUS PinProcess(PKSPIN Pin)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    /* Review P3: after a DART-fault teardown the pin reports a device error
     * instead of waiting for frames that will not come. */
    if (InterlockedCompareExchange(&dev->DeviceFault, 0, 0) != 0)
        return STATUS_DEVICE_HARDWARE_ERROR;
    PKSSTREAM_POINTER sp = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (sp == NULL)
        return STATUS_SUCCESS;
    /* OffsetOut.Data is the system-space mapping of the locked frame; the
     * header's Data may be a user-mode address of an arbitrary process
     * (cross-review finding 2). */
    if (sp->OffsetOut.Data == NULL || !AispCopyReadyFrame(dev, sp->OffsetOut.Data, sp->OffsetOut.Remaining)) {
        KsStreamPointerUnlock(sp, FALSE);
        return STATUS_PENDING; /* woken by KsPinAttemptProcessing from the DPC */
    }
    sp->StreamHeader->DataUsed = dev->FrameBytes;
    sp->StreamHeader->Duration = FRAME_100NS;
    sp->StreamHeader->OptionsFlags |= KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;
    KsStreamPointerAdvanceOffsetsAndUnlock(sp, 0, dev->FrameBytes, TRUE);
    return STATUS_SUCCESS;
}

/* Format negotiation (ks.h PFNKSINTERSECTHANDLEREX).  KS has already matched
 * major type, subtype and specifier of the caller's range against one of our
 * descriptor ranges (MatchingDataRange).  The result is the one format that
 * range describes: KSDATAFORMAT + KS_VIDEOINFOHEADER from our own range.  A
 * zero-sized buffer is a size query (STATUS_BUFFER_OVERFLOW).  A caller range
 * that names another frame size does not match.  Device state is not read. */
static NTSTATUS PinIntersect(PVOID Context, PIRP Irp, PKSP_PIN Pin, PKSDATARANGE DataRange,
                             PKSDATARANGE MatchingDataRange, ULONG DataBufferSize, PVOID Data, PULONG DataSize)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(Pin);
    const GUID vinfo = {STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO};
    if (MatchingDataRange->FormatSize < sizeof(KS_DATARANGE_VIDEO) ||
        !IsEqualGUID(&MatchingDataRange->Specifier, &vinfo))
        return STATUS_NO_MATCH;
    const KS_DATARANGE_VIDEO *ours = (const KS_DATARANGE_VIDEO *)MatchingDataRange;
    if (DataRange->FormatSize >= sizeof(KS_DATARANGE_VIDEO)) {
        const KS_DATARANGE_VIDEO *theirs = (const KS_DATARANGE_VIDEO *)DataRange;
        LONG h = theirs->VideoInfoHeader.bmiHeader.biHeight;
        if (theirs->VideoInfoHeader.bmiHeader.biWidth != ours->VideoInfoHeader.bmiHeader.biWidth ||
            (h != ours->VideoInfoHeader.bmiHeader.biHeight && -h != ours->VideoInfoHeader.bmiHeader.biHeight))
            return STATUS_NO_MATCH;
    }
    const ULONG size = (ULONG)(sizeof(KSDATAFORMAT) + KS_SIZE_VIDEOHEADER(&ours->VideoInfoHeader));
    if (DataBufferSize == 0) {
        *DataSize = size;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (DataBufferSize < size)
        return STATUS_BUFFER_TOO_SMALL;
    KS_DATAFORMAT_VIDEOINFOHEADER *f = Data;
    RtlZeroMemory(f, size);
    RtlCopyMemory(&f->DataFormat, &ours->DataRange, sizeof(KSDATAFORMAT));
    f->DataFormat.FormatSize = size;
    f->DataFormat.SampleSize = ours->VideoInfoHeader.bmiHeader.biSizeImage;
    RtlCopyMemory(&f->VideoInfoHeader, &ours->VideoInfoHeader, KS_SIZE_VIDEOHEADER(&ours->VideoInfoHeader));
    *DataSize = size;
    return STATUS_SUCCESS;
}

static const KSPIN_DISPATCH CaptureDispatch = {
    .Create = PinCreate,
    .Close = PinClose,
    .Process = PinProcess,
    .Reset = NULL,
    .SetDataFormat = PinSetDataFormat,
    .SetDeviceState = PinSetDeviceState,
    .Connect = NULL,
    .Disconnect = NULL,
    .Clock = NULL,
    .Allocator = NULL,
};

static const GUID CaptureCategory = {STATIC_PINNAME_VIDEO_CAPTURE};
static const GUID FilterCategories[] = {
    {STATIC_KSCATEGORY_CAPTURE},
    {STATIC_KSCATEGORY_VIDEO},
    {STATIC_KSCATEGORY_VIDEO_CAMERA},
};
/* KSNAME_Filter is the "GLOBAL" reference string the INF interfaces use. */
static const GUID AispFilterReference = {STATIC_KSNAME_Filter};

NTSTATUS AispCreateFilter(PAISP_DEVICE Dev)
{
    const struct aisp_sensor *s = Dev->SensorTable;
    ULONG maxBytes = 0;
    ULONG count = aisp_formats_select(s, AISP_FIXED_FORMAT != 0, Dev->RangePreset, AISP_MAX_PRESETS);
    if (count == 0)
        return STATUS_NOT_SUPPORTED;
    Dev->Ranges = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(KS_DATARANGE_VIDEO) * count, AISP_POOL_TAG);
    if (Dev->Ranges == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG i = 0; i < count; i++) {
        FillRange(&Dev->Ranges[i], Dev->RangePreset[i]);
        Dev->RangePtr[i] = (PKSDATARANGE)&Dev->Ranges[i];
        maxBytes = max(maxBytes, PresetFrameBytes(Dev->RangePreset[i]));
    }
    Dev->RangeCount = count;

    RtlZeroMemory(&Dev->Framing, sizeof(Dev->Framing));
    Dev->Framing.CountItems = 1;
    Dev->Framing.OutputCompression.RatioNumerator = 1;
    Dev->Framing.OutputCompression.RatioDenominator = 1;
    Dev->Framing.FramingItem[0].MemoryType = (GUID){STATIC_KSMEMORY_TYPE_KERNEL_PAGED};
    Dev->Framing.FramingItem[0].Flags = KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY;
    Dev->Framing.FramingItem[0].Frames = 2;
    Dev->Framing.FramingItem[0].FileAlignment = FILE_LONG_ALIGNMENT;
    Dev->Framing.FramingItem[0].PhysicalRange.MinFrameSize = maxBytes;
    Dev->Framing.FramingItem[0].PhysicalRange.MaxFrameSize = maxBytes;
    Dev->Framing.FramingItem[0].FramingRange.Range.MinFrameSize = maxBytes;
    Dev->Framing.FramingItem[0].FramingRange.Range.MaxFrameSize = maxBytes;

    RtlZeroMemory(&Dev->PinDesc, sizeof(Dev->PinDesc));
    Dev->PinDesc.Dispatch = &CaptureDispatch;
    Dev->PinDesc.PinDescriptor.DataRangesCount = Dev->RangeCount;
    Dev->PinDesc.PinDescriptor.DataRanges = Dev->RangePtr;
    Dev->PinDesc.PinDescriptor.DataFlow = KSPIN_DATAFLOW_OUT;
    Dev->PinDesc.PinDescriptor.Communication = KSPIN_COMMUNICATION_BOTH;
    Dev->PinDesc.PinDescriptor.Category = &CaptureCategory;
    Dev->PinDesc.PinDescriptor.Name = &CaptureCategory;
    Dev->PinDesc.Flags = KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY | KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING;
    Dev->PinDesc.InstancesPossible = 1;
    Dev->PinDesc.InstancesNecessary = 1;
    Dev->PinDesc.AllocatorFraming = &Dev->Framing;
    Dev->PinDesc.IntersectHandler = PinIntersect;

    RtlZeroMemory(&Dev->FilterDesc, sizeof(Dev->FilterDesc));
    Dev->FilterDesc.Version = KSFILTER_DESCRIPTOR_VERSION;
    Dev->FilterDesc.ReferenceGuid = &AispFilterReference;
    Dev->FilterDesc.PinDescriptorsCount = 1;
    Dev->FilterDesc.PinDescriptorSize = sizeof(KSPIN_DESCRIPTOR_EX);
    Dev->FilterDesc.PinDescriptors = &Dev->PinDesc;
    Dev->FilterDesc.CategoriesCount = RTL_NUMBER_OF(FilterCategories);
    Dev->FilterDesc.Categories = FilterCategories;
    Dev->FilterDesc.NodeDescriptorSize = sizeof(KSNODE_DESCRIPTOR);

    NTSTATUS status = KsCreateFilterFactory(Dev->KsDevice->FunctionalDeviceObject, &Dev->FilterDesc, L"GLOBAL",
                                            NULL, 0, NULL, NULL, &Dev->Factory);
    if (NT_SUCCESS(status))
        status = KsFilterFactorySetDeviceClassesState(Dev->Factory, TRUE);
    return status;
}

VOID AispFreeFilter(PAISP_DEVICE Dev)
{
    /* The factory belongs to the KS device and goes with it. */
    if (Dev->Ranges != NULL)
        ExFreePoolWithTag(Dev->Ranges, AISP_POOL_TAG);
    Dev->Ranges = NULL;
    Dev->RangeCount = 0;
}
