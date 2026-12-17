#include <initguid.h>
#include <wdmguid.h>
#include "apple_input_device.h"
#include "kbdbl_ioctl.h"

/*
 * Link from the keyboard to AppleKbdBacklight (ACPI\APPL0005):
 *   - Fn+F5 / Fn+F6 send IOCTL_KBDBL_STEP_LEVEL (-1 / +1);
 *   - any keyboard report sends IOCTL_KBDBL_KEYBOARD_ACTIVITY, at most once
 *     per AI_BACKLIGHT_ACTIVITY_INTERVAL, for the idle-off policy.
 * The backlight device is optional: without it nothing is sent and reports
 * pass unchanged.  Two independent switches (absent = on):
 *   Parameters\BacklightHotkeys = 0  no Fn+F5/F6, reports never filtered;
 *   Parameters\BacklightActivity = 0 no keyboard-activity IOCTL.
 * With both 0 the link is not started at all.
 */

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, AiBacklightLinkStart)
#pragma alloc_text(PAGE, AiBacklightLinkStop)
#pragma alloc_text(PAGE, AiBacklightLinkCreate)
#endif

#define AI_BACKLIGHT_ACTIVITY_INTERVAL (10LL * 1000 * 1000) /* 1 s in 100 ns */

static VOID AiBacklightCloseTarget(PAI_DEVICE_CONTEXT Context)
{
    WDFIOTARGET target;

    WdfWaitLockAcquire(Context->BacklightLock, NULL);
    target = Context->BacklightTarget;
    Context->BacklightTarget = NULL;
    WdfWaitLockRelease(Context->BacklightLock);
    if (target) {
        WdfIoTargetClose(target);
        WdfObjectDelete(target);
    }
}

static VOID AiBacklightRemoveComplete(WDFIOTARGET Target)
{
    PAI_DEVICE_CONTEXT context =
        AiGetDeviceContext(WdfIoTargetGetDevice(Target));
    AiBacklightCloseTarget(context);
}

static VOID AiBacklightOpenWork(WDFWORKITEM WorkItem)
{
    PAI_DEVICE_CONTEXT context =
        AiGetDeviceContext(WdfWorkItemGetParentObject(WorkItem));
    WDF_IO_TARGET_OPEN_PARAMS open;
    WDF_OBJECT_ATTRIBUTES attributes;
    WCHAR buffer[AI_BACKLIGHT_LINK_CHARS];
    UNICODE_STRING name;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    WdfWaitLockAcquire(context->BacklightLock, NULL);
    if (context->BacklightLinkStopped || context->BacklightTarget ||
        context->BacklightLinkName.Length == 0) {
        WdfWaitLockRelease(context->BacklightLock);
        return;
    }
    RtlCopyMemory(buffer, context->BacklightLinkBuffer,
                  context->BacklightLinkName.Length);
    name.Buffer = buffer;
    name.Length = context->BacklightLinkName.Length;
    name.MaximumLength = (USHORT)sizeof(buffer);
    WdfWaitLockRelease(context->BacklightLock);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = context->Device;
    status = WdfIoTargetCreate(context->Device, &attributes, &target);
    if (!NT_SUCCESS(status))
        return;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &name,
        GENERIC_READ | GENERIC_WRITE);
    open.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
    open.EvtIoTargetRemoveComplete = AiBacklightRemoveComplete;
    status = WdfIoTargetOpen(target, &open);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        return;
    }
    WdfWaitLockAcquire(context->BacklightLock, NULL);
    /* The link may have been stopped while the target was being opened. */
    if (!context->BacklightLinkStopped && !context->BacklightTarget) {
        context->BacklightTarget = target;
        target = NULL;
    }
    WdfWaitLockRelease(context->BacklightLock);
    if (target) {
        WdfIoTargetClose(target);
        WdfObjectDelete(target);
    }
}

