/* SPDX-License-Identifier: MIT */
/*
 * PWR10: read-only SMC key access for the sensor tool (GPU thermal step 0).
 * IOCTL_APPLESMC_KEY: key count, key name by index, key info, read. The SMC side is
 * common/smc_keys.c (host-tested); this file adds the Windows gates: an elevated administrator,
 * the device value SmcKeyAccess=1, and the device lock shared with the battery poll.
 */
#include <ntifs.h> /* SeTokenIsAdmin; must precede ntddk.h */
#include "applesmc_device.h"

C_ASSERT(sizeof(APPLESMC_KEY_REQUEST) == 24);
C_ASSERT(FIELD_OFFSET(APPLESMC_KEY_RESPONSE, Milli) == 56);
C_ASSERT(FIELD_OFFSET(APPLESMC_KEY_RESPONSE, Data) == 64);
C_ASSERT(sizeof(APPLESMC_KEY_RESPONSE) == 120);
C_ASSERT(sizeof(((APPLESMC_KEY_RESPONSE *)0)->Data) == SMC_KEY_MAX_DATA);
C_ASSERT(APPLESMC_KOP_COUNT == SMC_KOP_COUNT && APPLESMC_KOP_BY_INDEX == SMC_KOP_BY_INDEX);
C_ASSERT(APPLESMC_KOP_INFO == SMC_KOP_INFO && APPLESMC_KOP_READ == SMC_KOP_READ);

static ULONGLONG AppleSmcNowUs(void) { return KeQueryInterruptTime() / 10u; }

_Use_decl_annotations_
void AppleSmcKeyPathReset(PAPPLESMC_DEVICE Ctx)
{
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    smc_keypath_init(&Ctx->KeyPath, AppleSmcNowUs());
    /* EXP2967: a timeout holds the diagnostic path off and then retries, like the thermal path;
     * the client's three-consecutive-timeouts fault still protects the battery session. */
    smc_keypath_set_holdoff(&Ctx->KeyPath, APPLESMC_KEY_HOLDOFF_US);
    smc_keypath_init(&Ctx->ThermalPath, AppleSmcNowUs());
    smc_keypath_set_holdoff(&Ctx->ThermalPath, APPLESMC_THERMAL_HOLDOFF_US);
    WdfWaitLockRelease(Ctx->Lock);
}

/* PWR11: not reachable from any IOCTL; called by the sensor role inside this driver only. The
 * key path's allow-list (sensor classes) and read-only command set apply unchanged, and the
 * SmcKeyAccess gate does not: that gate covers the diagnostic user path (PWR10). */
_Use_decl_annotations_
BOOLEAN AppleSmcThermalRead(PAPPLESMC_DEVICE Ctx, smc_key Key, ULONG Size, ULONG Type, LONGLONG *Milli,
                            PULONG Refusal)
{
    struct smc_key_req q;
    struct smc_key_resp r;
    RtlZeroMemory(&q, sizeof(q));
    RtlZeroMemory(&r, sizeof(r));
    q.op = SMC_KOP_READ;
    q.key = Key;
    q.size = Size;
    q.type_hint = Type;
    *Milli = 0;
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    if (!Ctx->InD0) {
        r.refusal = SMC_KR_NOT_READY;
        Ctx->ThermalPath.requests++;
        Ctx->ThermalPath.refused++;
    } else {
        smc_client_set_caller(&Ctx->Client, SMC_CALLER_THERMAL);
        smc_keypath_do(&Ctx->ThermalPath, &Ctx->Client, AppleSmcNowUs(), &q, &r);
    }
    WdfWaitLockRelease(Ctx->Lock);
    *Refusal = r.refusal;
    if (r.refusal != SMC_KR_OK || !r.decoded)
        return FALSE;
    *Milli = r.milli;
    return TRUE;
}

static ULONG AppleSmcKeyAccessValue(PAPPLESMC_DEVICE Ctx)
{
    WDFKEY key;
    ULONG v = 0;
    DECLARE_CONST_UNICODE_STRING(name, L"SmcKeyAccess");
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
            v = 0;
        WdfRegistryClose(key);
    }
    return v;
}

_Use_decl_annotations_
NTSTATUS AppleSmcKeyPreprocess(PAPPLESMC_DEVICE Ctx, PIRP Irp)
{
    if (Irp->RequestorMode == UserMode) {
        SECURITY_SUBJECT_CONTEXT sc;
        BOOLEAN admin;
        SeCaptureSubjectContext(&sc);
        SeLockSubjectContext(&sc);
        admin = SeTokenIsAdmin(SeQuerySubjectContextToken(&sc));
        SeUnlockSubjectContext(&sc);
        SeReleaseSubjectContext(&sc);
        if (!admin)
            return STATUS_ACCESS_DENIED;
    }
    Ctx->KeyAccess = AppleSmcKeyAccessValue(Ctx);
    return Ctx->KeyAccess == 1u ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
void AppleSmcKeyIoctl(PAPPLESMC_DEVICE Ctx, WDFREQUEST Request)
{
    APPLESMC_KEY_REQUEST *in;
    APPLESMC_KEY_RESPONSE *out;
    struct smc_key_req q;
    struct smc_key_resp r;
    size_t len = 0;
    NTSTATUS status;

    status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, &len);
    if (NT_SUCCESS(status) && in->Version != APPLESMC_KEY_VERSION)
        status = STATUS_REVISION_MISMATCH;
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    /* METHOD_BUFFERED: input and output share one buffer; take the request first. */
    RtlZeroMemory(&q, sizeof(q));
    q.op = in->Op;
    q.index = in->Index;
    q.key = in->Key;
    q.size = in->Size;
    q.type_hint = in->TypeHint;
    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, &len);
    if (NT_SUCCESS(status) && len < sizeof(*out))
        status = STATUS_BUFFER_TOO_SMALL;
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    RtlZeroMemory(&r, sizeof(r));
    WdfWaitLockAcquire(Ctx->Lock, NULL);
    if (!Ctx->InD0) {
        r.refusal = SMC_KR_NOT_READY;
        Ctx->KeyPath.requests++;
        Ctx->KeyPath.refused++;
    } else {
        smc_client_set_caller(&Ctx->Client, SMC_CALLER_KEYPATH);
        smc_keypath_do(&Ctx->KeyPath, &Ctx->Client, AppleSmcNowUs(), &q, &r);
    }
    RtlZeroMemory(out, sizeof(*out));
    out->Version = APPLESMC_KEY_VERSION;
    out->Op = q.op;
    out->Refusal = r.refusal;
    out->Status = r.status;
    out->Result = r.result;
    out->Count = r.count;
    out->Key = r.key;
    out->Index = q.index;
    out->Size = r.size;
    out->Type = r.type;
    out->TypeSource = r.type_source;
    out->Flags = r.flags;
    out->Decoded = r.decoded;
    out->SharedBuffer = Ctx->Client.rtk.shmem != 0;
    out->Milli = r.milli;
    RtlCopyMemory(out->Data, r.data, sizeof(out->Data));
    out->Requests = Ctx->KeyPath.requests;
    out->Commands = Ctx->KeyPath.commands;
    out->Refused = Ctx->KeyPath.refused;
    out->Timeouts = Ctx->KeyPath.timeouts;
    out->Disabled = Ctx->KeyPath.disabled ? 1u : 0u;
    out->Errors = Ctx->KeyPath.smc_errors;
    WdfWaitLockRelease(Ctx->Lock);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(*out));
}
