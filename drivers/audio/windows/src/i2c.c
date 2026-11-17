/*
 * AppleAudio: polled master for the Apple I2C controller carrying the
 * headphone codec (instance chosen by the machine table).
 * Polling, not interrupts: codec traffic is a few hundred bytes per stream
 * start/stop and jack poll, at PASSIVE_LEVEL; the I2C3 interrupt resource is
 * reserved for a later interrupt-driven variant.
 */
#include "apple_audio_device.h"

#define AA_I2C_TIMEOUT_US 100000u /* 100 ms, as the Asahi/m1n1 controllers */
#define AA_I2C_POLL_US 10u
/* Read-only diagnostic register (Linux i2c-pasemi-core.c REG_XFSTA 0x0c). */
#define AA_I2C_REG_XFSTA_DIAG 0x0cu

VOID AaI2cTraceReset(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    Ctx->I2cTraceCount = 0;
    RtlZeroMemory(Ctx->I2cTrace, sizeof(Ctx->I2cTrace));
}

static AA_I2C_TRACE *TraceSlot(PAA_DEVICE_CONTEXT Ctx, ULONG Op)
{
    AA_I2C_TRACE *t;

    if (Ctx->I2cTraceCount >= AA_I2C_TRACE_N)
        return NULL; /* keep the first transfers: the failure is at the start */
    t = &Ctx->I2cTrace[Ctx->I2cTraceCount++];
    RtlZeroMemory(t, sizeof(*t));
    t->Op = Op;
    return t;
}

static volatile ULONG *I2cReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual + Offset);
}

NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG ctl;

    if (!Ctx->Machine)
        return STATUS_DEVICE_NOT_READY;
    if (!Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* The revision decides CTL_EN (Linux pasemi_i2c_common_probe reads REG_REV, pasemi_reset sets EN for >= 6). */
    ctl = AaI2cCtlValue(Ctx->Machine->soc->i2c_ref_hz, Ctx->Machine->hp_codec.i2c_bus_hz,
                        READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_REV)));
    if (!ctl)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_IMASK), 0);
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_CTL), ctl);
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    /* Diagnostic read-back (no decision uses it): does the block hold our CTL, what is its revision. */
    Ctx->I2cRegs[0] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_CTL));
    Ctx->I2cRegs[1] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
    Ctx->I2cRegs[2] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_IMASK));
    Ctx->I2cRegs[3] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_REV));
    Ctx->I2cRegs[4] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_XFSTA_DIAG));
    return STATUS_SUCCESS;
}

static NTSTATUS I2cWaitDone(PAA_DEVICE_CONTEXT Ctx, AA_I2C_TRACE *T)
{
    ULONG waited, status = 0;
    ULONGLONG t0 = KeQueryInterruptTime();
    NTSTATUS result = STATUS_SUCCESS;

    for (waited = 0; waited < AA_I2C_TIMEOUT_US; waited += AA_I2C_POLL_US) {
        status = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
        if ((status & AA_I2C_SMSTA_XEN) && !(status & AA_I2C_SMSTA_XIP))
            break;
        KeStallExecutionProcessor(AA_I2C_POLL_US);
    }
    if (T) {
        T->SmstaAfter = status;
        T->WaitUs = (ULONG)((KeQueryInterruptTime() - t0) / 10u);
    }
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), status);
    if (waited >= AA_I2C_TIMEOUT_US || (status & AA_I2C_SMSTA_ERRORS)) {
        /* Reset FIFOs and controller state; the caller fails closed. */
        (VOID)AaI2cInit(Ctx);
        result = waited >= AA_I2C_TIMEOUT_US ? STATUS_IO_TIMEOUT : STATUS_DEVICE_PROTOCOL_ERROR;
    }
    if (T)
        T->Status = result;
    return result;
}

NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len)
{
    ULONG words[AA_I2C_MAX_WRITE + 1];
    ULONG n, i;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY; /* never touch unmapped MMIO (review audio-0160 #2) */
    AA_I2C_TRACE *t;

    n = AaI2cEncodeWrite(Addr, Data, Len, (uint32_t *)words, AA_I2C_MAX_WRITE + 1);
    if (!n)
        return STATUS_INVALID_PARAMETER;
    t = TraceSlot(Ctx, ((ULONG)Addr << 1) | ((ULONG)Data[0] << 8) | ((Len & 0xffu) << 16));
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    if (t)
        t->SmstaBefore = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
    for (i = 0; i < n; i++)
        WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MTXFIFO), words[i]);
    return I2cWaitDone(Ctx, t);
}

NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len)
{
    ULONG words[4];
    ULONG n, i;
    NTSTATUS status;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY;
    AA_I2C_TRACE *t;

    n = AaI2cEncodeRegRead(Addr, Reg, Len, (uint32_t *)words, 4);
    if (!n)
        return STATUS_INVALID_PARAMETER;
    t = TraceSlot(Ctx, 1u | ((ULONG)Addr << 1) | ((ULONG)Reg << 8) | ((Len & 0xffu) << 16));
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    if (t)
        t->SmstaBefore = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
    for (i = 0; i < n; i++)
        WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MTXFIFO), words[i]);
    status = I2cWaitDone(Ctx, t);
    if (!NT_SUCCESS(status))
        return status;
    for (i = 0; i < Len; i++) {
        ULONG v = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MRXFIFO));
        if (t && i == 0)
            t->Rx = v;
        if (v & AA_I2C_RX_EMPTY) {
            if (t)
                t->Status = STATUS_DEVICE_PROTOCOL_ERROR;
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
        Data[i] = (UCHAR)(v & 0xff);
    }
    return STATUS_SUCCESS;
}
