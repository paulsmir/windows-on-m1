/*
 * sensor.c - H0 fake fingerprint sensor: a UMDF 2 driver with the Windows Biometric Driver Interface.
 *
 * Contract: Microsoft Learn, "Supporting Biometric IOCTL Calling Sequence", "Installing a Biometric
 * Driver" and winbio_ioctl.h. It opens no bus, no hardware and no other device. A "touch" is a named
 * event that only SYSTEM or an administrator can set (h0ctl touch). It refuses to start outside a
 * known virtual machine.
 */
#include <windows.h>
#include <sddl.h>
#include <wdf.h>
#include <initguid.h>
#include <winbio_types.h>
#include <winbio_ioctl.h>
#include <winbio_err.h>
#include <strsafe.h>

#include "h0bir.h"
#include "h0core.h"
#include "h0log.h"
#include "h0names.h"
#include "h0vm.h"

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD H0DeviceAdd;
static EVT_WDF_DEVICE_D0_ENTRY H0D0Entry;
static EVT_WDF_DEVICE_D0_EXIT H0D0Exit;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL H0IoControl;

typedef struct H0_DEVICE {
    WDFQUEUE Pending;   /* manual queue: at most one capture */
    WDFWAITLOCK Lock;   /* guards "at most one", and touch against reset */
    HANDLE Stop;
    HANDLE Touch[H0_FINGERS];
    HANDLE Thread;
    ULONG Serial;
} H0_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(H0_DEVICE, H0GetDevice)

/* The capture answer: Microsoft's fixed part, then our BIR. */
#define H0_CAPTURE_SIZE (FIELD_OFFSET(WINBIO_CAPTURE_DATA, CaptureData.Data) + sizeof(H0_BIR))

/* Copies a finished answer out, or returns the needed size when only a DWORD fits. */
static void H0Finish(WDFREQUEST request, const void *payload, size_t size)
{
    void *out = NULL;
    size_t have = 0;
    DWORD need = (DWORD)size;

    if (!NT_SUCCESS(WdfRequestRetrieveOutputBuffer(request, sizeof(DWORD), &out, &have))) {
        WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    switch (h0_out_plan(have, size)) {
    case H0_OUT_FULL:
        CopyMemory(out, payload, size);
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, size);
        break;
    case H0_OUT_SIZE:
        CopyMemory(out, &need, sizeof(need));
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(need));
        break;
    default:
        WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
        break;
    }
}

static void H0FinishCapture(WDFREQUEST request, HRESULT result, WINBIO_SENSOR_STATUS status, ULONG finger,
                            ULONG serial)
{
    union {
        WINBIO_CAPTURE_DATA Data;
        UCHAR Raw[H0_CAPTURE_SIZE];
    } answer;
    H0_BIR bir;
    size_t size = FIELD_OFFSET(WINBIO_CAPTURE_DATA, CaptureData.Data);

    ZeroMemory(&answer, sizeof(answer));
    if (SUCCEEDED(result)) {
        H0MakeBir(&bir, finger, serial);
        size = H0_CAPTURE_SIZE;
        answer.Data.CaptureData.Size = sizeof(bir);
        CopyMemory(answer.Raw + FIELD_OFFSET(WINBIO_CAPTURE_DATA, CaptureData.Data), &bir, sizeof(bir));
    }
    answer.Data.PayloadSize = (DWORD)size;
    answer.Data.WinBioHresult = result;
    answer.Data.SensorStatus = status;
    answer.Data.RejectDetail = 0;
    H0Finish(request, &answer, size);
}

static void H0CancelPending(H0_DEVICE *device)
{
    WDFREQUEST request;

    WdfWaitLockAcquire(device->Lock, NULL);
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(device->Pending, &request))) {
        H0FinishCapture(request, WINBIO_E_CANCELED, WINBIO_SENSOR_READY, 0, 0);
    }
    WdfWaitLockRelease(device->Lock);
}

static DWORD WINAPI H0TouchThread(void *context)
{
    H0_DEVICE *device = context;
    HANDLE wait[1 + H0_FINGERS];
    WDFREQUEST request;
    DWORD got;
    ULONG i;
    BOOLEAN taken;

    wait[0] = device->Stop;
    for (i = 0; i < H0_FINGERS; i++) {
        wait[1 + i] = device->Touch[i];
    }
    for (;;) {
        got = WaitForMultipleObjects(ARRAYSIZE(wait), wait, FALSE, INFINITE);
        if (got <= WAIT_OBJECT_0 || got > WAIT_OBJECT_0 + H0_FINGERS) {
            return 0; /* stop, or a wait error */
        }
        i = got - WAIT_OBJECT_0; /* the finger number, 1.. */
        WdfWaitLockAcquire(device->Lock, NULL);
        taken = NT_SUCCESS(WdfIoQueueRetrieveNextRequest(device->Pending, &request));
        if (taken) {
            device->Serial++;
            H0FinishCapture(request, S_OK, WINBIO_SENSOR_ACCEPT, i, device->Serial);
        }
        WdfWaitLockRelease(device->Lock);
        /* A touch that nobody waits for is dropped, so an old touch can never unlock anything later. */
        H0Log(H0_LOG_SENSOR, EVENTLOG_INFORMATION_TYPE, L"touch finger=%lu captured=%d", i, (int)taken);
    }
}

