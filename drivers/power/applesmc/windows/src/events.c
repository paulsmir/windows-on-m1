/* SPDX-License-Identifier: MIT */
/*
 * PWR-E1 (docs/drivers/power/PWR4_EVENTS_LID_BUTTON_AC.md): SMC notifications, lid and power
 * key. Everything here is read-only towards the SMC:
 *  - events reach the client's event ring only if NTAP=1 was ever set (W1, a user decision;
 *    this driver never writes it); each id goes through the host-tested smc_event_actions;
 *  - lid / power key state comes from READ_KEY MSLD (1 byte) and bHLD (4 bytes) on the 100 ms
 *    tick when the device key ButtonsEnabled=1 (B1), and is reported through the poclass
 *    system-button interface: GUID_DEVICE_LID / GUID_DEVICE_SYS_BUTTON with
 *    IOCTL_GET_SYS_BUTTON_CAPS / IOCTL_GET_SYS_BUTTON_EVENT (one device, two interfaces told
 *    apart by their reference strings).
 */
#include "applesmc_device.h"
#include "smc_events.h"

#define APPLESMC_REF_LID L"LID"
#define APPLESMC_REF_PWR L"PWRBTN"

_Use_decl_annotations_
BOOLEAN AppleSmcDrainEventsLocked(PAPPLESMC_DEVICE Ctx)
{
    BOOLEAN refresh = FALSE;
    smc_u32 id;
    while (smc_client_pop_event(&Ctx->Client, &id)) {
        struct smc_event ev;
        smc_u32 act;
        smc_event_decode(id, &ev);
        act = smc_event_actions(&ev);
        Ctx->EventsSeen++;
        if (act & SMC_ACT_COUNT_ONLY)
            Ctx->EventsUnknown++;
        if (act & SMC_ACT_BATTERY_REFRESH)
            refresh = TRUE;
        if (Ctx->ButtonsEnabled && Ctx->ButtonsProbed)
            smc_buttons_event(&Ctx->Buttons, &ev, 0);
    }
    /* Supply / critical ids carry no state: re-read CHIS/BCF0 now (PWR4 section 4). */
    return refresh && AppleSmcBatteryRefreshLocked(Ctx);
}

static int ReadMsld(PAPPLESMC_DEVICE Ctx, smc_u8 *closed)
{
    smc_client_set_caller(&Ctx->Client, SMC_CALLER_EVENTS);
    return smc_client_read(&Ctx->Client, SMC_KEY_MSLD, closed, 1) == SMC_OK;
}

static int ReadBhld(PAPPLESMC_DEVICE Ctx, smc_u32 *v)
{
    smc_u8 b[4];
    smc_client_set_caller(&Ctx->Client, SMC_CALLER_EVENTS);
    if (smc_client_read(&Ctx->Client, SMC_KEY_BHLD, b, 4) != SMC_OK)
        return 0;
    *v = (smc_u32)b[0] | ((smc_u32)b[1] << 8) | ((smc_u32)b[2] << 16) | ((smc_u32)b[3] << 24);
    return 1;
}

/* Capability = the key answers a read (Asahi macsmc_input_probe uses key presence). */
_Use_decl_annotations_
void AppleSmcButtonsProbeLocked(PAPPLESMC_DEVICE Ctx)
{
    smc_u8 closed = 0;
    smc_u32 held = 0;
    int lid, pwr;
    if (!Ctx->ButtonsEnabled || Ctx->ButtonsProbed)
        return;
    lid = ReadMsld(Ctx, &closed);
    pwr = ReadBhld(Ctx, &held);
    smc_buttons_init(&Ctx->Buttons, lid, pwr);
    smc_buttons_poll(&Ctx->Buttons, lid, closed, pwr, held, 0);
    Ctx->ButtonsProbed = TRUE;
}

