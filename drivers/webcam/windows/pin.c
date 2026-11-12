/* AppleIsp AVStream filter: one video capture pin, NV12 1280x720 @ 30 fps.
 * Layout follows the KS structures in the pinned SDK 10.0.26100 ks.h /
 * ksmedia.h.  Stage 2 only; stages 0/1 expose the filter but refuse to run. */
#include "appleisp.h"

#define NV12_FOURCC 0x3231564Eu /* 'NV12' */
#define FRAME_100NS (10000000ll / AISP_FPS)

static const KS_DATARANGE_VIDEO Nv12Range = {
    .DataRange = {
        .FormatSize = sizeof(KS_DATARANGE_VIDEO),
        .Flags = 0,
        .SampleSize = AISP_FRAME_BYTES,
        .Reserved = 0,
        .MajorFormat = {STATIC_KSDATAFORMAT_TYPE_VIDEO},
        .SubFormat = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}},
        .Specifier = {STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO},
    },
    .bFixedSizeSamples = TRUE,
    .bTemporalCompression = FALSE,
    .StreamDescriptionFlags = KS_VIDEOSTREAM_CAPTURE,
    .MemoryAllocationFlags = 0,
    .ConfigCaps = {
        .guid = {STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO},
        .VideoStandard = KS_AnalogVideo_None,
        .InputSize = {AISP_WIDTH, AISP_HEIGHT},
        .MinCroppingSize = {AISP_WIDTH, AISP_HEIGHT},
        .MaxCroppingSize = {AISP_WIDTH, AISP_HEIGHT},
        .CropGranularityX = 1,
        .CropGranularityY = 1,
        .CropAlignX = 1,
        .CropAlignY = 1,
        .MinOutputSize = {AISP_WIDTH, AISP_HEIGHT},
        .MaxOutputSize = {AISP_WIDTH, AISP_HEIGHT},
        .OutputGranularityX = 1,
        .OutputGranularityY = 1,
        .MinFrameInterval = FRAME_100NS,
        .MaxFrameInterval = FRAME_100NS,
        .MinBitsPerSecond = (LONG)(8u * AISP_FRAME_BYTES * AISP_FPS),
        .MaxBitsPerSecond = (LONG)(8u * AISP_FRAME_BYTES * AISP_FPS),
    },
    .VideoInfoHeader = {
        .rcSource = {0, 0, 0, 0},
        .rcTarget = {0, 0, 0, 0},
        .dwBitRate = 8u * AISP_FRAME_BYTES * AISP_FPS,
        .dwBitErrorRate = 0,
        .AvgTimePerFrame = FRAME_100NS,
        .bmiHeader = {
            .biSize = sizeof(KS_BITMAPINFOHEADER),
            .biWidth = AISP_WIDTH,
            .biHeight = AISP_HEIGHT,
            .biPlanes = 1,
            .biBitCount = 12,
            .biCompression = NV12_FOURCC,
            .biSizeImage = AISP_FRAME_BYTES,
        },
    },
};

static const PKSDATARANGE CaptureRanges[] = {(PKSDATARANGE)&Nv12Range};

BOOLEAN AispCopyReadyFrame(PAISP_DEVICE Dev, PUCHAR Dst, ULONG DstSize)
{
    KIRQL irql;
    BOOLEAN copied = FALSE;
    if (DstSize < AISP_FRAME_BYTES)
        return FALSE;
    KeAcquireSpinLock(&Dev->StreamLock, &irql);
    /* Privacy: frames leave the driver only while the sensor channel runs. */
    if (aisp_stream_may_deliver(Dev->Stream) && Dev->ReadyFrame >= 0) {
        RtlCopyMemory(Dst, Dev->Staging[Dev->ReadyFrame], AISP_FRAME_BYTES);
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
    UNREFERENCED_PARAMETER(Irp);
#if AISP_STAGE < 2
    UNREFERENCED_PARAMETER(Pin);
    return STATUS_DEVICE_NOT_READY;
#else
    PAISP_DEVICE dev = PinDevice(Pin);
    if (dev->Pin != NULL)
        return STATUS_DEVICE_BUSY;
    dev->Pin = Pin;
    return STATUS_SUCCESS;
#endif
}

static NTSTATUS PinClose(PKSPIN Pin, PIRP Irp)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    UNREFERENCED_PARAMETER(Irp);
    AispHwStopStream(dev);
    dev->Pin = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS PinSetDeviceState(PKSPIN Pin, KSSTATE To, KSSTATE From)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    /* The sensor channel runs only from ACQUIRE to STOP; leaving it powers
     * the ISP down (firmware, sensor clock, ISP power domains). */
    if (From == KSSTATE_STOP && To == KSSTATE_ACQUIRE)
        return AispHwStartStream(dev);
    if (To == KSSTATE_STOP)
        AispHwStopStream(dev);
    return STATUS_SUCCESS;
}

