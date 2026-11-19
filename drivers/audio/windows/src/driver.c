/* AppleAudio: driver entry and device add (KMDF + ACX). */
#include "apple_audio_device.h"

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    ACX_DRIVER_CONFIG acxConfig;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, AaEvtDeviceAdd);
    config.DriverPoolTag = AA_POOL_TAG;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status))
        return status;

    ACX_DRIVER_CONFIG_INIT(&acxConfig);
    status = AcxDriverInitialize(driver, &acxConfig);
    AaAddReceipt(1, status); /* DriverEntry reached its end (AddStep 1, AddStatus = AcxDriverInitialize) */
    return status;
}

NTSTATUS AaEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    ACX_DEVICEINIT_CONFIG devInitConfig;
    ACX_DEVICE_CONFIG devConfig;
    WDFDEVICE device;
    PAA_DEVICE_CONTEXT ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AaEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AaEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AaEvtD0Entry;
    pnp.EvtDeviceD0Exit = AaEvtD0Exit;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = AaEvtD0EntryPostInterruptsEnabled;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = AaEvtD0ExitPreInterruptsDisabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    /* ACX: must run before WdfDeviceCreate (acxdevice.h, MS docs). */
    ACX_DEVICEINIT_CONFIG_INIT(&devInitConfig);
    AA_ADD_STEP(10, AcxDeviceInitInitialize(DeviceInit, &devInitConfig));

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AA_DEVICE_CONTEXT);
    AA_ADD_STEP(11, WdfDeviceCreate(&DeviceInit, &attributes, &device));

    ctx = AaGetDeviceContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    AaRcptInstanceInit(ctx); /* receipts: this instance's identity (AaInstance) */
    ctx->Device = device;
    ctx->CodecPage = 0xff;
    AaModelInit(&ctx->Model);
    ctx->VolumeDbX100 = -2000; /* level request; the machine ceiling caps it (hp_max_db) */
    {
        LARGE_INTEGER hz;
        ULONG d;
        (VOID)KeQueryPerformanceCounter(&hz);
        ctx->QpcHz = (ULONGLONG)hz.QuadPart;
        for (d = 0; d < AA_RT_DIRS; d++)
            AaPosReset(&ctx->Strm[d]);
    }

    AA_ADD_STEP(12, WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->I2cLock));
    AA_ADD_STEP(13, WdfSpinLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->StreamLock));
    AA_ADD_STEP(14, WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->LinkLock));
    AA_ADD_STEP(15, WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->JackLock));
    {
        WDF_WORKITEM_CONFIG wc;
        WDF_OBJECT_ATTRIBUTES wa;
        WDF_WORKITEM_CONFIG_INIT(&wc, AaFaultWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&wa);
        wa.ParentObject = device;
        AA_ADD_STEP(16, WdfWorkItemCreate(&wc, &wa, &ctx->FaultWork));
        WDF_WORKITEM_CONFIG_INIT(&wc, AaCleanupWork);
        AA_ADD_STEP(17, WdfWorkItemCreate(&wc, &wa, &ctx->CleanupWork));
    }

    ACX_DEVICE_CONFIG_INIT(&devConfig);
    AA_ADD_STEP(18, AcxDeviceInitialize(device, &devConfig));

    {
        WDF_INTERRUPT_CONFIG ic;
        WDF_INTERRUPT_CONFIG_INIT(&ic, AaAdmacIsr, AaAdmacDpc);
        ic.InterruptTranslated = NULL; /* resources bound in PrepareHardware order */
        AA_ADD_STEP(19, WdfInterruptCreate(device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt[AA_IRQ_ADMAC]));
    }

    {
        WDF_TIMER_CONFIG tc;
        WDF_OBJECT_ATTRIBUTES ta;
        /* One-shot, re-armed by the callback with the machine's poll period. */
        WDF_TIMER_CONFIG_INIT(&tc, AaJackPollTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&ta);
        ta.ParentObject = device;
        ta.ExecutionLevel = WdfExecutionLevelPassive;
        tc.AutomaticSerialization = FALSE;
        AA_ADD_STEP(20, WdfTimerCreate(&tc, &ta, &ctx->JackTimer));
    }