static NTSTATUS AiBacklightInterfaceChange(PVOID Notification, PVOID Ctx)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION change = Notification;
    PAI_DEVICE_CONTEXT context = Ctx;
    USHORT length;

    if (!change || !context ||
        !IsEqualGUID(&change->Event, &GUID_DEVICE_INTERFACE_ARRIVAL) ||
        !change->SymbolicLinkName)
        return STATUS_SUCCESS;
    /* Opening a target from this callback can deadlock: defer it. */
    WdfWaitLockAcquire(context->BacklightLock, NULL);
    if (context->BacklightLinkStopped) {
        WdfWaitLockRelease(context->BacklightLock);
        return STATUS_SUCCESS;
    }
    length = change->SymbolicLinkName->Length;
    if (!context->BacklightTarget &&
        length <= sizeof(context->BacklightLinkBuffer)) {
        RtlCopyMemory(context->BacklightLinkBuffer,
                      change->SymbolicLinkName->Buffer, length);
        context->BacklightLinkName.Buffer = context->BacklightLinkBuffer;
        context->BacklightLinkName.Length = length;
        context->BacklightLinkName.MaximumLength =
            (USHORT)sizeof(context->BacklightLinkBuffer);
    }
    WdfWaitLockRelease(context->BacklightLock);
    WdfWorkItemEnqueue(context->BacklightOpenWork);
    return STATUS_SUCCESS;
}

static VOID AiBacklightRequestDone(WDFREQUEST Request, WDFIOTARGET Target,
                                   PWDF_REQUEST_COMPLETION_PARAMS Params,
                                   WDFCONTEXT Ctx)
{
    UNREFERENCED_PARAMETER(Target);
    UNREFERENCED_PARAMETER(Params);
    UNREFERENCED_PARAMETER(Ctx);
    WdfObjectDelete(Request);
}

static VOID AiBacklightSend(PAI_DEVICE_CONTEXT Context, ULONG Ioctl, LONG Value)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFREQUEST request = NULL;
    WDFMEMORY memory = NULL;
    WDFIOTARGET target;
    PLONG buffer = NULL;
    NTSTATUS status;

    WdfWaitLockAcquire(Context->BacklightLock, NULL);
    target = Context->BacklightTarget;
    if (target)
        WdfObjectReference(target);
    WdfWaitLockRelease(Context->BacklightLock);
    if (!target)
        return;

    /* Parent: the device, not the target.  A backlight removal deletes the
     * target (and would delete its children) while this worker may still be
     * formatting or sending; the reference above keeps the target handle
     * valid, the request is deleted here or by the completion routine. */
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Context->Device;
    status = WdfRequestCreate(&attributes, target, &request);
    if (NT_SUCCESS(status)) {
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = request;
        status = WdfMemoryCreate(&attributes, NonPagedPoolNx, 'lBiA',
                                 sizeof(LONG), &memory, (PVOID *)&buffer);
    }
    if (NT_SUCCESS(status)) {
        if (buffer)
            *buffer = Value;
        status = WdfIoTargetFormatRequestForIoctl(target, request, Ioctl,
                                                  memory, NULL, NULL, NULL);
    }
    if (NT_SUCCESS(status)) {
        WdfRequestSetCompletionRoutine(request, AiBacklightRequestDone, NULL);
        if (!WdfRequestSend(request, target, WDF_NO_SEND_OPTIONS))
            status = WdfRequestGetStatus(request);
        else
            request = NULL;           /* completion routine deletes it */
    }
    if (request)
        WdfObjectDelete(request);
    WdfObjectDereference(target);
    if (!NT_SUCCESS(status))
        InterlockedIncrement(&Context->BacklightSendFailures);
}

/* Called from the passive transport worker for every accepted keyboard
 * report.  Returns the report to submit (Filtered or the original). */
