/* SPDX-License-Identifier: MIT */
/* BcmBus implementation: see BcmBus.h.  Revision history of the logic: AppleBcmProbe revs 4-17. */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>
#include <bcrypt.h>
#include <acpiioct.h>                   /* D17: IOCTL_ACPI_EVAL_METHOD for the platform MAC */

#include "BcmBus.h"

#define PCI_CAP_ID_EXP 0x10u
#define PCI_EXP_DEVCAP_FLR (1u << 28)
#define PCI_EXP_LNKCTL_ASPM 0x3u
/* G3b: shared level INTx connected, never claimed (no firmware -> the chip is silent);
 * more than this many ISR entries means a stuck line, and a DPC on another CPU sets
 * PCI Command.InterruptDisable (bit 10) to stop it. */
#define PCI_CMD_INTX_DISABLE 0x0400u
#define PCI_STS_INTX_PENDING 0x0008u


VOID BcmWriteReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                               WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignULong(key, &name, Value);
    WdfRegistryClose(key);
}

/* Receipts never carry the platform address: a private copy of the data is redacted
 * (bcm_redact_mac) before it is written.  Without a copy buffer nothing is written. */
static PUCHAR BcmRedactedCopy(_In_ WDFDEVICE Device, _In_reads_bytes_(Len) const VOID *Data, _In_ ULONG Len)
{
    PBCM_BUS ctx = BcmBusGetContext(Device);
    PUCHAR copy = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, Len ? Len : 1, BCM_TAG);
    if (!copy)
        return NULL;
    RtlCopyMemory(copy, Data, Len);
    if (ctx->MacValid)
        InterlockedAdd(&ctx->MacRedactions, (LONG)bcm_redact_mac(copy, Len, ctx->Mac));
    return copy;
}

VOID BcmWriteReceiptBinary(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) PVOID Data,
                                    _In_ ULONG Len)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    PUCHAR copy = BcmRedactedCopy(Device, Data, Len);
    if (!copy)
        return;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, Name);
        (VOID)WdfRegistryAssignValue(key, &name, REG_BINARY, Len, copy);
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(copy, BCM_TAG);
}

static ULONG BcmMsSince(_In_ LARGE_INTEGER T0)
{
    LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);
    return f.QuadPart ? (ULONG)(((t.QuadPart - T0.QuadPart) * 1000) / f.QuadPart) : 0;
}

/* Stage marker: written and the device key flushed, so a crash leaves the step on disk
 * together with every receipt written before it. */
static VOID BcmMarker(_In_ PBCM_BUS Ctx, _In_ UCHAR Value);

VOID BcmStage(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    /* vUART breadcrumb first (survives anything): Stage = value, StageDone = value | 0x80;
     * sub-step 0x100 maps to 0x40 */
    BcmMarker(BcmBusGetContext(Device), (UCHAR)((Value & 0x3fu) | ((Value & 0x100u) ? 0x40u : 0u) |
                                                 (Name[5] == L'D' ? 0x80u : 0u)));
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE | KEY_READ,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignULong(key, &name, Value);
    (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
}

ULONG BcmStageMask(_In_ WDFDEVICE Device)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = STAGE_EROM;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device), KEY_READ,
                                                      WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, L"StageMask");
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
            v = STAGE_EROM;
        WdfRegistryClose(key);
    }
    return v | STAGE_EROM;
}

static NTSTATUS BcmConfigWrite32(_In_ PBCM_BUS Ctx, _In_ ULONG Offset, _In_ ULONG Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

NTSTATUS BcmConfigRead32(_In_ PBCM_BUS Ctx, _In_ ULONG Offset, _Out_ PULONG Value)
{
    ULONG done;
    *Value = 0;
    done = Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, Value, Offset,
                               sizeof(*Value));
    return done == sizeof(*Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static VOID BcmMarker(_In_ PBCM_BUS Ctx, _In_ UCHAR Value)
{
    /* only once the original byte is saved (it is restored at ReleaseHardware) */
    if (Ctx->BusValid && Ctx->IntLineValid)
        (VOID)Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, CFG_INTLINE, 1);
}

/* 0.1.50.0: the stop-path markers (config space: works in any D-state, without the registry) */
VOID BcmBusMarker(_In_ PBCM_BUS Ctx, _In_ UCHAR Value)
{
    BcmMarker(Ctx, Value);
}

static ULONG BcmTraceMs(_In_ PBCM_BUS Ctx);

/* 0.1.76.0, any IRQL: microseconds, wraps after 71 minutes (differences only) */
static ULONG BcmNowUs(VOID)
{
    ULONG64 qpc;
    return (ULONG)(KeQueryInterruptTimePrecise(&qpc) / 10ull);
}

ULONG BcmBusNowMs(_In_ PBCM_BUS Ctx)
{
    return BcmTraceMs(Ctx);
}

BOOLEAN BcmBusScanRingFrozenToFinal(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    BOOLEAN frozen = FALSE;
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    {
        const bcm_rsnap *r = &Ctx->RSnap;
        const bcm_rsnap_point *px = &r->p[BCM_RS_EXIT], *pf = &r->p[BCM_RS_FINAL];
        if (px->valid && pf->valid && px->e[2][0] != 0xffffffffu && pf->e[2][0] != 0xffffffffu &&
            ((px->e[2][1] ^ pf->e[2][1]) & (0x3fffu << 16)) == 0 &&
            (px->e[2][0] >> 16) == (pf->e[2][0] >> 16) &&
            (pf->e[2][0] >> 16) != (pf->e[2][0] & 0xffffu) &&
            r->tx[BCM_RS_FINAL] != r->tx[BCM_RS_START])
            frozen = TRUE;
    }
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
    return frozen;
}

static NTSTATUS BcmConfigWrite16(_In_ PBCM_BUS Ctx, _In_ ULONG Offset, _In_ USHORT Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

/* 0.1.48.0, <= DISPATCH: clear Bus Master Enable in the Command register (config space works
 * with memory space off), so a running dongle cannot DMA into host memory we are about to
 * free.  pci.sys enables bus mastering again at the next start. */
static VOID BcmBusMasterOff(_In_ PBCM_BUS Ctx)
{
    ULONG v = 0;
    USHORT cmd;
    if (!Ctx->BusValid)
        return;
    if (Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &v, 0x04, sizeof(USHORT)) != sizeof(USHORT))
        return;
    cmd = (USHORT)(v & 0xffffu);
    if (cmd & 0x0004u) {
        cmd = (USHORT)(cmd & ~0x0004u);
        (VOID)BcmConfigWrite16(Ctx, 0x04, cmd);
    }
}

static VOID BcmWriteReceiptString(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ PCSTR Ascii)
{
    WDFKEY key = NULL;
    UNICODE_STRING name, value;
    WCHAR wide[BCM_OTP_PARAM_MAX];
    ULONG i;
    NTSTATUS status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                               WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return;
    for (i = 0; i + 1 < BCM_OTP_PARAM_MAX && Ascii[i]; i++)
        wide[i] = (WCHAR)(UCHAR)Ascii[i];
    wide[i] = L'\0';
    RtlInitUnicodeString(&name, Name);
    RtlInitUnicodeString(&value, wide);
    (VOID)WdfRegistryAssignUnicodeString(key, &name, &value);
    WdfRegistryClose(key);
}

/* Offset of a capability in the function's config space (bounded walk), 0 if absent. */
static ULONG BcmFindCap(_In_ PBCM_BUS Ctx, _In_ UCHAR Id)
{
    ULONG v = 0, ptr, guard;
    if (!NT_SUCCESS(BcmConfigRead32(Ctx, 0x04, &v)) || !((v >> 16) & 0x10u))
        return 0;
    if (!NT_SUCCESS(BcmConfigRead32(Ctx, 0x34, &v)))
        return 0;
    ptr = v & 0xfcu;
    for (guard = 0; ptr >= 0x40u && ptr < 0x100u && guard < 48; guard++) {
        if (!NT_SUCCESS(BcmConfigRead32(Ctx, ptr, &v)))
            return 0;
        if ((v & 0xffu) == Id)
            return ptr;
        ptr = (v >> 8) & 0xfcu;
    }
    return 0;
}

/* Backplane accessor for bcm_bp.c: BAR0 window (config 0x80) + the 4 KiB BAR0 view.
 * PASSIVE_LEVEL only (config access through the bus interface). */
static VOID BcmSetWindow(_In_ PBCM_BUS Ctx, _In_ ULONG Addr)
{
    ULONG win = Addr & ~(BCM_PCIE_BAR0_WINDOW_SIZE - 1u);
    if (Ctx->WindowCached != win) {
        (VOID)BcmConfigWrite32(Ctx, BCM_PCIE_CFG_BAR0_WINDOW, win);
        Ctx->WindowCached = win;
    }
}
static uint32_t BcmBpRd32(void *C, uint32_t Addr)
{
    PBCM_BUS ctx = (PBCM_BUS)C;
    BcmSetWindow(ctx, Addr);
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 4u))));
}
static uint16_t BcmBpRd16(void *C, uint32_t Addr)
{
    PBCM_BUS ctx = (PBCM_BUS)C;
    BcmSetWindow(ctx, Addr);
    return READ_REGISTER_USHORT((volatile USHORT *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 2u))));
}
static void BcmBpWr32(void *C, uint32_t Addr, uint32_t Value)
{
    PBCM_BUS ctx = (PBCM_BUS)C;
    BcmSetWindow(ctx, Addr);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 4u))), Value);
}
static void BcmBpDelay(void *C, uint32_t Us)
{
    LARGE_INTEGER t;
    UNREFERENCED_PARAMETER(C);
    t.QuadPart = -(LONGLONG)Us * 10;
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static DOWNLOAD_STATUS BcmDownload(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx,
                                     _In_ const bcm_chip_desc *Desc, _In_ const bcm_bp *Bp);

/* G4-0: inventory of the chip behind the BAR0 window, then one watchdog reset round
 * trip.  Every value goes to the receipt; nothing here can enable DMA. */
static VOID BcmChipInventory(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx,
                               _In_ const bcm_chip_desc *Desc)
{
    bcm_bp bp;
    bcm_bp_cores *cores;
    const bcm_bp_core *cr4, *c;
    bcm_otp_ids otp;
    UCHAR *otpbuf;
    ULONG cap, v = 0, lnkctl = 0, cmd = 0, chipAfter;
    int r;

    bp.ctx = Ctx;
    bp.rd32 = BcmBpRd32;
    bp.wr32 = BcmBpWr32;
    bp.rd16 = BcmBpRd16;
    bp.delay_us = BcmBpDelay;
    Ctx->WindowCached = ~0u;

    Ctx->StageMask = Ctx->StageMaskFixed ? Ctx->StageMaskFixed : BcmStageMask(Device);
    BcmWriteReceipt(Device, L"StageMaskUsed", Ctx->StageMask);
    /* guest memory-attribute table, also on the vUART: 0xA0, MAIR_EL1 bytes low first, 0xA1 */
    if (!Ctx->IntLineValid &&
        Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Ctx->IntLineSaved, CFG_INTLINE, 1) == 1)
        Ctx->IntLineValid = TRUE;
    {
        ULONG64 mair = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 0, 10, 2, 0));
        ULONG k;
        BcmWriteReceipt(Device, L"MairEl1Low", (ULONG)mair);
        BcmWriteReceipt(Device, L"MairEl1High", (ULONG)(mair >> 32));
        BcmMarker(Ctx, 0xa0);
        for (k = 0; k < 8; k++)
            BcmMarker(Ctx, (UCHAR)(mair >> (8 * k)));
        BcmMarker(Ctx, 0xa1);
    }
    BcmStage(Device, L"StageDone", 0);
    BcmStage(Device, L"Stage", STAGE_EROM);
    cores = (bcm_bp_cores *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*cores), BCM_TAG);
    if (!cores) {
        BcmWriteReceipt(Device, L"EromStatus", (ULONG)BCM_BP_ERR_RANGE);
        return;
    }
    r = bcm_bp_erom_scan(&bp, Desc->enum_base, cores);
    BcmWriteReceipt(Device, L"EromStatus", (ULONG)r);
    BcmWriteReceipt(Device, L"CoreCount", cores->count);
    if (r == BCM_BP_OK) {
        /* identity and agent (wrapper) state only: no core's own registers here */
        static const struct { uint16_t id; PCWSTR rev; PCWSTR base; PCWSTR ioctl; PCWSTR rst; } named[] = {
            {BCM_COREID_CHIPCOMMON, L"CoreChipCommonRev", L"CoreChipCommonBase", L"CoreChipCommonIoctl", L"CoreChipCommonResetCtl"},
            {BCM_COREID_PCIE2, L"CorePcie2Rev", L"CorePcie2Base", L"CorePcie2Ioctl", L"CorePcie2ResetCtl"},
            {BCM_COREID_ARM_CR4, L"CoreArmCr4Rev", L"CoreArmCr4Base", L"CoreArmCr4Ioctl", L"CoreArmCr4ResetCtl"},
            {BCM_COREID_80211, L"Core80211Rev", L"Core80211Base", L"Core80211Ioctl", L"Core80211ResetCtl"},
            {BCM_COREID_GCI, L"CoreGciRev", L"CoreGciBase", L"CoreGciIoctl", L"CoreGciResetCtl"},
        };
        ULONG i;
        for (i = 0; i < RTL_NUMBER_OF(named); i++) {
            c = bcm_bp_find(cores, named[i].id);
            BcmWriteReceipt(Device, named[i].rev, c ? c->rev : 0xffffffffu);
            BcmWriteReceipt(Device, named[i].base, c ? c->base : 0);
            if (c && c->wrap) {
                BcmWriteReceipt(Device, named[i].ioctl, bcm_bp_core_ioctl(&bp, c));
                BcmWriteReceipt(Device, named[i].rst, bcm_bp_core_resetctl(&bp, c));
            }
        }
    }
    BcmStage(Device, L"StageDone", STAGE_EROM);

    cap = BcmFindCap(Ctx, PCI_CAP_ID_EXP);
    BcmWriteReceipt(Device, L"PcieCap", cap);
    if (cap && NT_SUCCESS(BcmConfigRead32(Ctx, cap + 4, &v)))
        BcmWriteReceipt(Device, L"DevCapFlr", (v & PCI_EXP_DEVCAP_FLR) ? 1u : 0u);
    if (cap && NT_SUCCESS(BcmConfigRead32(Ctx, cap + 8, &v)))
        BcmWriteReceipt(Device, L"DevCtlSta", v);
    if (r != BCM_BP_OK) {
        ExFreePoolWithTag(cores, BCM_TAG);
        return;
    }
    cr4 = bcm_bp_find(cores, BCM_COREID_ARM_CR4);
    Ctx->Cores = cores; /* kept for the release-time reset */

    /* 0x02: CR4 halted out of reset with its clock on (brcmf_chip_set_passive), then the
     * TCM size from its bank registers - only once its agent shows it accessible */
    if ((Ctx->StageMask & STAGE_PASSIVE) && cr4) {
        BcmStage(Device, L"Stage", STAGE_PASSIVE);
        (VOID)bcm_bp_cr4_set_passive(&bp, cores);
        BcmWriteReceipt(Device, L"Cr4IoctlPassive", bcm_bp_core_ioctl(&bp, cr4));
        BcmWriteReceipt(Device, L"Cr4ResetCtlPassive", bcm_bp_core_resetctl(&bp, cr4));
        BcmWriteReceipt(Device, L"Cr4Accessible", (ULONG)bcm_bp_core_accessible(&bp, cr4));
        BcmStage(Device, L"Stage", STAGE_PASSIVE | 0x100u); /* bank registers next */
        Ctx->RamSize = bcm_bp_cr4_ramsize(&bp, cr4);
        BcmWriteReceipt(Device, L"TcmRamSize", Ctx->RamSize);
        BcmWriteReceipt(Device, L"TcmRamBase", Desc->tcm_rambase);
        BcmStage(Device, L"StageDone", STAGE_PASSIVE);
    }

    /* 0x04: OTP from the table's core, only when that core is accessible */
    if ((Ctx->StageMask & STAGE_OTP) && !(Ctx->StageMask & STAGE_OTP_LINUX_ORDER)) {
        BcmStage(Device, L"Stage", STAGE_OTP);
        otpbuf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2u * Desc->wlan_otp.words, BCM_TAG);
        if (otpbuf) {
            r = bcm_bp_otp_read(&bp, Desc, cores, otpbuf, 2u * Desc->wlan_otp.words, &otp);
            BcmWriteReceipt(Device, L"OtpStatus", (ULONG)r);
            if (r == BCM_BP_OK) {
                BcmWriteReceiptString(Device, L"OtpModule", otp.module);
                BcmWriteReceiptString(Device, L"OtpVendor", otp.vendor);
                BcmWriteReceiptString(Device, L"OtpVersion", otp.version);
            }
            ExFreePoolWithTag(otpbuf, BCM_TAG);
        }
        BcmStage(Device, L"StageDone", STAGE_OTP);
    }

    /* 0x08: whole-chip watchdog reset round trip (ASPM off around it), CR4 passive again */
    if (Ctx->StageMask & STAGE_WDRESET) {
        BcmStage(Device, L"Stage", STAGE_WDRESET);
        if (cap)
            (VOID)BcmConfigRead32(Ctx, cap + 0x10, &lnkctl);
        BcmWriteReceipt(Device, L"LinkCtlBefore", lnkctl);
        if (cap)
            (VOID)BcmConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & ~PCI_EXP_LNKCTL_ASPM & 0xffffu));
        r = bcm_bp_watchdog_reset(&bp, cores);
        BcmWriteReceipt(Device, L"WdResetStatus", (ULONG)r);
        Ctx->WindowCached = ~0u;
        if (cap)
            (VOID)BcmConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & 0xffffu));
        (VOID)BcmConfigRead32(Ctx, 0x04, &cmd);
        BcmWriteReceipt(Device, L"CmdStatusAfterReset", cmd);
        (VOID)BcmConfigRead32(Ctx, 0x10, &v);
        BcmWriteReceipt(Device, L"Bar0AfterReset", v);
        BcmStage(Device, L"Stage", STAGE_WDRESET | 0x100u); /* first backplane read after reset */
        chipAfter = BcmBpRd32(Ctx, Desc->enum_base + BCM_CC_REG_CHIPID);
        BcmWriteReceipt(Device, L"ChipIdAfterReset", chipAfter);
        BcmWriteReceipt(Device, L"WdResetChipOk", bcm_chipid_check(Desc, chipAfter) == 0 ? 1u : 0u);
        if (cr4 && bcm_chipid_check(Desc, chipAfter) == 0) {
            (VOID)bcm_bp_cr4_set_passive(&bp, cores);
            BcmWriteReceipt(Device, L"Cr4AccessibleAfterReset", (ULONG)bcm_bp_core_accessible(&bp, cr4));
        }
        BcmStage(Device, L"StageDone", STAGE_WDRESET);
    }

    /* 0x80: OTP after the reset round trip (Linux order), right before the download */
    if (Ctx->StageMask & STAGE_OTP_LINUX_ORDER) {
        BcmStage(Device, L"Stage", STAGE_OTP_LINUX_ORDER);
        otpbuf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2u * Desc->wlan_otp.words, BCM_TAG);
        if (otpbuf) {
            r = bcm_bp_otp_read(&bp, Desc, cores, otpbuf, 2u * Desc->wlan_otp.words, &otp);
            BcmWriteReceipt(Device, L"OtpStatus", (ULONG)r);
            if (r == BCM_BP_OK) {
                BcmWriteReceiptString(Device, L"OtpModule", otp.module);
                BcmWriteReceiptString(Device, L"OtpVendor", otp.vendor);
                BcmWriteReceiptString(Device, L"OtpVersion", otp.version);
            }
            ExFreePoolWithTag(otpbuf, BCM_TAG);
        }
        BcmStage(Device, L"StageDone", STAGE_OTP_LINUX_ORDER);
    }

    /* 0x40: endpoint link PM off for the firmware boot (single variable vs. 0x1F) */
    if (cap) {
        ULONG v2 = 0;
        if (NT_SUCCESS(BcmConfigRead32(Ctx, cap + 0x28, &v2)))
            BcmWriteReceipt(Device, L"DevCtl2Sta2", v2);
        if (NT_SUCCESS(BcmConfigRead32(Ctx, cap + 0x30, &v2)))
            BcmWriteReceipt(Device, L"LinkCtl2Sta2", v2);
        if (NT_SUCCESS(BcmConfigRead32(Ctx, cap + 0x10, &v2)))
            BcmWriteReceipt(Device, L"LinkCtlAtDownload", v2);
        if (Ctx->StageMask & STAGE_LINKPM_OFF) {
            BcmStage(Device, L"Stage", STAGE_LINKPM_OFF);
            (VOID)BcmConfigWrite16(Ctx, cap + 0x10,
                                     (USHORT)(v2 & ~(PCI_EXP_LNKCTL_ASPM | PCI_EXP_LNKCTL_CLKPM) & 0xffffu));
            if (NT_SUCCESS(BcmConfigRead32(Ctx, cap + 0x10, &v2)))
                BcmWriteReceipt(Device, L"LinkCtlLinkPmOff", v2);
            BcmStage(Device, L"StageDone", STAGE_LINKPM_OFF);
        }
    }

    /* 0x10: firmware download (needs the CR4 passive state and a fresh reset) */
    if ((Ctx->StageMask & (STAGE_DOWNLOAD | STAGE_PASSIVE | STAGE_WDRESET)) ==
        (STAGE_DOWNLOAD | STAGE_PASSIVE | STAGE_WDRESET)) {
        BcmStage(Device, L"Stage", STAGE_DOWNLOAD);
        BcmWriteReceipt(Device, L"DownloadStatus", (ULONG)BcmDownload(Device, Ctx, Desc, &bp));
        BcmStage(Device, L"StageDone", STAGE_DOWNLOAD);
    }
}

static ULONG BcmPcie2Rd(_In_ PBCM_BUS Ctx, _In_ ULONG Reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + Reg));
}
static VOID BcmPcie2Wr(_In_ PBCM_BUS Ctx, _In_ ULONG Reg, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + Reg), Value);
}
static VOID BcmTcmWrite(_In_ PBCM_BUS Ctx, _In_ ULONG Off, _In_reads_bytes_(Len) const UCHAR *Src,
                          _In_ ULONG Len)
{
    ULONG i = 0;
    for (; i + 4 <= Len; i += 4) {
        ULONG v = (ULONG)Src[i] | ((ULONG)Src[i + 1] << 8) | ((ULONG)Src[i + 2] << 16) |
                  ((ULONG)Src[i + 3] << 24);
        WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Off + i), v);
    }
    for (; i < Len; i++)
        WRITE_REGISTER_UCHAR((volatile UCHAR *)((PUCHAR)Ctx->Tcm + Off + i), Src[i]);
}
static VOID BcmTcmZero(_In_ PBCM_BUS Ctx, _In_ ULONG From, _In_ ULONG To)
{
    ULONG a;
    for (a = From & ~3u; a + 4 <= To; a += 4)
        if (a >= From)
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + a), 0);
}
static ULONG BcmScanKeysWord(_In_ PBCM_BUS Ctx);   /* 0.1.45.0, defined with BcmEscanKeys */
static VOID BcmSelectMbRegs(_In_ PBCM_BUS Ctx);    /* 0.1.51.0 */
static BOOLEAN BcmCheckGone(_In_ PBCM_BUS Ctx, _In_ ULONG Where);   /* 0.1.46.0 */
static VOID BcmFwDeadEnter(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* 0.1.55.0 */
static VOID BcmFwTrapPrevReceipts(_In_ WDFDEVICE Device);              /* 0.1.55.0 */
static ULONG BcmTcmRd32(_In_ PBCM_BUS Ctx, _In_ ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Off));
}

/* PASSIVE_LEVEL: whole file into paged pool (caller frees with BCM_TAG). */
static NTSTATUS BcmReadFile(_In_ PCUNICODE_STRING Path, UCHAR **Data, _Out_ ULONG *Len)
{
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h = NULL;
    NTSTATUS status;
    *Data = NULL;
    *Len = 0;
    InitializeObjectAttributes(&oa, (PUNICODE_STRING)Path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(status) && (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 0x800000))
        status = STATUS_FILE_TOO_LARGE;
    if (NT_SUCCESS(status)) {
        *Data = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)info.EndOfFile.QuadPart, BCM_TAG);
        if (!*Data)
            status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (NT_SUCCESS(status)) {
        status = ZwReadFile(h, NULL, NULL, NULL, &io, *Data, (ULONG)info.EndOfFile.QuadPart, NULL, NULL);
        if (NT_SUCCESS(status) && io.Information != (ULONG_PTR)info.EndOfFile.QuadPart)
            status = STATUS_END_OF_FILE;
        if (NT_SUCCESS(status))
            *Len = (ULONG)info.EndOfFile.QuadPart;
    }
    if (!NT_SUCCESS(status) && *Data) {
        ExFreePoolWithTag(*Data, BCM_TAG);
        *Data = NULL;
    }
    ZwClose(h);
    return status;
}

/* 0.1.39.0: Parameters FirmwareSet (DWORD 0..9, read at each device start): 0 or absent =
 * the paths as before; N = the same names with the digit N appended (FirmwareFileN,
 * NvramFileN, ClmFileN, TxcapFileN), so a second staged firmware set is one variable.  A
 * missing suffixed path fails like a missing path (never a silent mix of two sets). */
static ULONG BcmFirmwareSet(_In_ WDFDRIVER Driver)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = 0;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 0;
    RtlInitUnicodeString(&name, L"FirmwareSet");
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)) || v > 9)
        v = 0;
    WdfRegistryClose(key);
    return v;
}

/* 0.1.40.0: a small Parameters DWORD (0 when absent or above Max), read at device start */
static ULONG BcmParamDword(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _In_ ULONG Max)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = 0;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 0;
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)) || v > Max)
        v = 0;
    WdfRegistryClose(key);
    return v;
}

/* 0.1.55.0: as BcmParamDword, but an absent or out-of-range value reads Default */
static ULONG BcmParamDwordOr(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _In_ ULONG Max, _In_ ULONG Default)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = Default;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return Default;
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)) || v > Max)
        v = Default;
    WdfRegistryClose(key);
    return v;
}

/* 0.1.73.0: the stage-1 memory type Windows really gave a mapping (MAIR format).  AT S1E1R
 * writes PAR_EL1, a per-CPU register: no preemption or interrupt between the two. */
static ULONG BcmStage1Attr(_In_opt_ PVOID Va)
{
    KIRQL irql;
    ULONG64 par;
    if (!Va)
        return BCM_ATTR_NONE;
    KeRaiseIrql(HIGH_LEVEL, &irql);
    (void)__sys(ARM64_SYSINSTR(1, 0, 7, 8, 0), (__int64)(ULONG_PTR)Va);
    __isb(_ARM64_BARRIER_SY);
    par = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 0, 7, 4, 0));
    KeLowerIrql(irql);
    return bcm_par_attr(par);
}

/* 0.1.73.0: BARs are mapped write-combining (Normal-NC).  Behind today's m1n1 BAR trap the type
 * has no effect: EL2 performs every access.  Behind a stage-2 Device-nGnRE window the result is
 * Device-nGnRE: posted, not merged, not speculated.  Never use it with a plain stage-2
 * pass-through.  Parameters BarMapWc 0 = the old non-cached mapping. */
static PVOID BcmMapBar(_In_ BOOLEAN Wc, _In_ PHYSICAL_ADDRESS Start, _In_ SIZE_T Length)
{
    PVOID va = Wc ? MmMapIoSpaceEx(Start, Length, PAGE_READWRITE | PAGE_WRITECOMBINE) : NULL;
    return va ? va : MmMapIoSpaceEx(Start, Length, PAGE_READWRITE | PAGE_NOCACHE);
}

static NTSTATUS BcmParamPath(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _Out_ WDFSTRING *Out)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    WCHAR nameBuf[40];
    ULONG set = BcmFirmwareSet(Driver);
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
    *Out = NULL;
    if (!NT_SUCCESS(status))
        return status;
    status = WdfStringCreate(NULL, WDF_NO_OBJECT_ATTRIBUTES, Out);
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&name, Name);
        if (set) {
            RtlInitEmptyUnicodeString(&name, nameBuf, sizeof(nameBuf));
            if (NT_SUCCESS(RtlAppendUnicodeToString(&name, Name)) && name.Length + 2 * sizeof(WCHAR) <= name.MaximumLength) {
                nameBuf[name.Length / sizeof(WCHAR)] = (WCHAR)(L'0' + set);
                name.Length += sizeof(WCHAR);
            } else {
                RtlInitUnicodeString(&name, L"FirmwareSetNameTooLong");   /* fails the lookup */
            }
        }
        status = WdfRegistryQueryString(key, &name, *Out);
        if (!NT_SUCCESS(status)) {
            WdfObjectDelete(*Out);
            *Out = NULL;
        }
    }
    WdfRegistryClose(key);
    return status;
}

/* Parameters MacAddress: REG_BINARY of exactly 6 bytes, a unicast address that is not
 * all-zero.  The value itself is never written anywhere. */
static BOOLEAN BcmParamMac(_In_ WDFDRIVER Driver, _Out_writes_bytes_(6) UCHAR *Mac)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG len = 0, type = 0, i, any = 0;
    NTSTATUS status;
    RtlZeroMemory(Mac, 6);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    RtlInitUnicodeString(&name, L"MacAddress");
    status = WdfRegistryQueryValue(key, &name, 6, Mac, &len, &type);
    WdfRegistryClose(key);
    if (!NT_SUCCESS(status) || type != REG_BINARY || len != 6) {
        RtlZeroMemory(Mac, 6);
        return FALSE;
    }
    for (i = 0; i < 6; i++)
        any |= Mac[i];
    if (!any || (Mac[0] & 1u)) {
        RtlZeroMemory(Mac, 6);
        return FALSE;
    }
    return TRUE;
}

/* D17 (package after 0.1.70.0), PASSIVE (PrepareHardware): the platform MAC from the ACPI
 * companion's _DSD (Mu MUCPCWIFI002: \_SB.PCI1.RP00.WLAN, "local-mac-address", present only for
 * a valid address).  Sent down this device's own stack; ACPI.sys answers it when the function
 * has an ACPI node.  On an older Mu without Device (WLAN) there is no ACPI filter and the bus
 * driver rejects the IOCTL: that is "absent" (BCM_ACPI_MAC_EVAL_FAILED), never an error of the
 * start.  The reply is parsed by bcm_acpi_dsd_mac (host-tested) and wiped; the address is
 * never written to a receipt, a log or a debug print. */
#define BCM_ACPI_OUT_LEN 1024u
static NTSTATUS BcmAcpiEval(_In_ WDFDEVICE Device, _In_reads_(4) const CHAR *Name,
                            _Inout_updates_bytes_(Cap) UCHAR *Out, _In_ ULONG Cap, _Out_ SIZE_T *Got)
{
    ACPI_EVAL_INPUT_BUFFER in;
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    WDF_REQUEST_SEND_OPTIONS opt;
    ULONG_PTR got = 0;
    NTSTATUS st;
    RtlZeroMemory(&in, sizeof(in));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(in.MethodName, Name, sizeof(in.MethodName));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, Out, Cap);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opt, WDF_REL_TIMEOUT_IN_SEC(2));
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL, IOCTL_ACPI_EVAL_METHOD,
                                           &inDesc, &outDesc, &opt, &got);
    *Got = !NT_SUCCESS(st) ? 0 : got < Cap ? (SIZE_T)got : Cap;
    return st;
}

static int BcmAcpiDsdMac(_In_ WDFDEVICE Device, _Out_writes_bytes_(6) UCHAR *Mac, _Out_ NTSTATUS *St)
{
    SIZE_T got = 0;
    UCHAR *out;
    int rc;
    RtlZeroMemory(Mac, 6);
    out = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, BCM_ACPI_OUT_LEN, BCM_TAG);
    if (!out) {
        *St = STATUS_INSUFFICIENT_RESOURCES;
        return BCM_ACPI_MAC_EVAL_FAILED;
    }
    *St = BcmAcpiEval(Device, "_DSD", out, BCM_ACPI_OUT_LEN, &got);
    rc = NT_SUCCESS(*St) ? bcm_acpi_dsd_mac(out, got, Mac) : BCM_ACPI_MAC_EVAL_FAILED;
    RtlSecureZeroMemory(out, BCM_ACPI_OUT_LEN);
    ExFreePoolWithTag(out, BCM_TAG);
    return rc;
}

/* PASSIVE: the transmit calibration from the same ACPI companion (method WCAL, one Buffer; Mu
 * builds it from the ADT).  0 = absent: an older Mu, or a machine without the property.  The
 * bytes are never written to a receipt, a log or a debug print. */
static ULONG BcmAcpiCal(_In_ WDFDEVICE Device, _Out_writes_bytes_(Cap) UCHAR *Cal, _In_ ULONG Cap, _Out_ NTSTATUS *St)
{
    const ULONG outLen = Cap + 16u;                     /* output header 12, argument header 4 */
    const uint8_t *data = NULL;
    size_t n = 0;
    SIZE_T got = 0;
    UCHAR *out = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, outLen, BCM_TAG);
    if (!out) {
        *St = STATUS_INSUFFICIENT_RESOURCES;
        return 0;
    }
    *St = BcmAcpiEval(Device, "WCAL", out, outLen, &got);
    if (NT_SUCCESS(*St) && bcm_acpi_buffer(out, got, Cap, &data, &n) == 0)
        RtlCopyMemory(Cal, data, n);
    RtlSecureZeroMemory(out, outLen);
    ExFreePoolWithTag(out, BCM_TAG);
    return (ULONG)n;
}

/* PASSIVE_LEVEL (PrepareHardware): one 32-bit WDF common buffer for the msgbuf rings and
 * buffers; its logical address is the guest IPA, translated by the G3c identity DART
 * window (Windows has no IOMMU description for the port). */
static VOID BcmDmaAlloc(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG ShVersion)
{
    WDF_DMA_ENABLER_CONFIG cfg;
    NTSTATUS status;
    if (Ctx->CommonBuffer || bcm_mb_make_layout(ShVersion, &Ctx->Mb) != 0)
        return;
    WDF_DMA_ENABLER_CONFIG_INIT(&cfg, WdfDmaProfilePacket, Ctx->Mb.total);
    status = WdfDmaEnablerCreate(Device, &cfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->DmaEnabler);
    if (NT_SUCCESS(status))
        status = WdfCommonBufferCreate(Ctx->DmaEnabler, Ctx->Mb.total, WDF_NO_OBJECT_ATTRIBUTES,
                                       &Ctx->CommonBuffer);
    BcmWriteReceipt(Device, L"CommonBufferStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        Ctx->CommonBuffer = NULL;
        return;
    }
    Ctx->CbVa = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(Ctx->CommonBuffer);
    Ctx->CbLa = (ULONGLONG)WdfCommonBufferGetAlignedLogicalAddress(Ctx->CommonBuffer).QuadPart;
}

/* R3: per-load reset, then the brcmfmac PCIe firmware download and shared-area poll. */
static DOWNLOAD_STATUS BcmDownload(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx,
                                     _In_ const bcm_chip_desc *Desc, _In_ const bcm_bp *Bp)
{
    WDFSTRING fwPath = NULL, nvPath = NULL;
    UNICODE_STRING us;
    UCHAR *fw = NULL, *nvText = NULL, *nvImage = NULL;
    ULONG fwLen = 0, nvTextLen = 0, ramsize, mbInt, mbMask, cfg, before, shared = 0, ms;
    SIZE_T nvLen = 0, cap = 0;
    const bcm_bp_core *cr4, *pcie;
    bcm_dl_plan plan;
    LARGE_INTEGER t0;
    UCHAR seed[BCM_DL_SEED_LEN];
    UCHAR footer[8];
    DOWNLOAD_STATUS st = DlNotRun;
    LARGE_INTEGER delay;

    cr4 = bcm_bp_find(Ctx->Cores, BCM_COREID_ARM_CR4);
    pcie = bcm_bp_find(Ctx->Cores, BCM_COREID_PCIE2);
    if (!cr4 || !pcie)
        return DlNoCore;
    if (!Ctx->Tcm || Ctx->Bar0Length < BCM_PCIE_BAR0_MIN_MAP)
        return DlNoTcmBar;

    /* the reset round trip and the CR4 passive state come from stages 0x08 / 0x02 */
    if (pcie->rev >= 64) {
        mbInt = BCM_PCIE2_64_MAILBOXINT;
        mbMask = BCM_PCIE2_64_MAILBOXMASK;
    } else {
        mbInt = BCM_PCIE2_MAILBOXINT;
        mbMask = BCM_PCIE2_MAILBOXMASK;
    }
    cfg = BcmPcie2Rd(Ctx, mbInt);
    if (cfg != 0xffffffffu)
        BcmPcie2Wr(Ctx, mbInt, cfg);

    if (!NT_SUCCESS(BcmParamPath(WdfDeviceGetDriver(Device), L"FirmwareFile", &fwPath)) ||
        !NT_SUCCESS(BcmParamPath(WdfDeviceGetDriver(Device), L"NvramFile", &nvPath))) {
        st = DlNoFiles;
        goto out;
    }
    BcmWriteReceipt(Device, L"FirmwareSet", BcmFirmwareSet(WdfDeviceGetDriver(Device)));   /* 0.1.39.0 */
    /* EXP2513: without the platform MAC this firmware stops at ~83 ms; refuse instead.
     * D17: ACPI _DSD first (MacSource 1), the Parameters value only as the bench override (2),
     * else no address (0) and the download refuses */
    {
        UCHAR pm[6];
        NTSTATUS as = STATUS_SUCCESS;
        int arc = BcmAcpiDsdMac(Device, Ctx->Mac, &as);
        BOOLEAN pv = BcmParamMac(WdfDeviceGetDriver(Device), pm);
        uint32_t src = bcm_mac_source(arc, pv ? 1 : 0);
        if (src == 2u)
            RtlCopyMemory(Ctx->Mac, pm, 6);
        else if (src == 0u)
            RtlZeroMemory(Ctx->Mac, 6);
        RtlSecureZeroMemory(pm, sizeof(pm));
        Ctx->MacValid = src != 0u ? TRUE : FALSE;
        BcmWriteReceipt(Device, L"MacPresent", Ctx->MacValid ? 1u : 0u);
        BcmWriteReceipt(Device, L"MacSource", src);                     /* 1 ACPI, 2 override, 0 none */
        BcmWriteReceipt(Device, L"MacAcpiResult", (ULONG)arc);          /* BCM_ACPI_MAC_* */
        BcmWriteReceipt(Device, L"MacAcpiStatus", (ULONG)as);           /* the IOCTL's NTSTATUS */
    }
    if (!Ctx->MacValid) {
        st = DlNoMac;
        goto out;
    }
    WdfStringGetUnicodeString(fwPath, &us);
    if (!NT_SUCCESS(BcmReadFile(&us, &fw, &fwLen)) || fwLen < 4) {
        st = DlFileError;
        goto out;
    }
    WdfStringGetUnicodeString(nvPath, &us);
    if (!NT_SUCCESS(BcmReadFile(&us, &nvText, &nvTextLen))) {
        st = DlFileError;
        goto out;
    }
    BcmWriteReceipt(Device, L"FwLength", fwLen);
    BcmWriteReceipt(Device, L"NvramTextLength", nvTextLen);
    cap = bcm_nvram_image_bound(nvTextLen);
    nvImage = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, cap, BCM_TAG);
    if (!nvImage) {
        st = DlNoMemory;
        goto out;
    }
    if (bcm_nvram_build_image_mac((const char *)nvText, nvTextLen, Ctx->Mac, nvImage, cap, &nvLen) != BCM_NVRAM_OK ||
        nvLen < 4 || nvLen > cap) {
        st = DlNvramError;
        goto out;
    }
    BcmWriteReceipt(Device, L"NvramImageLength", (ULONG)nvLen);
    {
        ULONG token = 0;
        RtlCopyMemory(&token, nvImage + (nvLen - sizeof(token)), sizeof(token)); /* little-endian */
        BcmWriteReceipt(Device, L"NvramToken", token);
    }
    if (!NT_SUCCESS(BCryptGenRandom(NULL, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        st = DlRngError;
        goto out;
    }


    ramsize = bcm_bp_cr4_ramsize(Bp, cr4);
    BcmWriteReceipt(Device, L"TcmRamSize", ramsize);
    BcmWriteReceipt(Device, L"TcmBarLength", (ULONG)Ctx->TcmLength);
    if (bcm_dl_make_plan(Desc->tcm_rambase, ramsize, (uint32_t)Ctx->TcmLength, fwLen, (uint32_t)nvLen,
                         &plan) != BCM_BP_OK) {
        st = DlPlanError;
        goto out;
    }
    BcmWriteReceipt(Device, L"NvramAddr", plan.nvram_addr);
    BcmWriteReceipt(Device, L"SeedAddr", plan.seed_addr);

    /* attach: rewrite the BAR1 window size register (brcmf_pcie_attach) */
    BcmSetWindow(Ctx, pcie->base);
    BcmPcie2Wr(Ctx, BCM_PCIE2_CONFIGADDR, BCM_PCIE2_CFG_BAR1_WINSZ);
    cfg = BcmPcie2Rd(Ctx, BCM_PCIE2_CONFIGDATA);
    BcmPcie2Wr(Ctx, BCM_PCIE2_CONFIGDATA, cfg);

    /* enter download state: every dongle->host interrupt masked */
    BcmPcie2Wr(Ctx, mbMask, 0);
    BcmPcie2Wr(Ctx, mbInt, 0xffffffffu);
    (VOID)BcmConfigWrite32(Ctx, BCM_PCIE_CFG_INTMASK, 0);
    BcmPcie2Wr(Ctx, BCM_PCIE2_CONFIGADDR, BCM_PCIE2_CFG_TLCNTRL_5);
    BcmPcie2Wr(Ctx, BCM_PCIE2_CONFIGDATA, 0xffffffffu);

    /* firmware, last word cleared, NVRAM at the top, seed footer + seed below it */
    t0 = KeQueryPerformanceCounter(NULL);
    BcmTcmWrite(Ctx, plan.fw_addr, fw, fwLen);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + plan.last_word), 0);
    /* C6385 false positive: nvLen <= cap is checked after bcm_nvram_build_image */
