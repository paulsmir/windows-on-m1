/*
 * AppleAudio: polled master for the Apple I2C controllers: the one carrying the
 * headphone codec (instance chosen by the machine table) and, in the speaker
 * build, the amp bus (role-generic AaI2cInitBus / AaI2cWriteOn / AaI2cReadRegOn;
 * the speaker glue passes the role from the machine table).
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

/* One controller: the device and the MMIO role of its range (the callbacks' context). */
typedef struct _AA_I2C_PORT {
    PAA_DEVICE_CONTEXT Ctx;
    ULONG Role;
} AA_I2C_PORT;

static volatile ULONG *I2cRegOf(PAA_DEVICE_CONTEXT Ctx, ULONG Role, ULONG Offset)
{
    return (volatile ULONG *)(Ctx->Mem[Role].Virtual + Offset);
}

static volatile ULONG *I2cReg(PAA_DEVICE_CONTEXT Ctx, ULONG Offset)
{
    return I2cRegOf(Ctx, AA_MMIO_CODEC_I2C, Offset);
}

/* Register access for the shared transfer sequence (apple_audio_i2c.c). */
static uint32_t BusRd(void *C, uint32_t Off)
{
    const AA_I2C_PORT *p = (const AA_I2C_PORT *)C;
    return READ_REGISTER_ULONG(I2cRegOf(p->Ctx, p->Role, Off));
}

static void BusWr(void *C, uint32_t Off, uint32_t Val)
{
    const AA_I2C_PORT *p = (const AA_I2C_PORT *)C;
    WRITE_REGISTER_ULONG(I2cRegOf(p->Ctx, p->Role, Off), Val);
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

static struct aa_i2c_bus Bus(AA_I2C_PORT *Port, ULONG Ctl)
{
    struct aa_i2c_bus b;

    b.ctx = Port;
    b.rd = BusRd;
    b.wr = BusWr;
    b.stall_us = BusStall;
    b.now_us = BusNowUs;
    b.ctl = Ctl;
    return b;
}

/* The CTL value of a controller role (0: not brought up). */
static ULONG CtlOf(PAA_DEVICE_CONTEXT Ctx, ULONG Role)
{
    if (Role == AA_MMIO_CODEC_I2C)
        return Ctx->I2cCtl;
#ifdef AA_SPEAKER_PROTECTION
    if (Role == AA_MMIO_AMP_I2C)
        return Ctx->AmpI2cCtl;
#endif
    return 0;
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

/* One bring-up sequence for every controller (Linux pasemi_i2c_common_probe / pasemi_reset): the
 * revision decides CTL_EN, the divider comes from the SoC reference clock and the bus speed; then
 * IMASK 0, CTL with the FIFO strobes, SMSTA cleared.  *Ctl = 0 on failure. */
NTSTATUS AaI2cInitBus(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _Out_ PULONG Ctl)
{
    struct aa_i2c_bus b;
    AA_I2C_PORT port;

    *Ctl = 0;
    if (!Ctx->Machine || Role >= AA_MEM_MAX)
        return STATUS_DEVICE_NOT_READY;
    if (!Ctx->Mem[Role].Virtual)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    *Ctl = AaI2cCtlValue(Ctx->Machine->soc->i2c_ref_hz, AaMachineI2cHz(Ctx->Machine, Role),
                         READ_REGISTER_ULONG(I2cRegOf(Ctx, Role, AA_I2C_REG_REV)));
    if (!*Ctl)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    port.Ctx = Ctx;
    port.Role = Role;
    b = Bus(&port, *Ctl);
    (VOID)AaI2cReset(&b); /* IMASK 0, CTL (FIFO strobes), SMSTA cleared */
    return STATUS_SUCCESS;
}

NTSTATUS AaI2cInit(_In_ PAA_DEVICE_CONTEXT Ctx)
{
    NTSTATUS status;

    if (!Ctx->Machine)
        return STATUS_DEVICE_NOT_READY;
    status = AaI2cInitBus(Ctx, AA_MMIO_CODEC_I2C, &Ctx->I2cCtl);
    if (NT_SUCCESS(status))
        ReadBack(Ctx);
    return status;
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

NTSTATUS AaI2cWriteOn(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _In_ UCHAR Addr,
                      _In_reads_(Len) const UCHAR *Data, _In_ ULONG Len)
{
    struct aa_i2c_bus b;
    struct aa_i2c_info info;
    AA_I2C_PORT port;
    AA_I2C_TRACE *t;
    ULONG ctl;
    int r;

    if (Role >= AA_MEM_MAX || !Ctx->ResourcesValid || !Ctx->Mem[Role].Virtual)
        return STATUS_DEVICE_NOT_READY; /* never touch unmapped MMIO (review audio-0160 #2) */
    ctl = CtlOf(Ctx, Role);
    if (!ctl && Role != AA_MMIO_CODEC_I2C)
        return STATUS_DEVICE_NOT_READY; /* amp controller not brought up (the codec path is unchanged) */
    if (!Data || Len == 0 || Len > AA_I2C_MAX_WRITE)
        return STATUS_INVALID_PARAMETER;
    t = TraceSlot(Ctx, ((ULONG)Addr << 1) | ((ULONG)Data[0] << 8) | ((Len & 0xffu) << 16));
    port.Ctx = Ctx;
    port.Role = Role;
    b = Bus(&port, ctl);
    r = AaI2cXferWrite(&b, Addr, Data, Len, &info);
    return Finish(Ctx, t, &info, r);
}

NTSTATUS AaI2cReadRegOn(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ ULONG Role, _In_ UCHAR Addr, _In_ UCHAR Reg,
                        _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len)
{
    struct aa_i2c_bus b;
    struct aa_i2c_info info;
    AA_I2C_PORT port;
    AA_I2C_TRACE *t;
    ULONG ctl;
    int r;

    if (Role >= AA_MEM_MAX || !Ctx->ResourcesValid || !Ctx->Mem[Role].Virtual)
        return STATUS_DEVICE_NOT_READY;
    ctl = CtlOf(Ctx, Role);
    if (!ctl && Role != AA_MMIO_CODEC_I2C)
        return STATUS_DEVICE_NOT_READY;
    t = TraceSlot(Ctx, 1u | ((ULONG)Addr << 1) | ((ULONG)Reg << 8) | ((Len & 0xffu) << 16));
    port.Ctx = Ctx;
    port.Role = Role;
    b = Bus(&port, ctl);
    r = AaI2cXferRead(&b, Addr, Reg, Data, Len, &info); /* fewer bytes than asked = RX_EMPTY = failure */
    return Finish(Ctx, t, &info, r);
}

NTSTATUS AaI2cWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_reads_(Len) const UCHAR *Data,
                    _In_ ULONG Len)
{
    return AaI2cWriteOn(Ctx, AA_MMIO_CODEC_I2C, Addr, Data, Len);
}

NTSTATUS AaI2cReadReg(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ UCHAR Addr, _In_ UCHAR Reg,
                      _Out_writes_(Len) PUCHAR Data, _In_ ULONG Len)
{
    return AaI2cReadRegOn(Ctx, AA_MMIO_CODEC_I2C, Addr, Reg, Data, Len);
}