static NTSTATUS PinSetDataFormat(PKSPIN Pin, PKSDATAFORMAT OldFormat, PKSMULTIPLE_ITEM OldAttributeList,
                                 const KSDATARANGE *DataRange, const KSATTRIBUTE_LIST *AttributeRange)
{
    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributeList);
    UNREFERENCED_PARAMETER(AttributeRange);
    if (DataRange != (const KSDATARANGE *)&Nv12Range ||
        Pin->ConnectionFormat->FormatSize < sizeof(KS_DATAFORMAT_VIDEOINFOHEADER))
        return STATUS_NO_MATCH;
    const KS_DATAFORMAT_VIDEOINFOHEADER *f = (const KS_DATAFORMAT_VIDEOINFOHEADER *)Pin->ConnectionFormat;
    const KS_BITMAPINFOHEADER *b = &f->VideoInfoHeader.bmiHeader;
    if (b->biWidth != (LONG)AISP_WIDTH || (b->biHeight != (LONG)AISP_HEIGHT && b->biHeight != -(LONG)AISP_HEIGHT) ||
        b->biCompression != NV12_FOURCC || b->biSizeImage < AISP_FRAME_BYTES)
        return STATUS_NO_MATCH;
    return STATUS_SUCCESS;
}

static NTSTATUS PinProcess(PKSPIN Pin)
{
    PAISP_DEVICE dev = PinDevice(Pin);
    PKSSTREAM_POINTER sp = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (sp == NULL)
        return STATUS_SUCCESS;
    if (!AispCopyReadyFrame(dev, sp->StreamHeader->Data, sp->OffsetOut.Remaining)) {
        KsStreamPointerUnlock(sp, FALSE);
        return STATUS_PENDING; /* woken by KsPinAttemptProcessing from the DPC */
    }
    sp->StreamHeader->DataUsed = AISP_FRAME_BYTES;
    sp->StreamHeader->Duration = FRAME_100NS;
    sp->StreamHeader->OptionsFlags |= KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;
    KsStreamPointerAdvanceOffsetsAndUnlock(sp, 0, AISP_FRAME_BYTES, TRUE);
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

static const KSALLOCATOR_FRAMING_EX CaptureFraming = {
    .CountItems = 1,
    .PinFlags = 0,
    .OutputCompression = {1, 1, 0},
    .PinWeight = 0,
    .FramingItem = {{
        .MemoryType = {STATIC_KSMEMORY_TYPE_KERNEL_PAGED},
        .BusType = {STATIC_GUID_NULL},
        .MemoryFlags = 0,
        .BusFlags = 0,
        .Flags = KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
        .Frames = 2,
        .FileAlignment = FILE_LONG_ALIGNMENT,
        .MemoryTypeWeight = 0,
        .PhysicalRange = {AISP_FRAME_BYTES, AISP_FRAME_BYTES, 0},
        .FramingRange = {{AISP_FRAME_BYTES, AISP_FRAME_BYTES, 0}, 0, 0},
    }},
};

static const GUID CaptureCategory = {STATIC_PINNAME_VIDEO_CAPTURE};

static const KSPIN_DESCRIPTOR_EX CapturePins[] = {{
    .Dispatch = &CaptureDispatch,
    .AutomationTable = NULL,
    .PinDescriptor = {
        .InterfacesCount = 0,
        .Interfaces = NULL,
        .MediumsCount = 0,
        .Mediums = NULL,
        .DataRangesCount = RTL_NUMBER_OF(CaptureRanges),
        .DataRanges = CaptureRanges,
        .DataFlow = KSPIN_DATAFLOW_OUT,
        .Communication = KSPIN_COMMUNICATION_BOTH,
        .Category = &CaptureCategory,
        .Name = &CaptureCategory,
    },
    .Flags = KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY | KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING,
    .InstancesPossible = 1,
    .InstancesNecessary = 1,
    .AllocatorFraming = &CaptureFraming,
    .IntersectHandler = NULL, /* default intersection on the single fixed range */
}};

static const GUID FilterCategories[] = {
    {STATIC_KSCATEGORY_CAPTURE},
    {STATIC_KSCATEGORY_VIDEO},
    {STATIC_KSCATEGORY_VIDEO_CAMERA},
};

/* KSNAME_Filter is the "GLOBAL" reference string the INF interfaces use. */
static const GUID AispFilterReference = {STATIC_KSNAME_Filter};

const KSFILTER_DESCRIPTOR AispFilterDescriptor = {
    .Dispatch = NULL,
    .AutomationTable = NULL,
    .Version = KSFILTER_DESCRIPTOR_VERSION,
    .Flags = 0,
    .ReferenceGuid = &AispFilterReference,
    .PinDescriptorsCount = RTL_NUMBER_OF(CapturePins),
    .PinDescriptorSize = sizeof(KSPIN_DESCRIPTOR_EX),
    .PinDescriptors = CapturePins,
    .CategoriesCount = RTL_NUMBER_OF(FilterCategories),
    .Categories = FilterCategories,
    .NodeDescriptorsCount = 0,
    .NodeDescriptorSize = sizeof(KSNODE_DESCRIPTOR),
    .NodeDescriptors = NULL,
    .ConnectionsCount = 0,
    .Connections = NULL,
    .ComponentId = NULL,
};
