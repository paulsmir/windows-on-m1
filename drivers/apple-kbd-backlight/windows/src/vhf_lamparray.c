#include "kbdbl_device.h"

/*
 * HID LampArray (usage page 0x59) published through the Virtual HID
 * Framework, the route Microsoft documents for Dynamic Lighting devices
 * ("native FW implementation, or through a VHF driver").  All reports are
 * feature reports; their layout and parsing live in the portable core.
 * VHF calls these at IRQL <= DISPATCH_LEVEL (vhf.h).
 */

static VOID KbdblLampArrayGetFeature(PVOID ClientContext, VHFOPERATIONHANDLE Op,
                                     PVOID OpContext, PHID_XFER_PACKET Packet)
{
    PKBDBL_DEVICE_CONTEXT context = (PKBDBL_DEVICE_CONTEXT)ClientContext;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    USHORT lamp_id;
    int rc = KBDBL_EINVAL;

    UNREFERENCED_PARAMETER(OpContext);
    if (context && Packet && Packet->reportBuffer) {
        switch (Packet->reportId) {
        case KBDBL_RID_ATTRIBUTES:
            rc = kbdbl_build_attributes(&context->Geometry, Packet->reportBuffer,
                                        Packet->reportBufferLen);
            break;
        case KBDBL_RID_ATTR_RESPONSE:
            WdfSpinLockAcquire(context->Lock);
            lamp_id = context->RequestedLampId;
            /* Lamp attributes are read sequentially; there is one lamp. */
            context->RequestedLampId = 0;
            WdfSpinLockRelease(context->Lock);
            rc = kbdbl_build_lamp_attributes(&context->Geometry, lamp_id,
                                             Packet->reportBuffer,
                                             Packet->reportBufferLen);
            break;
        default:
            rc = KBDBL_EUNSUPPORTED;
            break;
        }
        status = rc == KBDBL_OK ? STATUS_SUCCESS :
                 rc == KBDBL_ESHORT ? STATUS_BUFFER_TOO_SMALL :
                 STATUS_INVALID_PARAMETER;
    }
    VhfAsyncOperationComplete(Op, status);
}

static VOID KbdblLampArraySetFeature(PVOID ClientContext, VHFOPERATIONHANDLE Op,
                                     PVOID OpContext, PHID_XFER_PACKET Packet)
{
    PKBDBL_DEVICE_CONTEXT context = (PKBDBL_DEVICE_CONTEXT)ClientContext;
    const UCHAR *buffer;
    SIZE_T length;
    USHORT lamp_id = 0;
    int rc = KBDBL_EINVAL;

    UNREFERENCED_PARAMETER(OpContext);
    if (!context || !Packet || !Packet->reportBuffer) {
        VhfAsyncOperationComplete(Op, STATUS_INVALID_PARAMETER);
        return;
    }
    buffer = Packet->reportBuffer;
    length = Packet->reportBufferLen;
    WdfSpinLockAcquire(context->Lock);
    switch (Packet->reportId) {
    case KBDBL_RID_ATTR_REQUEST:
        rc = kbdbl_parse_attr_request(buffer, length, &lamp_id);
        if (rc == KBDBL_OK)
            context->RequestedLampId = lamp_id;
        break;
    case KBDBL_RID_MULTI_UPDATE:
        rc = kbdbl_apply_multi_update(&context->State, buffer, length);
        break;
    case KBDBL_RID_RANGE_UPDATE:
        rc = kbdbl_apply_range_update(&context->State, buffer, length);
        break;
    case KBDBL_RID_CONTROL:
        rc = kbdbl_apply_control(&context->State, buffer, length);
        break;
    default:
        rc = KBDBL_EUNSUPPORTED;
        break;
    }
    if (rc == KBDBL_OK)
        KbdblApplyLocked(context);
    WdfSpinLockRelease(context->Lock);
    if (rc == KBDBL_OK)
        KbdblUpdatePowerReference(context);
    VhfAsyncOperationComplete(Op, rc == KBDBL_OK ? STATUS_SUCCESS :
                                  STATUS_INVALID_PARAMETER);
}

NTSTATUS KbdblLampArrayStart(PKBDBL_DEVICE_CONTEXT Context)
{
    VHF_CONFIG config;
    VHFHANDLE handle = NULL;
    NTSTATUS status;

    if (!Context || Context->Vhf)
        return STATUS_SUCCESS;
    VHF_CONFIG_INIT(&config, WdfDeviceWdmGetDeviceObject(Context->Device),
                    (USHORT)kbdbl_lamparray_descriptor_len,
                    (PUCHAR)kbdbl_lamparray_descriptor);
    config.VhfClientContext = Context;
    config.EvtVhfAsyncOperationGetFeature = KbdblLampArrayGetFeature;
    config.EvtVhfAsyncOperationSetFeature = KbdblLampArraySetFeature;
    status = VhfCreate(&config, &handle);
    if (!NT_SUCCESS(status))
        return status;
    status = VhfStart(handle);
    if (!NT_SUCCESS(status)) {
        VhfDelete(handle, TRUE);
        return status;
    }
    Context->Vhf = handle;
    return STATUS_SUCCESS;
}

VOID KbdblLampArrayStop(PKBDBL_DEVICE_CONTEXT Context)
{
    VHFHANDLE handle;

    if (!Context)
        return;
    handle = Context->Vhf;
    Context->Vhf = NULL;
    if (handle)
        VhfDelete(handle, TRUE);
}