#pragma warning(suppress : 6385)
    BcmTcmWrite(Ctx, plan.nvram_addr, nvImage, (ULONG)nvLen);
    footer[0] = (UCHAR)(BCM_DL_SEED_LEN & 0xffu);
    footer[1] = (UCHAR)((BCM_DL_SEED_LEN >> 8) & 0xffu);
    footer[2] = 0;
    footer[3] = 0;
    footer[4] = (UCHAR)(BCM_DL_SEED_MAGIC & 0xffu);
    footer[5] = (UCHAR)((BCM_DL_SEED_MAGIC >> 8) & 0xffu);
    footer[6] = (UCHAR)((BCM_DL_SEED_MAGIC >> 16) & 0xffu);
    footer[7] = (UCHAR)((BCM_DL_SEED_MAGIC >> 24) & 0xffu);
    BcmTcmWrite(Ctx, plan.seed_footer_addr, footer, sizeof(footer));
    BcmTcmWrite(Ctx, plan.seed_addr, seed, sizeof(seed));
    BcmWriteReceiptBinary(Device, L"SeedBytes", seed, sizeof(seed));
    BcmWriteReceipt(Device, L"SeedFooterAddr", plan.seed_footer_addr);
    BcmTcmZero(Ctx, plan.clear_from, plan.clear_to);
    BcmWriteReceipt(Device, L"DlWriteMs", BcmMsSince(t0));

    /* read-back verification of everything written (validates the bulk write path) */
    t0 = KeQueryPerformanceCounter(NULL);
    {
        ULONG bad = 0, firstOff = 0xffffffffu, firstExp = 0, firstAct = 0, i;
        struct { const UCHAR *src; ULONG addr; ULONG len; PCWSTR name; } chk[3];
        ULONG k;
        chk[0].src = fw; chk[0].addr = plan.fw_addr; chk[0].len = fwLen & ~3u; chk[0].name = L"VerifyFwBad";
        chk[1].src = nvImage; chk[1].addr = plan.nvram_addr; chk[1].len = (ULONG)nvLen & ~3u; chk[1].name = L"VerifyNvramBad";
        chk[2].src = footer; chk[2].addr = plan.seed_footer_addr; chk[2].len = sizeof(footer); chk[2].name = L"VerifyFooterBad";
        for (k = 0; k < 3; k++) {
            ULONG kbad = 0;
            for (i = 0; i < chk[k].len; i += 4) {
                ULONG exp = (ULONG)chk[k].src[i] | ((ULONG)chk[k].src[i + 1] << 8) |
                            ((ULONG)chk[k].src[i + 2] << 16) | ((ULONG)chk[k].src[i + 3] << 24);
                ULONG act = BcmTcmRd32(Ctx, chk[k].addr + i);
                if (act != exp) {
                    if (firstOff == 0xffffffffu) {
                        firstOff = chk[k].addr + i;
                        firstExp = exp;
                        firstAct = act;
                    }
                    kbad++;
                }
            }
            BcmWriteReceipt(Device, chk[k].name, kbad);
            bad += kbad;
        }
        BcmWriteReceipt(Device, L"VerifyBadTotal", bad);
        BcmWriteReceipt(Device, L"VerifyFirstBadAddr", firstOff);
        BcmWriteReceipt(Device, L"VerifyFirstBadExp", firstExp);
        BcmWriteReceipt(Device, L"VerifyFirstBadAct", firstAct);
        BcmWriteReceipt(Device, L"VerifySeedWord0", BcmTcmRd32(Ctx, plan.seed_addr));
    }
    BcmWriteReceipt(Device, L"DlVerifyMs", BcmMsSince(t0));
    before = BcmTcmRd32(Ctx, plan.last_word);
    BcmWriteReceipt(Device, L"LastWordBefore", before);

    /* exit download state: reset vector to TCM 0, release the ARM */
    BcmWriteReceipt(Device, L"ResetVector", (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) |
                                                 ((ULONG)fw[3] << 24));
    WRITE_REGISTER_ULONG((volatile ULONG *)Ctx->Tcm,
                         (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) | ((ULONG)fw[3] << 24));
    BcmWriteReceipt(Device, L"TcmWord0AfterVector", BcmTcmRd32(Ctx, 0));
    (VOID)bcm_bp_cr4_set_active(Bp, Ctx->Cores);
    Ctx->FwStarted = TRUE;
    BcmWriteReceipt(Device, L"Cr4IoctlAfterRelease", bcm_bp_core_ioctl(Bp, cr4));
    BcmWriteReceipt(Device, L"Cr4ResetCtlAfterRelease", bcm_bp_core_resetctl(Bp, cr4));

    for (ms = 0; ms < BCM_FW_UP_TIMEOUT_MS; ms += 50) {
        delay.QuadPart = -50LL * 10000;
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        shared = BcmTcmRd32(Ctx, plan.last_word);
        if (shared != before)
            break;
    }
    BcmWriteReceipt(Device, L"FwUpMs", ms);
    BcmWriteReceipt(Device, L"SharedRamAddr", shared);
    BcmWriteReceipt(Device, L"Cr4StateAfter", bcm_bp_core_state(Bp, cr4));
    BcmWriteReceipt(Device, L"Cr4IoctlAfterPoll", bcm_bp_core_ioctl(Bp, cr4));
    BcmWriteReceipt(Device, L"Cr4ResetCtlAfterPoll", bcm_bp_core_resetctl(Bp, cr4));
    if (shared == before) {
        st = DlTimeout;
        /* status-6 rung: RAM tail (console/trap area) and the 4 KiB after the image */
        {
            ULONG tailLen = 0x10000, headLen = 0x1000, i;
            PULONG tbuf = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, tailLen, BCM_TAG);
            if (tbuf) {
                ULONG from = Desc->tcm_rambase + ramsize - tailLen;
                for (i = 0; i < tailLen / 4; i++)
                    tbuf[i] = BcmTcmRd32(Ctx, from + 4 * i);
                BcmWriteReceipt(Device, L"DumpTailAddr", from);
                BcmWriteReceiptBinary(Device, L"DumpTail", tbuf, tailLen);
                for (i = 0; i < headLen / 4; i++)
                    tbuf[i] = BcmTcmRd32(Ctx, ((plan.fw_addr + fwLen + 3) & ~3u) + 4 * i);
                BcmWriteReceipt(Device, L"DumpAfterFwAddr", (plan.fw_addr + fwLen + 3) & ~3u);
                BcmWriteReceiptBinary(Device, L"DumpAfterFw", tbuf, headLen);
                for (i = 0; i < 0x100 / 4; i++)
                    tbuf[i] = BcmTcmRd32(Ctx, 4 * i);
                BcmWriteReceiptBinary(Device, L"DumpTcm0", tbuf, 0x100);
                ExFreePoolWithTag(tbuf, BCM_TAG);
            }
        }
        /* post-timeout image diff: which words did the running firmware (or anyone) change */
        {
            ULONG nb = (fwLen + 0xffffu) >> 16, i, changed = 0, nlist = 0;
            PULONG hist = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, nb * sizeof(ULONG), BCM_TAG);
            PULONG list = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, 128 * 3 * sizeof(ULONG), BCM_TAG);
            if (hist && list) {
                for (i = 0; i + 4 <= fwLen; i += 4) {
                    ULONG exp = (ULONG)fw[i] | ((ULONG)fw[i + 1] << 8) | ((ULONG)fw[i + 2] << 16) |
                                ((ULONG)fw[i + 3] << 24);
                    ULONG act = BcmTcmRd32(Ctx, plan.fw_addr + i);
                    if (act != exp) {
                        changed++;
                        hist[i >> 16]++;
                        if (nlist < 128) {
                            list[3 * nlist] = plan.fw_addr + i;
                            list[3 * nlist + 1] = exp;
                            list[3 * nlist + 2] = act;
                            nlist++;
                        }
                    }
                }
                BcmWriteReceipt(Device, L"PostChangedWords", changed);
                BcmWriteReceiptBinary(Device, L"PostChangedHist64K", hist, nb * sizeof(ULONG));
                BcmWriteReceiptBinary(Device, L"PostChangedFirst128", list, nlist * 3 * sizeof(ULONG));
            }
            if (hist)
                ExFreePoolWithTag(hist, BCM_TAG);
            if (list)
                ExFreePoolWithTag(list, BCM_TAG);
        }
    } else if (shared < Desc->tcm_rambase || shared >= Desc->tcm_rambase + ramsize ||
               (SIZE_T)shared + 4 > Ctx->TcmLength) {
        st = DlBadShared;
    } else {
        BcmWriteReceipt(Device, L"SharedFlags", BcmTcmRd32(Ctx, shared));
        Ctx->SharedAddr = shared;
        Ctx->RamSize = ramsize;
        Ctx->Pcie2Rev = pcie->rev;
        BcmDmaAlloc(Device, Ctx, BcmTcmRd32(Ctx, shared) & BCM_SH_VERSION_MASK);
        if (Ctx->StageMask & (STAGE_RXPOST | STAGE_FLOWRING))
            (VOID)BcmDataAlloc(Device, Ctx);
        st = DlSharedOk;
    }
out:
    RtlSecureZeroMemory(seed, sizeof(seed));
    BcmWriteReceipt(Device, L"MacRedactions", (ULONG)InterlockedCompareExchange(&Ctx->MacRedactions, 0, 0));
    if (nvImage) {
        RtlSecureZeroMemory(nvImage, cap); /* carries the platform address */
        ExFreePoolWithTag(nvImage, BCM_TAG);
    }
    if (nvText)
        ExFreePoolWithTag(nvText, BCM_TAG);
    if (fw)
        ExFreePoolWithTag(fw, BCM_TAG);
    if (fwPath)
        WdfObjectDelete(fwPath);
    if (nvPath)
        WdfObjectDelete(nvPath);
    return st;
}

/* DIRQL.  Before the rings are up nothing of ours can be pending: never claim.  With the
 * rings up, claim exactly when the dongle's MAILBOXINT is non-zero: mask the mailbox
 * (the level line drops) and leave the work to the DPC.  Unclaimed entries still feed
 * the storm guard (the line is shared with the Bluetooth function). */
BOOLEAN
BcmEvtIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PBCM_BUS ctx = BcmBusGetContext(WdfInterruptGetDevice(Interrupt));
    BOOLEAN claimed = FALSE;
    UNREFERENCED_PARAMETER(MessageID);
    /* 0.1.51.0: the mailbox is read in the start window too (registers known before the
     * interrupt is connected); a set bit is always claimed and cleared (bcm_isr_plan) */
    if (!InterlockedCompareExchange(&ctx->HwStopped, 0, 0) && ctx->Bar0 && ctx->MbIntReg) {
        BOOLEAN up = InterlockedCompareExchange(&ctx->RingsUp, 0, 0) != 0;
        ULONG st = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbIntReg));
        uint32_t plan = bcm_isr_plan(up ? 1 : 0, st);
        if (st == 0xffffffffu)
            InterlockedIncrement(&ctx->IsrAllOnes);   /* 0.1.46.0: the live tick confirms "gone" */
        if (plan == BCM_ISR_EARLY) {
            /* rings not up: mask everything and ack every bit read, here (no DPC yet) */
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbMaskReg), 0);
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbIntReg), st);
            InterlockedIncrement(&ctx->IsrEarly);
            InterlockedExchange(&ctx->IsrEarlyLast, (LONG)st);
            claimed = TRUE;
        } else if (plan == BCM_ISR_NONE && st != 0xffffffffu &&
                   InterlockedCompareExchange(&ctx->UnclaimedSnapTaken, 1, 0) == 0) {
            /* 0.1.51.0: once per start - the line fired but our MAILBOXINT is clear */
            PUCHAR p2 = (PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2;
            ctx->UnclaimedSnap[0] = up ? 1u : 0u;
            ctx->UnclaimedSnap[1] = st;
            ctx->UnclaimedSnap[2] = READ_REGISTER_ULONG((volatile ULONG *)(p2 + 0x20u));   /* INTSTATUS */
            ctx->UnclaimedSnap[3] = READ_REGISTER_ULONG((volatile ULONG *)(p2 + 0x24u));   /* INTMASK */
            ctx->UnclaimedSnap[4] = READ_REGISTER_ULONG((volatile ULONG *)(p2 + BCM_PCIE2_MAILBOXINT));
            ctx->UnclaimedSnap[5] = READ_REGISTER_ULONG((volatile ULONG *)(p2 + BCM_PCIE2_MAILBOXMASK));
            ctx->UnclaimedSnap[6] = READ_REGISTER_ULONG((volatile ULONG *)(p2 + BCM_PCIE2_64_MAILBOXMASK));
        } else if (plan == BCM_ISR_CLAIM) {
            LONG n;
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbMaskReg), 0);
            (VOID)InterlockedCompareExchange(&ctx->FirstMbInt, (LONG)st, 0);
            n = InterlockedIncrement(&ctx->MbIntLogN);
            if (n >= 1 && n <= 8)
                ctx->MbIntLog[n - 1] = st;
            InterlockedIncrement(&ctx->Claims);
            (VOID)WdfInterruptQueueDpcForIsr(Interrupt);
            claimed = TRUE;
        }
    }
    if (!claimed)
        InterlockedIncrement(&ctx->IsrCount);
    {
        /* 0.1.49.0: the storm guard sees every entry in every state (start window, running,
         * gated, gone): an unclaimed run or a claimed rate the ack does not stop */
        uint32_t why = bcm_storm_isr(&ctx->Storm, KeQueryInterruptTime(), claimed ? 1 : 0);
        if (why && InterlockedExchange(&ctx->GuardQueued, 1) == 0) {
            /* A level storm re-enters this CPU at every EOI: run the guard elsewhere. */
            (VOID)KeInsertQueueDpc(&ctx->GuardDpc[KeGetCurrentProcessorNumberEx(NULL) == 0 ? 1 : 0],
                                   (PVOID)(ULONG_PTR)why, NULL);
            bcm_storm_reset(&ctx->Storm);   /* the next firing needs a new run / window */
        }
    }
    return claimed;
}

static USHORT BcmTcmRd16(_In_ PBCM_BUS Ctx, _In_ ULONG Off)
{
    return READ_REGISTER_USHORT((volatile USHORT *)((PUCHAR)Ctx->Tcm + Off));
}
static VOID BcmTcmWr16(_In_ PBCM_BUS Ctx, _In_ ULONG Off, _In_ USHORT V)
{
    WRITE_REGISTER_USHORT((volatile USHORT *)((PUCHAR)Ctx->Tcm + Off), V);
}
static VOID BcmTcmWr32(_In_ PBCM_BUS Ctx, _In_ ULONG Off, _In_ ULONG V)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Off), V);
}

/* Ring index access: TCM (brcmf_pcie_read/write_tcm16) or the host index region in the
 * common buffer (brcmf_pcie_read/write_idx), per the layout's idx_host. */
static USHORT BcmIdxRd16(_In_ PBCM_BUS Ctx, _In_ ULONG Addr)
{
    if (Ctx->Mb.idx_host) {
        KeMemoryBarrier();
        return *(volatile USHORT *)(Ctx->CbVa + Ctx->Mb.idx_off + Addr);
    }
    return BcmTcmRd16(Ctx, Addr);
}
static VOID BcmIdxWr16(_In_ PBCM_BUS Ctx, _In_ ULONG Addr, _In_ USHORT V)
{
    if (Ctx->Mb.idx_host) {
        *(volatile USHORT *)(Ctx->CbVa + Ctx->Mb.idx_off + Addr) = V;
        KeMemoryBarrier();
        return;
    }
    BcmTcmWr16(Ctx, Addr, V);
}

/* DISPATCH_LEVEL: count one rejected scan event by rule (EXP2523: ScanParseErrors 1 of 12
 * without a name).  Rule 1..3 = event header rules, 4..7 = escan result rules.  The first
 * rejection's shape is kept: lengths, event type/status, the OUI/subtype bytes and the
 * escan header words - never the address bytes 0..11 or any bss_info content. */
static VOID BcmScanParseReject(_In_ PBCM_BUS Ctx, _In_ ULONG Rule, _In_reads_bytes_(Len) const UCHAR *Buf,
                               _In_ ULONG Len, _In_opt_ const bcm_event *Ev,
                               _In_reads_bytes_opt_(DataLen) const UCHAR *Data, _In_ ULONG DataLen)
{
    bcm_escan_shape sh;
    if (Rule == 0 || Rule >= RTL_NUMBER_OF(Ctx->ScanParseRule))
        Rule = 0;
    Ctx->ScanParseRule[Rule]++;
    if (Ctx->ScanParseFirstRule)
        return;
    Ctx->ScanParseFirstRule = Rule ? Rule : 0xffu;
    Ctx->ScanParseFirstLen = Len;
    if (Buf && Len >= 24)
        Ctx->ScanParseFirstOui = (ULONG)Buf[19] << 24 | (ULONG)Buf[20] << 16 | (ULONG)Buf[21] << 8 | Buf[23];
    if (Ev) {
        Ctx->ScanParseFirstEvType = Ev->event_type;
        Ctx->ScanParseFirstStatus = Ev->status;
        Ctx->ScanParseFirstDataLen = Ev->datalen;
    }
    if (Data) {
        bcm_escan_result_shape(Data, DataLen, &sh);
        Ctx->ScanParseFirstBufLen = sh.buflen;
        Ctx->ScanParseFirstBssCount = sh.bss_count;
        Ctx->ScanParseFirstBiLen = sh.bilen;
    }
}

/* PASSIVE: the per-rule counters and the first rejection's shape (counts and lengths only). */
VOID BcmBusWriteScanParseReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    static const PCWSTR names[8] = {
        L"ScanParseRuleOther", L"ScanParseEvShort", L"ScanParseEvOui", L"ScanParseEvDatalen",
        L"ScanParseResShort", L"ScanParseResBuflen", L"ScanParseResCount", L"ScanParseResBilen"};
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(names); i++)
        BcmWriteReceipt(Device, names[i], Ctx->ScanParseRule[i]);
    BcmWriteReceipt(Device, L"ScanParseFirstRule", Ctx->ScanParseFirstRule);
    BcmWriteReceipt(Device, L"ScanParseFirstLen", Ctx->ScanParseFirstLen);
    BcmWriteReceipt(Device, L"ScanParseFirstOui", Ctx->ScanParseFirstOui);
    BcmWriteReceipt(Device, L"ScanParseFirstEvType", Ctx->ScanParseFirstEvType);
    BcmWriteReceipt(Device, L"ScanParseFirstStatus", Ctx->ScanParseFirstStatus);
    BcmWriteReceipt(Device, L"ScanParseFirstDataLen", Ctx->ScanParseFirstDataLen);
    BcmWriteReceipt(Device, L"ScanParseFirstBufLen", Ctx->ScanParseFirstBufLen);
    BcmWriteReceipt(Device, L"ScanParseFirstBssCount", Ctx->ScanParseFirstBssCount);
    BcmWriteReceipt(Device, L"ScanParseFirstBiLen", Ctx->ScanParseFirstBiLen);
    /* W2 rev 4: scan ownership by sync_id (counts, ids and timings only) */
    BcmWriteReceipt(Device, L"ScanNumber", Ctx->ScanNumber);
    BcmWriteReceipt(Device, L"ScanIdStale", Ctx->ScanSm.stale);
    BcmWriteReceipt(Device, L"ScanIdUnknown", Ctx->ScanSm.unknown);
    BcmWriteReceipt(Device, L"ScanIdNone", Ctx->ScanSm.noid);
    BcmWriteReceipt(Device, L"ScanAbortStatusEnds", Ctx->ScanSm.abort_ends);
    BcmWriteReceipt(Device, L"ScanIdleFinals", Ctx->ScanSm.idle_final);
    BcmWriteReceipt(Device, L"ScanIdlePartials", Ctx->ScanSm.idle_partial);
    BcmWriteReceipt(Device, L"ScanIdleLastId", Ctx->ScanSm.idle_last_id);
    BcmWriteReceipt(Device, L"ScanIdleLastStatus", Ctx->ScanSm.idle_last_status);
    BcmWriteReceiptBinary(Device, L"ScanRing", Ctx->ScanRing, (ULONG)sizeof(Ctx->ScanRing));
    /* rev 5 change A */
    BcmWriteReceipt(Device, L"ScanAbortHost", Ctx->ScanAbortHost);
    BcmWriteReceipt(Device, L"ScanAbortFwLast", Ctx->ScanAbortFwLast);
    BcmWriteReceipt(Device, L"ScanAbortAtMsLast", Ctx->ScanAbortAtMsLast);
    BcmWriteReceipt(Device, L"ScanAbortNotes", Ctx->ScanSm.abort_notes);
    BcmWriteReceipt(Device, L"ScanAbortTaken", Ctx->ScanSm.abort_taken);
    BcmWriteReceipt(Device, L"ScanAbortSinceMsLast", Ctx->ScanAbortSinceMsLast);
    BcmWriteReceipt(Device, L"ScanRingStride", BCM_SCAN_RING_W);
    /* rev 5 change B */
    BcmWriteReceipt(Device, L"EvRepostDpc", (ULONG)Ctx->EvRepostDpc);
    BcmWriteReceipt(Device, L"EvRepostPassive", (ULONG)Ctx->EvRepostPassive);
    BcmWriteReceipt(Device, L"EvWhileIdle", (ULONG)Ctx->EvWhileIdle);
    BcmWriteReceipt(Device, L"EvIdleLastType", (ULONG)Ctx->EvIdleLastType);
}

VOID BcmBusRequestScanAbort(_In_ PBCM_BUS Ctx)
{
    InterlockedExchange(&Ctx->ScanAbortReq, 1);
}

VOID BcmBusNoteScanAbort(_In_ PBCM_BUS Ctx)
{
    /* PASSIVE, on the scan worker (the only caller is BcmBusEscanRun's abort path) */
    bcm_scan_sm_note_abort(&Ctx->ScanSm, (uint64_t)KeQueryPerformanceCounter(NULL).QuadPart);
}

/* 0.1.30.0 M1: phase record of the last associated scan (bcm_phase).  PhaseLock is a
 * leaf: callers hold no other bus lock.  Slot 0's r is the device-visible index. */
static ULONG BcmPhaseMs(_In_ PBCM_BUS Ctx)
{
    ULONGLONG ms = (KeQueryInterruptTime() - Ctx->PhaseT0) / 10000ull;
    return ms >= 0xffffffffull ? 0xfffffffeu : (ULONG)ms;
}

static VOID BcmPhaseSlot0(_In_ PBCM_BUS Ctx, _Out_ ULONG *R, _Out_ ULONG *W)
{
    *R = 0xffffu;
    *W = 0xffffu;
    if (Ctx->Flows.n && bcm_flow_is_open(&Ctx->Flows, 0)) {
        *R = BcmIdxRd16(Ctx, Ctx->FlowRing[0].r_idx_addr);
        *W = Ctx->FlowRing[0].w;
    }
}

static VOID BcmPhaseAdd(_In_ PBCM_BUS Ctx, _In_ ULONG Kind, _In_ ULONG Arg, _In_ ULONG R, _In_ ULONG W)
{
    KIRQL irql;
    if (!InterlockedCompareExchange(&Ctx->PhaseOn, 0, 0))
        return;
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    (VOID)bcm_phase_add(&Ctx->Phase, Kind, Arg, BcmPhaseMs(Ctx), R, W);
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
}

static VOID BcmPhaseAddSlot0(_In_ PBCM_BUS Ctx, _In_ ULONG Kind, _In_ ULONG Arg)
{
    ULONG r, w;
    if (!InterlockedCompareExchange(&Ctx->PhaseOn, 0, 0))
        return;
    BcmPhaseSlot0(Ctx, &r, &w);
    BcmPhaseAdd(Ctx, Kind, Arg, r, w);
}

/* 0.1.41.0: per-ring snapshot (bcm_rsnap) at START / EXIT / FINAL / AFTER.  Index reads
 * outside PhaseLock (receipts only, racy by design); the first sight of each point is kept. */
static VOID BcmRingSnap(_In_ PBCM_BUS Ctx, _In_ ULONG Scan, _In_ ULONG Point, _In_ ULONG Chan)
{
    uint32_t e[BCM_RSNAP_RINGS][2];
    ULONG i;
    KIRQL irql;
    bcm_mb_ring *rg;
    if (Point == BCM_RS_EXIT) {
        int due;
        KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
        due = bcm_rsnap_exit_due(&Ctx->RSnap, Chan);
        KeReleaseSpinLock(&Ctx->PhaseLock, irql);
        if (!due)
            return;
    }
    for (i = 0; i < BCM_RING_H2D_COUNT; i++) {
        rg = &Ctx->Mb.ring[i];
        bcm_rsnap_pack(rg, rg->max_item != 0, rg->w,
                       rg->max_item ? BcmIdxRd16(Ctx, rg->r_idx_addr) : 0, e[i]);
    }
    for (i = 0; i < 4u; i++) {
        int open = i < Ctx->Flows.n && bcm_flow_is_open(&Ctx->Flows, (uint16_t)i);
        rg = &Ctx->FlowRing[i];
        /* 0.1.54.0: the ring's creation generation in word b (RECREATED verdict) */
        bcm_rsnap_pack_gen(rg, open, rg->w, open ? BcmIdxRd16(Ctx, rg->r_idx_addr) : 0, Ctx->FlowGen[i], e[2 + i]);
    }
    for (i = 0; i < 3u; i++) {
        rg = &Ctx->Mb.ring[BCM_RING_CTRL_COMPLETE + i];
        bcm_rsnap_pack(rg, rg->max_item != 0, rg->r,
                       rg->max_item ? BcmIdxRd16(Ctx, rg->w_idx_addr) : 0, e[BCM_RSNAP_H2D + i]);
    }
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    bcm_rsnap_store(&Ctx->RSnap, Scan, Point, BcmPhaseMs(Ctx), Chan,
                    (uint32_t)InterlockedCompareExchange(&Ctx->TxPosted, 0, 0), (const uint32_t (*)[2])e);
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
}

static VOID BcmRingSnapOn(_In_ PBCM_BUS Ctx, _In_ ULONG Point, _In_ ULONG Chan)
{
    KIRQL irql;
    LONG on;
    ULONG scan;
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);     /* 0.1.43.0: the scan the sample belongs to */
    on = InterlockedCompareExchange(&Ctx->PhaseOn, 0, 0);
    scan = Ctx->RSnap.scan;
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
    if (on)
        BcmRingSnap(Ctx, scan, Point, Chan);
}

/* DPC and live tick: the first slot-0 r change after SCAN_COMPLETE, or none in 1 s */
static VOID BcmPhasePoll(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG r, w;
    int done;
    ULONG scan = 0;
    if (!InterlockedCompareExchange(&Ctx->PhaseOn, 0, 0))
        return;
    BcmPhaseSlot0(Ctx, &r, &w);
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    done = bcm_phase_poll(&Ctx->Phase, BcmPhaseMs(Ctx), r, w) > 0;
    if (done) {
        /* 0.1.43.0 (review 0142 finding 1): the record closes with its verdict, under the
         * lock, so a next scan's BcmPhaseBegin cannot be switched off by this poller; the
         * AFTER sample is tagged with this scan and dropped if the next scan began meanwhile */
        scan = Ctx->RSnap.scan;
        InterlockedExchange(&Ctx->PhaseOn, 0);
    }
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
    if (done)
        BcmRingSnap(Ctx, scan, BCM_RS_AFTER, 0);     /* 0.1.41.0: with the MOVE/NOMOVE sample */
}

VOID BcmBusPhaseArm(_In_ PBCM_BUS Ctx, _In_ ULONG HomeChan)
{
    Ctx->PhaseHome = HomeChan;
    InterlockedExchange(&Ctx->PhaseWant, 1);
}

/* PASSIVE (scan worker), at the escan IOCTL: a fresh record when the miniport armed one */
static VOID BcmPhaseBegin(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG r, w, scan;
    if (!InterlockedExchange(&Ctx->PhaseWant, 0))
        return;
    BcmPhaseSlot0(Ctx, &r, &w);
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    Ctx->PhaseT0 = KeQueryInterruptTime();
    bcm_phase_begin(&Ctx->Phase);
    (VOID)bcm_phase_add(&Ctx->Phase, BCM_PH_IOCTL, 0, 0, r, w);
    bcm_rsnap_begin(&Ctx->RSnap, Ctx->PhaseHome, BcmScanKeysWord(Ctx));   /* 0.1.41.0; 0.1.45.0 keys */
    scan = Ctx->RSnap.scan;
    InterlockedExchange(&Ctx->PhaseOn, 1);
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
    BcmRingSnap(Ctx, scan, BCM_RS_START, Ctx->PhaseHome);
}

VOID BcmBusPhaseComplete(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG r, w;
    InterlockedExchange(&Ctx->PhaseWant, 0);   /* armed but no escan ran (variant A1) */
    if (!InterlockedCompareExchange(&Ctx->PhaseOn, 0, 0))
        return;
    BcmPhaseSlot0(Ctx, &r, &w);
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
    bcm_phase_complete(&Ctx->Phase, BcmPhaseMs(Ctx), r, w);
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
}

/* 0.1.30.0: MSGBUF_TYPE_RING_STATUS (brcmf_msgbuf_process_ring_status logs a non-zero one) */
static VOID BcmRingStatus(_In_ PBCM_BUS Ctx, _In_ const bcm_mb_completion *D)
{
    InterlockedIncrement(&Ctx->RingStatusN);
    InterlockedExchange(&Ctx->RingStatusLast, (LONG)(((ULONG)(USHORT)D->status << 16) | D->flow_ring_id));
}

/* DISPATCH_LEVEL (DPC): every firmware event.  While no escan is armed an
 * ESCAN_RESULT is only counted (bcm_scan_sm idle path, as brcmfmac's "scan not ready");
 * while armed, an event carrying an earlier scan's sync_id is dropped (W2 rev 4). */
/* 0.1.27.0: every parsed firmware event by type (BCM_EV_HIST - 1 = that type or above) */
static int bcm_event_is_link_set(uint32_t t);
static ULONG BcmTraceMs(_In_ PBCM_BUS Ctx);

static VOID BcmEvHist(_In_ PBCM_BUS Ctx, _In_ ULONG Type)
{
    InterlockedIncrement(&Ctx->EvTypeHist[Type < BCM_EV_HIST - 1u ? Type : BCM_EV_HIST - 1u]);
    /* 0.1.45.0: every event code with its time (the DPC is the only caller, so the log
     * needs no lock); EventsOther now counts at any time, not only during a scan */
    bcm_evlog_push(&Ctx->EvLog, Type, BcmTraceMs(Ctx));
    if (Ctx->EventMaskMac == 1 && !bcm_event_is_link_set(Type)) {
        InterlockedIncrement(&Ctx->EvOther);                 /* 0.1.41.0: an event only macOS asks for */
        InterlockedExchange(&Ctx->EvOtherLast, (LONG)Type);
    }
}

/* the link event set (BcmBusLinkEvents); 0.1.41.0: events outside it are counted when
 * EventMaskMac adds the macOS set */
static const uint32_t BcmLinkEventSet[16] = {BCM_E_IF, BCM_E_ESCAN_RESULT, BCM_E_SET_SSID, BCM_E_AUTH, BCM_E_DEAUTH,
                                           BCM_E_DEAUTH_IND, BCM_E_ASSOC, BCM_E_REASSOC, BCM_E_DISASSOC_IND, BCM_E_LINK,
                                           BCM_E_ROAM, BCM_E_PRUNE, BCM_E_BCNLOST_MSG, BCM_E_ROAM_PREP,
                                           BCM_E_ROAM_START, BCM_E_PSK_SUP};

static int bcm_event_is_link_set(uint32_t t)
{
    ULONG k;
    for (k = 0; k < 16u; k++)
        if (BcmLinkEventSet[k] == t)
            return 1;
    return 0;
}

static VOID BcmScanEvent(_In_ PBCM_BUS Ctx, _In_reads_bytes_(Len) const UCHAR *Buf, _In_ ULONG Len)
{
    bcm_event ev;
    bcm_bss b;
    ULONG i;
    uint32_t sid;
    int rc, act;
    if (!InterlockedCompareExchange(&Ctx->ScanActive, 0, 0)) {
        if (bcm_event_parse(Buf, Len, &ev) == 0) {
            BcmEvHist(Ctx, ev.event_type);
            InterlockedIncrement(&Ctx->EvWhileIdle);
            InterlockedExchange(&Ctx->EvIdleLastType, (LONG)ev.event_type);
            if (Ctx->EventHook)
                Ctx->EventHook(Ctx->EventHookCtx, &ev);
            if (ev.event_type == BCM_E_ESCAN_RESULT)
                (VOID)bcm_scan_sm_event(&Ctx->ScanSm, ev.status, ev.data, ev.datalen, &sid);
        }
        return;
    }
    Ctx->ScanEvents++;
    rc = bcm_event_parse(Buf, Len, &ev);
    if (rc == 0)
        BcmEvHist(Ctx, ev.event_type);
    if (rc != 0) {
        Ctx->ScanParseErrors++;
        BcmScanParseReject(Ctx, (ULONG)(-rc), Buf, Len, NULL, NULL, 0);
        return;
    }
    if (!Ctx->ScanEtherType)
        Ctx->ScanEtherType = ev.ethertype;
    if (Ctx->EventHook)
        Ctx->EventHook(Ctx->EventHookCtx, &ev);
    if (ev.event_type != BCM_E_ESCAN_RESULT)
        return;
    act = bcm_scan_sm_event(&Ctx->ScanSm, ev.status, ev.data, ev.datalen, &sid);
    if (act == BCM_SCAN_EV_STALE && Ctx->ScanStaleStatus == 0xffffffffu) {
        Ctx->ScanStaleStatus = ev.status;
        Ctx->ScanStaleMs = BcmMsSince(Ctx->ScanT0);
    }
    if (act == BCM_SCAN_EV_STALE || act == BCM_SCAN_EV_IDLE)
        return;
    if (act == BCM_SCAN_EV_END) {
        BcmPhaseAddSlot0(Ctx, BCM_PH_FINAL, ev.status & 0xffu);   /* 0.1.30.0 */
        BcmRingSnapOn(Ctx, BCM_RS_FINAL, ev.status & 0xffu);      /* 0.1.41.0 */
        Ctx->ScanFinal = ev.status;
        Ctx->ScanEndId = sid;
        Ctx->ScanEndDataLen = ev.datalen;
        InterlockedExchange(&Ctx->ScanActive, 0);
        KeSetEvent(&Ctx->ScanDone, IO_NO_INCREMENT, FALSE);
        return;
    }
    rc = bcm_escan_result_parse(ev.data, ev.datalen, &b);
    if (rc != 0) {
        Ctx->ScanParseErrors++;
        BcmScanParseReject(Ctx, (ULONG)(3 - rc), Buf, Len, &ev, ev.data, ev.datalen);
        return;
    }
    Ctx->ScanRecords++;
    BcmPhaseAddSlot0(Ctx, BCM_PH_PARTIAL, b.channel);   /* 0.1.30.0: the result's channel */
    BcmRingSnapOn(Ctx, BCM_RS_EXIT, b.channel);          /* 0.1.41.0: first off-home result */
    if (Ctx->ScanHook) /* W2: the miniport's BSS entry builder (copies, at DISPATCH) */
        Ctx->ScanHook(Ctx->ScanHookCtx, ev.data, ev.datalen);
    for (i = 0; i < Ctx->BssCount; i++) {
        if (Ctx->Bss[i].Band == b.band && RtlCompareMemory(Ctx->Bss[i].Bssid, b.bssid, 6) == 6) {
            if (b.rssi > Ctx->Bss[i].Rssi)
                Ctx->Bss[i].Rssi = b.rssi;
            break;
        }
    }
    if (i == Ctx->BssCount && Ctx->BssCount < PROBE_BSS_MAX) {
        RtlCopyMemory(Ctx->Bss[i].Bssid, b.bssid, 6);
        Ctx->Bss[i].Band = b.band;
        Ctx->Bss[i].Channel = b.channel;
        Ctx->Bss[i].Rssi = b.rssi;
        Ctx->BssCount++;
    }
    RtlSecureZeroMemory(&b, sizeof(b));
}

/* ===== W4 4b data path (W4_DATAPATH.md 3) =====================================
 * RX: a driver pool of BCM_RX_POOL x 2048-byte buffers in one common buffer inside the
 * G3c window; RXBUF_POST keeps max_rxbufpost posted (bcm_rxpost, threshold 32); RX_CMPLT
 * returns the buffer to RxHook or straight back to the pool, then refills.
 * TX: station flowrings (bcm_flow, one per FIFO, slab slot = flowid) created/deleted on the
 * control ring; TX_POST only through BcmTxPost (W4 miniport), payload address checked
 * against the window; TX_STATUS returns the packet context to TxStatusHook.
 * Locks: CtrlLock (control-submit ring), RxLock (RXPOST ring, pool, RX ids), FlowLock
 * (flow table, flowrings, TX ids).  Never two at once. */
