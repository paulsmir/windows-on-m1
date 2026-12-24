/* SPDX-License-Identifier: MIT */
/*
 * SMC notifications, lid and power key (docs/drivers/power/PWR12_LID_AND_SLEEP.md). Everything
 * here is read-only towards the SMC:
 *  - events reach the client's event ring only if NTAP=1 was ever set (W1, a user decision;
 *    this driver never writes it); each id goes through the host-tested smc_event_actions;
 *  - lid state comes from READ_KEY MSLD (1 byte, every 0.5 s), power key state from bHLD
 *    (4 bytes, every 100 ms), each only when the device key ButtonsEnabled (SMC_BTN_*) asks.
 *
 * Windows side: one GUID_DEVICE_SYS_BUTTON interface. Its consumer is pdc.sys (26100, read with
 * the public symbols): it opens the interface, references the device object, DROPS the file
 * object, then sends IOCTL_GET_SYS_BUTTON_CAPS once (caps & 7: power 1, sleep 2, lid 4; 0 = the
 * device is forgotten) and keeps one IOCTL_GET_SYS_BUTTON_EVENT outstanding. Those IRPs carry no
 * file object, so nothing here may look at one, and the device has no file-object class (KMDF
 * would then require one). No inbox component listens to the separate lid interface GUID, so it
 * is not published (0.1.0.23 and older did both and could never have worked).
 */
#include "applesmc_device.h"
#include "smc_events.h"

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
    lid = smc_buttons_reads_lid(Ctx->ButtonsEnabled) && ReadMsld(Ctx, &closed);
    pwr = smc_buttons_reads_pwr(Ctx->ButtonsEnabled) && ReadBhld(Ctx, &held);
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
    if (Ctx->Buttons.lid_present && Ctx->Ticks % APPLESMC_LID_TICKS == 0 &&
        !(lid = ReadMsld(Ctx, &closed)))
        Ctx->ButtonReadErrors++;
    if (Ctx->Buttons.pwr_present && !(pwr = ReadBhld(Ctx, &held)))
        Ctx->ButtonReadErrors++;
    /* sleeping = 0: there is no low-power idle entry yet (PWR5); B3 wake work sets it later */
    smc_buttons_poll(&Ctx->Buttons, lid, closed, pwr, held, 0);
}

/* Under Lock: the merged pending word, counted. */
static ULONG TakeWordLocked(PAPPLESMC_DEVICE Ctx)
{
    ULONG word = smc_buttons_device_take(&Ctx->Buttons, Ctx->ButtonsEnabled);
    if (word & SMC_SYS_BUTTON_LID)
        Ctx->LidReported++;
    if (word & (SMC_SYS_BUTTON_POWER | SMC_SYS_BUTTON_WAKE))
        Ctx->PwrReported++;
    return word;
}

/* Completes the waiting IOCTL_GET_SYS_BUTTON_EVENT when a word is pending. */
_Use_decl_annotations_
void AppleSmcCompleteButtonWaits(PAPPLESMC_DEVICE Ctx)
{
    WDFREQUEST request = NULL;
    ULONG word = 0;
    ULONG *out;
    size_t len = 0;
    NTSTATUS status;
    if (!Ctx->ButtonWaitQueue)
        return;
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    if (smc_buttons_device_pending(&Ctx->Buttons, Ctx->ButtonsEnabled) &&
        NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Ctx->ButtonWaitQueue, &request)))
        word = TakeWordLocked(Ctx);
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
void AppleSmcButtonIoctl(PAPPLESMC_DEVICE Ctx, WDFREQUEST Request, ULONG IoControlCode)
{
    ULONG *out;
    size_t len = 0;
    ULONG word;
    NTSTATUS status;

    if (!Ctx->ButtonWaitQueue) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&out, &len);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (IoControlCode == IOCTL_GET_SYS_BUTTON_CAPS) {
        /* Before the first good probe (no SMC session, no key) this is 0: pdc.sys then drops the
         * device until the next start, and Windows behaves as without a lid. */
        WdfWaitLockAcquire(Ctx->Lock, NULL);
        word = Ctx->ButtonsProbed ? smc_buttons_device_caps(&Ctx->Buttons, Ctx->ButtonsEnabled) : 0;
        WdfWaitLockRelease(Ctx->Lock);
        *out = word;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }
    /* A word is delivered once: a user program must not be able to take the lid event away. */
    if (WdfRequestGetRequestorMode(Request) != KernelMode) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }
    /* IOCTL_GET_SYS_BUTTON_EVENT: answer a pending word now, else wait in the manual queue. */
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    word = TakeWordLocked(Ctx);
    WdfWaitLockRelease(Ctx->Lock);
    if (word) {
        *out = word;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }
    status = WdfRequestForwardToIoQueue(Request, Ctx->ButtonWaitQueue);
    if (!NT_SUCCESS(status))
        WdfRequestComplete(Request, status);
    /* a word produced between take and forward is delivered by the next tick's completion */
}

/* AddDevice, before WdfDeviceCreate: the ButtonsEnabled mask. Absent or not a valid mask = 0. */
_Use_decl_annotations_
ULONG AppleSmcButtonsReadMask(PWDFDEVICE_INIT DeviceInit)
{
    WDFKEY key;
    ULONG v = 0;
    DECLARE_CONST_UNICODE_STRING(name, L"ButtonsEnabled");
    if (!NT_SUCCESS(WdfFdoInitOpenRegistryKey(DeviceInit, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                              WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 0;
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
        v = 0;
    WdfRegistryClose(key);
    return smc_buttons_mask_valid(v) ? v : 0;
}

/* AddDevice, after WdfDeviceCreate: the wait queue and the one interface; none for 0 / observe. */
_Use_decl_annotations_
NTSTATUS AppleSmcButtonsCreateObjects(PAPPLESMC_DEVICE Ctx)
{
    WDF_IO_QUEUE_CONFIG q;
    NTSTATUS status;
    if (!(Ctx->ButtonsEnabled & (SMC_BTN_LID | SMC_BTN_PWR)))
        return STATUS_SUCCESS;
    WDF_IO_QUEUE_CONFIG_INIT(&q, WdfIoQueueDispatchManual);
    q.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(Ctx->Device, &q, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->ButtonWaitQueue);
    if (!NT_SUCCESS(status))
        return status;
    return WdfDeviceCreateDeviceInterface(Ctx->Device, &GUID_DEVICE_SYS_BUTTON, NULL);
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