#ifdef AA_SPEAKER_PROTECTION
    AA_ADD_STEP(21, AaSpeakerCreate(device, ctx));
    AA_ADD_STEP(23, WdfSpinLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->SpkRcptLock)); /* receipts (SpkLinkRcpt) */
#endif

    status = AaCreateRenderCircuit(device, ctx);   /* steps 100-120 */
    if (!NT_SUCCESS(status))
        return status;
    status = AaCreateCaptureCircuit(device, ctx);  /* steps 200-220 */
#ifdef AA_SPEAKER_PROTECTION
    if (NT_SUCCESS(status)) {
        NTSTATUS spk = AaCreateSpeakerCircuit(device, ctx); /* steps 500-522 */
        AaSpeakerCircuitReceipt(spk); /* AddStep is overwritten by 999 / 300 / 301: its own record */
        if (!NT_SUCCESS(spk))
            ctx->SpeakerCircuit = NULL; /* no speaker endpoint; the headphones are unaffected */
    }
#endif
    if (NT_SUCCESS(status))
        AaAddReceipt(999, STATUS_SUCCESS);
    return status;
}

static ULONG g_AaLastAddStep; /* the step of the last AaAddReceipt (DeviceAdd is serial per device) */

#ifdef AA_SPEAKER_PROTECTION
/* SpkCircuitRcpt = {last step 501..522, NTSTATUS}: the speaker circuit's DeviceAdd outcome (522/0 = created). */
VOID AaSpeakerCircuitReceipt(_In_ NTSTATUS Status)
{
    DECLARE_CONST_UNICODE_STRING(vRcpt, L"SpkCircuitRcpt");
    ULONG v[2];
    WDFKEY key;

    v[0] = g_AaLastAddStep;
    v[1] = (ULONG)Status;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)AaRcptAssign(key, &vRcpt, v, (ULONG)(sizeof(v)));
    WdfRegistryClose(key);
}
#endif

VOID AaAddReceipt(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    g_AaLastAddStep = Step;
    DECLARE_CONST_UNICODE_STRING(vStep, L"AddStep");
    DECLARE_CONST_UNICODE_STRING(vStatus, L"AddStatus");
    WDFKEY key;

    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignULong(key, &vStep, Step);
    (VOID)WdfRegistryAssignULong(key, &vStatus, (ULONG)Status);
    WdfRegistryClose(key);
}

static AA_RCPT_TRAILER g_AaRcptTrailer;

VOID AaRcptInstanceInit(_In_ PVOID ContextAddress)
{
    DECLARE_CONST_UNICODE_STRING(vInst, L"AaInstance");
    LARGE_INTEGER st;
    ULONGLONG it = KeQueryInterruptTime();
    WDFKEY key;

    KeQuerySystemTime(&st);
    g_AaRcptTrailer.Magic = AA_RCPT_TRAILER_MAGIC;
    g_AaRcptTrailer.Version = 1;
    g_AaRcptTrailer.Instance = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart ^ (it << 20) ^
                               ((ULONGLONG)(ULONG_PTR)ContextAddress << 4);
    g_AaRcptTrailer.BootTime = (ULONGLONG)st.QuadPart - it;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignValue(key, &vInst, REG_BINARY, sizeof(g_AaRcptTrailer), &g_AaRcptTrailer);
    WdfRegistryClose(key);
}

/* A receipt with the instance trailer appended (PASSIVE_LEVEL; the caller holds the key open). */
NTSTATUS AaRcptAssign(_In_ WDFKEY Key, _In_ PCUNICODE_STRING Name, _In_reads_bytes_(Len) const VOID *Data, _In_ ULONG Len)
{
    PUCHAR buf;
    NTSTATUS status;

    if (Len > 0x10000u)
        return STATUS_INVALID_PARAMETER;
    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)Len + sizeof(g_AaRcptTrailer), AA_POOL_TAG);
    if (!buf)
        return WdfRegistryAssignValue(Key, Name, REG_BINARY, Len, (PVOID)Data); /* no memory: the receipt alone */
    RtlCopyMemory(buf, Data, Len);
    RtlCopyMemory(buf + Len, &g_AaRcptTrailer, sizeof(g_AaRcptTrailer));
    status = WdfRegistryAssignValue(Key, Name, REG_BINARY, Len + (ULONG)sizeof(g_AaRcptTrailer), buf);
    ExFreePoolWithTag(buf, AA_POOL_TAG);
    return status;
}