static VOID BcmRingBell(_In_ PBCM_BUS Ctx, _In_ bcm_mb_ring *Ring);

#define BCM_DATA_FLOW_OFF  (BCM_RX_POOL * BCM_RX_BUF_LEN)
#define BCM_DATA_FLOW_LEN  (BCM_FLOWRING_CAP_ITEM * BCM_FLOWRING_ITEMSIZE)   /* 0.1.62.0: room for 768 */
#define BCM_DATA_TX_OFF    (BCM_DATA_FLOW_OFF + BCM_FLOW_SLOTS * BCM_DATA_FLOW_LEN)
#define BCM_DATA_LEN       (BCM_DATA_TX_OFF + BCM_TX_POOL * BCM_RX_BUF_LEN)
C_ASSERT(BCM_TX_POOL == BCM_TXQ_SLOTS);

static BOOLEAN BcmInWindow(_In_ PBCM_BUS Ctx, _In_ ULONGLONG La, _In_ ULONGLONG Len)
{
    return Ctx->WinLen && La >= Ctx->WinBase && La + Len <= (ULONGLONG)Ctx->WinBase + Ctx->WinLen &&
           La + Len >= La;
}

NTSTATUS BcmDataAlloc(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    NTSTATUS status;
    if (Ctx->DataCb)
        return STATUS_SUCCESS;
    if (!Ctx->DmaEnabler)
        return STATUS_DEVICE_NOT_READY;
    status = WdfCommonBufferCreate(Ctx->DmaEnabler, BCM_DATA_LEN, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->DataCb);
    BcmWriteReceipt(Device, L"DataBufferStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        Ctx->DataCb = NULL;
        return status;
    }
    Ctx->DataVa = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(Ctx->DataCb);
    Ctx->DataLa = (ULONGLONG)WdfCommonBufferGetAlignedLogicalAddress(Ctx->DataCb).QuadPart;
    Ctx->DataLen = BCM_DATA_LEN;
    Ctx->RxIdMem = (bcm_pktid_entry *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(bcm_pktid_entry) * BCM_RX_POOL, BCM_TAG);
    Ctx->TxIdMem = (bcm_pktid_entry *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(bcm_pktid_entry) * 2048u, BCM_TAG);
    Ctx->RxFree = (USHORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(USHORT) * BCM_RX_POOL, BCM_TAG);
    Ctx->TxFree = (USHORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(USHORT) * BCM_TX_POOL, BCM_TAG);
    if (!Ctx->RxIdMem || !Ctx->TxIdMem || !Ctx->RxFree || !Ctx->TxFree)
        return STATUS_INSUFFICIENT_RESOURCES;
    BcmWriteReceipt(Device, L"DataBufferLa", (ULONG)Ctx->DataLa);
    BcmWriteReceipt(Device, L"DataBufferLaHigh", (ULONG)(Ctx->DataLa >> 32));
    BcmWriteReceipt(Device, L"DataBufferLength", Ctx->DataLen);
    return STATUS_SUCCESS;
}

/* RxLock held: post what bcm_rxpost asks for, one pool buffer + one RX id each */
static ULONG BcmRxFillLocked(_In_ PBCM_BUS Ctx)
{
    bcm_mb_ring *rp = &Ctx->Mb.ring[BCM_RING_RXPOST_SUBMIT];
    ULONG want = bcm_rxpost_need(&Ctx->RxPost), done = 0;
    if (!want || !BcmBusHwOk(Ctx))           /* 0.1.45.0 gate */
        return 0;
    rp->r = BcmIdxRd16(Ctx, rp->r_idx_addr);
    if (rp->r >= rp->max_item)
        return 0;
    while (done < want && bcm_mb_ring_space(rp) && Ctx->RxFreeTop) {
        ULONG buf = Ctx->RxFree[Ctx->RxFreeTop - 1];
        ULONGLONG la = Ctx->DataLa + (ULONGLONG)buf * BCM_RX_BUF_LEN + BCM_RX_HEADROOM;
        uint32_t id;
        if (bcm_pktid_alloc(&Ctx->RxIds, (void *)(ULONG_PTR)buf, la, BCM_RX_BUF_LEN - BCM_RX_HEADROOM, &id) != 0) {
            InterlockedIncrement(&Ctx->RxPostFail);
            break;
        }
        Ctx->RxFreeTop--;
        bcm_mb_encode_rxbuf_post(Ctx->CbVa + bcm_mb_ring_write_slot(rp), rp->item_size, id, la,
                                 (uint16_t)(BCM_RX_BUF_LEN - BCM_RX_HEADROOM));
        bcm_mb_ring_commit_item(rp, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
        done++;
    }
    /* 0.1.76.0 receipts: did Windows ever hold so many buffers that the firmware had to go short */
    if (Ctx->RxFreeTop < Ctx->RxFreeMin)
        Ctx->RxFreeMin = Ctx->RxFreeTop;
    if (Ctx->RxPost.posted + done < Ctx->RxPostedMin)
        Ctx->RxPostedMin = Ctx->RxPost.posted + done;
    if (done < want && !Ctx->RxFreeTop)
        Ctx->RxStarved++;
    if (done) {
        bcm_rxpost_posted(&Ctx->RxPost, done);
        KeMemoryBarrier();
        BcmRingBell(Ctx, rp);
    }
    return done;
}

NTSTATUS BcmDataStart(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG i, posted;
    if (!Ctx->DataCb || !Ctx->DataVa || !InterlockedCompareExchange(&Ctx->RingsUp, 0, 0))
        return STATUS_DEVICE_NOT_READY;
    /* the same explicit DMA bound as the msgbuf buffer: nothing is described to the dongle
     * unless the whole data buffer lies inside the staged window */
    if (!BcmInWindow(Ctx, Ctx->DataLa, Ctx->DataLen)) {
        BcmWriteReceipt(Device, L"DataStatus", 2);
        return STATUS_INVALID_ADDRESS;
    }
    Ctx->JoinVer = -2;                 /* W5: a fresh firmware download each D0 */
    bcm_eapol_init(&Ctx->Eapol);
    RtlZeroMemory(Ctx->TxEapol, sizeof(Ctx->TxEapol));
    Ctx->MaxRxBufPost = BcmTcmRd16(Ctx, Ctx->SharedAddr + BCM_SH_MAX_RXBUFPOST);
    Ctx->RxDataOffset = BcmTcmRd32(Ctx, Ctx->SharedAddr + BCM_SH_RX_DATAOFFSET);
    if (!Ctx->MaxRxBufPost || Ctx->MaxRxBufPost > BCM_RX_POOL)
        Ctx->MaxRxBufPost = BCM_RX_POOL - BCM_RXBUFPOST_THRESHOLD; /* brcmfmac: default 255; capped by the pool */
    BcmWriteReceipt(Device, L"DataMaxRxBufPost", Ctx->MaxRxBufPost);
    BcmWriteReceipt(Device, L"DataRxDataOffset", Ctx->RxDataOffset);
    RtlZeroMemory(Ctx->DataVa, Ctx->DataLen);
    KeAcquireSpinLock(&Ctx->RxLock, &irql);
    (VOID)bcm_pktid_init(&Ctx->RxIds, Ctx->RxIdMem, BCM_RX_POOL);
    for (i = 0; i < BCM_RX_POOL; i++)
        Ctx->RxFree[i] = (USHORT)(BCM_RX_POOL - 1u - i);
    Ctx->RxFreeTop = BCM_RX_POOL;
    Ctx->RxFreeMin = Ctx->RxPostedMin = BCM_RX_POOL;
    Ctx->RxStarved = 0;
    bcm_rxpost_init(&Ctx->RxPost, Ctx->MaxRxBufPost, BCM_RXBUFPOST_THRESHOLD);
    InterlockedExchange(&Ctx->DataUp, 1);
    posted = BcmRxFillLocked(Ctx);
    KeReleaseSpinLock(&Ctx->RxLock, irql);
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    (VOID)bcm_pktid_init(&Ctx->TxIds, Ctx->TxIdMem, 2048u);
    for (i = 0; i < BCM_TX_POOL; i++)
        Ctx->TxFree[i] = (USHORT)(BCM_TX_POOL - 1u - i);
    Ctx->TxFreeTop = BCM_TX_POOL;
    Ctx->TxInFlightMax = 0;
    RtlZeroMemory(Ctx->TxUnrung, sizeof(Ctx->TxUnrung));
    bcm_txq_reset(&Ctx->Txq);
    bcm_flow_init(&Ctx->Flows, BCM_FLOW_SLOTS < Ctx->Mb.max_flow ? BCM_FLOW_SLOTS : Ctx->Mb.max_flow);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    BcmWriteReceipt(Device, L"DataRxPostedInitial", posted);
    BcmWriteReceipt(Device, L"DataStatus", 1);
    return STATUS_SUCCESS;
}

VOID BcmDataStop(_In_ PBCM_BUS Ctx)
{
    InterlockedExchange(&Ctx->DataUp, 0);
}

VOID BcmDataReturnRx(_In_ PBCM_BUS Ctx, _In_ ULONG Buf)
{
    KIRQL irql;
    if (Buf >= BCM_RX_POOL)
        return;
    KeAcquireSpinLock(&Ctx->RxLock, &irql);
    if (Ctx->RxFreeTop < BCM_RX_POOL)
        Ctx->RxFree[Ctx->RxFreeTop++] = (USHORT)Buf;
    if (InterlockedCompareExchange(&Ctx->DataUp, 0, 0))
        (VOID)BcmRxFillLocked(Ctx);
    KeReleaseSpinLock(&Ctx->RxLock, irql);
}

PUCHAR BcmRxBufVa(_In_ PBCM_BUS Ctx, _In_ ULONG Buf)
{
    return Buf < BCM_RX_POOL && Ctx->DataVa ? Ctx->DataVa + (SIZE_T)Buf * BCM_RX_BUF_LEN : NULL;
}

USHORT BcmFlowFind(_In_ PBCM_BUS Ctx, _In_ UCHAR Prio, _In_ UCHAR IfIdx, _Out_ BOOLEAN *Open)
{
    KIRQL irql;
    USHORT f;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    f = bcm_flow_lookup(&Ctx->Flows, Prio, IfIdx);
    *Open = f != BCM_FLOW_INVALID && bcm_flow_is_open(&Ctx->Flows, f);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    return f;
}

/* 0.1.25.0: ms since the connect (the trace's base), saturated below 0xffffffff */
static ULONG BcmTraceMs(_In_ PBCM_BUS Ctx)
{
    ULONGLONG ms = (KeQueryInterruptTime() - Ctx->KTraceT0) / 10000ull;
    return ms >= 0xffffffffull ? 0xfffffffeu : (ULONG)ms;
}

/* 0.1.17.0: ordered handshake trace (classes, codes, ms since the connect only) */
VOID BcmBusTrace(_In_ PBCM_BUS Ctx, _In_ ULONG Kind, _In_ ULONG Cls, _In_ USHORT Aux)
{
    KIRQL irql;
    ULONGLONG ms;
    KeAcquireSpinLock(&Ctx->KTraceLock, &irql);
    ms = (KeQueryInterruptTime() - Ctx->KTraceT0) / 10000ull;
    bcm_ktrace_add(&Ctx->KTrace, Kind, Cls, Aux, ms > 0xffffffffull ? 0xffffffffu : (uint32_t)ms);
    KeReleaseSpinLock(&Ctx->KTraceLock, irql);
}

VOID BcmBusTraceReset(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    bcm_hs_init(&Ctx->Hs);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    KeAcquireSpinLock(&Ctx->KTraceLock, &irql);
    bcm_ktrace_init(&Ctx->KTrace);
    Ctx->KTraceT0 = KeQueryInterruptTime();
    KeReleaseSpinLock(&Ctx->KTraceLock, irql);
    InterlockedExchange(&Ctx->LastTxStatusMs, -1);   /* 0.1.25.0: per connect */
    InterlockedExchange(&Ctx->LastRxMs, -1);
    InterlockedExchange(&Ctx->KDataTx, 0);
    InterlockedExchange(&Ctx->KDataRxU, 0);
    InterlockedExchange(&Ctx->KDataRxM, 0);
}

/* DPC: one received 802.3 frame -> EAPOL-Key class (handshake state + trace), or the first
 * unicast / multicast data frame of the connect */
static VOID BcmTraceRx(_In_ PBCM_BUS Ctx, _In_reads_bytes_(Len) const UCHAR *Va, _In_ ULONG Len)
{
    if (Len < BCM_ETH_HLEN)
        return;
    if (Va[12] == 0x88 && Va[13] == 0x8e) {
        ULONG cls = bcm_eapol_key_class(Va + BCM_ETH_HLEN, Len - BCM_ETH_HLEN);
        KIRQL irql;
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        bcm_hs_on_rx(&Ctx->Hs, cls);
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        BcmBusTrace(Ctx, BCM_KT_RX_EAPOL, cls, 0);
    } else if (Va[0] & 1u) {
        if (InterlockedCompareExchange(&Ctx->KDataRxM, 1, 0) == 0)
            BcmBusTrace(Ctx, BCM_KT_DATA_RX, 2, 0);
    } else if (InterlockedCompareExchange(&Ctx->KDataRxU, 1, 0) == 0) {
        BcmBusTrace(Ctx, BCM_KT_DATA_RX, 1, 0);
    }
}

/* DPC: one D2H data ring (RX_COMPLETE or TX_COMPLETE) */
static VOID BcmDataDrain(_In_ PBCM_BUS Ctx, _In_ ULONG RingIdx)
{
    bcm_mb_ring *r = &Ctx->Mb.ring[RingIdx];
    ULONG n, completed = 0;
    r->w = BcmIdxRd16(Ctx, r->w_idx_addr);
    if (r->w >= r->max_item)
        return;
    for (n = bcm_mb_ring_avail(r); n; n--) {
        bcm_mb_completion d;
        (VOID)bcm_mb_ring_check_phase(r, Ctx->CbVa + bcm_mb_ring_read_slot(r));   /* 0.1.40.0 */
        bcm_mb_decode(Ctx->CbVa + bcm_mb_ring_read_slot(r), &d);
        if (d.msgtype == BCM_MSG_RX_CMPLT) {
            void *bufp = NULL;
            KIRQL irql;
            int rc;
            KeAcquireSpinLock(&Ctx->RxLock, &irql);
            rc = bcm_pktid_take(&Ctx->RxIds, d.request_id, &bufp, NULL, NULL);
            KeReleaseSpinLock(&Ctx->RxLock, irql);
            completed++;
            if (rc != 0) {
                InterlockedIncrement(&Ctx->RxBadId);
            } else {
                ULONG buf = (ULONG)(ULONG_PTR)bufp;
                ULONG off = d.data_offset ? d.data_offset : Ctx->RxDataOffset;
                BOOLEAN keep = FALSE;
                InterlockedIncrement(&Ctx->RxCmplt);
                InterlockedExchange(&Ctx->LastRxMs, (LONG)BcmTraceMs(Ctx));
                if (off > BCM_RX_BUF_LEN - BCM_RX_HEADROOM || d.data_len > BCM_RX_BUF_LEN - BCM_RX_HEADROOM - off ||
                    d.data_len < BCM_ETH_HLEN) {
                    InterlockedIncrement(&Ctx->RxBadLen);
                } else if ((d.flags & BCM_PKT_FLAGS_FRAME_MASK) == BCM_PKT_FLAGS_FRAME_802_11) {
                    InterlockedIncrement(&Ctx->RxMonitor);     /* monitor frames: not configured */
                } else {
                    InterlockedAdd64(&Ctx->RxBytes, d.data_len);
                    BcmTraceRx(Ctx, Ctx->DataVa + (SIZE_T)buf * BCM_RX_BUF_LEN + BCM_RX_HEADROOM + off, d.data_len);
                    if (Ctx->RxHook)
                        keep = Ctx->RxHook(Ctx->DataHookCtx, buf,
                                           Ctx->DataVa + (SIZE_T)buf * BCM_RX_BUF_LEN + BCM_RX_HEADROOM + off,
                                           d.data_len, d.flags, d.ifidx);
                    else
                        InterlockedIncrement(&Ctx->RxDropped);  /* no consumer (probe) */
                }
                if (keep)
                    InterlockedIncrement(&Ctx->RxKept);
                else
                    BcmDataReturnRx(Ctx, buf);
            }
        } else if (d.msgtype != BCM_MSG_TX_STATUS) {
            if (d.msgtype == BCM_MSG_RING_STATUS)
                BcmRingStatus(Ctx, &d);                          /* 0.1.30.0 */
            InterlockedIncrement(&Ctx->DataOtherTypes);          /* 0.1.27.0 */
            InterlockedExchange(&Ctx->DataOtherTypeLast, (LONG)d.msgtype);
        }
        if (d.msgtype == BCM_MSG_TX_STATUS) {
            uint32_t tl = 0;                                     /* 0.1.41.0: v7 tail (receipt) */
            if (bcm_mb_txstatus_tail(Ctx->CbVa + bcm_mb_ring_read_slot(r), r->item_size, &tl)) {
                InterlockedIncrement(&Ctx->TxsTailNz);
                InterlockedExchange(&Ctx->TxsTailLast, (LONG)tl);
            }
        }
        if (d.msgtype == BCM_MSG_TX_STATUS) {
            void *pkt = NULL;
            KIRQL irql;
            int rc;
            UCHAR ek = 0;
            USHORT flow = bcm_flow_from_ring_id(&Ctx->Flows, d.flow_ring_id);
            KeAcquireSpinLock(&Ctx->FlowLock, &irql);
            {
                uint64_t slot = 0;
                rc = d.request_id ? bcm_pktid_take(&Ctx->TxIds, d.request_id - 1u, &pkt, &slot, NULL) : -1;
                if (rc == 0 && slot < BCM_TX_POOL) {
                    ek = Ctx->TxEapol[slot];
                    bcm_eapol_on_done(&Ctx->Eapol, Ctx->TxEapol[slot]);
                    Ctx->TxEapol[slot] = 0;
                    bcm_txq_done(&Ctx->Txq, (uint32_t)slot, BcmNowUs());
                }
                if (rc == 0 && slot < BCM_TX_POOL && Ctx->TxFreeTop < BCM_TX_POOL)
                    Ctx->TxFree[Ctx->TxFreeTop++] = (USHORT)slot;   /* the bounce slot comes back */
            }
            KeReleaseSpinLock(&Ctx->FlowLock, irql);
            if (rc != 0) {
                InterlockedIncrement(&Ctx->TxBadId);
            } else {
                InterlockedIncrement(&Ctx->TxStatus);
                InterlockedExchange(&Ctx->LastTxStatusMs, (LONG)BcmTraceMs(Ctx));
                if (d.tx_status) {
                    InterlockedIncrement(&Ctx->TxStatusNonZero);
                    /* 0.1.69.1 (EXP2707 steady 1-4/min): split by "a scan was running", to
                     * test whether our own off-channel excursions produce the steady count */
                    if (InterlockedCompareExchange(&Ctx->ScanActive, 0, 0))
                        InterlockedIncrement(&Ctx->TxNzInScan);
                    /* 0.1.27.0: the value brcmfmac ignores, as a histogram (15 = >= 15) */
                    InterlockedIncrement(&Ctx->TxStatusHist[d.tx_status < 15u ? d.tx_status : 15u]);
                    InterlockedExchange(&Ctx->TxStatusLastNz, (LONG)d.tx_status);
                }
                if (ek)
                    BcmBusTrace(Ctx, BCM_KT_TX_STATUS, ek & 0x7fu, d.tx_status);
                if (Ctx->TxStatusHook)
                    Ctx->TxStatusHook(Ctx->DataHookCtx, pkt, flow, d.tx_status);
            }
        }
        bcm_mb_ring_consume_checked(r, 1);           /* 0.1.40.0: the expected phase flips at the wrap */
    }
    BcmIdxWr16(Ctx, r->r_idx_addr, (USHORT)r->r);
    if (completed) {
        KIRQL irql;
        KeAcquireSpinLock(&Ctx->RxLock, &irql);
        bcm_rxpost_completed(&Ctx->RxPost, completed);
        if (InterlockedCompareExchange(&Ctx->DataUp, 0, 0))
            (VOID)BcmRxFillLocked(Ctx);
        KeReleaseSpinLock(&Ctx->RxLock, irql);
    }
}

/* DPC, control-complete ring: FLOW_RING_CREATE/DELETE completions */
static VOID BcmFlowCompletion(_In_ PBCM_BUS Ctx, _In_ const bcm_mb_completion *D)
{
    USHORT flow = bcm_flow_from_ring_id(&Ctx->Flows, D->flow_ring_id);
    KIRQL irql;
    int rc;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    rc = D->msgtype == BCM_MSG_FLOW_RING_CREATE_CMPLT ? bcm_flow_create_done(&Ctx->Flows, flow, D->status)
                                                      : bcm_flow_delete_done(&Ctx->Flows, flow, D->status);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    if (rc < 0) {
        InterlockedIncrement(&Ctx->FlowBadResp);
        return;
    }
    InterlockedIncrement(&Ctx->FlowResp);
    Ctx->FlowDoneStatus = D->status;
    Ctx->FlowDoneId = flow;
    KeSetEvent(&Ctx->FlowDone, IO_NO_INCREMENT, FALSE);
}

/* PASSIVE: one control-ring request for a flowring and the wait for its completion */
static NTSTATUS BcmFlowRequest(_In_ PBCM_BUS Ctx, _In_ BOOLEAN Create, _In_ USHORT Flow, _In_ UCHAR IfIdx,
                               _In_reads_opt_(6) const UCHAR *Da, _In_ UCHAR Tid, _Out_ LONG *FwStatus)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    LARGE_INTEGER timeout;
    KIRQL irql;
    *FwStatus = 0;
    if (!BcmBusHwOk(Ctx) || InterlockedCompareExchange(&Ctx->FwDead, 0, 0))
        return STATUS_DEVICE_NOT_READY;          /* 0.1.56.0: no flowring request to a trapped firmware */
    KeClearEvent(&Ctx->FlowDone);
    KeAcquireSpinLock(&Ctx->CtrlLock, &irql);
    cs->r = BcmIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item || bcm_mb_ring_space(cs) < 1) {
        KeReleaseSpinLock(&Ctx->CtrlLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    if (Create)
        bcm_mb_encode_flow_create_n(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, IfIdx, Flow, Da,
                                    Ctx->Mac, Tid, Ctx->DataLa + BCM_DATA_FLOW_OFF + (ULONGLONG)Flow * BCM_DATA_FLOW_LEN,
                                    (uint16_t)Ctx->FlowRing[Flow].max_item);   /* 0.1.54.0: as the ring */
    else
        bcm_mb_encode_flow_delete(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, IfIdx, Flow);
    bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
    KeMemoryBarrier();
    BcmRingBell(Ctx, cs);
    KeReleaseSpinLock(&Ctx->CtrlLock, irql);
    timeout.QuadPart = -2000LL * 10000;
    if (KeWaitForSingleObject(&Ctx->FlowDone, Executive, KernelMode, FALSE, &timeout) != STATUS_SUCCESS)
        return STATUS_IO_TIMEOUT;
    *FwStatus = Ctx->FlowDoneStatus;
    return Ctx->FlowDoneId == Flow ? STATUS_SUCCESS : STATUS_REQUEST_ABORTED;
}

NTSTATUS BcmFlowCreate(_In_ PBCM_BUS Ctx, _In_ UCHAR Prio, _In_ UCHAR IfIdx, _In_reads_(6) const UCHAR *Da,
                       _Out_ USHORT *FlowId, _Out_ LONG *FwStatus)
{
    KIRQL irql;
    USHORT flow;
    NTSTATUS st;
    *FlowId = BCM_FLOW_INVALID;
    *FwStatus = 0;
    if (!InterlockedCompareExchange(&Ctx->DataUp, 0, 0))
        return STATUS_DEVICE_NOT_READY;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    flow = bcm_flow_create(&Ctx->Flows, Prio, IfIdx, Da);
    if (flow != BCM_FLOW_INVALID) {
        bcm_mb_ring *fr = &Ctx->FlowRing[flow];
        if (bcm_mb_flowring_init_n(&Ctx->Mb, flow, BCM_DATA_FLOW_OFF + (ULONG)flow * BCM_DATA_FLOW_LEN,
                                   Ctx->FlowMaxItems ? Ctx->FlowMaxItems : BCM_FLOWRING_MAX_ITEM, fr) != 0) {
            Ctx->Flows.f[flow].state = BCM_FLOW_FREE;
            flow = BCM_FLOW_INVALID;
        } else {
            /* 0.1.40.0: init reset the phase to 1 (macOS: a recreated flow is a new ring object,
             * SubmissionRing::initWithOwnerAndOptions sets phase 1) */
            fr->hdr_mode = Ctx->HdrMode;
            if (flow < BCM_FLOW_SLOTS)
                Ctx->TxUnrung[flow] = 0;
            if (flow < 4u)
                Ctx->FlowGen[flow]++;            /* 0.1.54.0: a new ring object in this slot */
            RtlZeroMemory(Ctx->DataVa + fr->buf_off, BCM_DATA_FLOW_LEN);
            BcmIdxWr16(Ctx, fr->w_idx_addr, 0);   /* brcmf_commonring_config: w = r = 0 */
        }
    }
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    if (flow == BCM_FLOW_INVALID)
        return STATUS_INSUFFICIENT_RESOURCES;
    *FlowId = flow;
    /* 0.1.31.0: tid = the FIFO (AC mode, brcmfmac) unless FlowPrioMap applied TID mode */
    st = BcmFlowRequest(Ctx, TRUE, flow, IfIdx, Da,
                        bcm_flow_create_tid(bcm_prio2fifo[Prio & 7u], Ctx->FlowTidMode ? 1 : 0), FwStatus);
    if (st == STATUS_IO_TIMEOUT) {
        /* no completion: the firmware may still own the ring memory - never reuse the slot */
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        Ctx->Flows.f[flow].state = BCM_FLOW_LEAKED;
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
    }
    return st;
}

/* 0.1.76.0, FlowLock held: publish the write index and ring, once for all unrung packets of the flow */
static VOID BcmTxBellLocked(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId)
{
    bcm_mb_ring *fr;
    if (FlowId >= BCM_FLOW_SLOTS || !Ctx->TxUnrung[FlowId])
        return;
    fr = &Ctx->FlowRing[FlowId];
    Ctx->TxUnrung[FlowId] = 0;
    KeMemoryBarrier();
    BcmIdxWr16(Ctx, fr->w_idx_addr, (USHORT)fr->w);
    BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);
    InterlockedIncrement(&Ctx->TxBells);              /* 0.1.28.0 */
}

VOID BcmTxFlush(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    USHORT f;
    if (Ctx->TxBellBatch <= 1)
        return;                                       /* nothing can be unrung */
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (BcmBusHwOk(Ctx)) {
        for (f = 0; f < BCM_FLOW_SLOTS; f++)
            if (Ctx->TxUnrung[f] && bcm_flow_is_open(&Ctx->Flows, f))
                BcmTxBellLocked(Ctx, f);
    }
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
}

BOOLEAN BcmTxRoom(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId)
{
    KIRQL irql;
    ULONG space = BCM_FLOWRING_CAP_ITEM, max = BCM_FLOWRING_CAP_ITEM;
    BOOLEAN room, up;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    /* a stopped data path has no room: the sender would be woken in a loop until its queue is cancelled */
    up = InterlockedCompareExchange(&Ctx->DataUp, 0, 0) && BcmBusHwOk(Ctx);
    if (up && FlowId < BCM_FLOW_SLOTS && bcm_flow_is_open(&Ctx->Flows, FlowId)) {
        bcm_mb_ring *fr = &Ctx->FlowRing[FlowId];
        fr->r = BcmIdxRd16(Ctx, fr->r_idx_addr);
        max = fr->max_item;
        space = fr->r < max ? bcm_mb_ring_space(fr) : 0;
    }
    room = up && (!Ctx->TxDeep || bcm_txq_room(&Ctx->Txq, BcmNowUs())) &&
           bcm_tx_room(Ctx->TxFreeTop, BCM_TX_POOL, space, max) ? TRUE : FALSE;
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    return room;
}

NTSTATUS BcmFlowDelete(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId, _Out_ LONG *FwStatus)
{
    KIRQL irql;
    int rc;
    NTSTATUS st;
    *FwStatus = 0;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (BcmBusHwOk(Ctx) && bcm_flow_is_open(&Ctx->Flows, FlowId))
        BcmTxBellLocked(Ctx, FlowId);             /* 0.1.76.0: every posted packet gets its TX_STATUS */
    rc = bcm_flow_delete_begin(&Ctx->Flows, FlowId);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    if (rc != 0)
        return STATUS_INVALID_PARAMETER;
    st = BcmFlowRequest(Ctx, FALSE, FlowId, Ctx->Flows.f[FlowId].ifidx, NULL, 0, FwStatus);
    if (st == STATUS_IO_TIMEOUT) {
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        Ctx->Flows.f[FlowId].state = BCM_FLOW_LEAKED;
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
    }
    return st;
}

PUCHAR BcmTxSlotAlloc(_In_ PBCM_BUS Ctx, _Out_ ULONG *Slot)
{
    KIRQL irql;
    ULONG slot = BCM_TX_POOL;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (InterlockedCompareExchange(&Ctx->DataUp, 0, 0) && Ctx->TxFreeTop &&
        (!Ctx->TxDeep || bcm_txq_admit(&Ctx->Txq, BcmNowUs())))              /* 0.1.76.0: bounded wait */
        slot = Ctx->TxFree[--Ctx->TxFreeTop];
    if (BCM_TX_POOL - Ctx->TxFreeTop > Ctx->TxInFlightMax)
        Ctx->TxInFlightMax = BCM_TX_POOL - Ctx->TxFreeTop;
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    *Slot = slot;
    if (slot >= BCM_TX_POOL) {
        InterlockedIncrement(&Ctx->TxRingFull);
        return NULL;
    }
    return Ctx->DataVa + BCM_DATA_TX_OFF + (SIZE_T)slot * BCM_RX_BUF_LEN;
}

VOID BcmTxSlotFree(_In_ PBCM_BUS Ctx, _In_ ULONG Slot)
{
    KIRQL irql;
    if (Slot >= BCM_TX_POOL)
        return;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (Ctx->TxFreeTop < BCM_TX_POOL)
        Ctx->TxFree[Ctx->TxFreeTop++] = (USHORT)Slot;
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
}

NTSTATUS BcmTxPost(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId, _In_reads_(14) const UCHAR *EthHdr,
                   _In_ ULONG Slot, _In_ ULONG Off, _In_ USHORT DataLen, _In_ UCHAR Prio, _In_opt_ PVOID PktCtx)
{
    KIRQL irql;
    bcm_mb_ring *fr;
    uint32_t id;
    ULONGLONG la;
    ULONG ekls = 0;
    int eapol;
    /* W3 gate: nothing is transmitted before the configured country is applied and read back */
    if (!BcmBusCountryApplied(Ctx)) {
        InterlockedIncrement(&Ctx->TxCountryRefused);
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Slot >= BCM_TX_POOL || Off > BCM_RX_BUF_LEN || DataLen > BCM_RX_BUF_LEN - Off)
        return STATUS_INVALID_PARAMETER;
    la = Ctx->DataLa + BCM_DATA_TX_OFF + (ULONGLONG)Slot * BCM_RX_BUF_LEN + Off;
    if (!BcmInWindow(Ctx, la, DataLen)) {
        InterlockedIncrement(&Ctx->TxOutOfWindow);   /* never posted */
        return STATUS_INVALID_ADDRESS;
    }
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (!BcmBusHwOk(Ctx) || !bcm_flow_is_open(&Ctx->Flows, FlowId)) {   /* 0.1.45.0 gate */
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        return STATUS_DEVICE_NOT_READY;
    }
    fr = &Ctx->FlowRing[FlowId];
    fr->r = BcmIdxRd16(Ctx, fr->r_idx_addr);
    if (fr->r >= fr->max_item || !bcm_mb_ring_space(fr) ||
        bcm_pktid_alloc(&Ctx->TxIds, PktCtx, Slot, DataLen, &id) != 0) {
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        InterlockedIncrement(&Ctx->TxRingFull);
        return STATUS_DEVICE_BUSY;
    }
    /* W5: EAPOL in flight is drained before any key install (brcmf pend_8021x_cnt) */
    eapol = bcm_eapol_on_post(&Ctx->Eapol, (uint16_t)(((unsigned)EthHdr[12] << 8) | EthHdr[13]));
    if (eapol) {
        /* 0.1.17.0: the class of the frame (payload starts at the 802.1X header) */
        ekls = bcm_eapol_key_class(Ctx->DataVa + BCM_DATA_TX_OFF + (SIZE_T)Slot * BCM_RX_BUF_LEN + Off, DataLen);
        bcm_hs_on_tx(&Ctx->Hs, ekls);
    }
    Ctx->TxEapol[Slot] = eapol ? (UCHAR)(0x80u | ekls) : 0;
    bcm_mb_encode_tx_post(Ctx->DataVa + fr->buf_off + fr->w * fr->item_size, fr->item_size,
                          Ctx->Flows.f[FlowId].ifidx, id, Prio, EthHdr, la, DataLen);
    bcm_mb_ring_commit_item(fr, Ctx->DataVa);   /* 0.1.40.0: header flags per ring */
    bcm_txq_post(&Ctx->Txq, Slot, DataLen + 14u, BcmNowUs());
    /* 0.1.76.0: one doorbell per batch (EAPOL at once); BcmTxFlush rings for the rest of a pass */
    if (bcm_tx_bell_due(Ctx->TxBellBatch, ++Ctx->TxUnrung[FlowId], eapol))
        BcmTxBellLocked(Ctx, FlowId);
    {
        ULONG pr = BcmIdxRd16(Ctx, fr->r_idx_addr), pw = fr->w;
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        BcmPhaseAdd(Ctx, BCM_PH_TXPOST, FlowId, pr, pw);  /* 0.1.30.0: this flow's r/w */
    }
    InterlockedIncrement(&Ctx->TxPosted);
    if (eapol)
        BcmBusTrace(Ctx, BCM_KT_TX_EAPOL, ekls, 0);
    else if (InterlockedCompareExchange(&Ctx->KDataTx, 1, 0) == 0)
        BcmBusTrace(Ctx, BCM_KT_DATA_TX, 0, 0);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ W5 association -- */

static VOID BcmStepReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR WaitName, _In_ PCWSTR FwName,
                           _In_ NTSTATUS Wait, _In_ LONG Fw);

static NTSTATUS BcmSetVarBuf(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_reads_bytes_opt_(Len) const VOID *Data,
                             _In_ ULONG Len, _Out_ LONG *Fw)
{
    UCHAR io[BCM_MB_IOCTL_REQ_LEN];
    ULONG rl = 0;
    NTSTATUS st;
    SIZE_T n = bcm_iovar_build(io, sizeof(io), Name, Data, Len);
    *Fw = 0;
    if (!n)
        return STATUS_BUFFER_TOO_SMALL;
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, Fw, &rl);
    RtlSecureZeroMemory(io, n);
    return st;
}

static NTSTATUS BcmSetVarU32(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_ ULONG Value, _Out_ LONG *Fw)
{
    UCHAR v[4];
    v[0] = (UCHAR)Value; v[1] = (UCHAR)(Value >> 8); v[2] = (UCHAR)(Value >> 16); v[3] = (UCHAR)(Value >> 24);
    return BcmSetVarBuf(Ctx, Name, v, 4, Fw);
}

static NTSTATUS BcmGetVarBuf(_In_ PBCM_BUS Ctx, _In_ const char *Name, _Out_writes_bytes_(Len) UCHAR *Out,
                             _In_ ULONG Len, _Out_ LONG *Fw, _Out_ ULONG *RespLen)
{
    static const UCHAR zero[512] = {0};
    UCHAR io[64 + 512];
    SIZE_T n;
    *Fw = 0;
    *RespLen = 0;
    if (Len > 512)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Out, Len);
    n = bcm_iovar_build(io, sizeof(io), Name, zero, Len);
    if (!n)
        return STATUS_BUFFER_TOO_SMALL;
    return BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, Out, Len, Fw, RespLen);
}

/* the shared ioctl request buffer and the posted response buffers after a key ioctl:
 * ioctls are serialized on the one worker, so no other request is in flight */
static VOID BcmScrubIoctlBuffers(_In_ PBCM_BUS Ctx)
{
    ULONG i;
    RtlSecureZeroMemory(Ctx->CbVa + Ctx->Mb.ioctl_req_off, BCM_MB_IOCTL_REQ_LEN);
    for (i = 0; i < BCM_MB_POSTED_IOCTL; i++)
        RtlSecureZeroMemory(Ctx->CbVa + Ctx->Mb.ioctl_buf_off[i], BCM_MB_CTRL_BUF_LEN);
}

