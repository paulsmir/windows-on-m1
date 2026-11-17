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

static volatile ULONG *I2cReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual + Offset);
}

NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    ULONG ctl;

    if (!Ctx->Machine)
        return STATUS_DEVICE_NOT_READY;
    ctl = AaI2cCtlValue(Ctx->Machine->soc->i2c_ref_hz, Ctx->Machine->hp_codec.i2c_bus_hz);
    if (!ctl || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_IMASK), 0);
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_CTL), ctl);
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    return STATUS_SUCCESS;
}

static NTSTATUS I2cWaitDone(PAA_DEVICE_CONTEXT Ctx)
{
    ULONG waited, status = 0;

    for (waited = 0; waited < AA_I2C_TIMEOUT_US; waited += AA_I2C_POLL_US) {
        status = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
        if ((status & AA_I2C_SMSTA_XEN) && !(status & AA_I2C_SMSTA_XIP))
            break;
        KeStallExecutionProcessor(AA_I2C_POLL_US);
    }
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), status);
    if (waited >= AA_I2C_TIMEOUT_US || (status & AA_I2C_SMSTA_ERRORS)) {
        /* Reset FIFOs and controller state; the caller fails closed. */
        (VOID)AaI2cInit(Ctx);
        return waited >= AA_I2C_TIMEOUT_US ? STATUS_IO_TIMEOUT : STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len)
{
    ULONG words[AA_I2C_MAX_WRITE + 1];
    ULONG n, i;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY; /* never touch unmapped MMIO (review audio-0160 #2) */
    n = AaI2cEncodeWrite(Addr, Data, Len, (uint32_t *)words, AA_I2C_MAX_WRITE + 1);
    if (!n)
        return STATUS_INVALID_PARAMETER;
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    for (i = 0; i < n; i++)
        WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MTXFIFO), words[i]);
    return I2cWaitDone(Ctx);
}

NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len)
{
    ULONG words[4];
    ULONG n, i;
    NTSTATUS status;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY;
    n = AaI2cEncodeRegRead(Addr, Reg, Len, (uint32_t *)words, 4);
    if (!n)
        return STATUS_INVALID_PARAMETER;
    WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA), 0xffffffffu);
    for (i = 0; i < n; i++)
        WRITE_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MTXFIFO), words[i]);
    status = I2cWaitDone(Ctx);
    if (!NT_SUCCESS(status))
        return status;
    for (i = 0; i < Len; i++) {
        ULONG v = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_MRXFIFO));
        if (v & AA_I2C_RX_EMPTY)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        Data[i] = (UCHAR)(v & 0xff);
    }
    return STATUS_SUCCESS;
}
