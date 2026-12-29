#include "apple_input_device.h"

static NTSTATUS AiKeyboardVhfPublish(PAI_DEVICE_CONTEXT Context,
                                     PUCHAR Descriptor, USHORT Length)
{
    VHF_CONFIG config;
    VHFHANDLE handle = NULL;
    NTSTATUS status;

    VHF_CONFIG_INIT(&config,
        WdfDeviceWdmGetDeviceObject(Context->Device), Length, Descriptor);
    config.VhfClientContext = Context;
    status = VhfCreate(&config, &handle);
    if (!NT_SUCCESS(status))
        return status;
    Context->KeyboardVhf = handle;
    status = VhfStart(handle);
    if (!NT_SUCCESS(status)) {
        Context->KeyboardVhf = NULL;
        VhfDelete(handle, TRUE);
    }
    return status;
}

NTSTATUS AiKeyboardVhfStart(PAI_DEVICE_CONTEXT Context)
{
    const struct ai_descriptor_slot *descriptor;
    size_t length;
    NTSTATUS status;

    if (!Context || !Context->Device)
        return STATUS_INVALID_PARAMETER;
    descriptor = ai_descriptor_store_get(&Context->Descriptors, 1);
    if (!descriptor || !Context->KeyboardInputContract.valid)
        return STATUS_DEVICE_NOT_READY;
    if (Context->KeyboardVhf)
        return STATUS_SUCCESS;

    /* The hardware descriptor has no volume, mute or brightness usages: give
     * Windows a copy with one Consumer collection added.  Unsupported layout
     * or MediaKeys = 0: the hardware descriptor as it is. */
    RtlZeroMemory(&Context->MediaMap, sizeof(Context->MediaMap));
    RtlZeroMemory(&Context->MediaState, sizeof(Context->MediaState));
    RtlZeroMemory(&Context->MediaDelivery, sizeof(Context->MediaDelivery));
    length = 0;
    if (Context->MediaKeys)
        length = ai_media_descriptor_build(
            descriptor->bytes, descriptor->length,
            Context->KeyboardVhfDescriptor,
            sizeof(Context->KeyboardVhfDescriptor), &Context->MediaMap);
    if (length != 0) {
        status = AiKeyboardVhfPublish(Context, Context->KeyboardVhfDescriptor,
                                      (USHORT)length);
        if (NT_SUCCESS(status)) {
            AiMediaRecordState(Context, 1);
            return status;
        }
        /* Never lose the keyboard over the media keys. */
        RtlZeroMemory(&Context->MediaMap, sizeof(Context->MediaMap));
        AiMediaRecordState(Context, (ULONG)status);
    } else {
        AiMediaRecordState(Context, 0);
    }
    return AiKeyboardVhfPublish(Context, (PUCHAR)descriptor->bytes,
                                descriptor->length);
}

NTSTATUS AiKeyboardVhfSubmit(PAI_DEVICE_CONTEXT Context,
                             const UCHAR *Report, SIZE_T Length)
{
    HID_XFER_PACKET packet;
    uint8_t report_id;

    if (!Context || !Context->KeyboardVhf)
        return STATUS_DEVICE_NOT_READY;
    if (!ai_hid_input_report_valid(&Context->KeyboardInputContract,
                                   Report, Length, &report_id))
        return STATUS_INVALID_BUFFER_SIZE;
    RtlZeroMemory(&packet, sizeof(packet));
    packet.reportBuffer = (PUCHAR)Report;
    packet.reportBufferLen = (ULONG)Length;
    packet.reportId = report_id;
    return VhfReadReportSubmit(Context->KeyboardVhf, &packet);
}

/* One report of the added Consumer collection (not part of the hardware's
 * input contract, so it has its own path). */
NTSTATUS AiKeyboardVhfSubmitMedia(PAI_DEVICE_CONTEXT Context,
                                  const UCHAR *Report)
{
    HID_XFER_PACKET packet;

    if (!Context || !Context->KeyboardVhf || !Context->MediaMap.valid)
        return STATUS_DEVICE_NOT_READY;
    RtlZeroMemory(&packet, sizeof(packet));
    packet.reportBuffer = (PUCHAR)Report;
    packet.reportBufferLen = AI_MEDIA_REPORT_SIZE;
    packet.reportId = Report[0];
    return VhfReadReportSubmit(Context->KeyboardVhf, &packet);
}

/* Called from the passive transport worker for every accepted keyboard
 * report.  Sends a media key change and returns the report to submit
 * (Filtered or the original). */
const UCHAR *AiKeyboardFilterMedia(PAI_DEVICE_CONTEXT Context,
                                   const UCHAR *Report, SIZE_T Length,
                                   UCHAR *Filtered)
{
    UCHAR media[AI_MEDIA_REPORT_SIZE];

    if (!Context->MediaMap.valid || !Report || Length == 0 ||
        Length > AI_HOTKEY_MAX_REPORT)
        return Report;
    if (ai_media_process(&Context->MediaMap, &Context->MediaState,
                         Context->MediaKeysFirst, Report, Length, Filtered,
                         media))
        AiVhfFrontendSubmitMedia(Context, media);
    else if (Context->MediaDelivery.pending)
        AiVhfFrontendSubmitMedia(Context, NULL);
    return Filtered;
}

VOID AiKeyboardVhfStop(PAI_DEVICE_CONTEXT Context)
{
    VHFHANDLE handle;

    if (!Context)
        return;
    handle = Context->KeyboardVhf;
    Context->KeyboardVhf = NULL;
    if (handle)
        VhfDelete(handle, TRUE);
}