NTSTATUS BcmBusLinkEvents(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    /* 0.1.18.0: plus ROAM, PRUNE, BCNLOST_MSG, ROAM_PREP, ROAM_START, PSK_SUP (trace only) */
    const uint32_t *events = BcmLinkEventSet;

    UCHAR mask[4 + BCM_EVENT_MASK_MAC_BODY];
    uint32_t all[16 + BCM_EVENT_MASK_MAC_N];
    SIZE_T ml;
    LONG fw = 0;
    NTSTATUS st;
    ULONG k, mac = 0;
    C_ASSERT(4 + BCM_EVENT_MASK_MAC_BODY >= 4 + BCM_WCC_EVENT_MASK_LEN);
    if (Ctx->EventMaskMac == 1 && Ctx->EventMsgsExt) {
        /* 0.1.41.0 EventMaskMac: ours plus the macOS set, in the macOS ext form */
        for (k = 0; k < 16u; k++)
            all[k] = events[k];
        for (k = 0; k < BCM_EVENT_MASK_MAC_N; k++)
            all[16 + k] = bcm_event_mask_mac[k];
        ml = bcm_event_mask_build_mac(mask, sizeof(mask), all, 16 + BCM_EVENT_MASK_MAC_N);
        mac = ml ? 1u : 0u;
    } else {
        ml = bcm_event_mask_build(mask, sizeof(mask), Ctx->EventMsgsExt ? 1 : 0, events, 16);
    }
    BcmWriteReceipt(Device, L"EventMaskMacUsed", Ctx->EventMaskMac == 1 ? (mac ? 1u : 2u) : 0u);  /* 2: no ext */
    st = ml ? BcmSetVarBuf(Ctx, Ctx->EventMsgsExt ? "event_msgs_ext" : "event_msgs", mask, (ULONG)ml, &fw)
            : STATUS_INVALID_PARAMETER;
    BcmStepReceipt(Device, L"LinkEventsWait", L"LinkEventsFw", st, fw);
    return (st == STATUS_SUCCESS && fw == 0) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/* 0.1.18.0 (EXP2547): brcmf_dongle_roam with roamoff 1 -- Windows owns roaming under WDI
 * (ROAMING_NEEDED indication, OID_WDI_TASK_ROAM), so the firmware's own roam engine is off:
 * bcn_timeout 4 (ROAM_OFF), roam_off 1, then SET_ROAM_TRIGGER {-75, all bands} and
 * SET_ROAM_DELTA {20, all bands} as brcmfmac sends them in either mode.  After C_UP. */
NTSTATUS BcmBusRoamOff(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    UCHAR v[8];
    LONG fw = 0, fwAll = 0;
    ULONG rl = 0;
    NTSTATUS st, first = STATUS_SUCCESS;
    st = BcmSetVarU32(Ctx, "bcn_timeout", BCM_ROAMOFF_BCN_TIMEOUT, &fw);
    BcmStepReceipt(Device, L"BcnTimeoutWait", L"BcnTimeoutFw", st, fw);
    if (st != STATUS_SUCCESS || fw != 0) {
        first = STATUS_UNSUCCESSFUL;
        fwAll = fw;
    }
    if (first == STATUS_SUCCESS) {         /* brcmfmac: a bcn_timeout error skips the rest */
        st = BcmSetVarU32(Ctx, "roam_off", 1u, &fw);
        BcmStepReceipt(Device, L"RoamOffWait", L"RoamOffFw", st, fw);
        if (st != STATUS_SUCCESS || fw != 0) {
            first = STATUS_UNSUCCESSFUL;
            fwAll = fw;
        }
    }
    if (first == STATUS_SUCCESS) {
        ULONG t = (ULONG)(LONG)BCM_ROAM_TRIGGER_LEVEL, d = (ULONG)BCM_ROAM_DELTA;
        v[0] = (UCHAR)t; v[1] = (UCHAR)(t >> 8); v[2] = (UCHAR)(t >> 16); v[3] = (UCHAR)(t >> 24);
        v[4] = (UCHAR)BCM_BAND_ALL; v[5] = v[6] = v[7] = 0;
        st = BcmIoctl(Ctx, BCM_C_SET_ROAM_TRIGGER, v, 8, NULL, 0, &fw, &rl);
        BcmStepReceipt(Device, L"RoamTriggerWait", L"RoamTriggerFw", st, fw);   /* logged only, as brcmfmac */
        v[0] = (UCHAR)d; v[1] = (UCHAR)(d >> 8); v[2] = (UCHAR)(d >> 16); v[3] = (UCHAR)(d >> 24);
        st = BcmIoctl(Ctx, BCM_C_SET_ROAM_DELTA, v, 8, NULL, 0, &fw, &rl);
        BcmStepReceipt(Device, L"RoamDeltaWait", L"RoamDeltaFw", st, fw);
        /* read back: the value the firmware now holds (0xffffffff = GET failed) */
        RtlZeroMemory(v, sizeof(v));
        st = BcmGetVarBuf(Ctx, "roam_off", v, 4, &fw, &rl);
        BcmWriteReceipt(Device, L"RoamOffReadback",
                        (st == STATUS_SUCCESS && fw == 0 && rl >= 4) ? ((ULONG)v[0] | (ULONG)v[1] << 8 |
                                                                        (ULONG)v[2] << 16 | (ULONG)v[3] << 24)
                                                                     : 0xffffffffu);
    }
    BcmWriteReceipt(Device, L"RoamOffStatus", first == STATUS_SUCCESS ? 0u : (ULONG)fwAll | 0x80000000u);
    return first;
}

static LONG BcmJoinVersion(_In_ PBCM_BUS Ctx)
{
    UCHAR out[16];
    LONG fw = 0;
    ULONG rl = 0;
    int hasJ = 0, hasW = 0;
    uint32_t jmaj = 0, wmaj = 0, wmin = 0;
    if (Ctx->JoinVer != -2)
        return Ctx->JoinVer;
    /* feature.c: struct brcmf_join_version_le {version, length, join_ver_major, pad} */
    if (BcmGetVarBuf(Ctx, "join_ver", out, 8, &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 6) {
        hasJ = 1;
        jmaj = (uint32_t)out[4] | ((uint32_t)out[5] << 8);
    } else if (BcmGetVarBuf(Ctx, "wlc_ver", out, 16, &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 16) {
        /* struct brcmf_wlc_version_le: wlc_ver_major at 12, minor at 14 */
        hasW = 1;
        wmaj = (uint32_t)out[12] | ((uint32_t)out[13] << 8);
        wmin = (uint32_t)out[14] | ((uint32_t)out[15] << 8);
    }
    Ctx->JoinVer = bcm_join_version(hasJ, jmaj, hasW, wmaj, wmin);
    return Ctx->JoinVer;
}

NTSTATUS BcmBusConnect(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_(SsidLen) const UCHAR *Ssid,
                       _In_ ULONG SsidLen, _In_reads_(6) const UCHAR *Bssid, _In_ USHORT Chanspec,
                       _In_ BOOLEAN Psk, _Out_ ULONG *Step, _Out_ LONG *Fw)
{
    UCHAR ie[32], jp[BCM_EXTJOIN1_BASE + 2], fb[BCM_JOIN1_BASE + 2];
    SIZE_T iel = 0, jl, fl;
    LONG ver;
    NTSTATUS st;
    *Step = 0;
    *Fw = 0;
    if (!BcmBusCountryApplied(Ctx)) {
        InterlockedIncrement(&Ctx->ConnectRefused);
        return STATUS_INVALID_DEVICE_STATE;
    }
    InterlockedIncrement(&Ctx->ConnectRuns);
    BcmBusTraceReset(Ctx);
    ver = BcmJoinVersion(Ctx);
    BcmWriteReceipt(Device, L"JoinVersion", (ULONG)ver);
    if (ver < 0) {
        *Step = 1;
        goto out;
    }
    jl = bcm_extjoin_build(jp, sizeof(jp), (uint32_t)ver, Ssid, SsidLen, Bssid, Chanspec);
    if (!jl) {
        *Step = 2;
        goto out;
    }
    if (Psk)
        iel = bcm_rsn_ie_psk_ccmp(ie, sizeof(ie));
    /* brcmf_cfg80211_connect order */
    st = BcmSetVarBuf(Ctx, "wpaie", iel ? ie : NULL, (ULONG)iel, Fw);
    if (st != STATUS_SUCCESS || *Fw) { *Step = 3; goto out; }
    st = BcmSetVarU32(Ctx, "auth", 0, Fw);                                  /* open system */
    if (st != STATUS_SUCCESS || *Fw) { *Step = 4; goto out; }
    st = BcmSetVarU32(Ctx, "wsec", Psk ? 0x4u : 0u, Fw);                    /* AES_ENABLED */
    if (st != STATUS_SUCCESS || *Fw) { *Step = 5; goto out; }
    st = BcmSetVarU32(Ctx, "wpa_auth", Psk ? 0x80u : 0u, Fw);               /* WPA2_AUTH_PSK */
    if (st != STATUS_SUCCESS || *Fw) { *Step = 6; goto out; }
    st = BcmSetVarU32(Ctx, "mfp", 0, Fw);                                   /* MFPCapable 0 */
    if (st != STATUS_SUCCESS || (*Fw && *Fw != BCM_FW_UNSUPPORTED)) { *Step = 7; goto out; }
    st = BcmSetVarU32(Ctx, "sup_wpa", 0, Fw);                               /* host supplicant */
    if (st != STATUS_SUCCESS || (*Fw && *Fw != BCM_FW_UNSUPPORTED)) { *Step = 8; goto out; }
    st = BcmSetVarBuf(Ctx, "join", jp, (ULONG)jl, Fw);
    if (st == STATUS_SUCCESS && *Fw == 0)
        goto out;
    if (ver >= 1) {                                                         /* brcmfmac: no fallback */
        *Step = 9;
        goto out;
    }
    fl = bcm_join_from_ext(fb, sizeof(fb), (uint32_t)ver, jp, jl);
    if (!fl) {
        *Step = 10;
        goto out;
    }
    {
        ULONG rl = 0;
        st = BcmIoctl(Ctx, 26u /* BRCMF_C_SET_SSID */, fb, (ULONG)fl, NULL, 0, Fw, &rl);
    }
    if (st != STATUS_SUCCESS || *Fw)
        *Step = 11;
out:
    RtlSecureZeroMemory(jp, sizeof(jp));
    RtlSecureZeroMemory(fb, sizeof(fb));
    Ctx->ConnectStepLast = (LONG)*Step;
    Ctx->ConnectFwLast = *Fw;
    BcmWriteReceipt(Device, L"ConnectStepLast", *Step);
    BcmWriteReceipt(Device, L"ConnectFwLast", (ULONG)*Fw);
    return *Step ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

NTSTATUS BcmBusSetKey(_In_ PBCM_BUS Ctx, _Inout_updates_bytes_(BCM_WSEC_KEY_LEN) UCHAR *Key, _Out_ LONG *Fw)
{
    LARGE_INTEGER d;
    ULONG ms, kind = bcm_wsec_key_kind(Key, BCM_WSEC_KEY_LEN);
    KIRQL irql;
    NTSTATUS st;
    BOOLEAN drainTimeout = FALSE, ok;
    *Fw = 0;
    if (!BcmBusCountryApplied(Ctx)) {
        InterlockedIncrement(&Ctx->KeysFailed);
        return STATUS_INVALID_DEVICE_STATE;
    }
    /* send_key_to_dongle: brcmf_netdev_wait_pend8021x first (EAPOL 4/4 must leave unencrypted) */
    d.QuadPart = -10LL * 10000;
    for (ms = 0;; ms += 10) {
        uint32_t pend;
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        pend = Ctx->Eapol.pending;
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        if (!pend)
            break;
        if (ms >= 1000) {
            InterlockedIncrement(&Ctx->EapolDrainTimeouts);
            drainTimeout = TRUE;
            /* 0.1.24.0: brcmf_netdev_wait_pend8021x clears the count on timeout (core.c:1583) */
            KeAcquireSpinLock(&Ctx->FlowLock, &irql);
            bcm_eapol_reset(&Ctx->Eapol);
            RtlZeroMemory(Ctx->TxEapol, sizeof(Ctx->TxEapol));
            KeReleaseSpinLock(&Ctx->FlowLock, irql);
            break;
        }
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    st = BcmSetVarBuf(Ctx, "wsec_key", Key, BCM_WSEC_KEY_LEN, Fw);
    BcmScrubIoctlBuffers(Ctx);
    Ctx->KeyFwLast = *Fw;
    ok = st == STATUS_SUCCESS && *Fw == 0;
    if (ok)
        InterlockedIncrement(&Ctx->KeysSet);
    else {
        InterlockedIncrement(&Ctx->KeysFailed);
        InterlockedExchange(&Ctx->KeyFwRefusedLast, st == STATUS_SUCCESS ? *Fw : (LONG)st);  /* 0.1.21.0 */
    }
    /* aux: drain ms (<= 0x3fff) | 0x4000 drain timeout | 0x8000 refused by the firmware */
    BcmBusTrace(Ctx, BCM_KT_KEY, kind,
                (USHORT)((ms > 0x3fffu ? 0x3fffu : ms) | (drainTimeout ? 0x4000u : 0u) | (ok ? 0u : 0x8000u)));
    return ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

ULONG BcmBusM4Hold(_In_ PBCM_BUS Ctx)
{
    LARGE_INTEGER d;
    ULONG ms;
    KIRQL irql;
    int hold;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    hold = bcm_hs_hold_pairwise(&Ctx->Hs);
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    if (!hold)
        return 0;
    InterlockedIncrement(&Ctx->M4Holds);
    d.QuadPart = -10LL * 10000;
    for (ms = 0;; ms += 10) {
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        hold = bcm_hs_hold_pairwise(&Ctx->Hs);
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        if (!hold) {
            BcmBusTrace(Ctx, BCM_KT_HOLD, 1, (USHORT)(ms + 10));
            return 1;
        }
        if (ms + 10 >= BCM_M4_HOLD_MS) {
            InterlockedIncrement(&Ctx->M4HoldTimeouts);
            BcmBusTrace(Ctx, BCM_KT_HOLD, 2, (USHORT)(ms + 10));
            return 2;
        }
    }
}

NTSTATUS BcmBusDisconnect(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Bssid, _In_ ULONG Reason, _Out_ LONG *Fw)
{
    UCHAR scb[12];                  /* struct brcmf_scb_val_le {le32 val; u8 ea[6]} padded */
    ULONG rl = 0;
    NTSTATUS st;
    RtlZeroMemory(scb, sizeof(scb));
    scb[0] = (UCHAR)Reason; scb[1] = (UCHAR)(Reason >> 8); scb[2] = (UCHAR)(Reason >> 16); scb[3] = (UCHAR)(Reason >> 24);
    RtlCopyMemory(scb + 4, Bssid, 6);
    st = BcmIoctl(Ctx, 52u /* BRCMF_C_DISASSOC */, scb, sizeof(scb), NULL, 0, Fw, &rl);
    RtlSecureZeroMemory(scb, sizeof(scb));
    Ctx->DisassocFwLast = *Fw;
    return st;
}

NTSTATUS BcmBusGetChanspec(_In_ PBCM_BUS Ctx, _Out_ ULONG *Chanspec)
{
    UCHAR v[4];
    LONG fw = 0;
    ULONG rl = 0;
    NTSTATUS st = BcmGetVarBuf(Ctx, "chanspec", v, 4, &fw, &rl);
    *Chanspec = 0;
    if (st != STATUS_SUCCESS || fw || rl < 4)
        return STATUS_UNSUCCESSFUL;
    *Chanspec = (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24);
    return STATUS_SUCCESS;
}

NTSTATUS BcmBusGetPm(_In_ PBCM_BUS Ctx, _Out_ ULONG *Pm, _Out_ LONG *Fw)
{
    UCHAR v[4] = {0, 0, 0, 0};
    ULONG rl = 0;
    NTSTATUS st = BcmIoctl(Ctx, 85u /* BRCMF_C_GET_PM */, v, 4, v, 4, Fw, &rl);
    *Pm = 0xffffffffu;
    if (st != STATUS_SUCCESS || *Fw || rl < 4)
        return STATUS_UNSUCCESSFUL;
    *Pm = (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24);
    return STATUS_SUCCESS;
}

/* 0.1.29.0: integer ioctls for the run-time variants (brcmf_fil_cmd_int_get/set) */
/* 0.1.31.0: one u32 iovar (variants FlowPrioMap / H2dIdxD2hDma read, write and read back) */
NTSTATUS BcmBusVarU32(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_ BOOLEAN Set, _Inout_ ULONG *Value,
                      _Out_ LONG *Fw)
{
    UCHAR v[4];
    ULONG rl = 0;
    NTSTATUS st;
    if (Set)
        return BcmSetVarU32(Ctx, Name, *Value, Fw);
    st = BcmGetVarBuf(Ctx, Name, v, 4, Fw, &rl);
    if (st == STATUS_SUCCESS && !*Fw && rl >= 4)
        *Value = (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24);
    else if (st == STATUS_SUCCESS && !*Fw)
        st = STATUS_INFO_LENGTH_MISMATCH;
    return st;
}

NTSTATUS BcmBusGetVarIn(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_reads_bytes_(InLen) const UCHAR *In,
                        _In_ ULONG InLen, _Out_writes_bytes_(OutLen) UCHAR *Out, _In_ ULONG OutLen, _Out_ LONG *Fw,
                        _Out_ ULONG *RespLen)
{
    UCHAR data[512];
    UCHAR io[64 + 512];
    SIZE_T n;
    *Fw = 0;
    *RespLen = 0;
    if (OutLen > sizeof(data) || InLen > OutLen)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(data, OutLen);
    RtlCopyMemory(data, In, InLen);               /* brcmfmac: the request buffer is the reply's */
    RtlZeroMemory(Out, OutLen);
    n = bcm_iovar_build(io, sizeof(io), Name, data, OutLen);
    if (!n)
        return STATUS_BUFFER_TOO_SMALL;
    return BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, Out, OutLen, Fw, RespLen);
}

NTSTATUS BcmBusIoctlGet(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _Inout_updates_bytes_(Len) UCHAR *Buf, _In_ ULONG Len,
                        _Out_ LONG *Fw, _Out_ ULONG *RespLen)
{
    *Fw = 0;
    *RespLen = 0;
    return BcmIoctl(Ctx, Cmd, Buf, Len, Buf, Len, Fw, RespLen);
}

NTSTATUS BcmBusVarBuf(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_ BOOLEAN Set,
                      _Inout_updates_bytes_(Len) UCHAR *Buf, _In_ ULONG Len, _Out_ LONG *Fw, _Out_ ULONG *RespLen)
{
    *RespLen = 0;
    if (Set)
        return BcmSetVarBuf(Ctx, Name, Buf, Len, Fw);
    return BcmGetVarBuf(Ctx, Name, Buf, Len, Fw, RespLen);
}

/* 0.1.45.0: the scan keys this escan uses, recorded with RingSnap and EscanReqRaw */
static ULONG BcmScanKeysWord(_In_ PBCM_BUS Ctx)
{
    return bcm_rsnap_keys(Ctx->ScanHomeAwayMs, Ctx->EscanTimesMac, Ctx->ScanLowPrio,
                          Ctx->ScanAssocModeUsed, Ctx->EscanVerUsed);
}

/* 0.1.44.0 (WIFI-T2-ESCAN-PARAMS): the two escan keys applied to a built request.
 * EscanTimesMac: active 20 ms while associated / 40 otherwise, passive 110, home 45 (macOS
 * IO80211ScanRequest::getScanRequestForDriver).  ScanLowPrio: LOW_PRIO on an associated escan. */
static VOID BcmEscanKeys(_In_ PBCM_BUS Ctx, _Inout_updates_bytes_(Len) UCHAR *Req, _In_ SIZE_T Len, _In_ ULONG Ver)
{
    if (Ctx->EscanTimesMac == 1)
        (VOID)bcm_escan_patch(Req, Len, Ver,
                              Ctx->ScanAssoc ? BCM_ESCAN_MAC_ACTIVE_ASSOC : BCM_ESCAN_MAC_ACTIVE,
                              BCM_ESCAN_MAC_PASSIVE, BCM_ESCAN_MAC_HOME, 0);
    if (Ctx->ScanLowPrio == 1 && Ctx->ScanAssoc)
        (VOID)bcm_escan_patch(Req, Len, Ver, 0, 0, 0, BCM_SCANFLAG_LOW_PRIO);
}

/* 0.1.42.0 (WIFI-T2-OFFCHANNEL-HOST): the firmware's scan timing / power iovars, GET only.
 * FwScanVars = 8 x {value, status} (bcm_scanvar_record, names bcm_scanvar_names); a refused
 * or unsupported name is recorded, never fatal. */
static const PCWSTR BcmScanVarRcpt[BCM_SCANVAR_N] = {
    L"FwScanHomeAwayTime", L"FwScanHomeTime", L"FwScanAssocTime", L"FwScanUnassocTime",
    L"FwScanPassiveTime", L"FwScanNprobes", L"FwScanPs", L"FwOclEnable"};

VOID BcmBusScanVarsReceipt(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG rec[BCM_SCANVAR_N * 2];
    ULONG i;
    for (i = 0; i < BCM_SCANVAR_N; i++) {
        UCHAR v[4] = {0, 0, 0, 0};
        ULONG rl = 0;
        LONG fw = 0;
        uint32_t o[2];
        NTSTATUS st = BcmGetVarBuf(Ctx, bcm_scanvar_names[i], v, 4, &fw, &rl);
        bcm_scanvar_record(o, (st == STATUS_SUCCESS || fw != 0) ? 1 : 0, (int32_t)fw, rl >= 4 ? 1 : 0,
                           (uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24);
        rec[2 * i] = o[0];
        rec[2 * i + 1] = o[1];
        if (i == 0)
            Ctx->ScanHomeAwayOrig = o[1] == 0 ? o[0] : 0xffffffffu;   /* 0.1.43.0: restore value */
        BcmWriteReceipt(Device, BcmScanVarRcpt[i], o[0]);
    }
    BcmWriteReceiptBinary(Device, L"FwScanVars", rec, (ULONG)sizeof(rec));
    {
        /* 0.1.44.0: wlc_ver, GET only - macOS picks the escan params version from its
         * "firmware interface version" (>= 0x15 v4, >= 0x11 v3, >= 0xe v2, else v1) */
        UCHAR wv[24];
        ULONG rl = 0;
        LONG fw = 0;
        NTSTATUS st = BcmGetVarBuf(Ctx, "wlc_ver", wv, sizeof(wv), &fw, &rl);
        BcmWriteReceipt(Device, L"FwWlcVerFw", st == STATUS_SUCCESS ? (ULONG)fw : (ULONG)st);
        if (st == STATUS_SUCCESS && fw == 0)
            BcmWriteReceiptBinary(Device, L"FwWlcVer", wv, (ULONG)sizeof(wv));
    }
}

/* 0.1.42.0 key ScanHomeAwayMs (PASSIVE, scan worker, associated only): SET then read back */
VOID BcmBusScanHomeAway(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    LONG fw = 0;
    ULONG v = 0xffffffffu;
    NTSTATUS st;
    if (!Ctx->ScanHomeAwayMs)
        return;
    if (Ctx->ScanHomeAwayOrig == 0xffffffffu) {
        /* 0.1.43.0: no radio-up value to restore to, so no SET (the firmware stays as booted) */
        BcmWriteReceipt(Device, L"ScanHomeAwayNoOrig", 1);
        return;
    }
    st = BcmSetVarU32(Ctx, "scan_home_away_time", Ctx->ScanHomeAwayMs, &fw);
    Ctx->ScanHomeAwayDirty = 1;
    BcmWriteReceipt(Device, L"ScanHomeAwaySetSt", (ULONG)st);
    BcmWriteReceipt(Device, L"ScanHomeAwaySetFw", (ULONG)fw);
    BcmWriteReceipt(Device, L"ScanHomeAwaySets", (ULONG)InterlockedIncrement(&Ctx->ScanHomeAwaySets));
    fw = 0;
    st = BcmBusVarU32(Ctx, "scan_home_away_time", FALSE, &v, &fw);
    BcmWriteReceipt(Device, L"ScanHomeAwayReadBack", (st == STATUS_SUCCESS && fw == 0) ? v : 0xffffffffu);
    BcmWriteReceipt(Device, L"ScanHomeAwayReadBackFw", (ULONG)fw);
}

/* 0.1.43.0 (review 0142 finding 2): after the associated scan completes, put the radio-up
 * value back so a later key-0 run and the firmware's own scans see the firmware default */
VOID BcmBusScanHomeAwayRestore(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    LONG fw = 0;
    NTSTATUS st;
    if (!Ctx->ScanHomeAwayDirty)
        return;
    Ctx->ScanHomeAwayDirty = 0;
    st = BcmSetVarU32(Ctx, "scan_home_away_time", Ctx->ScanHomeAwayOrig, &fw);
    BcmWriteReceipt(Device, L"ScanHomeAwayRestoreSt", (ULONG)st);
    BcmWriteReceipt(Device, L"ScanHomeAwayRestoreFw", (ULONG)fw);
    BcmWriteReceipt(Device, L"ScanHomeAwayRestoreVal", Ctx->ScanHomeAwayOrig);
}

/* 0.1.42.0 key ScanEndDoorbell: a discriminator, not macOS behaviour (macOS never re-kicks a
 * flowring after a scan, WIFI-T2-OFFCHANNEL-HOST item 2).  Re-write each open flowring's w
 * index and ring the H2D doorbell once, as the TX post does. */
VOID BcmBusScanEndDoorbell(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG i, n = 0;
    if (Ctx->ScanEndDoorbell != 1)
        return;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    if (!BcmBusHwOk(Ctx)) {                    /* 0.1.45.0 gate */
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        return;
    }
    for (i = 0; i < 4u && i < Ctx->Flows.n; i++) {
        if (bcm_flow_is_open(&Ctx->Flows, (uint16_t)i)) {
            BcmIdxWr16(Ctx, Ctx->FlowRing[i].w_idx_addr, (USHORT)Ctx->FlowRing[i].w);
            n++;
        }
    }
    if (n) {
        KeMemoryBarrier();
        BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);
    }
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    if (n)
        InterlockedIncrement(&Ctx->ScanEndBells);
}

BOOLEAN BcmBusAnyFlowOpen(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    ULONG i;
    BOOLEAN any = FALSE;
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);
    for (i = 0; i < Ctx->Flows.n; i++)
        if (Ctx->Flows.f[i].state != BCM_FLOW_FREE && Ctx->Flows.f[i].state != BCM_FLOW_LEAKED)
            any = TRUE;
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    return any;
}

/* 0.1.60.0, PASSIVE: SET_SCB_AUTHORIZE (121) / SET_SCB_DEAUTHORIZE (122) with the peer
 * address, as brcmf_cfg80211_change_station (6-byte payload, no answer) */
NTSTATUS BcmBusScbAuthorize(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Peer, _In_ BOOLEAN Authorize, _Out_ LONG *Fw)
{
    UCHAR mac[6];
    ULONG rl = 0;
    RtlCopyMemory(mac, Peer, 6);
    return BcmIoctl(Ctx, Authorize ? BCM_C_SET_SCB_AUTHORIZE : BCM_C_SET_SCB_DEAUTHORIZE, mac, 6, NULL, 0, Fw, &rl);
}

/* 0.1.60.0, PASSIVE: the "sta_info" iovar for one peer (input = the peer address in the
 * first 6 bytes, as brcmf_cfg80211_get_station); *Flags etc. valid when TRUE is returned */
BOOLEAN BcmBusStaInfo(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Peer, _Out_ ULONG *Flags, _Out_ ULONG *Ver,
                      _Out_ ULONG *Len, _Out_ LONG *Fw)
{
    UCHAR param[BCM_STA_INFO_BUF], out[BCM_STA_INFO_BUF], io[64 + BCM_STA_INFO_BUF];
    SIZE_T n;
    ULONG rl = 0;
    uint32_t f = 0, v = 0, l = 0;
    *Flags = *Ver = *Len = 0;
    *Fw = 0;
    RtlZeroMemory(param, sizeof(param));
    RtlZeroMemory(out, sizeof(out));
    RtlCopyMemory(param, Peer, 6);
    n = bcm_iovar_build(io, sizeof(io), "sta_info", param, sizeof(param));
    if (!n || BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, sizeof(out), Fw, &rl) != STATUS_SUCCESS || *Fw)
        return FALSE;
    if (!bcm_sta_info_flags(out, rl < sizeof(out) ? rl : (ULONG)sizeof(out), &f, &v, &l))
        return FALSE;
    *Flags = f;
    *Ver = v;
    *Len = l;
    return TRUE;
}

NTSTATUS BcmBusIntIoctl(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _In_ BOOLEAN Set, _Inout_ ULONG *Value, _Out_ LONG *Fw)
{
    UCHAR v[4];
    ULONG rl = 0;
    NTSTATUS st;
    v[0] = (UCHAR)*Value; v[1] = (UCHAR)(*Value >> 8); v[2] = (UCHAR)(*Value >> 16); v[3] = (UCHAR)(*Value >> 24);
    st = BcmIoctl(Ctx, Cmd, v, 4, Set ? NULL : v, Set ? 0 : 4, Fw, &rl);
    if (!Set && st == STATUS_SUCCESS && !*Fw && rl >= 4)
        *Value = (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24);
    return st;
}

/* 0.1.25.0, PASSIVE: one snapshot per stall episode, indices and counts only.
 * Words: 0 layout 1; 1 ms; 2 TxPosted; 3 TxStatus; 4 RxCmplt; 5 LastTxStatusMs;
 * 6 LastRxMs; 7 Claims; 8 IsrCount (unclaimed); 9 DpcCount; 10 MAILBOXINT; 11 MAILBOXMASK;
 * 12 D2hItems; 13 MbData items; 14 MbData last; 15 RX ids in use;
 * 16..35 common rings 0..4 x {host w, host r, device-visible w, device-visible r};
 * 36..51 flow slots 0..3 x {state << 16 | open, host w, device-visible r, device-visible w}
 * (0xffffffff when the slot is not open); layout 2 (0.1.28.0): 52 TX doorbells written,
 * 53 H2D mailbox 0 read back, 54 channels in the last escan request, 55 escans run. */
static VOID BcmConsoleTail(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ PCWSTR Name);
static VOID BcmStallSnapshot(_In_ PBCM_BUS Ctx)
{
    ULONG *o = Ctx->StallSnap, i;
    KIRQL irql;
    RtlFillMemory(o, sizeof(Ctx->StallSnap), 0xff);
    o[0] = 2;                                   /* 0.1.28.0: words 52..55 added */
    o[1] = BcmTraceMs(Ctx);
    o[2] = (ULONG)InterlockedCompareExchange(&Ctx->TxPosted, 0, 0);
    o[3] = (ULONG)InterlockedCompareExchange(&Ctx->TxStatus, 0, 0);
    o[4] = (ULONG)InterlockedCompareExchange(&Ctx->RxCmplt, 0, 0);
    o[5] = (ULONG)InterlockedCompareExchange(&Ctx->LastTxStatusMs, 0, 0);
    o[6] = (ULONG)InterlockedCompareExchange(&Ctx->LastRxMs, 0, 0);
    o[7] = (ULONG)InterlockedCompareExchange(&Ctx->Claims, 0, 0);
    o[8] = (ULONG)InterlockedCompareExchange(&Ctx->IsrCount, 0, 0);
    o[9] = (ULONG)InterlockedCompareExchange(&Ctx->DpcCount, 0, 0);
    o[10] = BcmPcie2Rd(Ctx, Ctx->MbIntReg);
    o[11] = BcmPcie2Rd(Ctx, Ctx->MbMaskReg);
    o[12] = (ULONG)InterlockedCompareExchange(&Ctx->D2hItems, 0, 0);
    o[13] = Ctx->MbData.items;
    o[14] = Ctx->MbData.last;
    o[15] = Ctx->RxIds.in_use;
    for (i = 0; i < BCM_RING_COUNT; i++) {
        bcm_mb_ring *r = &Ctx->Mb.ring[i];
        o[16 + 4 * i] = r->w;
        o[17 + 4 * i] = r->r;
        o[18 + 4 * i] = BcmIdxRd16(Ctx, r->w_idx_addr);
        o[19 + 4 * i] = BcmIdxRd16(Ctx, r->r_idx_addr);
    }
    for (i = 0; i < BCM_FLOW_SLOTS; i++) {
        BOOLEAN open;
        ULONG state, hw;
        bcm_mb_ring fr;
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        open = bcm_flow_is_open(&Ctx->Flows, (uint16_t)i) ? TRUE : FALSE;
        state = Ctx->Flows.f[i].state;
        fr = Ctx->FlowRing[i];
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        if (!open)
            continue;
        hw = fr.w;
        o[36 + 4 * i] = state << 16 | 1u;
        o[37 + 4 * i] = hw;
        o[38 + 4 * i] = BcmIdxRd16(Ctx, fr.r_idx_addr);
        o[39 + 4 * i] = BcmIdxRd16(Ctx, fr.w_idx_addr);
    }
    o[52] = (ULONG)InterlockedCompareExchange(&Ctx->TxBells, 0, 0);
    o[53] = BcmPcie2Rd(Ctx, Ctx->H2dMb0);       /* H2D mailbox 0 as read back */
    o[54] = Ctx->ScanListLast;
    o[55] = Ctx->ScanNumber;
    Ctx->StallSnapAtMs = o[1];
}

static VOID BcmTxHistNow(_In_ PBCM_BUS Ctx, _Out_writes_(16) ULONG *H)
{
    ULONG k;
    for (k = 0; k < 16u; k++)
        H[k] = (ULONG)InterlockedCompareExchange(&Ctx->TxStatusHist[k], 0, 0);
}

VOID BcmBusAssocMark(_In_ PBCM_BUS Ctx)
{
    BcmTxHistNow(Ctx, Ctx->TxHistAssocBase);
    RtlCopyMemory(Ctx->TxHistPrev, Ctx->TxHistAssocBase, sizeof(Ctx->TxHistPrev));
    Ctx->TxNzAssocBase = Ctx->TxNzPrevTick = InterlockedCompareExchange(&Ctx->TxStatusNonZero, 0, 0);
    Ctx->TxNzInScanAssocBase = InterlockedCompareExchange(&Ctx->TxNzInScan, 0, 0);
    Ctx->AssocAtMs = BcmTraceMs(Ctx);
    bcm_txburst_reset(&Ctx->TxBurst);
    InterlockedExchange(&Ctx->AssocMarked, 1);
}

VOID BcmBusAssocClear(_In_ PBCM_BUS Ctx)
{
    InterlockedExchange(&Ctx->AssocMarked, 0);
}

/* 0.1.69.0 (EXP2707: one burst of 50-60 non-zero TX statuses 7-15 min after a VHT
 * association, a steady 1-4 per minute on the others): per association, the non-zero count
 * and the per-code histogram since it, and the first / last second with >= 10 (when, how
 * many, codes, scan running) */
static VOID BcmTxBurstTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG now[16], d[16], k;
    LONG nz = InterlockedCompareExchange(&Ctx->TxStatusNonZero, 0, 0);
    if (!InterlockedCompareExchange(&Ctx->AssocMarked, 0, 0))
        return;
    BcmTxHistNow(Ctx, now);
    (VOID)bcm_txburst_tick(&Ctx->TxBurst, bcm_delta_u32((uint32_t)nz, (uint32_t)Ctx->TxNzPrevTick), (const uint32_t *)now,
                           (const uint32_t *)Ctx->TxHistPrev, BcmTraceMs(Ctx) - Ctx->AssocAtMs,
                           InterlockedCompareExchange(&Ctx->ScanActive, 0, 0) ? 1u : 0u);
    RtlCopyMemory(Ctx->TxHistPrev, now, sizeof(now));
    Ctx->TxNzPrevTick = nz;
    for (k = 0; k < 16u; k++)
        d[k] = bcm_delta_u32(now[k], Ctx->TxHistAssocBase[k]);      /* review N1: clamped */
    BcmWriteReceipt(Device, L"TxNzAssoc", bcm_delta_u32((uint32_t)nz, (uint32_t)Ctx->TxNzAssocBase));
    BcmWriteReceipt(Device, L"TxNzInScanAssoc",                       /* 0.1.69.1 */
                    bcm_delta_u32((uint32_t)InterlockedCompareExchange(&Ctx->TxNzInScan, 0, 0),
                                  (uint32_t)Ctx->TxNzInScanAssocBase));
    BcmWriteReceiptBinary(Device, L"TxHistAssoc", d, (ULONG)sizeof(d));
    BcmWriteReceipt(Device, L"TxBursts", Ctx->TxBurst.bursts);
    if (Ctx->TxBurst.bursts) {
        BcmWriteReceiptBinary(Device, L"TxBurstFirst", Ctx->TxBurst.first, (ULONG)sizeof(Ctx->TxBurst.first));
        BcmWriteReceiptBinary(Device, L"TxBurstLast", Ctx->TxBurst.last, (ULONG)sizeof(Ctx->TxBurst.last));
    }
}

BOOLEAN BcmBusLiveTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG posted, status;
    BOOLEAN episode = FALSE;
    if (!BcmBusHwOk(Ctx) || !InterlockedCompareExchange(&Ctx->RingsUp, 0, 0)) {
        if (InterlockedCompareExchange(&Ctx->HwStopped, 0, 0))
            BcmMarker(Ctx, BCM_MK_TICK_STOPPED);   /* 0.1.50.0: a tick after the stop began */
        return FALSE;                         /* 0.1.45.0: never after the stop sequence */
    }
    if (BcmCheckGone(Ctx, 1))                 /* 0.1.46.0: memory space off / chip gone */
        return FALSE;
    posted = (ULONG)InterlockedCompareExchange(&Ctx->TxPosted, 0, 0);
    status = (ULONG)InterlockedCompareExchange(&Ctx->TxStatus, 0, 0);
    BcmTxBurstTick(Device, Ctx);                  /* 0.1.69.0 */
    if (InterlockedCompareExchange(&Ctx->DataUp, 0, 0) && bcm_stall_tick(&Ctx->Stall, posted, status)) {
        episode = TRUE;
        BcmStallSnapshot(Ctx);
        /* 0.1.29.0: the first episode keeps StallSnap; later ones (after a recovery) go to
         * StallSnap2, so both survive */
        BcmWriteReceiptBinary(Device, Ctx->Stall.episodes > 1 ? L"StallSnap2" : L"StallSnap",
                              (PVOID)Ctx->StallSnap, (ULONG)sizeof(Ctx->StallSnap));
        BcmConsoleTail(Device, Ctx, Ctx->Stall.episodes > 1 ? L"FwConsoleStall2" : L"FwConsoleStall");
        Ctx->ConsoleLater = 5;                             /* +5 s tail */
    } else if (Ctx->ConsoleLater && --Ctx->ConsoleLater == 0) {
        BcmConsoleTail(Device, Ctx, Ctx->Stall.episodes > 1 ? L"FwConsoleStall2Plus5" : L"FwConsoleStallPlus5");
    }
    BcmPhasePoll(Ctx);                                     /* 0.1.30.0: the 1 s NOMOVE bound */
    {
        /* 0.1.30.0 M1: PhaseHdr {scan, armed, n, dropped, txposts}, PhaseRec n x {a, b} */
        ULONG hdr[5];
        ULONG rec[BCM_PHASE_MAX * 2];
        KIRQL irql;
        ULONG k, n;
        KeAcquireSpinLock(&Ctx->PhaseLock, &irql);
        hdr[0] = Ctx->Phase.scan;
        hdr[1] = Ctx->Phase.armed;
        hdr[2] = n = Ctx->Phase.n;
        hdr[3] = Ctx->Phase.dropped;
        hdr[4] = Ctx->Phase.txposts;
        for (k = 0; k < n && k < BCM_PHASE_MAX; k++) {
            rec[2 * k] = Ctx->Phase.s[k][0];
            rec[2 * k + 1] = Ctx->Phase.s[k][1];
        }
        KeReleaseSpinLock(&Ctx->PhaseLock, irql);
        BcmWriteReceiptBinary(Device, L"PhaseHdr", hdr, (ULONG)sizeof(hdr));
        if (n)
            BcmWriteReceiptBinary(Device, L"PhaseRec", rec, n * 2u * (ULONG)sizeof(ULONG));
        BcmWriteReceipt(Device, L"RingStatusCount", (ULONG)InterlockedCompareExchange(&Ctx->RingStatusN, 0, 0));
        BcmWriteReceipt(Device, L"RingStatusLast", (ULONG)InterlockedCompareExchange(&Ctx->RingStatusLast, 0, 0));
    }
    {
        /* 0.1.40.0: D2H phase mismatches (PHASE mode only), H2D wraps, and a firmware trap
         * (shared-area trap address, FWHALT) with the console tail at its first sight */
        ULONG mis = 0, wraps = 0, k2, trap = Ctx->SharedAddr ? BcmTcmRd32(Ctx, Ctx->SharedAddr + 4) : 0;
        for (k2 = 0; k2 < BCM_RING_COUNT; k2++) {
            if (k2 >= BCM_RING_H2D_COUNT)
                mis += Ctx->Mb.ring[k2].phase_mismatch;
            else
                wraps += Ctx->Mb.ring[k2].wraps;
        }
        BcmWriteReceipt(Device, L"D2hPhaseMismatch", mis);
        BcmWriteReceipt(Device, L"H2dRingWraps", wraps);
        /* 0.1.41.0: the same per ring (wraps of a flowring count since its last create) */
        BcmWriteReceipt(Device, L"H2dWrapsCtrlSubmit", Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT].wraps);
        BcmWriteReceipt(Device, L"H2dWrapsRxPost", Ctx->Mb.ring[BCM_RING_RXPOST_SUBMIT].wraps);
        BcmWriteReceipt(Device, L"H2dWrapsFlow0", Ctx->FlowRing[0].wraps);
        BcmWriteReceipt(Device, L"H2dWrapsFlow1", Ctx->FlowRing[1].wraps);
        BcmWriteReceipt(Device, L"H2dWrapsFlow2", Ctx->FlowRing[2].wraps);
        BcmWriteReceipt(Device, L"H2dWrapsFlow3", Ctx->FlowRing[3].wraps);
        BcmWriteReceipt(Device, L"D2hMismatchCtrl", Ctx->Mb.ring[BCM_RING_CTRL_COMPLETE].phase_mismatch);
        BcmWriteReceipt(Device, L"D2hMismatchTx", Ctx->Mb.ring[BCM_RING_TX_COMPLETE].phase_mismatch);
        BcmWriteReceipt(Device, L"D2hMismatchRx", Ctx->Mb.ring[BCM_RING_RX_COMPLETE].phase_mismatch);
        BcmWriteReceipt(Device, L"TxStatusTailNz", (ULONG)InterlockedCompareExchange(&Ctx->TxsTailNz, 0, 0));
        BcmWriteReceipt(Device, L"TxStatusTailLast", (ULONG)InterlockedCompareExchange(&Ctx->TxsTailLast, 0, 0));
        BcmWriteReceipt(Device, L"EventsOther", (ULONG)InterlockedCompareExchange(&Ctx->EvOther, 0, 0));
        BcmWriteReceipt(Device, L"EventsOtherLast", (ULONG)InterlockedCompareExchange(&Ctx->EvOtherLast, 0, 0));
        BcmWriteReceipt(Device, L"ScanEndBells", (ULONG)InterlockedCompareExchange(&Ctx->ScanEndBells, 0, 0));
        {
            /* RingSnap {scan, home, frozen, 4 x {valid, ms, chan, 9 x {a, b}}} (bcm_rsnap);
             * 0.1.45.0 trailer {keys, tx[START], tx[EXIT], tx[FINAL], tx[AFTER], verdict} */
            ULONG rs[3 + BCM_RSNAP_POINTS * (3 + BCM_RSNAP_RINGS * 2) + 2 + BCM_RSNAP_POINTS];
            KIRQL ri;
            ULONG pt, rn, o = 3;
            KeAcquireSpinLock(&Ctx->PhaseLock, &ri);
            rs[0] = Ctx->RSnap.scan;
            rs[1] = Ctx->RSnap.home;
            rs[2] = bcm_rsnap_frozen(&Ctx->RSnap);
            for (pt = 0; pt < BCM_RSNAP_POINTS; pt++) {
                rs[o++] = Ctx->RSnap.p[pt].valid;
                rs[o++] = Ctx->RSnap.p[pt].ms;
                rs[o++] = Ctx->RSnap.p[pt].chan;
                for (rn = 0; rn < BCM_RSNAP_RINGS; rn++) {
                    rs[o++] = Ctx->RSnap.p[pt].e[rn][0];
                    rs[o++] = Ctx->RSnap.p[pt].e[rn][1];
                }
            }
            rs[o++] = Ctx->RSnap.keys;
            for (pt = 0; pt < BCM_RSNAP_POINTS; pt++)
                rs[o++] = Ctx->RSnap.tx[pt];
            rs[o++] = bcm_rsnap_verdict(&Ctx->RSnap);
            KeReleaseSpinLock(&Ctx->PhaseLock, ri);
            if (rs[0]) {
                BcmWriteReceiptBinary(Device, L"RingSnap", rs, (ULONG)sizeof(rs));
                BcmWriteReceipt(Device, L"RingSnapScan", rs[0]);
                BcmWriteReceipt(Device, L"RingFrozenMask", rs[2]);
                BcmWriteReceipt(Device, L"RingSnapStale", Ctx->RSnap.stale);   /* 0.1.43.0 */
                BcmWriteReceipt(Device, L"RingSnapKeys", Ctx->RSnap.keys);     /* 0.1.45.0 */
                BcmWriteReceipt(Device, L"RingSnapVerdict", rs[o - 1]);
                BcmWriteReceipt(Device, L"RingSnapTxDuring", Ctx->RSnap.p[BCM_RS_AFTER].valid
                                    ? Ctx->RSnap.tx[BCM_RS_AFTER] - Ctx->RSnap.tx[BCM_RS_START] : 0xffffffffu);
            }
        }
        {
            /* 0.1.45.0: EvLast = up to 32 x {event code, ms} oldest first; EvLastTotal */
            uint32_t el[BCM_EVLOG_N][2];
            ULONG en = bcm_evlog_snapshot(&Ctx->EvLog, el);
            BcmWriteReceipt(Device, L"EvLastTotal", Ctx->EvLog.total);
            if (en)
                BcmWriteReceiptBinary(Device, L"EvLast", el, en * 2u * (ULONG)sizeof(ULONG));
        }
        BcmWriteReceipt(Device, L"LiveShTrapAddr", trap);
        if ((trap || Ctx->MbData.fwhalt) && !Ctx->TrapSeen) {
            Ctx->TrapSeen = 1;
            BcmConsoleTail(Device, Ctx, L"FwConsoleTrap");
        }
        {
            /* 0.1.57.0: the host trap buffer's first word (HostTrapBuf in effect only) */
            ULONG hw = 0;
            if (Ctx->HostTrapUsed == 1 && Ctx->CbVa) {
                KeMemoryBarrier();
                hw = *(volatile ULONG *)(Ctx->CbVa + Ctx->Mb.trap_off);
                if (hw && !Ctx->HostTrapDumped) {
                    Ctx->HostTrapDumped = 1;
                    BcmWriteReceipt(Device, L"HostTrapWordFirstMs", BcmTraceMs(Ctx));
                    BcmWriteReceiptBinary(Device, L"HostTrapBufDump", Ctx->CbVa + Ctx->Mb.trap_off, BCM_MB_TRAPBUF_LEN);
                }
                Ctx->HostTrapWordLast = hw;
                BcmWriteReceipt(Device, L"HostTrapWord", hw);
                BcmWriteReceipt(Device, L"HostTrapWordFlags", bcm_hosttrap_word_flags(hw));
            }
            if (bcm_fwhealth_tick(&Ctx->FwHealth, trap, Ctx->MbData.fwhalt, hw, Ctx->HostTrapUsed == 1 ? 1u : 0u,
                                  BcmTraceMs(Ctx)))
                BcmFwDeadEnter(Device, Ctx);      /* 0.1.55.0: after the console tail above */
            else if (InterlockedExchange(&Ctx->IoctlFaultPending, 0)) {
                /* 0.1.68.0: ioctl time-outs, same planner.  0.1.68.1 (architect, review F2):
                 * report-only by default - counted (IoctlFaultDue) and recorded; the fault is
                 * raised only with Parameters IoctlTimeoutFault 1, until R1 has measured the
                 * restart path it leads into */
                InterlockedIncrement(&Ctx->IoctlFaultDue);
                InterlockedExchange(&Ctx->IoctlFaultDueSource, (LONG)Ctx->IoctlFaultSource);
                if (BcmParamDword(WdfDeviceGetDriver(Device), L"IoctlTimeoutFault", 1) == 1 &&
                    bcm_fwhealth_fault(&Ctx->FwHealth, Ctx->IoctlFaultSource, BcmTraceMs(Ctx)))
                    BcmFwDeadEnter(Device, Ctx);
            }
        }
        BcmWriteReceipt(Device, L"FwDeadBells", (ULONG)InterlockedCompareExchange(&Ctx->FwDeadBells, 0, 0));
    }
    BcmWriteReceipt(Device, L"LiveMs", BcmTraceMs(Ctx));
    BcmWriteReceipt(Device, L"IoctlTimeouts", (ULONG)InterlockedCompareExchange(&Ctx->IoctlTimeouts, 0, 0));   /* 0.1.68.0 */
    BcmWriteReceipt(Device, L"IoctlTimeoutRun", Ctx->IoctlTimeoutRun);
    BcmWriteReceipt(Device, L"InjectedTimeouts", (ULONG)InterlockedCompareExchange(&Ctx->InjectedTimeouts, 0, 0));
    BcmWriteReceipt(Device, L"IoctlFaultDue", (ULONG)InterlockedCompareExchange(&Ctx->IoctlFaultDue, 0, 0));   /* 0.1.68.1 */
    BcmWriteReceipt(Device, L"IoctlFaultDueSource", (ULONG)InterlockedCompareExchange(&Ctx->IoctlFaultDueSource, 0, 0));
    BcmWriteReceipt(Device, L"LiveTxPosted", posted);
    BcmWriteReceipt(Device, L"LiveTxStatus", status);
    BcmWriteReceipt(Device, L"LiveRxCmplt", (ULONG)InterlockedCompareExchange(&Ctx->RxCmplt, 0, 0));
    BcmWriteReceipt(Device, L"LastTxStatusMs", (ULONG)InterlockedCompareExchange(&Ctx->LastTxStatusMs, 0, 0));
    BcmWriteReceipt(Device, L"LastRxMs", (ULONG)InterlockedCompareExchange(&Ctx->LastRxMs, 0, 0));
    BcmWriteReceipt(Device, L"LiveClaims", (ULONG)InterlockedCompareExchange(&Ctx->Claims, 0, 0));
    BcmWriteReceipt(Device, L"LiveIsrCount", (ULONG)InterlockedCompareExchange(&Ctx->IsrCount, 0, 0));
    BcmWriteReceipt(Device, L"LiveDpcCount", (ULONG)InterlockedCompareExchange(&Ctx->DpcCount, 0, 0));
    BcmWriteReceipt(Device, L"MbDataItems", Ctx->MbData.items);
    BcmWriteReceipt(Device, L"MbDsEnterReq", Ctx->MbData.ds_enter);
    BcmWriteReceipt(Device, L"MbDsExitNote", Ctx->MbData.ds_exit);
    BcmWriteReceipt(Device, L"MbD3Ack", Ctx->MbData.d3_ack);
    BcmWriteReceipt(Device, L"MbFwHalt", Ctx->MbData.fwhalt);
    BcmWriteReceipt(Device, L"MbOther", Ctx->MbData.other);
    BcmWriteReceipt(Device, L"MbZero", Ctx->MbData.zero);
    BcmWriteReceipt(Device, L"MbLast", Ctx->MbData.last);
    BcmWriteReceipt(Device, L"MbDsEnterFirstMs", Ctx->MbDsEnterFirstMs);
    BcmWriteReceipt(Device, L"MbDsEnterLastMs", Ctx->MbDsEnterLastMs);
    BcmWriteReceipt(Device, L"MbDsAckSent", (ULONG)InterlockedCompareExchange(&Ctx->MbDsAckSent, 0, 0));
    BcmWriteReceipt(Device, L"MbDsAckFail", (ULONG)InterlockedCompareExchange(&Ctx->MbDsAckFail, 0, 0));
    BcmWriteReceiptBinary(Device, L"TxStatusHist", (PVOID)Ctx->TxStatusHist, (ULONG)sizeof(Ctx->TxStatusHist));
    BcmWriteReceipt(Device, L"TxStatusLastNz", (ULONG)InterlockedCompareExchange(&Ctx->TxStatusLastNz, 0, 0));
    BcmWriteReceiptBinary(Device, L"CtrlTypeHist", (PVOID)Ctx->CtrlTypeHist, (ULONG)sizeof(Ctx->CtrlTypeHist));
    BcmWriteReceiptBinary(Device, L"EvTypeHist", (PVOID)Ctx->EvTypeHist, (ULONG)sizeof(Ctx->EvTypeHist));
    BcmWriteReceipt(Device, L"DataOtherTypes", (ULONG)InterlockedCompareExchange(&Ctx->DataOtherTypes, 0, 0));
    BcmWriteReceipt(Device, L"DataOtherTypeLast", (ULONG)InterlockedCompareExchange(&Ctx->DataOtherTypeLast, 0, 0));
    BcmWriteReceipt(Device, L"LiveTxBells", (ULONG)InterlockedCompareExchange(&Ctx->TxBells, 0, 0));
    /* 0.1.76.0: depth really used, and the RX pool's low water */
    BcmWriteReceipt(Device, L"TxInFlightMax", Ctx->TxInFlightMax);
    BcmWriteReceipt(Device, L"TxWaitAvgUs", Ctx->Txq.wait_avg_us);           /* both modes, for the comparison */
    BcmWriteReceipt(Device, L"TxWaitMaxUs", Ctx->Txq.wait_max_us);
    BcmWriteReceipt(Device, L"RxFreeMin", Ctx->RxFreeMin);
    BcmWriteReceipt(Device, L"RxPostedMin", Ctx->RxPostedMin);
    BcmWriteReceipt(Device, L"RxStarved", Ctx->RxStarved);
    BcmWriteReceipt(Device, L"ScanListLast", Ctx->ScanListLast);
    BcmWriteReceipt(Device, L"ScanCsN", Ctx->ScanCsN);
    BcmWriteReceipt(Device, L"StallEpisodes", Ctx->Stall.episodes);
    BcmWriteReceipt(Device, L"StallOutAtSnap", Ctx->Stall.out_at_snap);
    BcmWriteReceipt(Device, L"StallSnapAtMs", Ctx->StallSnap[0] ? Ctx->StallSnapAtMs : 0xffffffffu);
    return episode;
}

