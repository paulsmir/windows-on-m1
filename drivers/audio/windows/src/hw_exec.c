/*
 * AppleAudio: executes the deterministic plans from drivers/audio/common.
 * Every MMIO access is bounds-checked against the mapped contract resource.
 */
#include "apple_audio_device.h"

static volatile ULONG *AaReg(PAA_DEVICE_CONTEXT Ctx, const struct aa_op *Op)
{
    ULONG mem;
    ULONGLONG offset;

    switch (Op->block) {
    case AA_BLOCK_MCA_CLUSTER:
        mem = AA_MEM_MCA_CLUSTER;
        offset = (ULONGLONG)Op->unit * AA_MCA_CLUSTER_STRIDE + Op->offset;
        break;
    case AA_BLOCK_MCA_SWITCH:
        mem = AA_MEM_MCA_SWITCH;
        offset = Op->offset; /* plans carry absolute switch offsets */
        break;
    case AA_BLOCK_NCO:
        mem = AA_MEM_NCO;
        offset = (ULONGLONG)Op->unit * AA_NCO_CHANNEL_STRIDE + Op->offset;
        break;
    case AA_BLOCK_ADMAC:
        mem = AA_MEM_ADMAC;
        offset = Op->offset;
        break;
    default:
        return NULL;
    }
    if (!Ctx->Mem[mem].Virtual || (offset & 3) || offset + 4 > Ctx->Mem[mem].Length)
        return NULL;
    return (volatile ULONG *)(Ctx->Mem[mem].Virtual + offset);
}

static NTSTATUS AaRunCodecOp(PAA_DEVICE_CONTEXT Ctx, const struct aa_op *Op)
{
    UCHAR value = 0;
    NTSTATUS status;
    ULONG waited;

    switch (Op->kind) {
    case AA_OP_WRITE:
        return AaCodecWrite(Ctx, (USHORT)Op->offset, (UCHAR)Op->value);
    case AA_OP_MODIFY:
        status = AaCodecRead(Ctx, (USHORT)Op->offset, &value);
        if (!NT_SUCCESS(status))
            return status;
        value = (UCHAR)((value & ~Op->mask) | (Op->value & Op->mask));
        return AaCodecWrite(Ctx, (USHORT)Op->offset, value);
    case AA_OP_POLL_SET:
        for (waited = 0; waited <= Op->value; waited += CS42L83_PLL_LOCK_POLL_US) {
            status = AaCodecRead(Ctx, (USHORT)Op->offset, &value);
            if (!NT_SUCCESS(status))
                return status;
            if ((value & Op->mask) == Op->mask)
                return STATUS_SUCCESS;
            KeStallExecutionProcessor(CS42L83_PLL_LOCK_POLL_US);
        }
        return STATUS_IO_TIMEOUT;
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS AaRunPlan(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ const struct aa_plan *Plan)
{
    ULONG i;

    if (!Plan || Plan->count > AA_PLAN_MAX_OPS)
        return STATUS_INVALID_PARAMETER;
    for (i = 0; i < Plan->count; i++) {
        const struct aa_op *op = &Plan->ops[i];
        volatile ULONG *reg;
        NTSTATUS status;

        if (op->kind == AA_OP_DELAY_US) {
            if (op->value >= 1000u && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                LARGE_INTEGER due;
                due.QuadPart = -10ll * (LONGLONG)op->value; /* relative, 100 ns units */
                (VOID)KeDelayExecutionThread(KernelMode, FALSE, &due);
            } else {
                KeStallExecutionProcessor(op->value);
            }
            continue;
        }
        if (op->block == AA_BLOCK_CODEC) {
            status = AaRunCodecOp(Ctx, op);
            if (!NT_SUCCESS(status))
                return status;
            continue;
        }
        reg = AaReg(Ctx, op);
        if (!reg)
            return STATUS_INVALID_PARAMETER;
        switch (op->kind) {
        case AA_OP_WRITE:
            WRITE_REGISTER_ULONG(reg, op->value);
            break;
        case AA_OP_MODIFY:
            WRITE_REGISTER_ULONG(reg, (READ_REGISTER_ULONG(reg) & ~op->mask) | (op->value & op->mask));
            break;
        case AA_OP_EXPECT_CLEAR:
            if (READ_REGISTER_ULONG(reg) & op->mask)
                return STATUS_DEVICE_HARDWARE_ERROR;
            break;
        default:
            return STATUS_INVALID_PARAMETER;
        }
    }
    return STATUS_SUCCESS;
}

/* CS42L83 paged access: write the page register when it changes, then the
 * low byte (m1n1 audio_capture.py sequence). */
static NTSTATUS AaCodecSelectPage(PAA_DEVICE_CONTEXT Ctx, UCHAR Page)
{
    UCHAR buf[2];
    NTSTATUS status;

    if (Ctx->CodecPage == Page)
        return STATUS_SUCCESS;
    buf[0] = (UCHAR)CS42L83_REG_PAGE;
    buf[1] = Page;
    status = AaI2cWrite(Ctx, (UCHAR)J313_AUDIO_HP_CODEC_I2C_ADDR, buf, 2);
    Ctx->CodecPage = NT_SUCCESS(status) ? Page : 0xff;
    return status;
}

NTSTATUS AaCodecWrite(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _In_ UCHAR Value)
{
    UCHAR buf[2];
    NTSTATUS status;

    WdfWaitLockAcquire(Ctx->I2cLock, NULL);
    status = AaCodecSelectPage(Ctx, (UCHAR)(Reg >> 8));
    if (NT_SUCCESS(status)) {
        buf[0] = (UCHAR)(Reg & 0xff);
        buf[1] = Value;
        status = AaI2cWrite(Ctx, (UCHAR)J313_AUDIO_HP_CODEC_I2C_ADDR, buf, 2);
    }
    WdfWaitLockRelease(Ctx->I2cLock);
    return status;
}

NTSTATUS AaCodecRead(_In_ PAA_DEVICE_CONTEXT Ctx, _In_ USHORT Reg, _Out_ PUCHAR Value)
{
    NTSTATUS status;

    *Value = 0;
    WdfWaitLockAcquire(Ctx->I2cLock, NULL);
    status = AaCodecSelectPage(Ctx, (UCHAR)(Reg >> 8));
    if (NT_SUCCESS(status))
        status = AaI2cReadReg(Ctx, (UCHAR)J313_AUDIO_HP_CODEC_I2C_ADDR, (UCHAR)(Reg & 0xff), Value, 1);
    WdfWaitLockRelease(Ctx->I2cLock);
    return status;
}