static void H0Capture(H0_DEVICE *device, WDFREQUEST request, size_t inSize, size_t outSize)
{
    WINBIO_CAPTURE_PARAMETERS *in;
    ULONG queued = 0;
    NTSTATUS status;

    if (inSize < sizeof(*in) || !NT_SUCCESS(WdfRequestRetrieveInputBuffer(request, sizeof(*in), (PVOID *)&in, NULL))) {
        WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    if (outSize < H0_CAPTURE_SIZE) {
        /* The caller asks for the size first; it must not wait for a finger. */
        H0FinishCapture(request, S_OK, WINBIO_SENSOR_READY, 1, 0);
        return;
    }
    if (in->Purpose == WINBIO_NO_PURPOSE_AVAILABLE) {
        H0FinishCapture(request, WINBIO_E_UNSUPPORTED_PURPOSE, WINBIO_SENSOR_READY, 0, 0);
        return;
    }
    WdfWaitLockAcquire(device->Lock, NULL);
    (void)WdfIoQueueGetState(device->Pending, &queued, NULL);
    if (queued != 0) {
        WdfWaitLockRelease(device->Lock);
        H0FinishCapture(request, WINBIO_E_DATA_COLLECTION_IN_PROGRESS, WINBIO_SENSOR_BUSY, 0, 0);
        return;
    }
    status = WdfRequestForwardToIoQueue(request, device->Pending); /* WDF handles cancellation there */
    WdfWaitLockRelease(device->Lock);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(request, status);
    }
}

static void H0Attributes(WDFREQUEST request)
{
    WINBIO_SENSOR_ATTRIBUTES a;

    ZeroMemory(&a, sizeof(a));
    a.PayloadSize = sizeof(a);
    a.WinBioHresult = S_OK;
    a.WinBioVersion.MajorVersion = WINBIO_WBDI_MAJOR_VERSION;
    a.WinBioVersion.MinorVersion = WINBIO_WBDI_MINOR_VERSION;
    a.SensorType = WINBIO_TYPE_FINGERPRINT;
    a.SensorSubType = WINBIO_FP_SENSOR_SUBTYPE_TOUCH;
    /* Only what is true: a plain sensor. Neither SECURE_SENSOR nor SCP_V1 (Enhanced Sign-in Security). */
    a.Capabilities = WINBIO_CAPABILITY_SENSOR;
    (void)StringCchCopyW(a.ManufacturerName, ARRAYSIZE(a.ManufacturerName), L"public_windows test");
    (void)StringCchCopyW(a.ModelName, ARRAYSIZE(a.ModelName), L"H0 FAKE sensor, no security");
    (void)StringCchCopyW(a.SerialNumber, ARRAYSIZE(a.SerialNumber), L"H0");
    a.FirmwareVersion.MajorVersion = 1;
    a.SupportedFormatEntries = 1;
    a.SupportedFormat[0].Owner = WINBIO_NO_FORMAT_OWNER_AVAILABLE; /* vendor format only */
    a.SupportedFormat[0].Type = WINBIO_NO_FORMAT_TYPE_AVAILABLE;
    H0Finish(request, &a, sizeof(a));
}

static void H0IoControl(WDFQUEUE queue, WDFREQUEST request, size_t outSize, size_t inSize, ULONG code)
{
    H0_DEVICE *device = H0GetDevice(WdfIoQueueGetDevice(queue));

    switch (code) {
    case IOCTL_BIOMETRIC_GET_ATTRIBUTES:
        H0Attributes(request);
        break;
    case IOCTL_BIOMETRIC_RESET: {
        WINBIO_BLANK_PAYLOAD blank = { sizeof(blank), S_OK };
        H0CancelPending(device);
        H0Finish(request, &blank, sizeof(blank));
        break;
    }
    case IOCTL_BIOMETRIC_CALIBRATE: {
        WINBIO_CALIBRATION_INFO info;
        ZeroMemory(&info, sizeof(info));
        info.PayloadSize = sizeof(info);
        H0Finish(request, &info, sizeof(info));
        break;
    }
    case IOCTL_BIOMETRIC_GET_SENSOR_STATUS: {
        WINBIO_DIAGNOSTICS state;
        ULONG queued = 0;
        ZeroMemory(&state, sizeof(state));
        (void)WdfIoQueueGetState(device->Pending, &queued, NULL);
        state.PayloadSize = sizeof(state);
        state.SensorStatus = queued != 0 ? WINBIO_SENSOR_BUSY : WINBIO_SENSOR_READY;
        H0Finish(request, &state, sizeof(state));
        break;
    }
    case IOCTL_BIOMETRIC_CAPTURE_DATA:
        H0Capture(device, request, inSize, outSize);
        break;
    default:
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST);
        break;
    }
}