VOID BcmBusDeleteFlows(_In_ PBCM_BUS Ctx)
{
    USHORT f;
    for (f = 0; f < BCM_FLOW_MAX; f++) {
        KIRQL irql;
        BOOLEAN open;
        LONG fw = 0;
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        open = bcm_flow_is_open(&Ctx->Flows, f) ? TRUE : FALSE;
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
        if (open)
            (VOID)BcmFlowDelete(Ctx, f, &fw);
    }
    {
        /* 0.1.24.0: EAPOL frames still in a deleted flowring never get a TX_STATUS that
         * counts; brcmfmac finalises them at flowring delete (flowring.c:251) */
        KIRQL irql;
        KeAcquireSpinLock(&Ctx->FlowLock, &irql);
        bcm_eapol_reset(&Ctx->Eapol);
        RtlZeroMemory(Ctx->TxEapol, sizeof(Ctx->TxEapol));
        bcm_txq_forget(&Ctx->Txq);                /* 0.1.76.0: nor do they hold back the next ring */
        KeReleaseSpinLock(&Ctx->FlowLock, irql);
    }
}

#define BCM_ASSOC_INFO_MAX 512u   /* WL_ASSOC_INFO_MAX: the firmware's assoc_info is larger than {req_len, resp_len} */

NTSTATUS BcmBusAssocIes(_In_ PBCM_BUS Ctx, _Out_writes_bytes_(ReqCap) UCHAR *Req, _In_ ULONG ReqCap, _Out_ ULONG *ReqLen,
                        _Out_writes_bytes_(RespCap) UCHAR *Resp, _In_ ULONG RespCap, _Out_ ULONG *RespLen,
                        _Out_ ULONG *Step, _Out_ LONG *Fw)
{
    UCHAR ai[BCM_ASSOC_INFO_MAX];
    uint32_t rq = 0, rs = 0;
    ULONG rl = 0;
    *ReqLen = *RespLen = 0;
    *Step = 1;
    if (BcmGetVarBuf(Ctx, "assoc_info", ai, sizeof(ai), Fw, &rl) != STATUS_SUCCESS || *Fw || rl < 8 ||
        bcm_assoc_info_parse(ai, 8, ReqCap < RespCap ? ReqCap : RespCap, &rq, &rs) != 0)
        return STATUS_UNSUCCESSFUL;
    *Step = 2;
    if (rq && (BcmGetVarBuf(Ctx, "assoc_req_ies", Req, rq, Fw, &rl) != STATUS_SUCCESS || *Fw))
        return STATUS_UNSUCCESSFUL;
    *Step = 3;
    if (rs && (BcmGetVarBuf(Ctx, "assoc_resp_ies", Resp, rs, Fw, &rl) != STATUS_SUCCESS || *Fw))
        return STATUS_UNSUCCESSFUL;
    *Step = 0;
    *ReqLen = rq;
    *RespLen = rs;
    return STATUS_SUCCESS;
}

VOID BcmDataWriteReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    BcmWriteReceipt(Device, L"ConnectRuns", (ULONG)Ctx->ConnectRuns);
    BcmWriteReceipt(Device, L"ConnectRefused", (ULONG)Ctx->ConnectRefused);
    BcmWriteReceipt(Device, L"KeysSet", (ULONG)Ctx->KeysSet);
    BcmWriteReceipt(Device, L"KeysFailed", (ULONG)Ctx->KeysFailed);
    BcmWriteReceipt(Device, L"KeyFwLast", (ULONG)Ctx->KeyFwLast);
    BcmWriteReceipt(Device, L"KeyFwRefusedLast", (ULONG)Ctx->KeyFwRefusedLast);
    BcmWriteReceipt(Device, L"DisassocFwLast", (ULONG)Ctx->DisassocFwLast);
    BcmWriteReceipt(Device, L"EapolTxPosted", Ctx->Eapol.posted);
    BcmWriteReceipt(Device, L"EapolTxDone", Ctx->Eapol.done);
    BcmWriteReceipt(Device, L"EapolTxUnderflow", Ctx->Eapol.underflow);
    BcmWriteReceipt(Device, L"EapolDrainTimeouts", (ULONG)Ctx->EapolDrainTimeouts);
    BcmWriteReceipt(Device, L"EapolResets", Ctx->Eapol.resets);
    BcmWriteReceipt(Device, L"M4Holds", (ULONG)Ctx->M4Holds);
    BcmWriteReceipt(Device, L"M4HoldTimeouts", (ULONG)Ctx->M4HoldTimeouts);
    BcmWriteReceipt(Device, L"TxStatusNonZero", (ULONG)Ctx->TxStatusNonZero);
    BcmWriteReceipt(Device, L"TxNzInScan", (ULONG)InterlockedCompareExchange(&Ctx->TxNzInScan, 0, 0));   /* 0.1.69.1 */
    {
        /* 8 bytes per event {kind, class, aux, ms}: classes and codes only */
        bcm_ktrace_ent e[BCM_KTRACE_MAX];
        ULONG n, dropped;
        KIRQL irql;
        KeAcquireSpinLock(&Ctx->KTraceLock, &irql);
        n = Ctx->KTrace.n;
        dropped = Ctx->KTrace.dropped;
        RtlCopyMemory(e, Ctx->KTrace.e, sizeof(e));
        KeReleaseSpinLock(&Ctx->KTraceLock, irql);
        BcmWriteReceipt(Device, L"EapolTraceN", n);
        BcmWriteReceipt(Device, L"EapolTraceDropped", dropped);
        if (n)
            BcmWriteReceiptBinary(Device, L"EapolTrace", (PVOID)e, n * (ULONG)sizeof(e[0]));
    }
    /* counts only: no frame bytes, no addresses */
    BcmWriteReceipt(Device, L"CountryState", (ULONG)InterlockedCompareExchange(&Ctx->CountryState, 0, 0));
    BcmWriteReceipt(Device, L"TxCountryRefused", (ULONG)InterlockedCompareExchange(&Ctx->TxCountryRefused, 0, 0));
    BcmWriteReceipt(Device, L"ScanActiveRuns", (ULONG)InterlockedCompareExchange(&Ctx->ScanActiveRuns, 0, 0));
    BcmWriteReceipt(Device, L"ScanActiveRefused", (ULONG)InterlockedCompareExchange(&Ctx->ScanActiveRefused, 0, 0));
    BcmWriteReceipt(Device, L"DataRxPosted", Ctx->RxPost.posted);
    BcmWriteReceipt(Device, L"DataRxPostUnderflow", Ctx->RxPost.underflow);
    BcmWriteReceipt(Device, L"DataRxPoolFree", Ctx->RxFreeTop);
    BcmWriteReceipt(Device, L"DataRxIdsInUse", Ctx->RxIds.in_use);
    BcmWriteReceipt(Device, L"DataRxIdHighWater", Ctx->RxIds.high_water);
    BcmWriteReceipt(Device, L"DataRxCmplt", (ULONG)Ctx->RxCmplt);
    BcmWriteReceipt(Device, L"DataRxBadId", (ULONG)Ctx->RxBadId);
    BcmWriteReceipt(Device, L"DataRxBadLen", (ULONG)Ctx->RxBadLen);
    BcmWriteReceipt(Device, L"DataRxMonitor", (ULONG)Ctx->RxMonitor);
    BcmWriteReceipt(Device, L"DataRxDropped", (ULONG)Ctx->RxDropped);
    BcmWriteReceipt(Device, L"DataRxKept", (ULONG)Ctx->RxKept);
    BcmWriteReceipt(Device, L"DataRxPostFail", (ULONG)Ctx->RxPostFail);
    BcmWriteReceipt(Device, L"DataTxSlotsFree", Ctx->TxFreeTop);
    BcmWriteReceipt(Device, L"DataTxPosted", (ULONG)Ctx->TxPosted);
    BcmWriteReceipt(Device, L"DataTxStatus", (ULONG)Ctx->TxStatus);
    BcmWriteReceipt(Device, L"DataTxBadId", (ULONG)Ctx->TxBadId);
    BcmWriteReceipt(Device, L"DataTxOutOfWindow", (ULONG)Ctx->TxOutOfWindow);
    BcmWriteReceipt(Device, L"DataTxRingFull", (ULONG)Ctx->TxRingFull);
    BcmWriteReceipt(Device, L"DataFlowResp", (ULONG)Ctx->FlowResp);
    BcmWriteReceipt(Device, L"DataFlowBadResp", (ULONG)Ctx->FlowBadResp);
    BcmWriteReceipt(Device, L"DataFlowCreates", Ctx->Flows.creates);
    BcmWriteReceipt(Device, L"DataFlowCreateFail", Ctx->Flows.create_fail);
    BcmWriteReceipt(Device, L"DataFlowDeletes", Ctx->Flows.deletes);
    BcmWriteReceipt(Device, L"DataFlowDeleteFail", Ctx->Flows.delete_fail);
}

/* PASSIVE, probe stages 0x2000/0x4000 (WIFI-W4-NOTX-RUNSHEET.md): RX buffers posted from
 * the pool, then one flowring CREATE/DELETE pair.  Nothing here can transmit: no TX_POST
 * is written (BcmTxPost is not called by the bus or the probe), RX posts only lend host
 * memory for frames the dongle receives, and a flowring create only registers an empty
 * host ring; the interface is up and unassociated (no join/auth ioctl in the ladder). */
static VOID BcmNoTxCheck(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    static const UCHAR bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    LARGE_INTEGER delay;
    NTSTATUS st;
    st = BcmDataStart(Device, Ctx);
    BcmWriteReceipt(Device, L"NoTxDataStart", (ULONG)st);
    if (!NT_SUCCESS(st))
        return;
    delay.QuadPart = -500LL * 10000;     /* let RX completions (if any) arrive */
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    if (Ctx->StageMask & STAGE_FLOWRING) {
        USHORT flow = BCM_FLOW_INVALID;
        LONG fw = 0;
        st = BcmFlowCreate(Ctx, 0, 0, bcast, &flow, &fw);
        BcmWriteReceipt(Device, L"NoTxFlowCreateWait", (ULONG)st);
        BcmWriteReceipt(Device, L"NoTxFlowCreateFw", (ULONG)fw);
        BcmWriteReceipt(Device, L"NoTxFlowId", flow);
        BcmWriteReceipt(Device, L"NoTxFlowOpen", bcm_flow_is_open(&Ctx->Flows, flow) ? 1u : 0u);
        if (st == STATUS_SUCCESS && fw == 0) {
            st = BcmFlowDelete(Ctx, flow, &fw);
            BcmWriteReceipt(Device, L"NoTxFlowDeleteWait", (ULONG)st);
            BcmWriteReceipt(Device, L"NoTxFlowDeleteFw", (ULONG)fw);
            BcmWriteReceipt(Device, L"NoTxFlowStateAfter", Ctx->Flows.f[flow].state);
        }
    }
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    BcmDataWriteReceipts(Device, Ctx);
}

/* <= DISPATCH, 0.1.26.0: one H2D mailbox-data word as brcmf_msgbuf_h2d_mb_write (the
 * mb_via_ctl form of brcmf_pcie_send_mb_data): an H2D_MAILBOX_DATA item on the
 * control-submit ring under CtrlLock, then the bell.  FALSE when the ring is full. */
static BOOLEAN BcmPostMbData(_In_ PBCM_BUS Ctx, _In_ ULONG Data)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    BOOLEAN ok = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->CtrlLock, &irql);
    cs->r = BcmIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r < cs->max_item && bcm_mb_ring_space(cs)) {
        bcm_mb_encode_h2d_mb_data(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, Data);
        bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
        KeMemoryBarrier();
        BcmRingBell(Ctx, cs);
        ok = TRUE;
    }
    KeReleaseSpinLock(&Ctx->CtrlLock, irql);
    return ok;
}

/* DISPATCH_LEVEL: acknowledge MAILBOXINT, drain the control-complete ring, unmask. */
VOID
BcmEvtDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    PBCM_BUS ctx = BcmBusGetContext(WdfInterruptGetDevice(Interrupt));
    bcm_mb_ring *cc = &ctx->Mb.ring[BCM_RING_CTRL_COMPLETE];
    ULONG st, n, evMask = 0;
    UNREFERENCED_PARAMETER(AssociatedObject);
    if (!BcmBusHwOk(ctx) || !InterlockedCompareExchange(&ctx->RingsUp, 0, 0))
        return;                               /* 0.1.45.0 gate */
    InterlockedIncrement(&ctx->DpcCount);
    st = BcmPcie2Rd(ctx, ctx->MbIntReg);
    if (st == 0xffffffffu && BcmCheckGone(ctx, 2))
        return;                               /* 0.1.46.0: no drain, no unmask on a gone device */
    if (st && st != 0xffffffffu)
        BcmPcie2Wr(ctx, ctx->MbIntReg, st);
    cc->w = BcmIdxRd16(ctx, cc->w_idx_addr);
    if (cc->w >= cc->max_item)
        cc->w = cc->r; /* bus noise: ignore */
    for (n = bcm_mb_ring_avail(cc); n; n--) {
        bcm_mb_completion d;
        (VOID)bcm_mb_ring_check_phase(cc, ctx->CbVa + bcm_mb_ring_read_slot(cc));   /* 0.1.40.0 */
        bcm_mb_decode(ctx->CbVa + bcm_mb_ring_read_slot(cc), &d);
        InterlockedIncrement(&ctx->D2hItems);
        InterlockedIncrement(&ctx->CtrlTypeHist[d.msgtype < 31u ? d.msgtype : 31u]);   /* 0.1.27.0 */
        if (d.msgtype == BCM_MSG_IOCTL_CMPLT) {
            ctx->Ioctl = d;
            KeSetEvent(&ctx->IoctlDone, IO_NO_INCREMENT, FALSE);
        } else if (d.msgtype == BCM_MSG_FLOW_RING_CREATE_CMPLT || d.msgtype == BCM_MSG_FLOW_RING_DELETE_CMPLT) {
            BcmFlowCompletion(ctx, &d);
        } else if (d.msgtype == BCM_MSG_WL_EVENT) {
            if (d.request_id >= 0x100u && d.request_id < 0x100u + BCM_MB_POSTED_EVENT) {
                PUCHAR eb = ctx->CbVa + ctx->Mb.event_buf_off[d.request_id - 0x100u];
                BcmScanEvent(ctx, eb, d.event_len < BCM_MB_CTRL_BUF_LEN ? d.event_len : BCM_MB_CTRL_BUF_LEN);
                RtlZeroMemory(eb, BCM_MB_CTRL_BUF_LEN); /* no SSID/BSSID lingers in a re-posted buffer */
                evMask |= 1u << (d.request_id - 0x100u);
            }
            InterlockedIncrement(&ctx->WlEvents);
            InterlockedIncrement(&ctx->OtherItems);
        } else if (d.msgtype == BCM_MSG_D2H_MAILBOX_DATA) {
            /* 0.1.25.0: mailbox data via the control ring (USE_MAILBOX clear), counted by
             * class as brcmf_pcie_handle_mb_data tests it.  0.1.26.0: DEEP SLEEP REQ is
             * answered with H2D_HOST_DS_ACK, as brcmfmac does */
            if (bcm_mbdata_count(&ctx->MbData, d.mb_data)) {
                ULONG ms = BcmTraceMs(ctx);
                if (ctx->MbDsEnterFirstMs == 0xffffffffu)
                    ctx->MbDsEnterFirstMs = ms;
                ctx->MbDsEnterLastMs = ms;
                if (BcmPostMbData(ctx, BCM_H2D_HOST_DS_ACK))
                    InterlockedIncrement(&ctx->MbDsAckSent);
                else
                    InterlockedIncrement(&ctx->MbDsAckFail);
            }
            InterlockedIncrement(&ctx->OtherItems);
        } else {
            if (d.msgtype == BCM_MSG_RING_STATUS)
                BcmRingStatus(ctx, &d);                          /* 0.1.30.0 */
            InterlockedIncrement(&ctx->OtherItems);
        }
        bcm_mb_ring_consume_checked(cc, 1);          /* 0.1.40.0 */
    }
    BcmIdxWr16(ctx, cc->r_idx_addr, (USHORT)cc->r);
    if (InterlockedCompareExchange(&ctx->DataUp, 0, 0)) {
        /* W4 4b: the data completion rings (brcmf_msgbuf_process_*_complete) */
        BcmDataDrain(ctx, BCM_RING_RX_COMPLETE);
        BcmDataDrain(ctx, BCM_RING_TX_COMPLETE);
    }
    BcmPhasePoll(ctx);                        /* 0.1.30.0 M1: first r move after the scan */
    if (evMask) {
        /* rev 5 change B: event buffers go back at once, scan or no scan, as brcmfmac's
         * completion path does; what does not fit waits for the next passive re-post */
        ULONG got = BcmPostBuffers(ctx, 0, evMask), k;
        for (k = 0; k < BCM_MB_POSTED_EVENT; k++)
            if (got & (1u << k))
                InterlockedIncrement(&ctx->EvRepostDpc);
        if (evMask & ~got)
            InterlockedOr(&ctx->EventRepost, (LONG)(evMask & ~got));
    }
    BcmPcie2Wr(ctx, ctx->MbMaskReg, ctx->MbIntBits);
}

/* REG_SZ receipt from device-written ASCII (printable bytes only, bounded). */
VOID BcmWriteReceiptText(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) const UCHAR *SrcRaw,
                                  _In_ ULONG Len)
{
    const UCHAR *Src;
    WDFKEY key = NULL;
    UNICODE_STRING name, value;
    PWCHAR wide;
    PUCHAR red;
    ULONG i;
    if (Len > PROBE_TEXT_MAX)
        Len = PROBE_TEXT_MAX;
    red = BcmRedactedCopy(Device, SrcRaw, Len);
    if (!red)
        return;
    Src = red;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        ExFreePoolWithTag(red, BCM_TAG);
        return;
    }
    wide = (PWCHAR)ExAllocatePool2(POOL_FLAG_PAGED, (PROBE_TEXT_MAX + 1) * sizeof(WCHAR), BCM_TAG);
    if (wide) {
        for (i = 0; i < Len && Src[i]; i++)
            wide[i] = (Src[i] >= 0x20 && Src[i] < 0x7f) ? (WCHAR)Src[i] : (Src[i] == '\n' ? L'|' : L'.');
        wide[i] = L'\0';
        RtlInitUnicodeString(&name, Name);
        RtlInitUnicodeString(&value, wide);
        (VOID)WdfRegistryAssignUnicodeString(key, &name, &value);
        ExFreePoolWithTag(wide, BCM_TAG);
    }
    WdfRegistryClose(key);
    ExFreePoolWithTag(red, BCM_TAG);
}

static VOID BcmRingBell(_In_ PBCM_BUS Ctx, _In_ bcm_mb_ring *Ring)
{
    if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0)) {
        InterlockedIncrement(&Ctx->FwDeadBells);   /* 0.1.56.0: no doorbell to a trapped firmware */
        return;
    }
    BcmIdxWr16(Ctx, Ring->w_idx_addr, (USHORT)Ring->w);
    BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);
}

/* Firmware console ring tail (TCM text ring), redacted by the text receipt writer. */
static VOID BcmConsoleTail(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ PCWSTR Name)
{
    ULONG con = BcmTcmRd32(Ctx, Ctx->SharedAddr + BCM_SH_CONSOLE_ADDR), buf, size, widx, take, i;
    UCHAR *txt;
    if (!con || (SIZE_T)con + 20 > Ctx->TcmLength)
        return;
    buf = BcmTcmRd32(Ctx, con + 8);
    size = BcmTcmRd32(Ctx, con + 12);
    widx = BcmTcmRd32(Ctx, con + 16);
    if (!size || size > 0x10000 || widx >= size || (SIZE_T)buf + size > Ctx->TcmLength)
        return;
    txt = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, PROBE_TEXT_MAX, BCM_TAG);
    if (!txt)
        return;
    take = size < PROBE_TEXT_MAX - 1 ? size : PROBE_TEXT_MAX - 1;
    for (i = 0; i < take; i++)
        txt[i] = READ_REGISTER_UCHAR((volatile UCHAR *)((PUCHAR)Ctx->Tcm + buf + (widx + size - take + i) % size));
    txt[take] = 0;
    BcmWriteReceiptText(Device, Name, txt, take);
    ExFreePoolWithTag(txt, BCM_TAG);
}

static BOOLEAN BcmParamUlong(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _Out_ ULONG *Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status;
    *Value = 0;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    RtlInitUnicodeString(&name, Name);
    status = WdfRegistryQueryULong(key, &name, Value);
    WdfRegistryClose(key);
    return NT_SUCCESS(status);
}

/* PASSIVE: (re-)post ioctl-response buffers (bit n = pktid n + 1) and event buffers
 * (bit n = pktid 0x100 + n) on the control submit ring, one bell for all. */
ULONG BcmPostBuffers(_In_ PBCM_BUS Ctx, _In_ ULONG IoctlMask, _In_ ULONG EventMask)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    ULONG i, posted = 0, evPosted = 0;
    KIRQL irql;
    if (!IoctlMask && !EventMask)
        return 0;
    KeAcquireSpinLock(&Ctx->CtrlLock, &irql);
    cs->r = BcmIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item) {
        KeReleaseSpinLock(&Ctx->CtrlLock, irql);
        return 0;
    }
    for (i = 0; i < BCM_MB_POSTED_IOCTL + BCM_MB_POSTED_EVENT && bcm_mb_ring_space(cs); i++) {
        BOOLEAN ev = i >= BCM_MB_POSTED_IOCTL;
        ULONG k = ev ? i - BCM_MB_POSTED_IOCTL : i;
        if (!((ev ? EventMask : IoctlMask) & (1u << k)))
            continue;
        bcm_mb_encode_buf_post(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, ev,
                               ev ? 0x100u + k : 1u + k,
                               Ctx->CbLa + (ev ? Ctx->Mb.event_buf_off[k] : Ctx->Mb.ioctl_buf_off[k]),
                               (uint16_t)BCM_MB_CTRL_BUF_LEN);
        bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
        posted++;
        if (ev)
            evPosted |= 1u << k;
    }
    if (posted) {
        KeMemoryBarrier();
        BcmRingBell(Ctx, cs);
    }
    KeReleaseSpinLock(&Ctx->CtrlLock, irql);
    return evPosted;
}

/* PASSIVE: event buffers the DPC could not re-post (ring full); counted as passive re-posts */
static VOID BcmRepostDeferred(_In_ PBCM_BUS Ctx, _In_ ULONG IoctlMask)
{
    ULONG want = (ULONG)InterlockedExchange(&Ctx->EventRepost, 0);
    ULONG got = BcmPostBuffers(Ctx, IoctlMask, want);
    ULONG left = want & ~got, k;
    for (k = 0; k < BCM_MB_POSTED_EVENT; k++)
        if (got & (1u << k))
            InterlockedIncrement(&Ctx->EvRepostPassive);
    if (left)
        InterlockedOr(&Ctx->EventRepost, (LONG)left);
}

/* PASSIVE: one ioctl as brcmf_msgbuf_tx_ioctl + query_dcmd (input = output length = Len,
 * input capped at the request buffer), then the consumed response buffer and any consumed
 * event buffers are re-posted.  Returns STATUS_SUCCESS only for a completion with the
 * matching transaction id; *FwStatus is the dongle's status (0 = OK). */
/* 0.1.68.0 (WIFI-RESET-CONTRACT): ioctl time-outs as a fault source.  BCM_IOCTL_FAULT_RUN
 * in a row raise the fault once; the live tick enters it (BcmFwDeadEnter), so it goes through
 * the same planner and budget as a trap.  Ioctls are serialized on the worker. */
static VOID BcmIoctlOutcome(_In_ PBCM_BUS Ctx, _In_ BOOLEAN TimedOut, _In_ BOOLEAN Injected)
{
    if (TimedOut)
        InterlockedIncrement(&Ctx->IoctlTimeouts);
    if (bcm_ioctl_timeout_step(&Ctx->IoctlTimeoutRun, TimedOut ? 1u : 0u)) {
        Ctx->IoctlFaultSource = BCM_FWH_IOCTL | (Injected ? BCM_FWH_INJECT : 0u);
        InterlockedExchange(&Ctx->IoctlFaultPending, 1);
    }
}

VOID BcmBusInjectIoctlTimeouts(_In_ PBCM_BUS Ctx, _In_ ULONG N)
{
    InterlockedExchange(&Ctx->InjectIoctl, (LONG)(N > 10u ? 10u : N));
}

NTSTATUS BcmIoctl(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _In_reads_bytes_(Len) const UCHAR *Buf,
                           _In_ ULONG Len, _Out_writes_bytes_opt_(OutCap) UCHAR *Out, _In_ ULONG OutCap,
                           _Out_ LONG *FwStatus, _Out_ ULONG *RespLen)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    PUCHAR req = Ctx->CbVa + Ctx->Mb.ioctl_req_off;
    ULONG inLen = Len < BCM_MB_IOCTL_REQ_LEN ? Len : BCM_MB_IOCTL_REQ_LEN, id, len;
    USHORT trans;
    LARGE_INTEGER timeout;
    NTSTATUS status;
    KIRQL irql;
    *FwStatus = 0;
    *RespLen = 0;
    if (Len > 0xffffu)
        return STATUS_INVALID_PARAMETER;
    if (!BcmBusHwOk(Ctx))
        return STATUS_DEVICE_NOT_READY;      /* 0.1.45.0 gate */
    if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0))
        return STATUS_DEVICE_NOT_READY;      /* 0.1.55.0: a trapped firmware answers nothing */
    if (InterlockedCompareExchange(&Ctx->InjectIoctl, 0, 0) > 0 && InterlockedDecrement(&Ctx->InjectIoctl) >= 0) {
        /* 0.1.68.0 (bench): an injected time-out - nothing is posted, the fault path is real */
        InterlockedIncrement(&Ctx->InjectedTimeouts);
        BcmIoctlOutcome(Ctx, TRUE, TRUE);
        return STATUS_IO_TIMEOUT;
    }
    trans = (USHORT)(++Ctx->TransId & 0xffffu);
    RtlZeroMemory(req, BCM_MB_IOCTL_REQ_LEN);
    RtlCopyMemory(req, Buf, inLen);
    KeClearEvent(&Ctx->IoctlDone);
    KeAcquireSpinLock(&Ctx->CtrlLock, &irql);  /* rev 5: the DPC re-posts on this ring too */
    cs->r = BcmIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item || bcm_mb_ring_space(cs) < 1) {
        KeReleaseSpinLock(&Ctx->CtrlLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    bcm_mb_encode_ioctl(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, Cmd, trans,
                        (uint16_t)inLen, (uint16_t)Len, Ctx->CbLa + Ctx->Mb.ioctl_req_off);
    bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
    KeMemoryBarrier();
    BcmRingBell(Ctx, cs);
    KeReleaseSpinLock(&Ctx->CtrlLock, irql);
    timeout.QuadPart = -2000LL * 10000;
    status = KeWaitForSingleObject(&Ctx->IoctlDone, Executive, KernelMode, FALSE, &timeout);
    if (InterlockedCompareExchange(&Ctx->DevGone, 0, 0))
        return STATUS_DEVICE_REMOVED;        /* 0.1.46.0: released by BcmCheckGone */
    if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0))
        return STATUS_DEVICE_NOT_READY;      /* 0.1.55.0: released by BcmFwDeadEnter */
    if (status != STATUS_SUCCESS) {
        /* 0.1.46.0: a timeout on a device that answers all-ones is "gone", not a slow ioctl */
        if (BcmCheckGone(Ctx, 3))
            return STATUS_DEVICE_REMOVED;
        BcmIoctlOutcome(Ctx, TRUE, FALSE);       /* 0.1.68.0 */
        return STATUS_IO_TIMEOUT;
    }
    BcmIoctlOutcome(Ctx, FALSE, FALSE);          /* 0.1.68.0: an answer resets the run */
    id = Ctx->Ioctl.request_id;
    len = Ctx->Ioctl.resp_len;
    *FwStatus = Ctx->Ioctl.status;
    *RespLen = len;
    if (id >= 1 && id <= BCM_MB_POSTED_IOCTL) {
        if (Out && OutCap) {
            ULONG take = len < OutCap ? len : OutCap;
            if (take > BCM_MB_CTRL_BUF_LEN)
                take = BCM_MB_CTRL_BUF_LEN;
            RtlCopyMemory(Out, Ctx->CbVa + Ctx->Mb.ioctl_buf_off[id - 1], take);
        }
        BcmRepostDeferred(Ctx, 1u << (id - 1));
    }
    return Ctx->Ioctl.trans_id == trans ? STATUS_SUCCESS : STATUS_REQUEST_ABORTED;
}