VOID AaD0Receipt(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Step, _In_ NTSTATUS Status)
{
    DECLARE_CONST_UNICODE_STRING(vStep, L"D0Step");
    DECLARE_CONST_UNICODE_STRING(vStatus, L"D0Status");
    DECLARE_CONST_UNICODE_STRING(vRegsInit, L"I2cRegsInit");
    DECLARE_CONST_UNICODE_STRING(vRegs, L"I2cRegs");
    DECLARE_CONST_UNICODE_STRING(vTrace, L"I2cTrace");
    DECLARE_CONST_UNICODE_STRING(vCount, L"I2cTraceCount");
    DECLARE_CONST_UNICODE_STRING(vDevId, L"DevId");
    WDFKEY key;

    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)WdfRegistryAssignULong(key, &vStep, Step);
    (VOID)WdfRegistryAssignULong(key, &vStatus, (ULONG)Status);
    (VOID)WdfRegistryAssignValue(key, Step == 401u ? &vRegsInit : &vRegs, REG_BINARY, sizeof(Ctx->I2cRegs),
                                 Ctx->I2cRegs);
    (VOID)WdfRegistryAssignValue(key, &vTrace, REG_BINARY, sizeof(Ctx->I2cTrace), Ctx->I2cTrace);
    (VOID)WdfRegistryAssignULong(key, &vCount, Ctx->I2cTraceCount);
    (VOID)WdfRegistryAssignULong(key, &vDevId, Ctx->DevId);
    WdfRegistryClose(key);
}

VOID AaStreamReceiptWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir)
{
    DECLARE_CONST_UNICODE_STRING(vTx, L"StreamRcptTx");
    DECLARE_CONST_UNICODE_STRING(vRx, L"StreamRcptRx");
    DECLARE_CONST_UNICODE_STRING(vSpk, L"StreamRcptSpk");
    DECLARE_CONST_UNICODE_STRING(vPosTx, L"PosRcptTx");
    DECLARE_CONST_UNICODE_STRING(vPosRx, L"PosRcptRx");
    DECLARE_CONST_UNICODE_STRING(vPosSpk, L"PosRcptSpk");
    PCUNICODE_STRING name = Dir == AA_RT_RENDER ? &vTx : Dir == AA_RT_CAPTURE ? &vRx : &vSpk;
    PCUNICODE_STRING posName = Dir == AA_RT_RENDER ? &vPosTx : Dir == AA_RT_CAPTURE ? &vPosRx : &vPosSpk;
    AA_POS_RECEIPT *pos;
    WDFKEY key;

    if ((ULONG)Dir >= AA_RT_DIRS || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)AaRcptAssign(key, name, &Ctx->Strm[Dir].Rcpt, (ULONG)(sizeof(AA_STREAM_RECEIPT)));
    pos = (AA_POS_RECEIPT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pos), AA_POOL_TAG);
    if (pos) {
        WdfSpinLockAcquire(Ctx->StreamLock); /* the DPC and the position callback update it */
        RtlCopyMemory(pos, &Ctx->Strm[Dir].Pos, sizeof(*pos));
        WdfSpinLockRelease(Ctx->StreamLock);
        (VOID)AaRcptAssign(key, posName, pos, (ULONG)(sizeof(*pos)));
        ExFreePoolWithTag(pos, AA_POOL_TAG);
    }
    WdfRegistryClose(key);
}

VOID AaStreamNote(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ enum aa_rt_dir Dir, _In_ ULONG Step, _In_ NTSTATUS Status)
{
    AA_STREAM_RECEIPT *r;

    if ((ULONG)Dir >= AA_RT_DIRS || Step >= AA_SS_COUNT)
        return;
    r = &Ctx->Strm[Dir].Rcpt;
    r->Calls[Step]++;
    r->Last[Step] = Status;
    AaStreamReceiptWrite(Ctx, Dir); /* only at PASSIVE_LEVEL; counters still move above it */
}

VOID AaJackReceiptWrite(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    DECLARE_CONST_UNICODE_STRING(vJack, L"JackRcpt");
    WDFKEY key;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (VOID)AaRcptAssign(key, &vJack, &Ctx->JackRcpt, (ULONG)(sizeof(AA_JACK_RECEIPT)));
    WdfRegistryClose(key);
}