_Use_decl_annotations_
void AppleSmcButtonsPollLocked(PAPPLESMC_DEVICE Ctx)
{
    smc_u8 closed = 0;
    smc_u32 held = 0;
    int lid = 0, pwr = 0;
    if (!Ctx->ButtonsEnabled || !Ctx->ButtonsProbed)
        return;
    if (Ctx->Buttons.lid_present && !(lid = ReadMsld(Ctx, &closed)))
        Ctx->ButtonReadErrors++;
    if (Ctx->Buttons.pwr_present && !(pwr = ReadBhld(Ctx, &held)))
        Ctx->ButtonReadErrors++;
    /* sleeping = 0: there is no low-power idle entry yet (PWR5); B3 wake work sets it later */
    smc_buttons_poll(&Ctx->Buttons, lid, closed, pwr, held, 0);
}

/* Completes at most one waiting IOCTL_GET_SYS_BUTTON_EVENT per button with its pending word. */
static void CompleteOne(PAPPLESMC_DEVICE Ctx, WDFQUEUE Queue, int lid)
{
    WDFREQUEST request = NULL;
    ULONG word = 0;
    ULONG *out;
    size_t len = 0;
    NTSTATUS status;
    if (!Queue)
        return;
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    if ((lid ? Ctx->Buttons.lid_word : Ctx->Buttons.pwr_word) != 0 &&
        NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Queue, &request))) {
        word = smc_buttons_take(&Ctx->Buttons, lid);
        if (lid)
            Ctx->LidReported++;
        else
            Ctx->PwrReported++;
    }
    WdfWaitLockRelease(Ctx->Lock);
    if (!request)
        return;
    status = WdfRequestRetrieveOutputBuffer(request, sizeof(ULONG), (PVOID *)&out, &len);
    if (NT_SUCCESS(status)) {
        *out = word;
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(ULONG));
    } else {
        WdfRequestComplete(request, status);
    }
}

_Use_decl_annotations_
void AppleSmcCompleteButtonWaits(PAPPLESMC_DEVICE Ctx)
{
    if (!Ctx->ButtonsEnabled)
        return;
    CompleteOne(Ctx, Ctx->LidWaitQueue, 1);
    CompleteOne(Ctx, Ctx->PwrWaitQueue, 0);
}

/* Which interface the handle was opened on: "\LID", "\PWRBTN"; -1 = neither. */
static int ButtonOfRequest(WDFREQUEST Request)
{
    DECLARE_CONST_UNICODE_STRING(lid, L"\\" APPLESMC_REF_LID);
    DECLARE_CONST_UNICODE_STRING(pwr, L"\\" APPLESMC_REF_PWR);
    WDFFILEOBJECT file = WdfRequestGetFileObject(Request);
    PUNICODE_STRING name = file ? WdfFileObjectGetFileName(file) : NULL;
    if (!name)
        return -1;
    if (RtlEqualUnicodeString(name, &lid, TRUE))
        return 1;
    if (RtlEqualUnicodeString(name, &pwr, TRUE))
        return 0;
    return -1;
}

_Use_decl_annotations_
void AppleSmcButtonIoctl(PAPPLESMC_DEVICE Ctx, WDFREQUEST Request, ULONG IoControlCode)
{
    int lid = ButtonOfRequest(Request);
    ULONG *out;
    size_t len = 0;
    ULONG word;
    NTSTATUS status;

    if (!Ctx->ButtonsEnabled || lid < 0) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&out, &len);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (IoControlCode == IOCTL_GET_SYS_BUTTON_CAPS) {
        WdfWaitLockAcquire(Ctx->Lock, NULL);
        word = smc_buttons_caps(&Ctx->Buttons, lid);
        WdfWaitLockRelease(Ctx->Lock);
        *out = word;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }
    /* IOCTL_GET_SYS_BUTTON_EVENT: answer a pending word now, else wait in the manual queue. */
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    word = smc_buttons_take(&Ctx->Buttons, lid);
    if (word && lid)
        Ctx->LidReported++;
    else if (word)
        Ctx->PwrReported++;
    WdfWaitLockRelease(Ctx->Lock);
    if (word) {
        *out = word;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }
    status = WdfRequestForwardToIoQueue(Request, lid ? Ctx->LidWaitQueue : Ctx->PwrWaitQueue);
    if (!NT_SUCCESS(status))
        WdfRequestComplete(Request, status);
    /* a word produced between take and forward is delivered by the next tick's completion */
}

/* AddDevice, before WdfDeviceCreate: read ButtonsEnabled; only then give the device file
 * objects (to tell the two interfaces apart). Default: nothing changes. */