/* Receipts <Name>Wait (NTSTATUS) and <Name>Fw (dongle status). */
static VOID BcmStepReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR WaitName, _In_ PCWSTR FwName,
                             _In_ NTSTATUS Wait, _In_ LONG Fw)
{
    BcmWriteReceipt(Device, WaitName, (ULONG)Wait);
    BcmWriteReceipt(Device, FwName, (ULONG)Fw);
}

/* brcmf_c_download_blob: 1400-byte chunks; on a failure read <statvar>. */
static VOID BcmBlob(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ UCHAR *Io, _In_ ULONG IoCap,
                      _In_reads_bytes_(Len) const UCHAR *Data, _In_ ULONG Len, _In_ const char *LoadVar,
                      _In_ const char *StatVar, _In_ PCWSTR ChunksName, _In_ PCWSTR FwName,
                      _In_ PCWSTR StatusName)
{
    ULONG off = 0, chunks = 0, rl = 0;
    uint32_t clen = 0;
    LONG fw = 0;
    USHORT flag = 0;
    NTSTATUS st = STATUS_SUCCESS;
    while (off < Len && bcm_dload_next(Len, off, &flag, &clen) == 0) {
        SIZE_T n = bcm_dload_build(Io, IoCap, LoadVar, flag, Data + off, clen);
        if (!n) {
            st = STATUS_BUFFER_OVERFLOW;
            break;
        }
        st = BcmIoctl(Ctx, BCM_C_SET_VAR, Io, (ULONG)n, NULL, 0, &fw, &rl);
        chunks++;
        if (st != STATUS_SUCCESS || fw != 0)
            break;
        off += clen;
    }
    BcmWriteReceipt(Device, ChunksName, chunks);
    BcmWriteReceipt(Device, FwName, st == STATUS_SUCCESS ? (ULONG)fw : (ULONG)st);
    if (st != STATUS_SUCCESS || fw != 0) {
        UCHAR v[4] = {0, 0, 0, 0};
        LONG fw2 = 0;
        SIZE_T n = bcm_iovar_build(Io, IoCap, StatVar, v, sizeof(v));
        if (n && BcmIoctl(Ctx, BCM_C_GET_VAR, Io, (ULONG)n, v, sizeof(v), &fw2, &rl) == STATUS_SUCCESS && fw2 == 0)
            BcmWriteReceipt(Device, StatusName, (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24));
    }
}

static VOID BcmFileBlob(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ UCHAR *Io, _In_ ULONG IoCap,
                          _In_ PCWSTR Param, _In_ const char *LoadVar, _In_ const char *StatVar,
                          _In_ PCWSTR LenName, _In_ PCWSTR ChunksName, _In_ PCWSTR FwName, _In_ PCWSTR StatusName)
{
    WDFSTRING path = NULL;
    UNICODE_STRING us;
    UCHAR *data = NULL;
    ULONG len = 0;
    if (!NT_SUCCESS(BcmParamPath(WdfDeviceGetDriver(Device), Param, &path))) {
        BcmWriteReceipt(Device, LenName, 0);
        return;
    }
    WdfStringGetUnicodeString(path, &us);
    if (NT_SUCCESS(BcmReadFile(&us, &data, &len)) && data && len) {
        BcmWriteReceipt(Device, LenName, len);
        BcmBlob(Device, Ctx, Io, IoCap, data, len, LoadVar, StatVar, ChunksName, FwName, StatusName);
    } else {
        BcmWriteReceipt(Device, LenName, 0xffffffffu); /* configured but unreadable */
    }
    if (data)
        ExFreePoolWithTag(data, BCM_TAG);
    WdfObjectDelete(path);
}

/* R5: brcmf_c_preinit_dcmds after the proven "ver" (see the rev 16 note). */
BOOLEAN BcmBusCountryApplied(_In_ PBCM_BUS Ctx)
{
    return InterlockedCompareExchange(&Ctx->CountryState, 0, 0) == (LONG)BCM_CC_APPLIED;
}

/* W3: the firmware's own channel list (brcmf_construct_chaninfo): GET "chanspecs" (1536-byte
 * reply, BRCMF_DCMD_MEDLEN), then GET "per_chan_info" for each distinct 20 MHz chanspec.
 * Read-only.  Receipts Chan<Before|After>*: counts per band, passive/radar counts, the
 * regulatory markers (2.4 GHz 12/13 and 14, 5 GHz DFS 52..144, U-NII-3 149..165, 144) and
 * the two-byte-per-channel list (bcm_chan_receipt).  Channel numbers are not private. */
#define BCM_CHANSPECS_LEN 1536u
typedef struct BCM_CENSUS_WORK {
    UCHAR io[16 + BCM_CHANSPECS_LEN];
    UCHAR reply[BCM_CHANSPECS_LEN];
    UINT16 cs[BCM_CHAN_MAX];
    UINT32 flags[BCM_CHAN_MAX];
    UCHAR known[BCM_CHAN_MAX];
    UCHAR rcp[2 * BCM_CHAN_MAX];
} BCM_CENSUS_WORK;

static VOID BcmChanCensus(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG After)
{
    static const PCWSTR nm[2][16] = {
        {L"ChanBeforeWait", L"ChanBeforeFw", L"ChanBeforeTotal", L"ChanBefore2g", L"ChanBefore5g",
         L"ChanBefore6g", L"ChanBeforePassive2g", L"ChanBeforePassive5g", L"ChanBeforeRadar5g",
         L"ChanBeforeFlagsKnown", L"ChanBeforeCh12_13", L"ChanBeforeCh14", L"ChanBeforeDfs5",
         L"ChanBeforeUnii3", L"ChanBeforeCh144", L"ChanBeforeList"},
        {L"ChanAfterWait", L"ChanAfterFw", L"ChanAfterTotal", L"ChanAfter2g", L"ChanAfter5g",
         L"ChanAfter6g", L"ChanAfterPassive2g", L"ChanAfterPassive5g", L"ChanAfterRadar5g",
         L"ChanAfterFlagsKnown", L"ChanAfterCh12_13", L"ChanAfterCh14", L"ChanAfterDfs5",
         L"ChanAfterUnii3", L"ChanAfterCh144", L"ChanAfterList"}};
    const PCWSTR *k = nm[After ? 1 : 0];
    BCM_CENSUS_WORK *w = (BCM_CENSUS_WORK *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(BCM_CENSUS_WORK), BCM_TAG);
    bcm_chan_census c;
    LONG fw = 0;
    ULONG rl = 0, total = 0;
    NTSTATUS st;
    SIZE_T n, i, len;
    if (!w)
        return;
    /* "chanspecs\0" + 1536 zero bytes (chanspec 0, country "": the current country) */
    len = bcm_iovar_build(w->io, sizeof(w->io), "chanspecs", w->reply, BCM_CHANSPECS_LEN);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, w->io, (ULONG)len, w->reply, BCM_CHANSPECS_LEN, &fw, &rl);
    BcmStepReceipt(Device, k[0], k[1], st, fw);
    if (st != STATUS_SUCCESS || fw != 0) {
        ExFreePoolWithTag(w, BCM_TAG);
        return;
    }
    n = bcm_chanspecs_20(w->reply, rl < BCM_CHANSPECS_LEN ? rl : BCM_CHANSPECS_LEN, w->cs, BCM_CHAN_MAX, (uint32_t *)&total);
    for (i = 0; i < n; i++) {
        UCHAR q[16 + 4], a[4];
        UINT32 arg = w->cs[i];
        SIZE_T ql = bcm_iovar_build(q, sizeof(q), "per_chan_info", &arg, 4);
        LONG pfw = 0;
        ULONG prl = 0;
        RtlZeroMemory(a, sizeof(a));
        st = BcmIoctl(Ctx, BCM_C_GET_VAR, q, (ULONG)ql, a, 4, &pfw, &prl);
        w->known[i] = (UCHAR)((st == STATUS_SUCCESS && pfw == 0 && prl >= 4) ? 1 : 0);
        w->flags[i] = (UINT32)a[0] | ((UINT32)a[1] << 8) | ((UINT32)a[2] << 16) | ((UINT32)a[3] << 24);
    }
    bcm_chan_census_build(w->cs, w->flags, w->known, n, &c);
    if (After) {
        /* 0.1.28.0: the firmware's 20 MHz chanspecs under the current country become the
         * escan channel list (cfg80211 always passes its enabled channels to brcmfmac) */
        RtlCopyMemory(Ctx->ScanCs, w->cs, n * sizeof(w->cs[0]));
        Ctx->ScanCsN = (ULONG)n;
    }
    BcmWriteReceipt(Device, k[2], total);
    BcmWriteReceipt(Device, k[3], c.n[BCM_RB_2G]);
    BcmWriteReceipt(Device, k[4], c.n[BCM_RB_5G]);
    BcmWriteReceipt(Device, k[5], c.n[BCM_RB_6G]);
    BcmWriteReceipt(Device, k[6], c.passive[BCM_RB_2G]);
    BcmWriteReceipt(Device, k[7], c.passive[BCM_RB_5G]);
    BcmWriteReceipt(Device, k[8], c.radar[BCM_RB_5G]);
    BcmWriteReceipt(Device, k[9], c.flags_known);
    BcmWriteReceipt(Device, k[10], c.ch12_13);
    BcmWriteReceipt(Device, k[11], c.ch14);
    BcmWriteReceipt(Device, k[12], c.dfs5);
    BcmWriteReceipt(Device, k[13], c.unii3);
    BcmWriteReceipt(Device, k[14], c.ch144);
    len = bcm_chan_receipt(w->cs, w->flags, w->known, n, w->rcp, sizeof(w->rcp));
    if (len)
        BcmWriteReceiptBinary(Device, k[15], w->rcp, (ULONG)len);
    ExFreePoolWithTag(w, BCM_TAG);
}

/* W3 / 0.1.72.0: SET `country` {ISO, 0, ISO}, GET it back, the verdict, then the census of
 * what the firmware holds now.  Returns the BCM_CC_* verdict; *SetOk = the firmware took the
 * SET (a refused SET leaves the firmware as it was).  PASSIVE, serialised with every ioctl. */
static ULONG BcmCountrySetVerify(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_(2) const char *iso,
                                 _Out_ int *SetOk)
{
    UCHAR io[32], out[12], pay[12];
    LONG fw = 0;
    ULONG rl = 0, state;
    NTSTATUS st;
    SIZE_T n;
    int getOk = 0;
    bcm_country c;
    RtlZeroMemory(&c, sizeof(c));
    n = bcm_iovar_build(io, sizeof(io), "country", pay, bcm_country_build(pay, sizeof(pay), iso));
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"CountrySetWait", L"CountrySetFw", st, fw);
    *SetOk = (st == STATUS_SUCCESS && fw == 0);
    RtlZeroMemory(pay, sizeof(pay));
    RtlZeroMemory(out, sizeof(out));
    n = bcm_iovar_build(io, sizeof(io), "country", pay, sizeof(pay));
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, sizeof(out), &fw, &rl);
    BcmStepReceipt(Device, L"CountryGetWait", L"CountryGetFw", st, fw);
    getOk = (st == STATUS_SUCCESS && fw == 0 && rl >= sizeof(out) && bcm_country_parse(out, sizeof(out), &c) == 0);
    if (getOk) {
        BcmWriteReceiptText(Device, L"CountryReadbackAbbrev", (const UCHAR *)c.abbrev, 4);
        BcmWriteReceiptText(Device, L"CountryReadbackCcode", (const UCHAR *)c.ccode, 4);
        BcmWriteReceipt(Device, L"CountryReadbackRev", (ULONG)c.rev);
    }
    state = bcm_country_verdict(iso, *SetOk, getOk, &c);
    BcmChanCensus(Device, Ctx, 1);   /* what the firmware holds now, applied or not */
    return state;
}

/* W3 country step (STAGE_COUNTRY, after the CLM upload, at every power-up).  The property
 * CountryCode lives in the device's driver (software) key, where NDIS advanced keywords are
 * stored.  0.1.72.0 (WIFI-AUTO-COUNTRY): bcm_cc_mode_parse - two letters = the user's code,
 * applied here as before; "AUTO" (INF default), the old "0" and "" = automatic (802.11d,
 * derived later by BcmBusCountryScanEnd / BcmBusCountryAtConnect); "OFF" = passive only;
 * anything else = bad config (passive only).  The policy state is re-initialised at every
 * power-up, so an automatic code is forgotten (the machine may have moved).  Receipts:
 * CountryConfig (BCM_CC_*), CountryMode, CountryConfigured, CountrySet*, CountryGet*,
 * CountryReadback*, CountryState (the gate), CountryApplied, CountrySource. */
static VOID BcmCountryStep(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    WCHAR val[8];
    ULONG len = 0, type = 0, cfg, state, mode = BCM_CCM_AUTO;
    char iso[2] = {0, 0};
    NTSTATUS qs = STATUS_OBJECT_NAME_NOT_FOUND;
    int setOk = 0;
    KIRQL irql;
    RtlZeroMemory(val, sizeof(val));
    InterlockedExchange(&Ctx->CountryState, (LONG)BCM_CC_NOT_SET);
    Ctx->CountryIso[0] = Ctx->CountryIso[1] = 0;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DRIVER, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, L"CountryCode");
        qs = WdfRegistryQueryValue(key, &name, sizeof(val) - sizeof(WCHAR), val, &len, &type);
        WdfRegistryClose(key);
    }
    if (NT_SUCCESS(qs) && type == REG_SZ)
        mode = bcm_cc_mode_parse((const uint16_t *)val, len / sizeof(WCHAR), iso);
    else if (NT_SUCCESS(qs) || qs == STATUS_BUFFER_OVERFLOW)
        mode = BCM_CCM_BAD;   /* wrong type or too long: never "automatic" by accident */
    cfg = mode == BCM_CCM_USER ? BCM_CC_APPLIED : mode == BCM_CCM_BAD ? BCM_CC_BAD_CONFIG : BCM_CC_NOT_SET;
    BcmWriteReceipt(Device, L"CountryConfig", cfg);
    BcmWriteReceipt(Device, L"CountryMode", mode);
    if (cfg == BCM_CC_APPLIED)
        BcmWriteReceiptText(Device, L"CountryConfigured", (const UCHAR *)iso, 2);
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    bcm_cc_auto_init(&Ctx->CcAuto, mode, iso);
    bcm_cc_votes_reset(&Ctx->CcVotes);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
    BcmChanCensus(Device, Ctx, 0);
    if (cfg == BCM_CC_APPLIED)
        state = BcmCountrySetVerify(Device, Ctx, iso, &setOk);
    else
        state = cfg;
    if (state == BCM_CC_APPLIED) {
        Ctx->CountryIso[0] = iso[0];
        Ctx->CountryIso[1] = iso[1];
        BcmWriteReceiptText(Device, L"CountryApplied", (const UCHAR *)iso, 2);
    }
    BcmWriteReceipt(Device, L"CountrySource", state == BCM_CC_APPLIED ? BCM_CCS_USER : BCM_CCS_NONE);
    KeMemoryBarrier();
    InterlockedExchange(&Ctx->CountryState, (LONG)state);
    BcmWriteReceipt(Device, L"CountryState", state);
}

/* 0.1.72.0, PASSIVE (worker): apply an automatically derived code (WIFI-AUTO-COUNTRY rules 3-6).
 * Applied and read back: the gate opens (or follows the new code).  A refused SET leaves the
 * firmware - and the gate - as they were; a SET that took but did not read back closes the gate,
 * since the firmware then holds a code we did not confirm.  Either failure is never retried in
 * this power cycle (bcm_cc_applied keeps it in the rejected list). */
static VOID BcmBusCountryApply(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_(2) const char *Iso,
                               _In_ ULONG Source)
{
    int setOk = 0, ok;
    ULONG state;
    KIRQL irql;
    state = BcmCountrySetVerify(Device, Ctx, Iso, &setOk);
    ok = state == BCM_CC_APPLIED;
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    bcm_cc_applied(&Ctx->CcAuto, Iso, Source, ok);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
    if (ok) {
        Ctx->CountryIso[0] = Iso[0];
        Ctx->CountryIso[1] = Iso[1];
        KeMemoryBarrier();
        InterlockedExchange(&Ctx->CountryState, (LONG)BCM_CC_APPLIED);
        InterlockedIncrement(&Ctx->CcAutoApplies);
        BcmWriteReceiptText(Device, L"CountryApplied", (const UCHAR *)Iso, 2);
        BcmWriteReceiptText(Device, L"CountryDerived", (const UCHAR *)Iso, 2);
        BcmWriteReceipt(Device, L"CountrySource", Source);
    } else if (setOk) {
        Ctx->CountryIso[0] = Ctx->CountryIso[1] = 0;
        InterlockedExchange(&Ctx->CountryState, (LONG)state);
        InterlockedIncrement(&Ctx->CcAutoRejects);
        BcmWriteReceiptText(Device, L"CountryRejected", (const UCHAR *)Iso, 2);
        BcmWriteReceipt(Device, L"CountrySource", BCM_CCS_NONE);
    } else {
        InterlockedIncrement(&Ctx->CcAutoRejects);
        BcmWriteReceiptText(Device, L"CountryRejected", (const UCHAR *)Iso, 2);
    }
    BcmWriteReceipt(Device, L"CountryAutoApplies", (ULONG)Ctx->CcAutoApplies);
    BcmWriteReceipt(Device, L"CountryAutoRejects", (ULONG)Ctx->CcAutoRejects);
    BcmWriteReceipt(Device, L"CountryState", (ULONG)InterlockedCompareExchange(&Ctx->CountryState, 0, 0));
}

/* 0.1.72.0, DISPATCH (escan result DPC): one vote per BSSID from its Country element.  The
 * BSSID stays in non-paged memory for this scan only and never reaches a receipt. */
VOID BcmBusCountryVote(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Bssid, _In_reads_bytes_(IesLen) const UCHAR *Ies,
                       _In_ ULONG IesLen)
{
    char cc[2] = {0, 0};
    int r = bcm_cc_ie_country(Ies, IesLen, cc);
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    if (Ctx->CcAuto.mode == BCM_CCM_AUTO)
        (VOID)bcm_cc_votes_add(&Ctx->CcVotes, Bssid, r, cc);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
}

/* 0.1.72.0: votes are per scan */
VOID BcmBusCountryScanStart(_In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    bcm_cc_votes_reset(&Ctx->CcVotes);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
}

/* 0.1.72.0, PASSIVE (worker, after the escan and the flush): consensus of this scan's votes
 * and the policy decision; receipts are codes and counts only. */
VOID BcmBusCountryScanEnd(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ BOOLEAN Associated)
{
    char cc[2] = {0, 0}, out[2] = {0, 0};
    UCHAR rec[BCM_CC_VOTE_CC_MAX * 4];
    ULONG cons, act, i, ncc, nbss, malformed, world, none, streak, mode;
    uint32_t top = 0, others = 0;
    KIRQL irql;
    RtlZeroMemory(rec, sizeof(rec));
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    mode = Ctx->CcAuto.mode;
    cons = bcm_cc_consensus(&Ctx->CcVotes, cc, &top, &others);
    ncc = Ctx->CcVotes.ncc;
    for (i = 0; i < ncc; i++) {
        rec[4 * i] = (UCHAR)Ctx->CcVotes.cc[i][0];
        rec[4 * i + 1] = (UCHAR)Ctx->CcVotes.cc[i][1];
        rec[4 * i + 2] = (UCHAR)(Ctx->CcVotes.count[i] & 0xffu);
        rec[4 * i + 3] = (UCHAR)((Ctx->CcVotes.count[i] >> 8) & 0xffu);
    }
    nbss = Ctx->CcVotes.nbss;
    malformed = Ctx->CcVotes.malformed;
    world = Ctx->CcVotes.world;
    none = Ctx->CcVotes.none;
    act = bcm_cc_after_scan(&Ctx->CcAuto, cons, cc, Associated ? 1 : 0, out);
    streak = Ctx->CcAuto.streak;
    KeReleaseSpinLock(&Ctx->CcLock, irql);
    if (mode != BCM_CCM_AUTO)
        return;
    BcmWriteReceipt(Device, L"CountryConsensus", cons);
    BcmWriteReceipt(Device, L"CountryVoteBss", nbss);
    BcmWriteReceipt(Device, L"CountryVoteMalformed", malformed);
    BcmWriteReceipt(Device, L"CountryVoteWorld", world);
    BcmWriteReceipt(Device, L"CountryVoteNone", none);
    BcmWriteReceipt(Device, L"CountryStreak", streak);
    if (ncc)   /* {cc[2], le16 count} per code */
        BcmWriteReceiptBinary(Device, L"CountryVotes", rec, ncc * 4u);
    if (act == BCM_CCA_APPLY)
        BcmBusCountryApply(Device, Ctx, out, BCM_CCS_D11);
}

/* 0.1.72.0, PASSIVE (worker, before a join while the gate is closed): the Country element of
 * the BSS Windows asks to join (cfg80211 sme.c: the connected AP's country hint).  TRUE when a
 * code was applied now. */
BOOLEAN BcmBusCountryAtConnect(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_bytes_opt_(IesLen) const UCHAR *Ies,
                               _In_ ULONG IesLen)
{
    char cc[2] = {0, 0}, out[2] = {0, 0};
    int r = bcm_cc_ie_country(Ies, IesLen, cc);
    ULONG act;
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    act = bcm_cc_at_connect(&Ctx->CcAuto, r, cc, out);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
    BcmWriteReceipt(Device, L"CountryConnectIe", (ULONG)r);
    if (act != BCM_CCA_APPLY)
        return FALSE;
    BcmBusCountryApply(Device, Ctx, out, BCM_CCS_CONNECT);
    return BcmBusCountryApplied(Ctx);
}

/* 0.1.72.0, PASSIVE (worker, after SET_RADIO_STATE on): an automatic code is forgotten and the
 * gate closes until it is derived again; a user code stays. */
VOID BcmBusCountryRadioUp(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    int had;
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->CcLock, &irql);
    had = bcm_cc_auto_reset(&Ctx->CcAuto);
    bcm_cc_votes_reset(&Ctx->CcVotes);
    KeReleaseSpinLock(&Ctx->CcLock, irql);
    if (!had)
        return;
    Ctx->CountryIso[0] = Ctx->CountryIso[1] = 0;
    InterlockedExchange(&Ctx->CountryState, (LONG)BCM_CC_NOT_SET);
    InterlockedIncrement(&Ctx->CcAutoResets);
    BcmWriteReceipt(Device, L"CountryAutoResets", (ULONG)Ctx->CcAutoResets);
    BcmWriteReceipt(Device, L"CountrySource", BCM_CCS_NONE);
    BcmWriteReceipt(Device, L"CountryState", BCM_CC_NOT_SET);
}

static VOID BcmPreinit(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    const ULONG cap = BCM_MB_IOCTL_REQ_LEN;
    UCHAR *io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, BCM_TAG);
    UCHAR *out = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 512, BCM_TAG);
    static const UCHAR zero[68] = {0};
    LONG fw = 0;
    ULONG rl = 0, k;
    NTSTATUS st;
    SIZE_T n;
    if (!io || !out) {
        BcmWriteReceipt(Device, L"PreinitStatus", 2);
        goto done;
    }
    /* the response buffer "ver" consumed goes back first */
    if (Ctx->Ioctl.request_id >= 1 && Ctx->Ioctl.request_id <= BCM_MB_POSTED_IOCTL)
        BcmRepostDeferred(Ctx, 1u << (Ctx->Ioctl.request_id - 1));

    /* identity: what the NVRAM gave, then the platform address set as brcmfmac does */
    n = bcm_iovar_build(io, cap, "cur_etheraddr", zero, 6);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    BcmStepReceipt(Device, L"EtherGetWait", L"EtherGetFw", st, fw);
    BcmWriteReceipt(Device, L"MacNvramApplied",
                      (st == STATUS_SUCCESS && fw == 0 && rl >= 6 && RtlCompareMemory(out, Ctx->Mac, 6) == 6) ? 1u : 0u);
    RtlSecureZeroMemory(out, 6);
    n = bcm_iovar_build(io, cap, "cur_etheraddr", Ctx->Mac, 6);
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"EtherSetWait", L"EtherSetFw", st, fw);
    n = bcm_iovar_build(io, cap, "cur_etheraddr", zero, 6);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    BcmWriteReceipt(Device, L"MacMatches",
                      (st == STATUS_SUCCESS && fw == 0 && rl >= 6 && RtlCompareMemory(out, Ctx->Mac, 6) == 6) ? 1u : 0u);
    RtlSecureZeroMemory(out, 6);
    RtlSecureZeroMemory(io, cap);

    /* revinfo (struct brcmf_rev_info_le, 17 x le32) */
    RtlZeroMemory(io, sizeof(zero));
    st = BcmIoctl(Ctx, BCM_C_GET_REVINFO, io, sizeof(zero), out, sizeof(zero), &fw, &rl);
    BcmStepReceipt(Device, L"RevinfoWait", L"RevinfoFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl >= sizeof(zero)) {
        static const PCWSTR names[17] = {L"RevVendorId", L"RevDeviceId", L"RevRadioRev", L"RevChipRev",
            L"RevCoreRev", L"RevBoardId", L"RevBoardVendor", L"RevBoardRev", L"RevDriverRev",
            L"RevUcodeRev", L"RevBus", L"RevChipNum", L"RevPhyType", L"RevPhyRev", L"RevAnaRev",
            L"RevChipPkg", L"RevNvramRev"};
        for (k = 0; k < 17; k++)
            BcmWriteReceipt(Device, names[k], (ULONG)out[4 * k] | ((ULONG)out[4 * k + 1] << 8) |
                                                ((ULONG)out[4 * k + 2] << 16) | ((ULONG)out[4 * k + 3] << 24));
    }

    if (Ctx->StageMask & STAGE_BLOBS) {
        BcmFileBlob(Device, Ctx, io, cap, L"ClmFile", "clmload", "clmload_status",
                      L"ClmLen", L"ClmChunks", L"ClmFw", L"ClmLoadStatus");
        BcmFileBlob(Device, Ctx, io, cap, L"TxcapFile", "txcapload", "txcapload_status",
                      L"TxcapLen", L"TxcapChunks", L"TxcapFw", L"TxcapLoadStatus");
        {
            /* calibration: device-unique; the platform's (ACPI) first, else Parameters CalBlob
             * (bench stage), else skipped.  Only its length and source are recorded */
            WDFKEY key = NULL;
            UNICODE_STRING name;
            NTSTATUS as = STATUS_SUCCESS;
            ULONG len = 0, type = 0, src = 0;
            UCHAR *cal = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, 8192, BCM_TAG);
            if (cal)
                len = BcmAcpiCal(Device, cal, 8192, &as);
            if (len)
                src = 1;
            if (cal && !len && NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device), KEY_READ,
                                                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
                RtlInitUnicodeString(&name, L"CalBlob");
                if (!NT_SUCCESS(WdfRegistryQueryValue(key, &name, 8192, cal, &len, &type)) || type != REG_BINARY)
                    len = 0;
                WdfRegistryClose(key);
                src = len ? 2u : 0u;
            }
            BcmWriteReceipt(Device, L"CalSource", src);                 /* 1 ACPI, 2 override, 0 none */
            BcmWriteReceipt(Device, L"CalAcpiStatus", (ULONG)as);       /* the IOCTL's NTSTATUS */
            BcmWriteReceipt(Device, L"CalLen", len);
            if (cal && len)
                BcmBlob(Device, Ctx, io, cap, cal, len, "calload", "calload_status",
                          L"CalChunks", L"CalFw", L"CalLoadStatus");
            if (cal) {
                RtlSecureZeroMemory(cal, 8192);
                ExFreePoolWithTag(cal, BCM_TAG);
            }
            RtlSecureZeroMemory(io, cap);
        }
    }

    /* clmver (text) */
    RtlZeroMemory(io, 256);
    (VOID)bcm_iovar_build(io, cap, "clmver", zero, 0);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, 256, out, 256, &fw, &rl);
    BcmStepReceipt(Device, L"ClmVerWait", L"ClmVerFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl) {
        out[255] = 0;
        BcmWriteReceiptText(Device, L"ClmVer", out, rl < 255 ? rl : 255);
    }
    /* mpc 1, scan channel / unassoc time 40 ms, txbf 1 (errors ignored by brcmfmac) */
    n = bcm_iovar_build_u32(io, cap, "mpc", 1);
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"MpcWait", L"MpcFw", st, fw);
    io[0] = (UCHAR)BCM_DEFAULT_SCAN_TIME; io[1] = io[2] = io[3] = 0;
    st = BcmIoctl(Ctx, BCM_C_SET_SCAN_CHANNEL_TIME, io, 4, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"ScanChTimeWait", L"ScanChTimeFw", st, fw);
    io[0] = (UCHAR)BCM_DEFAULT_SCAN_TIME; io[1] = io[2] = io[3] = 0;
    st = BcmIoctl(Ctx, BCM_C_SET_SCAN_UNASSOC_TIME, io, 4, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"ScanUnassocTimeWait", L"ScanUnassocTimeFw", st, fw);
    n = bcm_iovar_build_u32(io, cap, "txbf", 1);
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"TxbfWait", L"TxbfFw", st, fw);

    /* read-only answers for R6: country state after the CLM, event mask size */
    n = bcm_iovar_build(io, cap, "country", zero, 12);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 12, &fw, &rl);
    BcmStepReceipt(Device, L"CountryWait", L"CountryFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0) {
        bcm_country c;
        if (bcm_country_parse(out, 12, &c) == 0) {
            BcmWriteReceiptText(Device, L"CountryAbbrev", (const UCHAR *)c.abbrev, 4);
            BcmWriteReceiptText(Device, L"CountryCcode", (const UCHAR *)c.ccode, 4);
            BcmWriteReceipt(Device, L"CountryRev", (ULONG)c.rev);
        }
    }
    if ((Ctx->StageMask & STAGE_COUNTRY) && Ctx->StageMaskFixed)   /* miniport only */
        BcmCountryStep(Device, Ctx);
    n = bcm_iovar_build(io, cap, "event_msgs", zero, 32);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 32, &fw, &rl);
    BcmStepReceipt(Device, L"EventMsgsWait", L"EventMsgsFw", st, fw);
    BcmWriteReceipt(Device, L"EventMsgsRespLen", rl);
    BcmWriteReceipt(Device, L"WlEvents", (ULONG)InterlockedCompareExchange(&Ctx->WlEvents, 0, 0));
    BcmWriteReceipt(Device, L"PreinitStatus", 1);
done:
    if (io) {
        RtlSecureZeroMemory(io, cap);
        ExFreePoolWithTag(io, BCM_TAG);
    }
    if (out) {
        RtlSecureZeroMemory(out, 512);
        ExFreePoolWithTag(out, BCM_TAG);
    }
}

/* R6: one passive escan (see the rev 17 note).  Receipts are counts only. */
/* R6 / W2 shared scan primitives (extracted unchanged from rev 17 BcmScan).
 * Prepare: scan_ver, event mask {IF, ESCAN_RESULT}, C_UP 0, SET_INFRA 1 (brcmf_feat_attach,
 * brcmf_fweh_activate_events, brcmf_config_dongle).  *Ver = scan_ver major (1 if unsupported). */
NTSTATUS BcmBusScanPrepare(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _Out_ ULONG *Ver)
{
    const ULONG cap = BCM_MB_IOCTL_REQ_LEN;
    UCHAR *io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, BCM_TAG);
    UCHAR out[8];
    static const UCHAR zero[8] = {0};
    static const uint32_t events[2] = {BCM_E_IF, BCM_E_ESCAN_RESULT};
    LONG fw = 0;
    ULONG rl = 0, ver = 1;
    BOOLEAN ext;
    NTSTATUS st;
    SIZE_T n;
    *Ver = 1;
    if (!io)
        return STATUS_INSUFFICIENT_RESOURCES;
    /* scan_ver (brcmf_feat_attach): struct {le16 version, le16 length, le16 major} */
    n = bcm_iovar_build(io, cap, "scan_ver", zero, 6);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    BcmStepReceipt(Device, L"ScanVerWait", L"ScanVerFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl >= 6)
        ver = (ULONG)out[4] | ((ULONG)out[5] << 8);
    BcmWriteReceipt(Device, L"ScanVerMajor", ver);
    /* event mask: event_msgs_ext when the firmware does not call it unsupported */
    n = bcm_iovar_build(io, cap, "event_msgs_ext", zero, 4);
    st = BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 4, &fw, &rl);
    ext = (st == STATUS_SUCCESS && fw != BCM_FW_UNSUPPORTED);
    BcmWriteReceipt(Device, L"EventMsgsExt", ext ? 1u : 0u);
    Ctx->EventMsgsExt = ext;
    {
        UCHAR mask[4 + BCM_WCC_EVENT_MASK_LEN];
        SIZE_T ml = bcm_event_mask_build(mask, sizeof(mask), ext, events, 2);
        n = bcm_iovar_build(io, cap, ext ? "event_msgs_ext" : "event_msgs", mask, ml);
    }
    st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"EventMaskWait", L"EventMaskFw", st, fw);
    if (Ctx->WnmOff) {
        /* 0.1.19.0 (EXP2549): WiFiCx/WDI owns 802.11v -- the interface capability
         * BSSTransitionSupported stays FALSE and the connect's BSSTransitionSupported decides
         * whether the station advertises bit 19 (TlvGenerated_.hpp), so the firmware must not
         * advertise or act on BSS transition by itself.  "wnm" 0 = every WNM feature off
         * (bcmdhd bitmask convention: HYPOTHESIS, no local header); set while down, read back,
         * and checked in our association request (receipt WlanAssocExtCapBtm). */
        ULONG before = 0xffffffffu, after = 0xffffffffu;
        n = bcm_iovar_build(io, cap, "wnm", zero, 4);
        if (BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 4, &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 4)
            before = (ULONG)out[0] | (ULONG)out[1] << 8 | (ULONG)out[2] << 16 | (ULONG)out[3] << 24;
        BcmWriteReceipt(Device, L"WnmBefore", before);
        Ctx->WnmBefore = before;                          /* 0.1.33.0: WnmDefault restores it */
        n = bcm_iovar_build(io, cap, "wnm", zero, 4);
        st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
        BcmStepReceipt(Device, L"WnmSetWait", L"WnmSetFw", st, fw);
        n = bcm_iovar_build(io, cap, "wnm", zero, 4);
        if (BcmIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 4, &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 4)
            after = (ULONG)out[0] | (ULONG)out[1] << 8 | (ULONG)out[2] << 16 | (ULONG)out[3] << 24;
        BcmWriteReceipt(Device, L"WnmReadback", after);
    }
    /* brcmf_config_dongle: C_UP 0 ... SET_INFRA 1 */
    RtlZeroMemory(io, 4);
    st = BcmIoctl(Ctx, BCM_C_UP, io, 4, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"UpWait", L"UpFw", st, fw);
    io[0] = 1; io[1] = io[2] = io[3] = 0;
    st = BcmIoctl(Ctx, BCM_C_SET_INFRA, io, 4, NULL, 0, &fw, &rl);
    BcmStepReceipt(Device, L"InfraWait", L"InfraFw", st, fw);
    *Ver = ver;
    RtlSecureZeroMemory(io, cap);
    ExFreePoolWithTag(io, BCM_TAG);
    return (ver >= 1 && ver <= 4) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

/* Run: mpc 0, passive all-channel escan (scan_ver Ver), event buffers re-posted every
 * 20 ms until the final ESCAN_RESULT status or TimeoutMs, then mpc 1 (brcmf_do_escan).
 * Pump (optional, PASSIVE) is called on every 20 ms tick, e.g. to flush live updates.
 * Returns the final status (0xffffffff on timeout). */
ULONG BcmBusEscanRun(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG Ver, _In_ ULONG TimeoutMs,
                     _In_opt_ PFN_BCM_SCAN_PUMP Pump, _In_opt_ PVOID PumpCtx)
{
    return BcmBusEscanRunEx(Device, Ctx, Ver, TimeoutMs, FALSE, Pump, PumpCtx);
}

/* W3: Active asks for the brcmfmac active form (one wildcard SSID); it is honoured only
 * while BcmBusCountryApplied.  Per-channel passive (DFS, CLM-passive) stays with the
 * firmware, as with brcmfmac's single scan_type per request. */
