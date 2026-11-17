/*
 * AppleAudio: polled master for the Apple I2C controller carrying the
 * headphone codec (instance chosen by the machine table).
 * Polling, not interrupts: codec traffic is a few hundred bytes per stream
 * start/stop and jack poll, at PASSIVE_LEVEL; the I2C3 interrupt resource is
 * reserved for a later interrupt-driven variant.
 */
#include "apple_audio_device.h"
#include "apple_audio_i2c.h"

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

/* Register access for the shared transfer sequence (apple_audio_i2c.c). */
static uint32_t BusRd(void *C, uint32_t Off)
{
    return READ_REGISTER_ULONG(I2cReg((PAA_DEVICE_CONTEXT)C, Off));
}

static void BusWr(void *C, uint32_t Off, uint32_t Val)
{
    WRITE_REGISTER_ULONG(I2cReg((PAA_DEVICE_CONTEXT)C, Off), Val);
}

static void BusStall(void *C, uint32_t Us)
{
    UNREFERENCED_PARAMETER(C);
    KeStallExecutionProcessor(Us);
}

/* Microseconds from the performance counter.  EXP2705: KeQueryInterruptTime advances only at clock
 * interrupts, so the 0.1.12.4 wait receipts read 0 us or a whole tick step (5196 / 3284 us), never the
 * transfer time; the counter resolves it. */
static uint64_t BusNowUs(void *C)
{
    LARGE_INTEGER freq;
    LARGE_INTEGER now = KeQueryPerformanceCounter(&freq);

    UNREFERENCED_PARAMETER(C);
    if (freq.QuadPart <= 0)
        return KeQueryInterruptTime() / 10u;
    return (uint64_t)((now.QuadPart / freq.QuadPart) * 1000000ll +
                      ((now.QuadPart % freq.QuadPart) * 1000000ll) / freq.QuadPart);
}

static struct aa_i2c_bus Bus(PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_i2c_bus b;

    b.ctx = Ctx;
    b.rd = BusRd;
    b.wr = BusWr;
    b.stall_us = BusStall;
    b.now_us = BusNowUs;
    b.ctl = Ctx->I2cCtl;
    return b;
}

static VOID ReadBack(PAA_DEVICE_CONTEXT Ctx)
{
    /* Diagnostic read-back (no decision uses it): does the block hold our CTL, what is its revision. */
    Ctx->I2cRegs[0] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_CTL));
    Ctx->I2cRegs[1] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_SMSTA));
    Ctx->I2cRegs[2] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_IMASK));
    Ctx->I2cRegs[3] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_REV));
    Ctx->I2cRegs[4] = READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_XFSTA_DIAG));
}

NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    struct aa_i2c_bus b;

    if (!Ctx->Machine)
        return STATUS_DEVICE_NOT_READY;
    if (!Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* The revision decides CTL_EN (Linux pasemi_i2c_common_probe reads REG_REV, pasemi_reset sets EN for >= 6). */
    Ctx->I2cCtl = AaI2cCtlValue(Ctx->Machine->soc->i2c_ref_hz, Ctx->Machine->hp_codec.i2c_bus_hz,
                                READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_REV)));
    if (!Ctx->I2cCtl)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    b = Bus(Ctx);
    (VOID)AaI2cReset(&b); /* IMASK 0, CTL (FIFO strobes), SMSTA cleared */
    ReadBack(Ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS Finish(PAA_DEVICE_CONTEXT Ctx, AA_I2C_TRACE *T, const struct aa_i2c_info *I, int R)
{
    NTSTATUS status;

    switch (R) {
    case AA_I2CR_OK: status = STATUS_SUCCESS; break;
    case AA_I2CR_TIMEOUT: status = STATUS_IO_TIMEOUT; break;
    case AA_I2CR_ERROR: status = STATUS_DEVICE_PROTOCOL_ERROR; break;
    case AA_I2CR_RX_EMPTY: status = STATUS_DEVICE_PROTOCOL_ERROR; break;
    case AA_I2CR_STUCK: status = STATUS_IO_DEVICE_ERROR; break; /* Linux: "Bus is still stuck" -> -EIO */
    default: status = STATUS_INVALID_PARAMETER; break;
    }
    if (T) {
        T->SmstaBefore = I->smsta_clear;
        T->SmstaAfter = I->smsta_after;
        T->WaitUs = I->wait_us;
        T->Status = status;
        T->Rx = I->rx0;
    }
    if (R == AA_I2CR_TIMEOUT || R == AA_I2CR_ERROR)
        ReadBack(Ctx); /* the sequence reset the controller: record its state */
    return status;
}

NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len)
{
    struct aa_i2c_bus b;
    struct aa_i2c_info info;
    AA_I2C_TRACE *t;
    int r;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY; /* never touch unmapped MMIO (review audio-0160 #2) */
    if (!Data || Len == 0 || Len > AA_I2C_MAX_WRITE)
        return STATUS_INVALID_PARAMETER;
    t = TraceSlot(Ctx, ((ULONG)Addr << 1) | ((ULONG)Data[0] << 8) | ((Len & 0xffu) << 16));
    b = Bus(Ctx);
    r = AaI2cXferWrite(&b, Addr, Data, Len, &info);
    return Finish(Ctx, t, &info, r);
}

NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len)
{
    struct aa_i2c_bus b;
    struct aa_i2c_info info;
    AA_I2C_TRACE *t;
    int r;

    if (!Ctx->ResourcesValid || !Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)
        return STATUS_DEVICE_NOT_READY;
    t = TraceSlot(Ctx, 1u | ((ULONG)Addr << 1) | ((ULONG)Reg << 8) | ((Len & 0xffu) << 16));
    b = Bus(Ctx);
    r = AaI2cXferRead(&b, Addr, Reg, Data, Len, &info);
    return Finish(Ctx, t, &info, r);
}