static NTSTATUS H0D0Exit(WDFDEVICE wdfDevice, WDF_POWER_DEVICE_STATE target)
{
    H0_DEVICE *device = H0GetDevice(wdfDevice);
    ULONG i;

    UNREFERENCED_PARAMETER(target);
    if (device->Thread != NULL) {
        SetEvent(device->Stop);
        WaitForSingleObject(device->Thread, INFINITE);
        CloseHandle(device->Thread);
        device->Thread = NULL;
    }
    for (i = 0; i < H0_FINGERS; i++) {
        if (device->Touch[i] != NULL) {
            CloseHandle(device->Touch[i]);
            device->Touch[i] = NULL;
        }
    }
    if (device->Stop != NULL) {
        CloseHandle(device->Stop);
        device->Stop = NULL;
    }
    H0CancelPending(device);
    return STATUS_SUCCESS;
}

static NTSTATUS H0D0Entry(WDFDEVICE wdfDevice, WDF_POWER_DEVICE_STATE previous)
{
    H0_DEVICE *device = H0GetDevice(wdfDevice);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, FALSE };
    WCHAR name[64];
    BOOLEAN ok;
    DWORD error;
    ULONG i;

    UNREFERENCED_PARAMETER(previous);
    /* Full access for SYSTEM and administrators, and for LocalService, which hosts this driver. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)",
                                                              SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL)) {
        return STATUS_UNSUCCESSFUL;
    }
    device->Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok = device->Stop != NULL;
    for (i = 0; ok && i < H0_FINGERS; i++) {
        (void)StringCchPrintfW(name, ARRAYSIZE(name), H0_TOUCH_EVENT_FORMAT, i + 1);
        SetLastError(ERROR_SUCCESS);
        device->Touch[i] = CreateEventW(&sa, FALSE, FALSE, name);
        /* An existing event would belong to somebody else: refuse it. */
        ok = device->Touch[i] != NULL && GetLastError() != ERROR_ALREADY_EXISTS;
    }
    if (ok) {
        device->Thread = CreateThread(NULL, 0, H0TouchThread, device, 0, NULL);
        ok = device->Thread != NULL;
    }
    error = ok ? ERROR_SUCCESS : GetLastError();
    LocalFree(sa.lpSecurityDescriptor);
    H0Log(H0_LOG_SENSOR, ok ? EVENTLOG_INFORMATION_TYPE : EVENTLOG_ERROR_TYPE, L"start ok=%d error=%lu", (int)ok,
          error);
    if (!ok) {
        (void)H0D0Exit(wdfDevice, WdfPowerDeviceD3Final);
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS H0DeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG config;
    WDFDEVICE wdfDevice;
    H0_DEVICE *device;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(driver);
    if (!H0InKnownVm()) {
        H0Log(H0_LOG_SENSOR, EVENTLOG_ERROR_TYPE, L"refused: this is not a known virtual machine");
        return STATUS_NOT_SUPPORTED;
    }
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = H0D0Entry;
    power.EvtDeviceD0Exit = H0D0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, H0_DEVICE);
    status = WdfDeviceCreate(&init, &attributes, &wdfDevice);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    device = H0GetDevice(wdfDevice);

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = wdfDevice;
    status = WdfWaitLockCreate(&attributes, &device->Lock);
    if (NT_SUCCESS(status)) {
        /* Not power managed: D0 exit must be able to empty it. */
        WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchManual);
        config.PowerManaged = WdfFalse;
        status = WdfIoQueueCreate(wdfDevice, &config, WDF_NO_OBJECT_ATTRIBUTES, &device->Pending);
    }
    if (NT_SUCCESS(status)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&config, WdfIoQueueDispatchParallel);
        config.EvtIoDeviceControl = H0IoControl;
        status = WdfIoQueueCreate(wdfDevice, &config, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    }
    if (NT_SUCCESS(status)) {
        status = WdfDeviceCreateDeviceInterface(wdfDevice, &GUID_DEVINTERFACE_BIOMETRIC_READER, NULL);
    }
    return status;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, H0DeviceAdd);
    return WdfDriverCreate(driverObject, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