ULONG BcmBusEscanRunEx(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG Ver, _In_ ULONG TimeoutMs,
                       _In_ BOOLEAN Active, _In_opt_ PFN_BCM_SCAN_PUMP Pump, _In_opt_ PVOID PumpCtx)
{
    const ULONG cap = BCM_MB_IOCTL_REQ_LEN;
    UCHAR *io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, BCM_TAG);
    ULONG ver = Ver, ms = 0, rl = 0, sinceAbort, stale0, other0, abortAt;
    LONG fw = 0;
    NTSTATUS st;
    SIZE_T n;
    USHORT syncId;
    LARGE_INTEGER t0, delay, zeroWait;
    if (!io)
        return 0xffffffffu;
    /* 0.1.27.0 (EXP2562): no mpc around the escan.  brcmf_do_escan and
     * brcmf_notify_escan_complete go through brcmf_scan_config_mpc, which writes mpc only
     * with BRCMF_FEAT_QUIRK_NEED_MPC (feature.c: chip 4329); mpc 1 stays from preinit */
    Ctx->ScanFinal = 0xffffffffu;
    Ctx->ScanEndId = 0xffffffffu;
    Ctx->ScanEndDataLen = 0;
    Ctx->ScanRecords = Ctx->ScanEvents = Ctx->ScanParseErrors = Ctx->ScanEtherType = Ctx->BssCount = 0;
    KeInitializeEvent(&Ctx->ScanDone, NotificationEvent, FALSE);
    {
        LARGE_INTEGER f, now;
        now = KeQueryPerformanceCounter(&f);
        sinceAbort = bcm_scan_sm_take_abort_ms(&Ctx->ScanSm, now.QuadPart, f.QuadPart);
        if (sinceAbort != 0xffffffffu)
            Ctx->ScanAbortSinceMsLast = sinceAbort;   /* the value as computed, for the receipt */
    }
    stale0 = Ctx->ScanSm.stale;
    other0 = Ctx->ScanSm.unknown + Ctx->ScanSm.noid;
    Ctx->ScanStaleStatus = Ctx->ScanStaleMs = 0xffffffffu;
    abortAt = 0xffffffffu;
    Ctx->ScanT0 = KeQueryPerformanceCounter(NULL);
    syncId = bcm_scan_sm_arm(&Ctx->ScanSm);   /* before ScanActive: the DPC reads cur after it */
    KeMemoryBarrier();
    InterlockedExchange(&Ctx->ScanActive, 1);
    {
        UCHAR prm[8 + 76 + 2 * BCM_CHAN_MAX + BCM_SSID_LE_LEN];
        ULONG ncs = BcmBusCountryApplied(Ctx) ? Ctx->ScanCsN : 0;
        const UINT16 *csl = Ctx->ScanCs;
        if (ncs && Ctx->ScanOneCs) {
            csl = &Ctx->ScanOneCs;                /* 0.1.29.0 variant A2: home channel only */
            ncs = 1;
        }
        BOOLEAN active = Active && BcmBusCountryApplied(Ctx);
        SIZE_T pl;
        if (Active && !active)
            InterlockedIncrement(&Ctx->ScanActiveRefused);
        if (active)
            InterlockedIncrement(&Ctx->ScanActiveRuns);
        BcmWriteReceipt(Device, L"ScanLastActive", active ? 1u : 0u);
        /* 0.1.28.0 (EXP2563): an explicit chanspec list as brcmfmac always sends; the
         * "all channels" form (n = 0) only before the country is applied */
        /* 0.1.40.0: EscanParamsVer (macOS picks v3 by firmware interface version): the
         * escan header version and the params body follow it; refused -> scan_ver form */
        ULONG want = Ctx->EscanVerWant;
        Ctx->EscanVerUsed = want ? want : ver;
        pl = bcm_escan_build_list(prm, sizeof(prm), Ctx->EscanVerUsed, syncId, active ? 1 : 0, csl, ncs);
        BcmEscanKeys(Ctx, prm, pl, Ctx->EscanVerUsed);     /* 0.1.44.0 */
        Ctx->ScanListLast = ncs;
        n = bcm_iovar_build(io, cap, "escan", prm, pl);
        t0 = KeQueryPerformanceCounter(NULL);
        BcmPhaseBegin(Ctx);                   /* 0.1.30.0 M1: only when the miniport armed it */
        st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
        Ctx->EscanVerFw = st == STATUS_SUCCESS ? (ULONG)fw : (ULONG)st;
        if (want && want != ver && (st != STATUS_SUCCESS || fw != 0)) {
            Ctx->EscanVerUsed = ver;
            pl = bcm_escan_build_list(prm, sizeof(prm), ver, syncId, active ? 1 : 0, csl, ncs);
            BcmEscanKeys(Ctx, prm, pl, ver);               /* 0.1.44.0 */
            n = bcm_iovar_build(io, cap, "escan", prm, pl);
            st = BcmIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
        }
        BcmWriteReceipt(Device, L"EscanVerWant", want);
        BcmWriteReceipt(Device, L"EscanVerUsed", Ctx->EscanVerUsed);
        BcmWriteReceipt(Device, L"EscanVerFw", Ctx->EscanVerFw);
        {
            /* 0.1.44.0: the request as sent, fixed part only (header + params up to the
             * channel list: no SSID is ever placed there, the BSSID is broadcast) */
            SIZE_T fl = bcm_escan_fixed_len(Ctx->EscanVerUsed);
            if (fl && fl <= pl)
                BcmWriteReceiptBinary(Device, L"EscanReqRaw", prm, (ULONG)fl);
            BcmWriteReceipt(Device, L"EscanReqAssoc", Ctx->ScanAssoc ? 1u : 0u);
            BcmWriteReceipt(Device, L"EscanReqKeys", BcmScanKeysWord(Ctx));   /* 0.1.45.0 */
        }
    }
    BcmStepReceipt(Device, L"EscanWait", L"EscanFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0) {
        zeroWait.QuadPart = 0;
        for (ms = 0; ms < TimeoutMs; ms += 20) {
            BcmRepostDeferred(Ctx, 0);
            if (InterlockedExchange(&Ctx->ScanAbortReq, 0)) {
                /* rev 5 change A, brcmf_notify_escan_complete(aborted, fw_abort) order: the
                 * request is dropped first (late events of this id become idle/stale), then
                 * the firmware abort, then mpc 1 below; the caller completes at once */
                UCHAR prm[96];
                LONG afw = 0;
                ULONG arl = 0;
                SIZE_T an;
                NTSTATUS ast;
                InterlockedExchange(&Ctx->ScanActive, 0);
                KeMemoryBarrier();
                (VOID)bcm_scan_sm_abort(&Ctx->ScanSm);
                Ctx->ScanFinal = BCM_SCAN_FINAL_HOST_ABORT;
                abortAt = BcmMsSince(t0);
                an = bcm_scan_abort_build(prm, sizeof(prm), ver);
                ast = an ? BcmIoctl(Ctx, BCM_C_SCAN, prm, (ULONG)an, NULL, 0, &afw, &arl) : STATUS_INVALID_PARAMETER;
                Ctx->ScanAbortFwLast = ast == STATUS_SUCCESS ? (ULONG)afw : (ULONG)ast;
                Ctx->ScanAbortAtMsLast = abortAt;
                Ctx->ScanAbortHost++;
                BcmBusNoteScanAbort(Ctx);
                break;
            }
            if (Pump)
                Pump(PumpCtx);
            if (KeWaitForSingleObject(&Ctx->ScanDone, Executive, KernelMode, FALSE, &zeroWait) == STATUS_SUCCESS)
                break;
            delay.QuadPart = -20LL * 10000;
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }
    InterlockedExchange(&Ctx->ScanActive, 0);
    KeMemoryBarrier();
    bcm_scan_sm_disarm(&Ctx->ScanSm);
    {
        ULONG *e = Ctx->ScanRing[Ctx->ScanNumber % BCM_SCAN_RING];
        e[0] = Ctx->ScanNumber + 1u;
        e[1] = syncId;
        e[2] = BcmMsSince(t0);
        e[3] = Ctx->ScanRecords;
        e[4] = Ctx->ScanFinal;
        e[5] = Ctx->ScanEndId;
        e[6] = Ctx->ScanEndDataLen;
        e[7] = Ctx->ScanSm.stale - stale0;
        e[8] = Ctx->ScanSm.unknown + Ctx->ScanSm.noid - other0;
        e[9] = sinceAbort;
        e[10] = Ctx->ScanStaleStatus;
        e[11] = Ctx->ScanStaleMs;
        e[12] = abortAt;
        Ctx->ScanNumber++;
    }
    BcmWriteReceipt(Device, L"ScanMs", BcmMsSince(t0));
    BcmRepostDeferred(Ctx, 0);

    RtlSecureZeroMemory(io, cap);
    ExFreePoolWithTag(io, BCM_TAG);
    return Ctx->ScanFinal;
}

static VOID BcmScan(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG ver = 1, i, k;
    {
        NTSTATUS pst = BcmBusScanPrepare(Device, Ctx, &ver);
        if (pst != STATUS_SUCCESS) {
            /* 2: no memory (as rev 17); 3: unknown scan_ver, no scan */
            BcmWriteReceipt(Device, L"ScanStatus", pst == STATUS_INSUFFICIENT_RESOURCES ? 2u : 3u);
            goto done;
        }
    }
    (VOID)BcmBusEscanRun(Device, Ctx, ver, 15000, NULL, NULL);

    /* counts only */
    BcmWriteReceipt(Device, L"ScanFinalStatus", Ctx->ScanFinal);
    BcmWriteReceipt(Device, L"ScanEvents", Ctx->ScanEvents);
    BcmWriteReceipt(Device, L"ScanParseErrors", Ctx->ScanParseErrors);
    BcmBusWriteScanParseReceipts(Device, Ctx);
    BcmWriteReceipt(Device, L"ScanEtherType", Ctx->ScanEtherType);
    BcmWriteReceipt(Device, L"BssRecords", Ctx->ScanRecords);
    BcmWriteReceipt(Device, L"BssUnique", Ctx->BssCount);
    {
        ULONG band[4] = {0, 0, 0, 0};
        LONG rmin = 0, rmax = 0;
        USHORT hist[PROBE_CHAN_MAX * 2];
        ULONG nh = 0;
        RtlZeroMemory(hist, sizeof(hist));
        for (i = 0; i < Ctx->BssCount; i++) {
            PROBE_BSS_ENTRY *e = &Ctx->Bss[i];
            USHORT key = (USHORT)(((USHORT)e->Band << 8) | e->Channel);
            band[e->Band & 3]++;
            if (i == 0 || e->Rssi < rmin)
                rmin = e->Rssi;
            if (i == 0 || e->Rssi > rmax)
                rmax = e->Rssi;
            for (k = 0; k < nh && hist[2 * k] != key; k++)
                ;
            if (k == nh && nh < PROBE_CHAN_MAX)
                hist[2 * nh++] = key;
            if (k < nh)
                hist[2 * k + 1]++;
        }
        BcmWriteReceipt(Device, L"Bss2G", band[BCM_BAND_2G]);
        BcmWriteReceipt(Device, L"Bss5G", band[BCM_BAND_5G]);
        BcmWriteReceipt(Device, L"Bss6G", band[BCM_BAND_6G]);
        BcmWriteReceipt(Device, L"BssOtherBand", band[BCM_BAND_OTHER]);
        BcmWriteReceipt(Device, L"RssiMin", (ULONG)rmin);
        BcmWriteReceipt(Device, L"RssiMax", (ULONG)rmax);
        BcmWriteReceipt(Device, L"ChanHistEntries", nh);
        if (nh) /* pairs {band << 8 | channel, unique BSS count} */
            BcmWriteReceiptBinary(Device, L"ChanHist", hist, nh * 2 * sizeof(USHORT));
    }
    BcmWriteReceipt(Device, L"ScanStatus", 1);
done:
    RtlSecureZeroMemory(Ctx->Bss, sizeof(Ctx->Bss));
    Ctx->BssCount = 0;
}

/* PASSIVE_LEVEL (D0EntryPostInterruptsEnabled): the msgbuf host side, then GET_VAR "ver". */
static VOID BcmMsgbufUp(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG sh = Ctx->SharedAddr, ver, ri, ringmem, i;
    bcm_mb_ring *cs;
    NTSTATUS status;
    LARGE_INTEGER timeout;
    UCHAR *req;
    static const UCHAR verVar[] = "ver";

    Ctx->ShFlags = BcmTcmRd32(Ctx, sh + BCM_SH_FLAGS);
    ver = Ctx->ShFlags & BCM_SH_VERSION_MASK;
    BcmWriteReceipt(Device, L"ShVersion", ver);
    if (bcm_mb_make_layout(ver, &Ctx->Mb) != 0) {
        BcmWriteReceipt(Device, L"MsgbufStatus", 2); /* unsupported version */
        return;
    }
    {
        /* 0.1.40.0 dialect (WIFI-T2-NEWER-DIALECT (a)): PhaseBits 1 = the macOS pair
         * VALID_PHASE | TRAP_ON_BADPHASE with a phase in every H2D item; 2 = VALID_PHASE only
         * (diagnostic, not the macOS contract); HdrFlagBit0 1 = header flags bit 0 only */
        ULONG i2;
        Ctx->PhaseBits = BcmParamDword(WdfDeviceGetDriver(Device), L"PhaseBits", 2);
        Ctx->HdrBit0 = BcmParamDword(WdfDeviceGetDriver(Device), L"HdrFlagBit0", 1);
        Ctx->HdrMode = Ctx->PhaseBits ? BCM_HDR_PHASE : Ctx->HdrBit0 ? BCM_HDR_BIT0 : BCM_HDR_NONE;
        for (i2 = 0; i2 < BCM_RING_COUNT; i2++)
            Ctx->Mb.ring[i2].hdr_mode = Ctx->HdrMode;
        BcmWriteReceipt(Device, L"PhaseBits", Ctx->PhaseBits);
        BcmWriteReceipt(Device, L"HdrFlagBit0", Ctx->HdrBit0);
        BcmWriteReceipt(Device, L"HdrMode", Ctx->HdrMode);
        /* 0.1.41.0 dialect (WIFI-T2-NEWER-DIALECT (b) (c) (e)), one key per run:
         * PktTxStatus 1 = host_cap PKT_TXSTATUS under the macOS gate (version >= 7, flags2
         * bit 8); DsInbandDw 1 = DS_NO_OOB_DW | DS_INBAND_DW under the macOS gate (flags bit
         * 30), host DS state machine NOT implemented (receipts only); EventMaskMac 1 = our
         * link events plus the 56 macOS events in the macOS event_msgs_ext form */
        Ctx->PktTxStatus = BcmParamDword(WdfDeviceGetDriver(Device), L"PktTxStatus", 1);
        Ctx->DsInbandDw = BcmParamDword(WdfDeviceGetDriver(Device), L"DsInbandDw", 1);
        Ctx->EventMaskMac = BcmParamDword(WdfDeviceGetDriver(Device), L"EventMaskMac", 1);
        Ctx->HostTrapBuf = BcmParamDword(WdfDeviceGetDriver(Device), L"HostTrapBuf", 1);   /* 0.1.57.0 */
        Ctx->HostTrapUsed = Ctx->HostTrapBuf ? 2u : 0u;   /* refused unless flags2 says otherwise below */
        Ctx->HostTrapWordLast = 0;
        Ctx->HostTrapDumped = 0;
        BcmWriteReceipt(Device, L"HostTrapBuf", Ctx->HostTrapBuf);
        BcmWriteReceipt(Device, L"PktTxStatus", Ctx->PktTxStatus);
        BcmWriteReceipt(Device, L"DsInbandDw", Ctx->DsInbandDw);
        BcmWriteReceipt(Device, L"EventMaskMac", Ctx->EventMaskMac);
        /* 0.1.42.0 (WIFI-T2-OFFCHANNEL-HOST): ScanHomeAwayMs 1..1000 = SET scan_home_away_time
         * before each associated escan; ScanEndDoorbell 1 = re-kick flowrings after a scan */
        /* 0.1.45.0: ScanHomeAwayMs, EscanTimesMac, ScanLowPrio moved to a per-scan read of
         * the device key (miniport, WLAN_WORK_SCAN); 0 until the first scan sets them */
        Ctx->ScanHomeAwayMs = 0;
        Ctx->EscanTimesMac = 0;
        Ctx->ScanLowPrio = 0;
        Ctx->ScanEndDoorbell = BcmParamDword(WdfDeviceGetDriver(Device), L"ScanEndDoorbell", 1);
        Ctx->FlowMaxItems = bcm_flow_max_items_key(BcmParamDword(WdfDeviceGetDriver(Device), L"FlowCreateMaxItems", 0xffffffffu));
        BcmWriteReceipt(Device, L"FlowCreateMaxItems", Ctx->FlowMaxItems);   /* 0.1.54.0 */
        Ctx->ScanHomeAwayOrig = 0xffffffffu;   /* 0.1.43.0: unknown until the radio-up GET */
        Ctx->ScanHomeAwayDirty = 0;
        BcmWriteReceipt(Device, L"ScanEndDoorbell", Ctx->ScanEndDoorbell);
    }
    if (ver >= 6) {
        ULONG f2 = BcmTcmRd32(Ctx, sh + BCM_SH_FLAGS2);
        uint32_t refused = 0;
        ULONG hc = bcm_mb_host_cap_extra(bcm_mb_host_cap_dialect(bcm_mb_host_cap(Ctx->ShFlags), Ctx->PhaseBits),
                                         Ctx->ShFlags, f2, Ctx->PktTxStatus, Ctx->DsInbandDw, &refused);
        BcmWriteReceipt(Device, L"ShFlags2", f2);
        BcmWriteReceipt(Device, L"ShFlagsFw", Ctx->ShFlags);
        BcmWriteReceipt(Device, L"HostCapRefused", refused);   /* 0.1.41.0: a key whose gate failed */
        {
            uint32_t used = 0;                    /* C4057: uint32_t, not ULONG */
            hc |= bcm_hosttrap_plan(Ctx->HostTrapBuf, f2, &used);   /* 0.1.57.0: as the dext */
            Ctx->HostTrapUsed = used;
        }
        BcmTcmWr32(Ctx, sh + BCM_SH_HOST_CAP, hc);
        BcmWriteReceipt(Device, L"HostCapWritten", hc);
        BcmTcmWr32(Ctx, sh + BCM_SH_HOST_CAP2, 0);
    }

    /* firmware console tail before the host side (local receipt only) */
    BcmConsoleTail(Device, Ctx, L"FwConsoleTail");

    /* host DMA buffer, created in PrepareHardware (BcmDmaAlloc) */
    if (!Ctx->CommonBuffer || !Ctx->CbVa) {
        BcmWriteReceipt(Device, L"MsgbufStatus", 3);
        return;
    }
    RtlZeroMemory(Ctx->CbVa, Ctx->Mb.total);
    BcmWriteReceipt(Device, L"CommonBufferLa", (ULONG)Ctx->CbLa);
    BcmWriteReceipt(Device, L"CommonBufferLaHigh", (ULONG)(Ctx->CbLa >> 32));
    BcmWriteReceipt(Device, L"CommonBufferLength", Ctx->Mb.total);
    {
        /* explicit DMA bound: the G3c window the HV installed (staged by the bench);
         * nothing is described to the dongle unless the whole buffer lies inside it */
        ULONG wb = 0, wl = 0;
        BOOLEAN have = BcmParamUlong(WdfDeviceGetDriver(Device), L"DmaWindowBase", &wb) &&
                       BcmParamUlong(WdfDeviceGetDriver(Device), L"DmaWindowLength", &wl) && wl;
        BcmWriteReceipt(Device, L"DmaWindowBase", wb);
        BcmWriteReceipt(Device, L"DmaWindowLength", wl);
        if (!have) {
            BcmWriteReceipt(Device, L"MsgbufStatus", 7);
            return;
        }
        if (Ctx->CbLa < wb || Ctx->CbLa + Ctx->Mb.total > (ULONGLONG)wb + wl) {
            BcmWriteReceipt(Device, L"MsgbufStatus", 8);
            return;
        }
        Ctx->WinBase = wb;   /* W4: every later DMA address is checked against it */
        Ctx->WinLen = wl;
    }

    /* ring info: ring memory descriptors and TCM-resident indices */
    ri = BcmTcmRd32(Ctx, sh + BCM_SH_RING_INFO_ADDR);
    if (!ri || (SIZE_T)ri + 64 > Ctx->TcmLength) {
        BcmWriteReceipt(Device, L"MsgbufStatus", 4);
        return;
    }
    ringmem = BcmTcmRd32(Ctx, ri + BCM_RI_RINGMEM);
    BcmWriteReceipt(Device, L"RingInfoAddr", ri);
    BcmWriteReceipt(Device, L"RingMemAddr", ringmem);
    {
        ULONG raw[16], k, w52 = BcmTcmRd32(Ctx, ri + BCM_RI_MAX_FLOWRINGS),
              w56 = BcmTcmRd32(Ctx, ri + BCM_RI_MAX_COMPLETION);
        ULONG maxFlow = w52 & 0xffffu, maxSub = w52 >> 16, maxCompl = w56 & 0xffffu;
        for (k = 0; k < 16; k++)
            raw[k] = BcmTcmRd32(Ctx, ri + 4 * k);
        BcmWriteReceiptBinary(Device, L"RingInfoRaw", raw, sizeof(raw));
        BcmWriteReceipt(Device, L"RiMaxFlowrings", maxFlow);
        BcmWriteReceipt(Device, L"RiMaxSubmission", maxSub);
        BcmWriteReceipt(Device, L"RiMaxCompletion", maxCompl);
        bcm_mb_set_max_flow(&Ctx->Mb, maxFlow);
        if ((Ctx->StageMask & STAGE_DMA_IDX) && (Ctx->ShFlags & BCM_SH_DMA_INDEX)) {
            ULONG sz = (Ctx->ShFlags & BCM_SH_DMA_2B_IDX) ? 2u : 4u;
            ULONGLONG base = Ctx->CbLa + Ctx->Mb.idx_off;
            if (maxFlow > 512 || bcm_mb_set_dma_indices(&Ctx->Mb, maxSub, maxCompl, sz) != 0) {
                BcmWriteReceipt(Device, L"MsgbufStatus", 6); /* index region does not fit */
                return;
            }
            /* brcmf_pcie_init_ringbuffers: the four block addresses into ring info */
            BcmTcmWr32(Ctx, ri + BCM_RI_H2D_W_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_h2d_w));
            BcmTcmWr32(Ctx, ri + BCM_RI_H2D_W_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_h2d_w) >> 32));
            BcmTcmWr32(Ctx, ri + BCM_RI_H2D_R_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_h2d_r));
            BcmTcmWr32(Ctx, ri + BCM_RI_H2D_R_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_h2d_r) >> 32));
            BcmTcmWr32(Ctx, ri + BCM_RI_D2H_W_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_d2h_w));
            BcmTcmWr32(Ctx, ri + BCM_RI_D2H_W_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_d2h_w) >> 32));
            BcmTcmWr32(Ctx, ri + BCM_RI_D2H_R_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_d2h_r));
            BcmTcmWr32(Ctx, ri + BCM_RI_D2H_R_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_d2h_r) >> 32));
            BcmWriteReceipt(Device, L"IdxMode", sz);
            BcmWriteReceipt(Device, L"IdxBufLa", (ULONG)base);
            BcmWriteReceipt(Device, L"IdxBufLen", Ctx->Mb.idx_len);
        } else {
            bcm_mb_set_tcm_indices(&Ctx->Mb, BcmTcmRd32(Ctx, ri + BCM_RI_H2D_W_IDX_PTR),
                                   BcmTcmRd32(Ctx, ri + BCM_RI_H2D_R_IDX_PTR),
                                   BcmTcmRd32(Ctx, ri + BCM_RI_D2H_W_IDX_PTR),
                                   BcmTcmRd32(Ctx, ri + BCM_RI_D2H_R_IDX_PTR));
            BcmWriteReceipt(Device, L"IdxMode", 0);
        }
    }
    if (!ringmem || (SIZE_T)ringmem + BCM_RING_COUNT * BCM_RM_SIZE > Ctx->TcmLength) {
        BcmWriteReceipt(Device, L"MsgbufStatus", 5);
        return;
    }
    for (i = 0; i < BCM_RING_COUNT; i++) {
        ULONG d = ringmem + i * BCM_RM_SIZE;
        ULONGLONG la = Ctx->CbLa + Ctx->Mb.ring[i].buf_off;
        BcmTcmWr32(Ctx, d + BCM_RM_BASE_ADDR, (ULONG)la);
        BcmTcmWr32(Ctx, d + BCM_RM_BASE_ADDR + 4, (ULONG)(la >> 32));
        BcmTcmWr16(Ctx, d + BCM_RM_MAX_ITEM, (USHORT)Ctx->Mb.ring[i].max_item);
        BcmTcmWr16(Ctx, d + BCM_RM_LEN_ITEMS, (USHORT)Ctx->Mb.ring[i].item_size);
    }
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_ADDR, (ULONG)(Ctx->CbLa + Ctx->Mb.scratch_off));
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_ADDR + 4, (ULONG)((Ctx->CbLa + Ctx->Mb.scratch_off) >> 32));
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_LEN, BCM_MB_SCRATCH_LEN);
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_ADDR, (ULONG)(Ctx->CbLa + Ctx->Mb.ringupd_off));
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_ADDR + 4, (ULONG)((Ctx->CbLa + Ctx->Mb.ringupd_off) >> 32));
    BcmTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_LEN, BCM_MB_RINGUPD_LEN);
    if (Ctx->HostTrapUsed == 1) {
        /* 0.1.57.0 HostTrapBuf: the dext's non-health-check case - a 0x208-byte host buffer,
         * first word zero, its bus address at shared +0x58/+0x5c; nothing at +0x4c (the dext
         * writes the length word only in its health-check mode, 0x100194e78) */
        ULONGLONG la = Ctx->CbLa + Ctx->Mb.trap_off;
        RtlZeroMemory(Ctx->CbVa + Ctx->Mb.trap_off, BCM_MB_TRAPBUF_LEN);
        KeMemoryBarrier();
        BcmTcmWr32(Ctx, sh + BCM_SH_HOST_TRAP_ADDR, (ULONG)la);
        BcmTcmWr32(Ctx, sh + BCM_SH_HOST_TRAP_ADDR + 4, (ULONG)(la >> 32));
    }
    BcmWriteReceipt(Device, L"HostTrapBufUsed", Ctx->HostTrapUsed == 1 ? 1u : 0u);
    BcmWriteReceipt(Device, L"HostTrapBufRefused", Ctx->HostTrapUsed == 2 ? 1u : 0u);
    BcmWriteReceipt(Device, L"HostTrapBufAddrSet", Ctx->HostTrapUsed == 1 ? 1u : 0u);
    BcmWriteReceipt(Device, L"HostTrapBufLen", Ctx->HostTrapUsed == 1 ? BCM_MB_TRAPBUF_LEN : 0u);

    /* doorbells and mailbox interrupt bits (PCIe2 rev 64 moved them; DAR selects the
     * H2D mailbox pair) */
    BcmSelectMbRegs(Ctx);                     /* 0.1.51.0: shared with the start path */
    Ctx->H2dMb0 = (Ctx->ShFlags & BCM_SH_DAR) ? BCM_PCIE2_64_H2D_MAILBOX_0 : BCM_PCIE2_H2D_MAILBOX_0;
    Ctx->H2dMb1 = (Ctx->ShFlags & BCM_SH_DAR) ? BCM_PCIE2_64_H2D_MAILBOX_1 : BCM_PCIE2_H2D_MAILBOX_1;
    KeInitializeEvent(&Ctx->IoctlDone, NotificationEvent, FALSE);
    InterlockedExchange(&Ctx->RingsUp, 1);

    BcmWriteReceipt(Device, L"PreinitOrder", (Ctx->StageMask & STAGE_PREINIT_ORDER) ? 1u : 0u);
    if (!(Ctx->StageMask & STAGE_PREINIT_ORDER)) {
        /* rev 6..14 order: hostready, mask, then the buffer posts */
        if (Ctx->ShFlags & BCM_SH_HOSTRDY_DB1)
            BcmPcie2Wr(Ctx, Ctx->H2dMb1, 1);
        BcmPcie2Wr(Ctx, Ctx->MbMaskReg, Ctx->MbIntBits);
    }

    /* ioctl-response and event buffers, then GET_VAR "ver" */
    cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    cs->r = BcmIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item)
        cs->r = 0;
    for (i = 0; i < BCM_MB_POSTED_IOCTL + BCM_MB_POSTED_EVENT && bcm_mb_ring_space(cs); i++) {
        BOOLEAN ev = i >= BCM_MB_POSTED_IOCTL;
        ULONG off = ev ? Ctx->Mb.event_buf_off[i - BCM_MB_POSTED_IOCTL] : Ctx->Mb.ioctl_buf_off[i];
        bcm_mb_encode_buf_post(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, ev,
                               ev ? 0x100u + i : 1u + i, Ctx->CbLa + off, (uint16_t)BCM_MB_CTRL_BUF_LEN);
        bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
    }
    KeMemoryBarrier();
    BcmRingBell(Ctx, cs);
    if (Ctx->StageMask & STAGE_PREINIT_ORDER) {
        /* brcmf_pcie_preinit after the msgbuf buffer posts: intr_enable, then hostready */
        BcmPcie2Wr(Ctx, Ctx->MbMaskReg, Ctx->MbIntBits);
        if (Ctx->ShFlags & BCM_SH_HOSTRDY_DB1)
            BcmPcie2Wr(Ctx, Ctx->H2dMb1, 1);
    }

    req = Ctx->CbVa + Ctx->Mb.ioctl_req_off;
    RtlZeroMemory(req, BCM_MB_IOCTL_REQ_LEN);
    RtlCopyMemory(req, verVar, sizeof(verVar));
    {
        KIRQL irql;   /* rev 5: event buffers are live now; the DPC may re-post concurrently */
        KeAcquireSpinLock(&Ctx->CtrlLock, &irql);
        bcm_mb_encode_ioctl(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, BCM_C_GET_VAR, 1, 256, 256,
                            Ctx->CbLa + Ctx->Mb.ioctl_req_off);
        bcm_mb_ring_commit_item(cs, Ctx->CbVa);   /* 0.1.40.0: header flags per ring */
        KeMemoryBarrier();
        BcmRingBell(Ctx, cs);
        KeReleaseSpinLock(&Ctx->CtrlLock, irql);
    }
    BcmWriteReceipt(Device, L"MsgbufStatus", 1); /* rings up, ioctl sent */

    timeout.QuadPart = -2000LL * 10000;
    status = KeWaitForSingleObject(&Ctx->IoctlDone, Executive, KernelMode, FALSE, &timeout);
    BcmWriteReceipt(Device, L"IoctlWait", (ULONG)status);
    BcmWriteReceipt(Device, L"MailboxClaims", (ULONG)InterlockedCompareExchange(&Ctx->Claims, 0, 0));
    BcmWriteReceipt(Device, L"D2hItems", (ULONG)InterlockedCompareExchange(&Ctx->D2hItems, 0, 0));
    BcmWriteReceipt(Device, L"D2hOtherItems", (ULONG)InterlockedCompareExchange(&Ctx->OtherItems, 0, 0));
    BcmWriteReceipt(Device, L"FirstMbInt", (ULONG)InterlockedCompareExchange(&Ctx->FirstMbInt, 0, 0));
    {
        LONG n = InterlockedCompareExchange(&Ctx->MbIntLogN, 0, 0);
        if (n > 0)
            BcmWriteReceiptBinary(Device, L"MbIntLog", Ctx->MbIntLog, (ULONG)(n < 8 ? n : 8) * sizeof(ULONG));
    }
    BcmWriteReceipt(Device, L"ShTrapAddr", BcmTcmRd32(Ctx, sh + 4));
    BcmConsoleTail(Device, Ctx, L"FwConsoleAfter");
    if (status == STATUS_SUCCESS) {
        ULONG id = Ctx->Ioctl.request_id, len = Ctx->Ioctl.resp_len;
        BcmWriteReceipt(Device, L"IoctlStatus", (ULONG)(LONG)Ctx->Ioctl.status);
        BcmWriteReceipt(Device, L"IoctlRespLen", len);
        BcmWriteReceipt(Device, L"IoctlPktId", id);
        if (id >= 1 && id <= BCM_MB_POSTED_IOCTL && len) {
            if (len > 255)
                len = 255;
            BcmWriteReceiptText(Device, L"FwVersion", Ctx->CbVa + Ctx->Mb.ioctl_buf_off[id - 1], len);
        }
        Ctx->TransId = 1; /* "ver" used transaction 1 */
        if ((Ctx->StageMask & STAGE_PREINIT) && Ctx->Ioctl.status == 0 && Ctx->Ioctl.trans_id == 1) {
            BcmPreinit(Device, Ctx);
            if (Ctx->StageMask & STAGE_SCAN)
                BcmScan(Device, Ctx);
            if ((Ctx->StageMask & (STAGE_RXPOST | STAGE_FLOWRING)) && !Ctx->StageMaskFixed)
                BcmNoTxCheck(Device, Ctx);   /* probe only; the miniport starts its data path itself */
        }
    } else {
        /* no interrupt: did the dongle complete anyway?  Separates INTx from firmware. */
        BcmWriteReceipt(Device, L"CtrlCompleteWAfterTimeout",
                          BcmIdxRd16(Ctx, Ctx->Mb.ring[BCM_RING_CTRL_COMPLETE].w_idx_addr));
        BcmWriteReceipt(Device, L"CtrlSubmitRAfterTimeout", BcmIdxRd16(Ctx, cs->r_idx_addr));
        BcmWriteReceipt(Device, L"MailboxIntAfterTimeout", BcmPcie2Rd(Ctx, Ctx->MbIntReg));
    }
}

/* DISPATCH_LEVEL on another CPU: mask the function's INTx at its Command register. */
VOID
BcmGuardDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    PBCM_BUS ctx = (PBCM_BUS)Context;
    ULONG cmdsts = 0;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg2);
    if (!ctx || !ctx->BusValid)
        return;
    /* 0.1.49.0: the mailbox mask too when the chip is reachable (a claimed storm), then INTx
     * Disable at the Command register (works in every state, also with memory space off) */
    if (BcmBusHwOk(ctx) && ctx->MbMaskReg)
        BcmPcie2Wr(ctx, ctx->MbMaskReg, 0);
    if (NT_SUCCESS(BcmConfigRead32(ctx, 0x04, &cmdsts)))
        (VOID)BcmConfigWrite16(ctx, 0x04, (USHORT)((cmdsts & 0xffffu) | PCI_CMD_INTX_DISABLE));
    InterlockedExchange(&ctx->StormGuard, 1);
    InterlockedIncrement(&ctx->GuardFires);
    InterlockedExchange(&ctx->GuardLastReason, (LONG)(ULONG_PTR)Arg1);
    InterlockedExchange(&ctx->GuardLastAtMs, (LONG)BcmTraceMs(ctx));
    /* 0.1.48.0: re-arm (it was one-shot per device object, with a cumulative IsrCount, so a
     * storm after any earlier firing - or after pci.sys re-enabled INTx at a restart - went
     * unguarded); the next PROBE_STORM_LIMIT unclaimed entries fire it again */
    InterlockedExchange(&ctx->GuardQueued, 0);
}

/* PASSIVE_LEVEL one-shot: receipt after 10 s, then after 60 s. */
/* Connect the line interrupt only when the function does not already assert INTx. */
static VOID BcmConnectInterrupt(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx,
                                  _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    WDF_INTERRUPT_CONFIG config;
    ULONG i, count = WdfCmResourceListGetCount(Translated), cmdsts = 0;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR raw = NULL, tr = NULL;
    NTSTATUS status;

    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d && d->Type == CmResourceTypeInterrupt) {
            tr = d;
            raw = WdfCmResourceListGetDescriptor(Raw, i);
            break;
        }
    }
    if (!tr || !raw) {
        BcmWriteReceipt(Device, L"InterruptConnected", 0);
        return;
    }
    BcmWriteReceipt(Device, L"InterruptRawVector", raw->u.Interrupt.Vector);
    BcmWriteReceipt(Device, L"InterruptFlags", raw->Flags);
    BcmWriteReceipt(Device, L"InterruptShare", raw->ShareDisposition);
    (VOID)BcmConfigRead32(Ctx, 0x04, &cmdsts);
    BcmWriteReceipt(Device, L"CmdStatusBefore", cmdsts);
    if ((cmdsts >> 16) & PCI_STS_INTX_PENDING) {
        BcmWriteReceipt(Device, L"InterruptConnected", 0);
        BcmWriteReceipt(Device, L"IntxPendingAtStart", 1);
        return;
    }
    BcmWriteReceipt(Device, L"IntxPendingAtStart", 0);
    WDF_INTERRUPT_CONFIG_INIT(&config, BcmEvtIsr, BcmEvtDpc);
    config.InterruptRaw = raw;
    config.InterruptTranslated = tr;
    status = WdfInterruptCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Interrupt);
    if (!NT_SUCCESS(status))
        Ctx->Interrupt = NULL;
    BcmWriteReceipt(Device, L"InterruptCreateStatus", (ULONG)status);
    BcmWriteReceipt(Device, L"InterruptConnected", NT_SUCCESS(status) ? 1u : 0u);
}

/* Receipts are conditional (e.g. *AfterTimeout only on a timeout), so values from an earlier
 * load in the same boot could look current (EXP2519).  At every load all values of the
 * device's hardware key are deleted first; names starting with "Wdf" (framework) and all
 * subkeys are kept.  PASSIVE_LEVEL. */
/* 0.1.47.0: the previous stop record (written at D0Exit / ReleaseHardware of the previous
 * device start or boot) is kept across the clear as Prev<name>; 0xffffffff = absent */
/* EXP2728: + the 0.1.68.0 stop-reset receipts, which the clear deleted after every restart */
#define BCM_STOP_RECORD_N 7u
static const PCWSTR BcmStopRecord[BCM_STOP_RECORD_N] = {L"WlanD0ExitTarget", L"StopReaders", L"QuiesceChip",
                                                        L"ReleaseAfterDx", L"StopResetPath", L"StopResetUsed",
                                                        L"FlrStatus"};
static const PCWSTR BcmStopRecordPrev[BCM_STOP_RECORD_N] = {L"PrevWlanD0ExitTarget", L"PrevStopReaders",
                                                            L"PrevQuiesceChip", L"PrevReleaseAfterDx",
                                                            L"PrevStopResetPath", L"PrevStopResetUsed",
                                                            L"PrevFlrStatus"};

static VOID BcmClearReceipts(_In_ WDFDEVICE Device)
{
    WDFKEY key = NULL;
    HANDLE h;
    ULONG cleared = 0, index = 0, guard, k, prev[BCM_STOP_RECORD_N];
    UCHAR buf[sizeof(KEY_VALUE_BASIC_INFORMATION) + 256 * sizeof(WCHAR)];
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    for (k = 0; k < BCM_STOP_RECORD_N; k++) {
        UNICODE_STRING pn;
        RtlInitUnicodeString(&pn, BcmStopRecord[k]);
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &pn, &prev[k])))
            prev[k] = 0xffffffffu;
    }
    h = WdfRegistryWdmGetHandle(key);
    for (guard = 0; guard < 4096; guard++) {
        PKEY_VALUE_BASIC_INFORMATION vi = (PKEY_VALUE_BASIC_INFORMATION)buf;
        ULONG got = 0;
        UNICODE_STRING name;
        if (!NT_SUCCESS(ZwEnumerateValueKey(h, index, KeyValueBasicInformation, buf, sizeof(buf) - sizeof(WCHAR), &got)))
            break;
        name.Buffer = vi->Name;
        name.Length = name.MaximumLength = (USHORT)vi->NameLength;
        if (vi->NameLength >= 3 * sizeof(WCHAR) && vi->Name[0] == L'W' && vi->Name[1] == L'd' && vi->Name[2] == L'f') {
            index++;
            continue;
        }
        if (NT_SUCCESS(ZwDeleteValueKey(h, &name)))
            cleared++;
        else
            index++;
    }
    (VOID)ZwFlushKey(h);
    WdfRegistryClose(key);
    BcmWriteReceipt(Device, L"ReceiptsCleared", cleared);
    for (k = 0; k < BCM_STOP_RECORD_N; k++)
        BcmWriteReceipt(Device, BcmStopRecordPrev[k], prev[k]);   /* 0.1.47.0 */
}

/* 0.1.47.0: flush the device key after the stop record is written, so a shutdown or restart
 * keeps it for the next boot's Prev* values (if the registry is already closed for writes at
 * that point, the Prev* values read absent and the next boot shows it) */