_Use_decl_annotations_
NTSTATUS AppleSmcButtonsCreate(PWDFDEVICE_INIT DeviceInit, PBOOLEAN Enabled)
{
    WDFKEY key;
    ULONG v = 0;
    DECLARE_CONST_UNICODE_STRING(name, L"ButtonsEnabled");
    *Enabled = FALSE;
    if (NT_SUCCESS(WdfFdoInitOpenRegistryKey(DeviceInit, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
            *Enabled = v == 1;
        WdfRegistryClose(key);
    }
    if (*Enabled) {
        WDF_FILEOBJECT_CONFIG files;
        WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK,
                                   WDF_NO_EVENT_CALLBACK);
        WdfDeviceInitSetFileObjectConfig(DeviceInit, &files, WDF_NO_OBJECT_ATTRIBUTES);
    }
    return STATUS_SUCCESS;
}

/* AddDevice, after WdfDeviceCreate: wait queues and the two interfaces. */
_Use_decl_annotations_
NTSTATUS AppleSmcButtonsCreateObjects(PAPPLESMC_DEVICE Ctx)
{
    WDF_IO_QUEUE_CONFIG q;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(lid, APPLESMC_REF_LID);
    DECLARE_CONST_UNICODE_STRING(pwr, APPLESMC_REF_PWR);
    if (!Ctx->ButtonsEnabled)
        return STATUS_SUCCESS;
    WDF_IO_QUEUE_CONFIG_INIT(&q, WdfIoQueueDispatchManual);
    q.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(Ctx->Device, &q, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->LidWaitQueue);
    if (NT_SUCCESS(status))
        status = WdfIoQueueCreate(Ctx->Device, &q, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->PwrWaitQueue);
    if (NT_SUCCESS(status))
        status = WdfDeviceCreateDeviceInterface(Ctx->Device, &GUID_DEVICE_LID, &lid);
    if (NT_SUCCESS(status))
        status = WdfDeviceCreateDeviceInterface(Ctx->Device, &GUID_DEVICE_SYS_BUTTON, &pwr);
    return status;
}

/* After the first D0 probe: hide an interface whose key does not exist (desktops: no lid). */
_Use_decl_annotations_
void AppleSmcButtonsSetInterfaces(PAPPLESMC_DEVICE Ctx)
{
    DECLARE_CONST_UNICODE_STRING(lid, APPLESMC_REF_LID);
    DECLARE_CONST_UNICODE_STRING(pwr, APPLESMC_REF_PWR);
    BOOLEAN haveLid, havePwr;
    if (!Ctx->ButtonsEnabled)
        return;
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    haveLid = Ctx->ButtonsProbed && Ctx->Buttons.lid_present;
    havePwr = Ctx->ButtonsProbed && Ctx->Buttons.pwr_present;
    WdfWaitLockRelease(Ctx->Lock);
    WdfDeviceSetDeviceInterfaceState(Ctx->Device, &GUID_DEVICE_LID, &lid, haveLid);
    WdfDeviceSetDeviceInterfaceState(Ctx->Device, &GUID_DEVICE_SYS_BUTTON, &pwr, havePwr);
}

/* Passive follow-up of the mailbox interrupt: service the client (acks, replies already
 * consumed by a waiting command, notifications) and act on events. */
_Use_decl_annotations_
VOID AppleSmcEvtEventWork(WDFWORKITEM WorkItem)
{
    PAPPLESMC_DEVICE ctx = AppleSmcGetDevice((WDFDEVICE)WdfWorkItemGetParentObject(WorkItem));
    BOOLEAN notify = FALSE;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->InD0 && smc_client_needs_service(&ctx->Client)) { /* wake review D1 */
        smc_client_service(&ctx->Client, 32);
        notify = AppleSmcDrainEventsLocked(ctx);
    }
    WdfWaitLockRelease(ctx->Lock);
    AppleSmcCompleteButtonWaits(ctx);
    if (notify) {
        WdfWaitLockAcquire(ctx->ClassLock, NULL);
        if (ctx->ClassHandle)
            (void)BatteryClassStatusNotify(ctx->ClassHandle);
        WdfWaitLockRelease(ctx->ClassLock);
    }
}