const UCHAR *AiBacklightFilterKeyboard(PAI_DEVICE_CONTEXT Context,
                                       const UCHAR *Report, SIZE_T Length,
                                       UCHAR *Filtered)
{
    const struct ai_descriptor_slot *descriptor;
    LONGLONG now;
    int step;

    if (!Report || Length == 0)
        return Report;
    if (Context->BacklightActivity) {
        now = (LONGLONG)KeQueryInterruptTime();
        if (now - Context->BacklightLastActivity >= AI_BACKLIGHT_ACTIVITY_INTERVAL) {
            Context->BacklightLastActivity = now;
            AiBacklightSend(Context, IOCTL_KBDBL_KEYBOARD_ACTIVITY, 0);
        }
    }
    if (!Context->BacklightHotkeys || Length > AI_HOTKEY_MAX_REPORT)
        return Report;
    if (!Context->HotkeyMapComputed) {
        descriptor = ai_descriptor_store_get(&Context->Descriptors, 1);
        if (!descriptor)
            return Report;
        Context->HotkeyMapStatus = ai_hotkey_map_from_descriptor(
            descriptor->bytes, descriptor->length, &Context->HotkeyMap);
        Context->HotkeyMapComputed = TRUE;
    }
    /* An invalid map passes reports unchanged (ai_hotkey_process copies). */
    step = ai_hotkey_process(&Context->HotkeyMap, &Context->HotkeyState,
                             Report, Length, Filtered);
    if (step)
        AiBacklightSend(Context, IOCTL_KBDBL_STEP_LEVEL, step);
    return Filtered;
}

/* AddDevice: the link's objects (children of the device).  No registration
 * here: a WDFDEVICE cleanup callback runs after the framework cleaned up these
 * children, so the link lives between self-managed I/O init and cleanup. */
NTSTATUS AiBacklightLinkCreate(PAI_DEVICE_CONTEXT Context)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_WORKITEM_CONFIG work;
    NTSTATUS status;

    PAGED_CODE();
    Context->BacklightLinkStopped = TRUE;   /* until AiBacklightLinkStart */
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Context->Device;
    status = WdfWaitLockCreate(&attributes, &Context->BacklightLock);
    if (!NT_SUCCESS(status))
        return status;
    WDF_WORKITEM_CONFIG_INIT(&work, AiBacklightOpenWork);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Context->Device;
    return WdfWorkItemCreate(&work, &attributes, &Context->BacklightOpenWork);
}

/* EvtDeviceSelfManagedIoInit (PASSIVE): register for the backlight's device
 * interface.  The link is optional: a failure here must not stop the keyboard. */
NTSTATUS AiBacklightLinkStart(PAI_DEVICE_CONTEXT Context, PDRIVER_OBJECT Driver)
{
    PAGED_CODE();
    if (!Context->BacklightLock || !Context->BacklightOpenWork)
        return STATUS_SUCCESS;
    if (!Context->BacklightHotkeys && !Context->BacklightActivity)
        return STATUS_SUCCESS;
    WdfWaitLockAcquire(Context->BacklightLock, NULL);
    Context->BacklightLinkStopped = FALSE;
    WdfWaitLockRelease(Context->BacklightLock);
    if (!NT_SUCCESS(IoRegisterPlugPlayNotification(
            EventCategoryDeviceInterfaceChange,
            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
            (PVOID)&GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT, Driver,
            AiBacklightInterfaceChange, Context,
            &Context->BacklightNotification)))
        Context->BacklightNotification = NULL;
    return STATUS_SUCCESS;
}

/* EvtDeviceSelfManagedIoCleanup (PASSIVE, children still alive): stop first so
 * a notification or open work item still running cannot publish a new target,
 * then unregister, flush, and close the target. */
VOID AiBacklightLinkStop(PAI_DEVICE_CONTEXT Context)
{
    PAGED_CODE();
    if (!Context->BacklightLock)
        return;
    WdfWaitLockAcquire(Context->BacklightLock, NULL);
    Context->BacklightLinkStopped = TRUE;
    WdfWaitLockRelease(Context->BacklightLock);
    if (Context->BacklightNotification) {
        (VOID)IoUnregisterPlugPlayNotificationEx(Context->BacklightNotification);
        Context->BacklightNotification = NULL;
    }
    if (Context->BacklightOpenWork)
        WdfWorkItemFlush(Context->BacklightOpenWork);
    AiBacklightCloseTarget(Context);
}