VOID BcmBusFlushReceipts(_In_ WDFDEVICE Device)
{
    WDFKEY key = NULL;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
        WdfRegistryClose(key);
    }
}

/* 0.1.51.0: the PCIe2 mailbox interrupt registers for this core revision */
static VOID BcmSelectMbRegs(_In_ PBCM_BUS Ctx)
{
    if (Ctx->Pcie2Rev >= 64) {
        Ctx->MbIntReg = BCM_PCIE2_64_MAILBOXINT;
        Ctx->MbMaskReg = BCM_PCIE2_64_MAILBOXMASK;
        Ctx->MbIntBits = BCM_MB_64_INT_D2H_DB;
    } else {
        Ctx->MbIntReg = BCM_PCIE2_MAILBOXINT;
        Ctx->MbMaskReg = BCM_PCIE2_MAILBOXMASK;
        Ctx->MbIntBits = BCM_MB_INT_D2H_DB | BCM_MB_INT_FN0;
    }
}

/* 0.1.51.0, PASSIVE, PrepareHardware, before the interrupt object exists: whatever the
 * previous stop did (EXP2636: a start after a gone), the mailbox interrupt sources are masked
 * and every pending bit acknowledged, so the line is low when the interrupt is connected. */
static VOID BcmQuietMailbox(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG st;
    if (!Ctx->Bar0 || !Ctx->Pcie2Rev)
        return;                               /* no core revision known: nothing safe to write */
    BcmSelectMbRegs(Ctx);
    BcmPcie2Wr(Ctx, Ctx->MbMaskReg, 0);
    st = BcmPcie2Rd(Ctx, Ctx->MbIntReg);
    if (st && st != 0xffffffffu)
        BcmPcie2Wr(Ctx, Ctx->MbIntReg, st);
    BcmWriteReceipt(Device, L"StartMbIntBefore", st);
    BcmWriteReceipt(Device, L"StartMbIntAfter", BcmPcie2Rd(Ctx, Ctx->MbIntReg));
}

NTSTATUS
BcmBusPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                        _In_ WDFCMRESLIST ResourcesTranslated)
{
    PBCM_BUS ctx = BcmBusGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR bar0 = NULL;
    ULONG i, count, window = 0, chipRaw, ids = 0;
    const bcm_chip_desc *desc;
    bcm_chipid chip;
    NTSTATUS status;
    PROBE_STATUS verdict;
    BOOLEAN wc = BcmParamDwordOr(WdfDeviceGetDriver(Device), L"BarMapWc", 1, 1) != 0;   /* 0.1.73.0 */

    /* PASSIVE_LEVEL: the client's EvtDevicePrepareHardware (paged there) calls this */
    InterlockedExchange(&ctx->HwStopped, 0);   /* 0.1.45.0: a fresh start, chip in D0 */
    InterlockedExchange(&ctx->DevGone, 0);     /* 0.1.46.0 */
    InterlockedExchange(&ctx->IsrAllOnes, 0);
    InterlockedExchange(&ctx->IsrCount, 0);    /* 0.1.48.0: the storm guard is re-armed per start */
    bcm_storm_reset(&ctx->Storm);              /* 0.1.49.0 (no ISR connected yet at Prepare) */
    InterlockedExchange(&ctx->IsrEarly, 0);    /* 0.1.51.0 */
    InterlockedExchange(&ctx->UnclaimedSnapTaken, 0);
    InterlockedExchange(&ctx->GuardQueued, 0);
    InterlockedExchange(&ctx->StormGuard, 0);
    RtlZeroMemory(&ctx->StopPlan, sizeof(ctx->StopPlan));
    ctx->StopD3Final = 0;
    ctx->DxDone = FALSE;

    RtlZeroMemory(&ctx->FwHealth, sizeof(ctx->FwHealth));   /* 0.1.55.0 */
    (VOID)bcm_rcv_event(&ctx->Rcv, BCM_RCV_E_START, 0, 0, 0);   /* 0.1.68.0 */
    InterlockedExchange(&ctx->AssocMarked, 0);                    /* review N1: no stale mark across a start */
    ctx->IoctlTimeoutRun = 0;
    InterlockedExchange(&ctx->IoctlFaultPending, 0);
    InterlockedExchange(&ctx->InjectIoctl, 0);
    InterlockedExchange(&ctx->FwDead, 0);
    InterlockedExchange(&ctx->FwDeadActed, 0);
    InterlockedExchange(&ctx->FwDeadBells, 0);
    ctx->FwTrapRecValid = 0;
    ctx->TrapSeen = 0;

    BcmClearReceipts(Device);
    BcmFwTrapPrevReceipts(Device);            /* 0.1.55.0: the record of a trap-restart */
    BcmWriteReceipt(Device, L"ProbeVersion", ctx->ClientVersion);
    BcmWriteReceipt(Device, L"ChipTableVersion", BCM_CHIP_TABLE_VERSION);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d && d->Type == CmResourceTypeMemory) {
            bar0 = d;
            break;
        }
    }
    if (!bar0) {
        BcmWriteReceipt(Device, L"ProbeStatus", BcmNoBar0);
        return STATUS_SUCCESS;
    }
    /* TCM: the next memory resource after BAR0 (brcmfmac pci_resource 2) */
    for (i = i + 1; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d && d->Type == CmResourceTypeMemory) {
            BcmWriteReceipt(Device, L"TcmBarRawLength", d->u.Memory.Length);
            ctx->Tcm = BcmMapBar(wc, d->u.Memory.Start, d->u.Memory.Length);
            ctx->TcmLength = ctx->Tcm ? d->u.Memory.Length : 0;
            break;
        }
    }

    status = WdfFdoQueryForInterface(Device, &GUID_BUS_INTERFACE_STANDARD,
                                     (PINTERFACE)&ctx->Bus, sizeof(ctx->Bus), 1, NULL);
    if (!NT_SUCCESS(status)) {
        BcmWriteReceipt(Device, L"ProbeStatus", BcmNoBusInterface);
        return STATUS_SUCCESS;
    }
    ctx->BusValid = TRUE;
    {
        /* 0.1.68.0 (R0, read-only): what the PCI bus driver offers for this function */
        NTSTATUS rs;
        RtlZeroMemory(&ctx->ResetIf, sizeof(ctx->ResetIf));
        ctx->ResetIfValid = FALSE;
        ctx->ResetTypes = 0;
        rs = WdfFdoQueryForInterface(Device, &GUID_DEVICE_RESET_INTERFACE_STANDARD, (PINTERFACE)&ctx->ResetIf,
                                     (USHORT)sizeof(ctx->ResetIf), DEVICE_RESET_INTERFACE_VERSION, NULL);
        if (NT_SUCCESS(rs) && ctx->ResetIf.DeviceReset) {
            ctx->ResetIfValid = TRUE;
            ctx->ResetTypes = ctx->ResetIf.SupportedResetTypes;
        }
        BcmWriteReceipt(Device, L"ResetIfaceFound", ctx->ResetIfValid ? 1u : 0u);
        BcmWriteReceipt(Device, L"ResetIfaceStatus", (ULONG)rs);
        BcmWriteReceipt(Device, L"ResetTypesSupported", ctx->ResetTypes);   /* bit 0 FLR, bit 1 PLDR */
    }

    /* BT-1: the Bluetooth function binds for its receipt and line interrupt only. */
    if (NT_SUCCESS(BcmConfigRead32(ctx, 0, &ids)) && (ids & 0xffffu) == BCM_PCI_VENDOR_BROADCOM &&
        bcm_chip_by_bt_device((uint16_t)(ids >> 16)) != NULL) {
        ULONG cmdsts = 0;
        BcmWriteReceipt(Device, L"PciDevice", ids);
        (VOID)BcmConfigRead32(ctx, 0x04, &cmdsts);
        BcmWriteReceipt(Device, L"CmdStatus", cmdsts);
        BcmWriteReceipt(Device, L"ProbeStatus", BcmBluetoothFunction);
        BcmStage(Device, L"StageDone", 0);
        BcmConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);
        return STATUS_SUCCESS;
    }

    /* Vendor (low 16) and device (high 16) ID select the chip-table row. */
    if (!NT_SUCCESS(BcmConfigRead32(ctx, 0, &ids)) ||
        (ids & 0xffffu) != BCM_PCI_VENDOR_BROADCOM ||
        (desc = bcm_chip_by_wlan_device((uint16_t)(ids >> 16))) == NULL) {
        BcmWriteReceipt(Device, L"PciDevice", ids);
        BcmWriteReceipt(Device, L"ProbeStatus", BcmUnknownDevice);
        return STATUS_SUCCESS;
    }
    BcmWriteReceipt(Device, L"PciDevice", ids);

    /* BAR0: the 4 KiB backplane window plus the fixed PCIe2 core view (rev 5 needs
     * BCM_PCIE_BAR0_MIN_MAP; brcmfmac maps 32 KiB). */
    ctx->Bar0Length = bar0->u.Memory.Length < 0x8000u ? bar0->u.Memory.Length : 0x8000u;
    if (ctx->Bar0Length < BCM_PCIE_BAR0_WINDOW_SIZE) {
        BcmWriteReceipt(Device, L"ProbeStatus", BcmNoBar0);
        return STATUS_SUCCESS;
    }
    ctx->Bar0 = BcmMapBar(wc, bar0->u.Memory.Start, ctx->Bar0Length);
    if (!ctx->Bar0) {
        BcmWriteReceipt(Device, L"ProbeStatus", BcmMapFailed);
        return STATUS_SUCCESS;
    }
    {
        ULONG a0 = BcmStage1Attr(ctx->Bar0), a2 = BcmStage1Attr(ctx->Tcm);
        BcmWriteReceipt(Device, L"BarMapWc", wc);
        BcmWriteReceipt(Device, L"Bar0Stage1Attr", a0);
        BcmWriteReceipt(Device, L"TcmStage1Attr", a2);
        BcmWriteReceipt(Device, L"BarMapPostedOk", bcm_attr_posted_ok(a0) && bcm_attr_posted_ok(a2));
    }

    if (!NT_SUCCESS(BcmConfigWrite32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, desc->enum_base)) ||
        !NT_SUCCESS(BcmConfigRead32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, &window)) ||
        window != desc->enum_base) {
        BcmWriteReceipt(Device, L"WindowReadback", window);
        BcmWriteReceipt(Device, L"ProbeStatus", BcmWindowMismatch);
        return STATUS_SUCCESS;
    }

    chipRaw = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_CC_REG_CHIPID));
    chip = bcm_chipid_decode(chipRaw);
    verdict = bcm_chipid_check(desc, chipRaw) == 0 ? BcmOk : BcmUnexpectedChip;

    BcmWriteReceipt(Device, L"WindowReadback", window);
    BcmWriteReceipt(Device, L"ChipIdRaw", chipRaw);
    BcmWriteReceipt(Device, L"ChipId", chip.id);
    BcmWriteReceipt(Device, L"ChipRev", chip.rev);
    BcmWriteReceipt(Device, L"SteppingKnown", bcm_chip_stepping(desc, chip.rev) != NULL);
    BcmWriteReceipt(Device, L"ProbeStatus", verdict);
    if (verdict == BcmOk)
        BcmChipInventory(Device, ctx, desc);
    BcmQuietMailbox(Device, ctx);              /* 0.1.51.0: line low before the interrupt exists */
    BcmConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);
    return STATUS_SUCCESS;
}

/* 0.1.45.0: TRUE while BAR0/TCM may be touched (PrepareHardware .. stop sequence) */
BOOLEAN BcmBusHwOk(_In_ PBCM_BUS Ctx)
{
    return !InterlockedCompareExchange(&Ctx->HwStopped, 0, 0) && Ctx->Bar0 && Ctx->Tcm;
}

/* 0.1.46.0, PASSIVE or DISPATCH (never from the ISR): confirm "device gone" with two reads of
 * the shared flags; on gone close the gate exactly as the stop sequence does (no waiting:
 * the caller may itself be one of the readers) and release an ioctl waiter.  TRUE = gone. */
/* ---- 0.1.55.0: firmware trap -> report, bounded function restart --------------------- */

#define BCM_FWTRAP_KEY        L"FwTrapRecovery"
#define BCM_FWTRAP_WINDOW     (1800ull * 10000000ull)   /* 30 min, 100 ns units */

static VOID BcmFwDeadEnter(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG addr = Ctx->FwHealth.trap_addr, k;
    InterlockedExchange(&Ctx->FwDead, 1);
    (VOID)bcm_rcv_event(&Ctx->Rcv, (Ctx->FwHealth.source & BCM_FWH_INJECT) ? BCM_RCV_E_FAULT_INJECT
                                   : (Ctx->FwHealth.source & BCM_FWH_IOCTL) ? BCM_RCV_E_FAULT_IOCTL : BCM_RCV_E_FAULT_TRAP,
                        0, 0, 0);                         /* 0.1.68.0: the recovery path of this start */
    InterlockedExchange(&Ctx->DataUp, 0);                 /* no TX post, no stall episodes */
    InterlockedExchange(&Ctx->ScanAbortReq, 1);           /* a running escan ends now */
    KeSetEvent(&Ctx->IoctlDone, IO_NO_INCREMENT, FALSE);  /* a waiting ioctl returns now */
    BcmWriteReceipt(Device, L"FwTrap", 1);
    BcmWriteReceipt(Device, L"FwTrapSource", Ctx->FwHealth.source);
    BcmWriteReceipt(Device, L"FwTrapAtMs", Ctx->FwHealth.at_ms);
    BcmWriteReceipt(Device, L"FwTrapAddr", addr);
    BcmWriteReceipt(Device, L"FwTrapHostWord", Ctx->FwHealth.hostword);   /* 0.1.57.0 */
    if (bcm_fw_trap_record_ok(addr, Ctx->TcmLength > 0xffffffffu ? 0xffffffffu : (uint32_t)Ctx->TcmLength,
                              (uint32_t)sizeof(Ctx->FwTrapRec))) {
        BOOLEAN ones = FALSE;
        for (k = 0; k < RTL_NUMBER_OF(Ctx->FwTrapRec); k++) {
            Ctx->FwTrapRec[k] = BcmTcmRd32(Ctx, addr + 4u * k);
            if (Ctx->FwTrapRec[k] == 0xffffffffu)
                ones = TRUE;
        }
        /* 0.1.58.0 (review W2): an all-ones word may be a device that went away during the
         * read: the gone check (two shared-flag reads) decides; a gone device keeps no record */
        if (ones && BcmCheckGone(Ctx, 4)) {
            BcmWriteReceipt(Device, L"FwTrapRecordGone", 1);
        } else {
            Ctx->FwTrapRecValid = 1;
            BcmWriteReceiptBinary(Device, L"FwTrapRecord", Ctx->FwTrapRec, (ULONG)sizeof(Ctx->FwTrapRec));
        }
    }
}

BOOLEAN BcmBusFwDead(_In_ PBCM_BUS Ctx)
{
    return InterlockedCompareExchange(&Ctx->FwDead, 0, 0) != 0;
}

BOOLEAN BcmBusFwDeadTake(_In_ PBCM_BUS Ctx)
{
    return BcmBusFwDead(Ctx) && InterlockedExchange(&Ctx->FwDeadActed, 1) == 0;
}

static NTSTATUS BcmFwTrapKey(_In_ WDFDEVICE Device, _In_ BOOLEAN Create, _Out_ WDFKEY *Sub)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS st;
    *Sub = NULL;
    st = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(st))
        return st;
    RtlInitUnicodeString(&name, BCM_FWTRAP_KEY);
    st = Create ? WdfRegistryCreateKey(key, &name, KEY_READ | KEY_WRITE, REG_OPTION_VOLATILE, NULL,
                                       WDF_NO_OBJECT_ATTRIBUTES, Sub)
                : WdfRegistryOpenKey(key, &name, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, Sub);
    WdfRegistryClose(key);
    return st;
}

static ULONG BcmKeyULong(_In_ WDFKEY Key, _In_ PCWSTR Name, _In_ ULONG Absent)
{
    UNICODE_STRING n;
    ULONG v;
    RtlInitUnicodeString(&n, Name);
    return NT_SUCCESS(WdfRegistryQueryULong(Key, &n, &v)) ? v : Absent;
}

static BOOLEAN BcmKeySetULong(_In_ WDFKEY Key, _In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    return NT_SUCCESS(WdfRegistryAssignULong(Key, &n, Value));   /* 0.1.58.0 (W1): checked */
}

/* the console tail receipt (local text, never leaves the guest) is copied into the volatile
 * key so it survives the receipt clear of the restarted start */
static VOID BcmFwTrapCopyValue(_In_ WDFDEVICE Device, _In_ WDFKEY Sub, _In_ PCWSTR Name)
{
    WDFKEY key = NULL;
    UNICODE_STRING n;
    ULONG need = 0;
    PKEY_VALUE_PARTIAL_INFORMATION vi;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&n, Name);
    (VOID)ZwQueryValueKey(WdfRegistryWdmGetHandle(key), &n, KeyValuePartialInformation, NULL, 0, &need);
    if (need && need <= 64u * 1024u) {
        vi = (PKEY_VALUE_PARTIAL_INFORMATION)ExAllocatePool2(POOL_FLAG_PAGED, need, BCM_TAG);
        if (vi) {
            if (NT_SUCCESS(ZwQueryValueKey(WdfRegistryWdmGetHandle(key), &n, KeyValuePartialInformation, vi, need, &need)))
                (VOID)ZwSetValueKey(WdfRegistryWdmGetHandle(Sub), &n, 0, vi->Type, vi->Data, vi->DataLength);
            ExFreePool(vi);
        }
    }
    WdfRegistryClose(key);
}

ULONG BcmBusFwTrapRecover(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    WDFKEY sub = NULL;
    bcm_fwr_budget b;
    ULONG action, reportOnly, max;
    ULONG budgetFail = 0;                         /* 0.1.58.0 (W1): 1 key not opened, 2 write failed */
    BOOLEAN wrote = FALSE;
    ULONGLONG now = KeQueryInterruptTime();       /* since boot: a new boot never matches */
    reportOnly = BcmParamDword(WdfDeviceGetDriver(Device), L"FwTrapReportOnly", 1);
    max = BcmParamDwordOr(WdfDeviceGetDriver(Device), L"FwTrapRestartMax", 10, 3);   /* 3 per 30 min */
    RtlZeroMemory(&b, sizeof(b));
    if (NT_SUCCESS(BcmFwTrapKey(Device, TRUE, &sub))) {
        b.restarts = BcmKeyULong(sub, L"Restarts", 0);
        b.first_t = ((ULONGLONG)BcmKeyULong(sub, L"FirstTHi", 0) << 32) | BcmKeyULong(sub, L"FirstTLo", 0);
    } else {
        sub = NULL;
        budgetFail = 1;
    }
    action = bcm_fwrecover_plan(reportOnly, max, BCM_FWTRAP_WINDOW, &b, now, sub ? 1u : 0u);
    if (sub) {
        wrote = BcmKeySetULong(sub, L"Restarts", b.restarts);
        wrote = BcmKeySetULong(sub, L"FirstTLo", (ULONG)(b.first_t & 0xffffffffu)) && wrote;
        wrote = BcmKeySetULong(sub, L"FirstTHi", (ULONG)(b.first_t >> 32)) && wrote;
        if (wrote && action == BCM_FWR_RESTART)
            wrote = NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(sub)));   /* persisted before the restart */
        if (!wrote)
            budgetFail = 2;
        action = bcm_fwrecover_commit(action, wrote ? 1u : 0u);
        (VOID)BcmKeySetULong(sub, L"Traps", BcmKeyULong(sub, L"Traps", 0) + 1u);
        (VOID)BcmKeySetULong(sub, L"LastAddr", Ctx->FwHealth.trap_addr);
        (VOID)BcmKeySetULong(sub, L"LastSource", Ctx->FwHealth.source);
        (VOID)BcmKeySetULong(sub, L"LastAtMs", Ctx->FwHealth.at_ms);
        (VOID)BcmKeySetULong(sub, L"LastAction", action);
        (VOID)BcmKeySetULong(sub, L"LastBudgetFail", budgetFail);
        if (Ctx->FwTrapRecValid) {
            UNICODE_STRING n;
            RtlInitUnicodeString(&n, L"LastRecord");
            (VOID)ZwSetValueKey(WdfRegistryWdmGetHandle(sub), &n, 0, REG_BINARY, Ctx->FwTrapRec, (ULONG)sizeof(Ctx->FwTrapRec));
        }
        BcmFwTrapCopyValue(Device, sub, L"FwConsoleTrap");
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(sub));
        WdfRegistryClose(sub);
    }
    BcmWriteReceipt(Device, L"FwTrapAction", action);
    BcmWriteReceipt(Device, L"FwTrapBudgetFail", budgetFail);   /* 0.1.58.0 (W1) */
    BcmWriteReceipt(Device, L"FwTrapRestarts", b.restarts);
    BcmWriteReceipt(Device, L"FwTrapReportOnly", reportOnly);
    if (action == BCM_FWR_RESTART)
        WdfDeviceSetFailed(Device, WdfDeviceFailedAttemptRestart);
    else if (action == BCM_FWR_GIVE_UP)
        WdfDeviceSetFailed(Device, WdfDeviceFailedNoRestart);
    return action;
}

/* PASSIVE, PrepareHardware after the receipt clear: what the previous start's trap left */
static VOID BcmFwTrapPrevReceipts(_In_ WDFDEVICE Device)
{
    WDFKEY sub = NULL;
    if (!NT_SUCCESS(BcmFwTrapKey(Device, FALSE, &sub)))
        return;
    BcmWriteReceipt(Device, L"PrevFwTrapAddr", BcmKeyULong(sub, L"LastAddr", 0xffffffffu));
    BcmWriteReceipt(Device, L"PrevFwTrapSource", BcmKeyULong(sub, L"LastSource", 0xffffffffu));
    BcmWriteReceipt(Device, L"PrevFwTrapAtMs", BcmKeyULong(sub, L"LastAtMs", 0xffffffffu));
    BcmWriteReceipt(Device, L"PrevFwTrapAction", BcmKeyULong(sub, L"LastAction", 0xffffffffu));
    BcmWriteReceipt(Device, L"FwTrapRestarts", BcmKeyULong(sub, L"Restarts", 0));
    BcmWriteReceipt(Device, L"FwTrapsThisBoot", BcmKeyULong(sub, L"Traps", 0));
    WdfRegistryClose(sub);
}

static BOOLEAN BcmCheckGone(_In_ PBCM_BUS Ctx, _In_ ULONG Where)
{
    ULONG f1, f2;
    if (InterlockedCompareExchange(&Ctx->DevGone, 0, 0))
        return TRUE;
    if (!BcmBusHwOk(Ctx) || !Ctx->SharedAddr)
        return FALSE;
    f1 = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Ctx->SharedAddr + BCM_SH_FLAGS));
    if (f1 != 0xffffffffu)
        return FALSE;
    f2 = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Ctx->SharedAddr + BCM_SH_FLAGS));
    if (!bcm_dev_gone(f1, f2))
        return FALSE;
    if (InterlockedExchange(&Ctx->DevGone, 1) == 0) {
        Ctx->DevGoneWhere = Where;
        Ctx->DevGoneAtMs = BcmTraceMs(Ctx);
    }
    InterlockedExchange(&Ctx->HwStopped, 1);
    InterlockedExchange(&Ctx->DataUp, 0);
    InterlockedExchange(&Ctx->RingsUp, 0);
    BcmBusMasterOff(Ctx);                    /* 0.1.48.0: no DMA from a dongle we cannot reach */
    KeSetEvent(&Ctx->IoctlDone, IO_NO_INCREMENT, FALSE);   /* a waiting ioctl returns now */
    return TRUE;
}

static BOOLEAN BcmIsrBarrier(_In_ WDFINTERRUPT Interrupt, _In_ WDFCONTEXT Context)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UNREFERENCED_PARAMETER(Context);
    return TRUE;                              /* runs at DIRQL with the ISR lock: none in flight */
}

/* 0.1.45.0, PASSIVE, device still in D0 with interrupts connected (D0ExitPreInterruptsDisabled,
 * or ReleaseHardware without a D0Exit).  After it no ISR claims, no DPC drains, no TX/RX
 * post, ioctl, live tick or doorbell touches BAR0/TCM; the mailbox is masked last. */
VOID BcmBusStopReaders(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    KIRQL irql;
    BOOLEAN wasUp;
    InterlockedExchange(&Ctx->HwStopped, 1);                 /* 1: every gate closes */
    InterlockedExchange(&Ctx->DataUp, 0);
    wasUp = InterlockedExchange(&Ctx->RingsUp, 0) != 0;      /* 2: the ISR stops claiming */
    if (Ctx->Interrupt)
        (VOID)WdfInterruptSynchronize(Ctx->Interrupt, BcmIsrBarrier, Ctx);   /* 3: ISR in flight done */
    KeFlushQueuedDpcs();                                     /* 4: event DPC / guard DPC done */
    KeAcquireSpinLock(&Ctx->FlowLock, &irql);                /* 5: TX post / doorbell in flight done */
    KeReleaseSpinLock(&Ctx->FlowLock, irql);
    KeAcquireSpinLock(&Ctx->RxLock, &irql);                  /*    RX refill in flight done */
    KeReleaseSpinLock(&Ctx->RxLock, irql);
    KeAcquireSpinLock(&Ctx->PhaseLock, &irql);               /*    RingSnap store in flight done */
    KeReleaseSpinLock(&Ctx->PhaseLock, irql);
    {
        /* 0.1.48.0: decide from the device as it is now, not from an earlier "gone" */
        BOOLEAN gone = InterlockedCompareExchange(&Ctx->DevGone, 0, 0) != 0;
        ULONG probe = 0xffffffffu;
        if (gone && Ctx->Tcm && Ctx->SharedAddr)
            probe = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Ctx->SharedAddr + BCM_SH_FLAGS));
        bcm_stop_plan_make(&Ctx->StopPlan, gone ? 1 : 0, probe, Ctx->StopD3Final ? 1 : 0, Ctx->FwStarted ? 1 : 0);
        if (Ctx->StopPlan.recovered)
            InterlockedExchange(&Ctx->DevGone, 0);           /* it answers again: a normal stop */
    }
    if (Ctx->StopPlan.mask && Ctx->Bar0 && Ctx->MbMaskReg)
        BcmPcie2Wr(Ctx, Ctx->MbMaskReg, 0);                 /* 6: the line stays low (rings up or not) */
    BcmWriteReceipt(Device, L"StopReaders", wasUp ? 1u : 2u);
    BcmWriteReceipt(Device, L"StopPlan", (ULONG)(Ctx->StopPlan.alive | Ctx->StopPlan.recovered << 1 |
                                                 Ctx->StopPlan.mask << 2 | Ctx->StopPlan.reset << 3 |
                                                 Ctx->StopPlan.bme_off << 4));
}

/* 0.1.45.0, PASSIVE, device still in D0, after BcmBusStopReaders: leave a started dongle
 * quiet (whole-chip watchdog reset, ARM halted).  The last access to the chip. */
/* 0.1.46.0: the device-gone receipts (registry only; callable any time at PASSIVE) */
VOID BcmBusGoneReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    BcmWriteReceipt(Device, L"DeviceGone", (ULONG)InterlockedCompareExchange(&Ctx->DevGone, 0, 0));
    BcmWriteReceipt(Device, L"DeviceGoneWhere", Ctx->DevGoneWhere);
    BcmWriteReceipt(Device, L"DeviceGoneAtMs", Ctx->DevGoneAtMs);
    BcmWriteReceipt(Device, L"IsrAllOnes", (ULONG)InterlockedCompareExchange(&Ctx->IsrAllOnes, 0, 0));
    BcmWriteReceipt(Device, L"GuardFires", (ULONG)InterlockedCompareExchange(&Ctx->GuardFires, 0, 0));   /* 0.1.48.0 */
    BcmWriteReceipt(Device, L"GuardLastReason", (ULONG)InterlockedCompareExchange(&Ctx->GuardLastReason, 0, 0));   /* 0.1.49.0 */
    BcmWriteReceipt(Device, L"GuardLastAtMs", (ULONG)InterlockedCompareExchange(&Ctx->GuardLastAtMs, 0, 0));
    BcmWriteReceipt(Device, L"IsrEarly", (ULONG)InterlockedCompareExchange(&Ctx->IsrEarly, 0, 0));          /* 0.1.51.0 */
    BcmWriteReceipt(Device, L"IsrEarlyLast", (ULONG)InterlockedCompareExchange(&Ctx->IsrEarlyLast, 0, 0));
    if (InterlockedCompareExchange(&Ctx->UnclaimedSnapTaken, 0, 0))
        BcmWriteReceiptBinary(Device, L"IsrUnclaimedSnap", Ctx->UnclaimedSnap, (ULONG)sizeof(Ctx->UnclaimedSnap));
}

VOID BcmBusQuiesceChip(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)
{
    ULONG did = 0;
    if (!Ctx->StopPlan.alive) {
        BcmBusMasterOff(Ctx);                          /* 0.1.48.0 */
        BcmWriteReceipt(Device, L"QuiesceChip", 2);   /* 0.1.46.0: gone - nothing to reset */
        return;
    }
    {
        /* 0.1.68.0 (WIFI-RESET-CONTRACT, condition (a)): the reset at a final stop is chosen
         * by Parameters RecoverStopReset for the healthy AND the recovery path, so the bench
         * can compare them with Bluetooth running: 0 / absent = the chip watchdog (validated
         * since 0.1.52.0, the default), 1 = FLR of function 0 through the reset interface,
         * 2 = no reset.  Path and choice are recorded before the reset. */
        ULONG key = BcmParamDword(WdfDeviceGetDriver(Device), L"RecoverStopReset", 2);
        BOOLEAN can = Ctx->StopPlan.reset && Ctx->FwStarted && Ctx->Cores && Ctx->Bar0 && Ctx->BusValid;
        ULONG a = bcm_rcv_event(&Ctx->Rcv, BCM_RCV_E_STOP, key,
                                (Ctx->ResetIfValid && (Ctx->ResetTypes & (1u << FunctionLevelDeviceReset))) ? 1u : 0u,
                                can ? 1u : 0u);
        ULONG choice = (a & BCM_RCV_A_STOP) ? BCM_RCV_A_STOP_RESET(a) : BCM_STOPRST_NOT_NEEDED;
        BcmWriteReceipt(Device, L"RecoverStopReset", key);
        BcmWriteReceipt(Device, L"StopResetPath", (a & BCM_RCV_A_STOP) ? BCM_RCV_A_STOP_PATH(a) : 0xffffffffu);
        BcmWriteReceipt(Device, L"StopResetUsed", choice);
        if (choice != BCM_STOPRST_NOT_NEEDED) {
            bcm_bp bp;
            bp.ctx = Ctx;
            bp.rd32 = BcmBpRd32;
            bp.wr32 = BcmBpWr32;
            bp.rd16 = BcmBpRd16;
            bp.delay_us = BcmBpDelay;
            /* 0.1.52.0 (EXP2639: at an ordered restart the CR4-passive reads after the watchdog
             * reset hit a function the reset had taken down, 32+ faulted BAR0 reads at RESET_CTL
             * 0x800 / IOCTL 0x408).  Halt the ARM and the D11 core first, then the reset is the
             * very last chip access (no delay, no read after it). */
            Ctx->WindowCached = ~0u;
            (VOID)bcm_bp_cr4_set_passive(&bp, Ctx->Cores);
            Ctx->WindowCached = ~0u;
            if (choice == BCM_STOPRST_WATCHDOG) {
                (VOID)bcm_bp_watchdog_fire(&bp, Ctx->Cores);
                did = 1;
            } else if (choice == BCM_STOPRST_FLR) {
                /* the bus driver saves and restores the config space around the FLR; no BAR
                 * access follows (the bus-master-off below is a config write) */
                LARGE_INTEGER t0 = KeQueryPerformanceCounter(NULL), t1, f;
                NTSTATUS fs = Ctx->ResetIf.DeviceReset(Ctx->ResetIf.Context, FunctionLevelDeviceReset, 0, NULL);
                t1 = KeQueryPerformanceCounter(&f);
                BcmWriteReceipt(Device, L"FlrStatus", (ULONG)fs);
                BcmWriteReceipt(Device, L"FlrUs", f.QuadPart ? (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart) : 0u);
                did = 3;
            } else {
                did = 4;                               /* ARM halted, no reset (key 2, or no FLR offered) */
            }
            Ctx->FwStarted = FALSE;
        }
    }
    if (Ctx->StopPlan.bme_off)
        BcmBusMasterOff(Ctx);                          /* 0.1.48.0: after the reset, before memory is freed */
    BcmWriteReceipt(Device, L"QuiesceChip", did);
}

NTSTATUS
BcmBusReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PBCM_BUS ctx = BcmBusGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    BcmMarker(ctx, BCM_MK_RELEASE_IN);       /* 0.1.50.0 */
    /* 0.1.45.0: after a D0Exit the function is no longer in D0 (D3hot/D3cold): no BAR0/TCM
     * access here.  Without a D0Exit since PrepareHardware (a failed start, the probe) the
     * device is still in D0 and the stop sequence runs here, in the same order. */
    if (!ctx->DxDone) {
        ctx->StopD3Final = 1;                    /* 0.1.48.0: a release is final */
        BcmBusStopReaders(Device, ctx);
        BcmBusQuiesceChip(Device, ctx);
    } else {
        InterlockedExchange(&ctx->HwStopped, 1);
        InterlockedExchange(&ctx->RingsUp, 0);
    }
    /* 0.1.57.0: host DMA memory (rings, scratch, the host trap buffer) is freed below; a
     * firmware that may still run and master (a non-final D3 exit, no reset) loses bus
     * mastering first (bcm_release_needs_bme_off, host-tested over the stop-path model) */
    if (bcm_release_needs_bme_off(&ctx->StopPlan, ctx->FwStarted ? 1 : 0)) {
        BcmBusMasterOff(ctx);
        BcmWriteReceipt(Device, L"ReleaseBmeOff", 1);
    } else {
        BcmWriteReceipt(Device, L"ReleaseBmeOff", 0);
    }
    BcmWriteReceipt(Device, L"ReleaseAfterDx", ctx->DxDone ? 1u : 0u);
    if (ctx->ResetIfValid && ctx->ResetIf.InterfaceDereference) {      /* 0.1.68.0 */
        ctx->ResetIf.InterfaceDereference(ctx->ResetIf.Context);
        ctx->ResetIfValid = FALSE;
    }
    BcmBusFlushReceipts(Device);                 /* 0.1.47.0 */
    if (ctx->IntLineValid && ctx->BusValid) {
        (VOID)ctx->Bus.SetBusData(ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &ctx->IntLineSaved, CFG_INTLINE, 1);
        ctx->IntLineValid = FALSE;
    }
    BcmDataStop(ctx);
    if (ctx->DataCb) {
        WdfObjectDelete(ctx->DataCb);
        ctx->DataCb = NULL;
        ctx->DataVa = NULL;
    }
    if (ctx->RxIdMem) { ExFreePoolWithTag(ctx->RxIdMem, BCM_TAG); ctx->RxIdMem = NULL; }
    if (ctx->TxIdMem) { ExFreePoolWithTag(ctx->TxIdMem, BCM_TAG); ctx->TxIdMem = NULL; }
    if (ctx->RxFree) { ExFreePoolWithTag(ctx->RxFree, BCM_TAG); ctx->RxFree = NULL; }
    if (ctx->TxFree) { ExFreePoolWithTag(ctx->TxFree, BCM_TAG); ctx->TxFree = NULL; }
    if (ctx->CommonBuffer) {
        WdfObjectDelete(ctx->CommonBuffer);
        ctx->CommonBuffer = NULL;
        ctx->CbVa = NULL;
    }
    if (ctx->DmaEnabler) {
        WdfObjectDelete(ctx->DmaEnabler);
        ctx->DmaEnabler = NULL;
    }
    ctx->SharedAddr = 0;
    if (ctx->Cores) {
        ExFreePoolWithTag(ctx->Cores, BCM_TAG);
        ctx->Cores = NULL;
    }
    if (ctx->Tcm) {
        MmUnmapIoSpace(ctx->Tcm, ctx->TcmLength);
        ctx->Tcm = NULL;
    }
    if (ctx->Bar0) {
        MmUnmapIoSpace(ctx->Bar0, ctx->Bar0Length);
        ctx->Bar0 = NULL;
    }
    if (ctx->BusValid && ctx->Bus.InterfaceDereference) {
        ctx->Bus.InterfaceDereference(ctx->Bus.Context);
        ctx->BusValid = FALSE;
    }
    return STATUS_SUCCESS;
}


/* D0EntryPostInterruptsEnabled part shared by the drivers: the msgbuf host side and the
 * StageMask-selected preinit / scan, once per hardware start. */
VOID BcmBusD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device)
{
    PBCM_BUS ctx = BcmBusGetContext(Device);
    if (ctx->DxDone) {
        /* 0.1.45.0: D0 again without a new PrepareHardware: the chip was reset at D0Exit and
         * its firmware is gone; nothing touches it until the next PrepareHardware */
        BcmWriteReceipt(Device, L"D0AfterQuiesce", 1);
        return;
    }
    if ((ctx->StageMask & STAGE_MSGBUF) && ctx->Interrupt && ctx->SharedAddr && ctx->Tcm &&
        !InterlockedCompareExchange(&ctx->RingsUp, 0, 0)) {
        BcmStage(Device, L"Stage", STAGE_MSGBUF);
        BcmMsgbufUp(Device, ctx);
        BcmWriteReceipt(Device, L"MacRedactions", (ULONG)InterlockedCompareExchange(&ctx->MacRedactions, 0, 0));
        BcmStage(Device, L"StageDone", STAGE_MSGBUF);
    }
}

/* EvtDriverDeviceAdd part: the storm-guard DPCs (one per CPU 0/1). */
VOID BcmBusInitDevice(_In_ PBCM_BUS Ctx)
{
    ULONG cpu;
    bcm_scan_sm_init(&Ctx->ScanSm);
    Ctx->JoinVer = -2;
    Ctx->WnmBefore = 0xffffffffu;             /* 0.1.33.0: not read yet */
    bcm_eapol_init(&Ctx->Eapol);
    KeInitializeSpinLock(&Ctx->CtrlLock);
    KeInitializeSpinLock(&Ctx->RxLock);
    KeInitializeSpinLock(&Ctx->FlowLock);
    KeInitializeSpinLock(&Ctx->KTraceLock);
    KeInitializeSpinLock(&Ctx->PhaseLock);    /* 0.1.30.0 */
    KeInitializeSpinLock(&Ctx->CcLock);       /* 0.1.72.0 */
    bcm_cc_auto_init(&Ctx->CcAuto, BCM_CCM_OFF, NULL);   /* until the step reads the property */
    bcm_hs_init(&Ctx->Hs);
    bcm_ktrace_init(&Ctx->KTrace);
    bcm_stall_init(&Ctx->Stall);
    Ctx->MbDsEnterFirstMs = Ctx->MbDsEnterLastMs = 0xffffffffu;
    Ctx->LastTxStatusMs = Ctx->LastRxMs = -1;
    KeInitializeEvent(&Ctx->FlowDone, NotificationEvent, FALSE);
    for (cpu = 0; cpu < 2; cpu++) {
        KeInitializeDpc(&Ctx->GuardDpc[cpu], BcmGuardDpc, Ctx);
        KeSetImportanceDpc(&Ctx->GuardDpc[cpu], HighImportance);
        KeSetTargetProcessorDpc(&Ctx->GuardDpc[cpu], (CCHAR)cpu);
    }
}
