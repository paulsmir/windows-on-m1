/* SPDX-License-Identifier: MIT */
/*
 * AppleBcmProbe: milestone M2 of docs/drivers/wifi-bt/DESIGN.md.
 *
 * KMDF function driver for the Wi-Fi function of any chip in the wireless chip table
 * (drivers/wireless/common/bcm_chips.c).  It does exactly one read-only identification:
 *   1. read the PCI device ID and look the chip up in the table (unknown -> stop);
 *   2. map BAR0 (the first memory resource) uncached;
 *   3. point the BAR0 backplane window (PCI config 0x80) at the chip's enumeration base;
 *   4. read the chip-ID word at offset 0, decode it, map the revision to a stepping;
 *   5. write a receipt under the device's hardware registry key (Device Parameters):
 *        ProbeVersion, ChipTableVersion, PciDevice, ChipIdRaw, ChipId, ChipRev,
 *        SteppingKnown, WindowReadback, ProbeStatus.
 * No bus mastering, no interrupt connection, no firmware download, no write to BAR0.
 * PrepareHardware succeeds even when the chip ID is unexpected so the receipt is
 * readable; the receipt's ProbeStatus carries the verdict.
 *
 * Contracts (see DESIGN.md "Windows contract"):
 *   - config-space access through BUS_INTERFACE_STANDARD (WdfFdoQueryForInterface,
 *     GUID_BUS_INTERFACE_STANDARD) at PASSIVE_LEVEL;
 *   - BAR mapping with MmMapIoSpaceEx(PAGE_READWRITE | PAGE_NOCACHE) from the
 *     translated CmResourceTypeMemory descriptor, unmapped in ReleaseHardware.
 * Rev 4: NOT BUILT, NOT RUN when written; see BUILD.md for the builder recipe.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>
#include <bcrypt.h>

#include "bcm_bp.h"
#include "bcm_chip.h"

#define PROBE_VERSION 5u
/* Rev 5 (R3 = G4-1/G4-2): after the rev-4 inventory, the per-load reset path (watchdog
 * reset, CR4 halted, D11 disabled), then the brcmfmac PCIe download: firmware at rambase,
 * NVRAM image at the top of RAM with the Apple random-seed footer below it, reset vector
 * to TCM 0, CR4 released, and the last RAM word polled for the shared-area address.
 * Mailbox interrupts stay masked and no ring exists, so the dongle has nothing to DMA.
 * Files: service Parameters FirmwareFile / NvramFile (NT paths, set by the bench).  Without
 * them the load stops after the reset round trip (DownloadStatus 2): the R2 rung.
 * ReleaseHardware resets the chip again when firmware was started. */
/* Rev 4 (G4-0 / BT-1, docs/drivers/wifi-bt/G4_FIRMWARE_AND_BT.md): after the chip ID, walk
 * the enumeration ROM, read the ARM CR4 state and TCM size, parse the OTP module string,
 * read DevCap.FLR, then do one brcmfmac-style watchdog reset round trip (ASPM off around
 * it) and re-read the chip ID.  Still no DMA and no firmware.  The Bluetooth function
 * binds too: receipts and its line interrupt only, no BAR access. */
#define PCI_CAP_ID_EXP 0x10u
#define PCI_EXP_DEVCAP_FLR (1u << 28)
#define PCI_EXP_LNKCTL_ASPM 0x3u
/* G3b: shared level INTx connected, never claimed (no firmware -> the chip is silent);
 * more than this many ISR entries means a stuck line, and a DPC on another CPU sets
 * PCI Command.InterruptDisable (bit 10) to stop it. */
#define PROBE_STORM_LIMIT 64
#define PCI_CMD_INTX_DISABLE 0x0400u
#define PCI_STS_INTX_PENDING 0x0008u
#define PROBE_TAG 'pmcB'

typedef enum PROBE_STATUS {
    ProbeNotRun = 0,
    ProbeOk = 1,
    ProbeNoBar0 = 2,
    ProbeMapFailed = 3,
    ProbeNoBusInterface = 4,
    ProbeWindowMismatch = 5,
    ProbeUnexpectedChip = 6,
    ProbeUnknownDevice = 7,
    ProbeBluetoothFunction = 8,
} PROBE_STATUS;

typedef enum DOWNLOAD_STATUS {
    DlNotRun = 0,
    DlSharedOk = 1,
    DlNoFiles = 2,
    DlFileError = 3,
    DlNoTcmBar = 4,
    DlPlanError = 5,
    DlTimeout = 6,
    DlBadShared = 7,
    DlNvramError = 8,
    DlRngError = 9,
    DlNoCore = 10,
    DlNoMemory = 11,
} DOWNLOAD_STATUS;

typedef struct PROBE_CONTEXT {
    PVOID Bar0;
    SIZE_T Bar0Length;
    BUS_INTERFACE_STANDARD Bus;
    BOOLEAN BusValid;
    WDFINTERRUPT Interrupt;
    WDFTIMER Timer;
    ULONG TimerShot;
    volatile LONG IsrCount;
    volatile LONG StormGuard;
    volatile LONG GuardQueued;
    KDPC GuardDpc[2];          /* [0] targets CPU 0, [1] targets CPU 1 */
    ULONG WindowCached;        /* BAR0 window register value, ~0 = unknown */
    PVOID Tcm;                 /* second memory BAR: TCM */
    SIZE_T TcmLength;
    BOOLEAN FwStarted;
    bcm_bp_cores *Cores;       /* EROM result, kept for the release-time reset */
    ULONG Pcie2Rev;
} PROBE_CONTEXT, *PPROBE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PROBE_CONTEXT, ProbeGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE ProbeEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ProbeEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED ProbeEvtD0EntryPostInterruptsEnabled;
EVT_WDF_INTERRUPT_ISR ProbeEvtIsr;
EVT_WDF_TIMER ProbeEvtTimer;
KDEFERRED_ROUTINE ProbeGuardDpc;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, ProbeEvtDeviceAdd)
#pragma alloc_text(PAGE, ProbeEvtPrepareHardware)
#pragma alloc_text(PAGE, ProbeEvtD0EntryPostInterruptsEnabled)
#endif

static VOID ProbeWriteReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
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

static NTSTATUS ProbeConfigWrite32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _In_ ULONG Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static NTSTATUS ProbeConfigRead32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _Out_ PULONG Value)
{
    ULONG done;
    *Value = 0;
    done = Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, Value, Offset,
                               sizeof(*Value));
    return done == sizeof(*Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static NTSTATUS ProbeConfigWrite16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Offset, _In_ USHORT Value)
{
    ULONG done = Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, Offset,
                                     sizeof(Value));
    return done == sizeof(Value) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static VOID ProbeWriteReceiptString(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ PCSTR Ascii)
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
static ULONG ProbeFindCap(_In_ PPROBE_CONTEXT Ctx, _In_ UCHAR Id)
{
    ULONG v = 0, ptr, guard;
    if (!NT_SUCCESS(ProbeConfigRead32(Ctx, 0x04, &v)) || !((v >> 16) & 0x10u))
        return 0;
    if (!NT_SUCCESS(ProbeConfigRead32(Ctx, 0x34, &v)))
        return 0;
    ptr = v & 0xfcu;
    for (guard = 0; ptr >= 0x40u && ptr < 0x100u && guard < 48; guard++) {
        if (!NT_SUCCESS(ProbeConfigRead32(Ctx, ptr, &v)))
            return 0;
        if ((v & 0xffu) == Id)
            return ptr;
        ptr = (v >> 8) & 0xfcu;
    }
    return 0;
}

/* Backplane accessor for bcm_bp.c: BAR0 window (config 0x80) + the 4 KiB BAR0 view.
 * PASSIVE_LEVEL only (config access through the bus interface). */
static VOID ProbeSetWindow(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Addr)
{
    ULONG win = Addr & ~(BCM_PCIE_BAR0_WINDOW_SIZE - 1u);
    if (Ctx->WindowCached != win) {
        (VOID)ProbeConfigWrite32(Ctx, BCM_PCIE_CFG_BAR0_WINDOW, win);
        Ctx->WindowCached = win;
    }
}
static uint32_t ProbeBpRd32(void *C, uint32_t Addr)
{
    PPROBE_CONTEXT ctx = (PPROBE_CONTEXT)C;
    ProbeSetWindow(ctx, Addr);
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 4u))));
}
static uint16_t ProbeBpRd16(void *C, uint32_t Addr)
{
    PPROBE_CONTEXT ctx = (PPROBE_CONTEXT)C;
    ProbeSetWindow(ctx, Addr);
    return READ_REGISTER_USHORT((volatile USHORT *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 2u))));
}
static void ProbeBpWr32(void *C, uint32_t Addr, uint32_t Value)
{
    PPROBE_CONTEXT ctx = (PPROBE_CONTEXT)C;
    ProbeSetWindow(ctx, Addr);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + (Addr & (BCM_PCIE_BAR0_WINDOW_SIZE - 4u))), Value);
}
static void ProbeBpDelay(void *C, uint32_t Us)
{
    LARGE_INTEGER t;
    UNREFERENCED_PARAMETER(C);
    t.QuadPart = -(LONGLONG)Us * 10;
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static DOWNLOAD_STATUS ProbeDownload(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
                                     _In_ const bcm_chip_desc *Desc, _In_ const bcm_bp *Bp);

/* G4-0: inventory of the chip behind the BAR0 window, then one watchdog reset round
 * trip.  Every value goes to the receipt; nothing here can enable DMA. */
static VOID ProbeChipInventory(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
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
    bp.rd32 = ProbeBpRd32;
    bp.wr32 = ProbeBpWr32;
    bp.rd16 = ProbeBpRd16;
    bp.delay_us = ProbeBpDelay;
    Ctx->WindowCached = ~0u;

    cores = (bcm_bp_cores *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*cores), PROBE_TAG);
    if (!cores) {
        ProbeWriteReceipt(Device, L"EromStatus", (ULONG)BCM_BP_ERR_RANGE);
        return;
    }
    r = bcm_bp_erom_scan(&bp, Desc->enum_base, cores);
    ProbeWriteReceipt(Device, L"EromStatus", (ULONG)r);
    ProbeWriteReceipt(Device, L"CoreCount", cores->count);
    if (r == BCM_BP_OK) {
        static const struct { uint16_t id; PCWSTR rev; PCWSTR base; } named[] = {
            {BCM_COREID_CHIPCOMMON, L"CoreChipCommonRev", L"CoreChipCommonBase"},
            {BCM_COREID_PCIE2, L"CorePcie2Rev", L"CorePcie2Base"},
            {BCM_COREID_ARM_CR4, L"CoreArmCr4Rev", L"CoreArmCr4Base"},
            {BCM_COREID_80211, L"Core80211Rev", L"Core80211Base"},
            {BCM_COREID_GCI, L"CoreGciRev", L"CoreGciBase"},
        };
        ULONG i;
        for (i = 0; i < RTL_NUMBER_OF(named); i++) {
            c = bcm_bp_find(cores, named[i].id);
            ProbeWriteReceipt(Device, named[i].rev, c ? c->rev : 0xffffffffu);
            ProbeWriteReceipt(Device, named[i].base, c ? c->base : 0);
        }
        cr4 = bcm_bp_find(cores, BCM_COREID_ARM_CR4);
        if (cr4) {
            ProbeWriteReceipt(Device, L"Cr4State", bcm_bp_core_state(&bp, cr4));
            ProbeWriteReceipt(Device, L"Cr4Ioctl", bcm_bp_core_ioctl(&bp, cr4));
            ProbeWriteReceipt(Device, L"TcmRamSize", bcm_bp_cr4_ramsize(&bp, cr4));
            ProbeWriteReceipt(Device, L"TcmRamBase", Desc->tcm_rambase);
        }
        otpbuf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2u * Desc->wlan_otp.words, PROBE_TAG);
        if (otpbuf) {
            r = bcm_bp_otp_read(&bp, Desc, cores, otpbuf, 2u * Desc->wlan_otp.words, &otp);
            ProbeWriteReceipt(Device, L"OtpStatus", (ULONG)r);
            if (r == BCM_BP_OK) {
                ProbeWriteReceiptString(Device, L"OtpModule", otp.module);
                ProbeWriteReceiptString(Device, L"OtpVendor", otp.vendor);
                ProbeWriteReceiptString(Device, L"OtpVersion", otp.version);
            }
            ExFreePoolWithTag(otpbuf, PROBE_TAG);
        }
    }

    cap = ProbeFindCap(Ctx, PCI_CAP_ID_EXP);
    ProbeWriteReceipt(Device, L"PcieCap", cap);
    if (cap && NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 4, &v)))
        ProbeWriteReceipt(Device, L"DevCapFlr", (v & PCI_EXP_DEVCAP_FLR) ? 1u : 0u);
    if (cap && NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 8, &v)))
        ProbeWriteReceipt(Device, L"DevCtlSta", v);

    /* R3: per-load reset + firmware download (cores kept for the release-time reset). */
    if (cores->count) {
        if (cap)
            (VOID)ProbeConfigRead32(Ctx, cap + 0x10, &lnkctl);
        ProbeWriteReceipt(Device, L"LinkCtlBefore", lnkctl);
        if (cap)
            (VOID)ProbeConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & ~PCI_EXP_LNKCTL_ASPM & 0xffffu));
        Ctx->Cores = cores;
        ProbeWriteReceipt(Device, L"DownloadStatus", (ULONG)ProbeDownload(Device, Ctx, Desc, &bp));
        if (cap)
            (VOID)ProbeConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & 0xffffu));
        (VOID)ProbeConfigRead32(Ctx, 0x04, &cmd);
        ProbeWriteReceipt(Device, L"CmdStatusAfterReset", cmd);
        (VOID)ProbeConfigRead32(Ctx, 0x10, &v);
        ProbeWriteReceipt(Device, L"Bar0AfterReset", v);
        Ctx->WindowCached = ~0u;
        chipAfter = ProbeBpRd32(Ctx, Desc->enum_base + BCM_CC_REG_CHIPID);
        ProbeWriteReceipt(Device, L"ChipIdAfterReset", chipAfter);
        ProbeWriteReceipt(Device, L"WdResetChipOk", bcm_chipid_check(Desc, chipAfter) == 0 ? 1u : 0u);
        return;
    }
    ExFreePoolWithTag(cores, PROBE_TAG);
}

static ULONG ProbePcie2Rd(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + Reg));
}
static VOID ProbePcie2Wr(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Reg, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + Reg), Value);
}
static VOID ProbeTcmWrite(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Off, _In_reads_bytes_(Len) const UCHAR *Src,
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
static VOID ProbeTcmZero(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG From, _In_ ULONG To)
{
    ULONG a;
    for (a = From & ~3u; a + 4 <= To; a += 4)
        if (a >= From)
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + a), 0);
}
static ULONG ProbeTcmRd32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Off));
}

/* PASSIVE_LEVEL: whole file into paged pool (caller frees with PROBE_TAG). */
static NTSTATUS ProbeReadFile(_In_ PCUNICODE_STRING Path, UCHAR **Data, _Out_ ULONG *Len)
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
        *Data = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)info.EndOfFile.QuadPart, PROBE_TAG);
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
        ExFreePoolWithTag(*Data, PROBE_TAG);
        *Data = NULL;
    }
    ZwClose(h);
    return status;
}

static NTSTATUS ProbeParamPath(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _Out_ WDFSTRING *Out)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
    *Out = NULL;
    if (!NT_SUCCESS(status))
        return status;
    status = WdfStringCreate(NULL, WDF_NO_OBJECT_ATTRIBUTES, Out);
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&name, Name);
        status = WdfRegistryQueryString(key, &name, *Out);
        if (!NT_SUCCESS(status)) {
            WdfObjectDelete(*Out);
            *Out = NULL;
        }
    }
    WdfRegistryClose(key);
    return status;
}

/* R3: per-load reset, then the brcmfmac PCIe firmware download and shared-area poll. */
static DOWNLOAD_STATUS ProbeDownload(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
                                     _In_ const bcm_chip_desc *Desc, _In_ const bcm_bp *Bp)
{
    WDFSTRING fwPath = NULL, nvPath = NULL;
    UNICODE_STRING us;
    UCHAR *fw = NULL, *nvText = NULL, *nvImage = NULL;
    ULONG fwLen = 0, nvTextLen = 0, ramsize, mbInt, mbMask, cfg, before, shared = 0, ms;
    SIZE_T nvLen = 0, cap;
    const bcm_bp_core *cr4, *pcie;
    bcm_dl_plan plan;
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

    /* per-load reset path (always, also without staged files = the R2 round trip): whole-chip watchdog reset, then ARM halted and D11 disabled */
    (VOID)bcm_bp_cr4_set_passive(Bp, Ctx->Cores);
    (VOID)bcm_bp_watchdog_reset(Bp, Ctx->Cores);
    Ctx->WindowCached = ~0u;
    (VOID)bcm_bp_cr4_set_passive(Bp, Ctx->Cores);
    if (pcie->rev >= 64) {
        mbInt = BCM_PCIE2_64_MAILBOXINT;
        mbMask = BCM_PCIE2_64_MAILBOXMASK;
    } else {
        mbInt = BCM_PCIE2_MAILBOXINT;
        mbMask = BCM_PCIE2_MAILBOXMASK;
    }
    cfg = ProbePcie2Rd(Ctx, mbInt);
    if (cfg != 0xffffffffu)
        ProbePcie2Wr(Ctx, mbInt, cfg);

    if (!NT_SUCCESS(ProbeParamPath(WdfDeviceGetDriver(Device), L"FirmwareFile", &fwPath)) ||
        !NT_SUCCESS(ProbeParamPath(WdfDeviceGetDriver(Device), L"NvramFile", &nvPath))) {
        st = DlNoFiles;
        goto out;
    }
    WdfStringGetUnicodeString(fwPath, &us);
    if (!NT_SUCCESS(ProbeReadFile(&us, &fw, &fwLen)) || fwLen < 4) {
        st = DlFileError;
        goto out;
    }
    WdfStringGetUnicodeString(nvPath, &us);
    if (!NT_SUCCESS(ProbeReadFile(&us, &nvText, &nvTextLen))) {
        st = DlFileError;
        goto out;
    }
    ProbeWriteReceipt(Device, L"FwLength", fwLen);
    ProbeWriteReceipt(Device, L"NvramTextLength", nvTextLen);
    cap = bcm_nvram_image_bound(nvTextLen);
    nvImage = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, cap, PROBE_TAG);
    if (!nvImage) {
        st = DlNoMemory;
        goto out;
    }
    if (bcm_nvram_build_image((const char *)nvText, nvTextLen, nvImage, cap, &nvLen) != BCM_NVRAM_OK ||
        nvLen < 4 || nvLen > cap) {
        st = DlNvramError;
        goto out;
    }
    ProbeWriteReceipt(Device, L"NvramImageLength", (ULONG)nvLen);
    {
        ULONG token = 0;
        RtlCopyMemory(&token, nvImage + (nvLen - sizeof(token)), sizeof(token)); /* little-endian */
        ProbeWriteReceipt(Device, L"NvramToken", token);
    }
    if (!NT_SUCCESS(BCryptGenRandom(NULL, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        st = DlRngError;
        goto out;
    }


    ramsize = bcm_bp_cr4_ramsize(Bp, cr4);
    ProbeWriteReceipt(Device, L"TcmRamSize", ramsize);
    ProbeWriteReceipt(Device, L"TcmBarLength", (ULONG)Ctx->TcmLength);
    if (bcm_dl_make_plan(Desc->tcm_rambase, ramsize, (uint32_t)Ctx->TcmLength, fwLen, (uint32_t)nvLen,
                         &plan) != BCM_BP_OK) {
        st = DlPlanError;
        goto out;
    }
    ProbeWriteReceipt(Device, L"NvramAddr", plan.nvram_addr);
    ProbeWriteReceipt(Device, L"SeedAddr", plan.seed_addr);

    /* attach: rewrite the BAR1 window size register (brcmf_pcie_attach) */
    ProbeSetWindow(Ctx, pcie->base);
    ProbePcie2Wr(Ctx, BCM_PCIE2_CONFIGADDR, BCM_PCIE2_CFG_BAR1_WINSZ);
    cfg = ProbePcie2Rd(Ctx, BCM_PCIE2_CONFIGDATA);
    ProbePcie2Wr(Ctx, BCM_PCIE2_CONFIGDATA, cfg);

    /* enter download state: every dongle->host interrupt masked */
    ProbePcie2Wr(Ctx, mbMask, 0);
    ProbePcie2Wr(Ctx, mbInt, 0xffffffffu);
    (VOID)ProbeConfigWrite32(Ctx, BCM_PCIE_CFG_INTMASK, 0);
    ProbePcie2Wr(Ctx, BCM_PCIE2_CONFIGADDR, BCM_PCIE2_CFG_TLCNTRL_5);
    ProbePcie2Wr(Ctx, BCM_PCIE2_CONFIGDATA, 0xffffffffu);

    /* firmware, last word cleared, NVRAM at the top, seed footer + seed below it */
    ProbeTcmWrite(Ctx, plan.fw_addr, fw, fwLen);
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + plan.last_word), 0);
    /* C6385 false positive: nvLen <= cap is checked after bcm_nvram_build_image */
#pragma warning(suppress : 6385)
    ProbeTcmWrite(Ctx, plan.nvram_addr, nvImage, (ULONG)nvLen);
    footer[0] = (UCHAR)(BCM_DL_SEED_LEN & 0xffu);
    footer[1] = (UCHAR)((BCM_DL_SEED_LEN >> 8) & 0xffu);
    footer[2] = 0;
    footer[3] = 0;
    footer[4] = (UCHAR)(BCM_DL_SEED_MAGIC & 0xffu);
    footer[5] = (UCHAR)((BCM_DL_SEED_MAGIC >> 8) & 0xffu);
    footer[6] = (UCHAR)((BCM_DL_SEED_MAGIC >> 16) & 0xffu);
    footer[7] = (UCHAR)((BCM_DL_SEED_MAGIC >> 24) & 0xffu);
    ProbeTcmWrite(Ctx, plan.seed_footer_addr, footer, sizeof(footer));
    ProbeTcmWrite(Ctx, plan.seed_addr, seed, sizeof(seed));
    ProbeTcmZero(Ctx, plan.clear_from, plan.clear_to);
    before = ProbeTcmRd32(Ctx, plan.last_word);
    ProbeWriteReceipt(Device, L"LastWordBefore", before);

    /* exit download state: reset vector to TCM 0, release the ARM */
    ProbeWriteReceipt(Device, L"ResetVector", (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) |
                                                 ((ULONG)fw[3] << 24));
    WRITE_REGISTER_ULONG((volatile ULONG *)Ctx->Tcm,
                         (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) | ((ULONG)fw[3] << 24));
    (VOID)bcm_bp_cr4_set_active(Bp, Ctx->Cores);
    Ctx->FwStarted = TRUE;

    for (ms = 0; ms < BCM_FW_UP_TIMEOUT_MS; ms += 50) {
        delay.QuadPart = -50LL * 10000;
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        shared = ProbeTcmRd32(Ctx, plan.last_word);
        if (shared != before)
            break;
    }
    ProbeWriteReceipt(Device, L"FwUpMs", ms);
    ProbeWriteReceipt(Device, L"SharedRamAddr", shared);
    ProbeWriteReceipt(Device, L"Cr4StateAfter", bcm_bp_core_state(Bp, cr4));
    if (shared == before) {
        st = DlTimeout;
    } else if (shared < Desc->tcm_rambase || shared >= Desc->tcm_rambase + ramsize ||
               (SIZE_T)shared + 4 > Ctx->TcmLength) {
        st = DlBadShared;
    } else {
        ProbeWriteReceipt(Device, L"SharedFlags", ProbeTcmRd32(Ctx, shared));
        st = DlSharedOk;
    }
out:
    RtlSecureZeroMemory(seed, sizeof(seed));
    if (nvImage)
        ExFreePoolWithTag(nvImage, PROBE_TAG);
    if (nvText)
        ExFreePoolWithTag(nvText, PROBE_TAG);
    if (fw)
        ExFreePoolWithTag(fw, PROBE_TAG);
    if (fwPath)
        WdfObjectDelete(fwPath);
    if (nvPath)
        WdfObjectDelete(nvPath);
    return st;
}

/* DIRQL.  The chip has no firmware, so nothing of ours can be pending: never claim. */
BOOLEAN
ProbeEvtIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);
    if (InterlockedIncrement(&ctx->IsrCount) >= PROBE_STORM_LIMIT &&
        InterlockedExchange(&ctx->GuardQueued, 1) == 0) {
        /* A level storm re-enters this CPU at every EOI: run the guard elsewhere. */
        (VOID)KeInsertQueueDpc(&ctx->GuardDpc[KeGetCurrentProcessorNumberEx(NULL) == 0 ? 1 : 0],
                               NULL, NULL);
    }
    return FALSE;
}

/* DISPATCH_LEVEL on another CPU: mask the function's INTx at its Command register. */
VOID
ProbeGuardDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    PPROBE_CONTEXT ctx = (PPROBE_CONTEXT)Context;
    ULONG cmdsts = 0;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (!ctx || !ctx->BusValid)
        return;
    if (NT_SUCCESS(ProbeConfigRead32(ctx, 0x04, &cmdsts)))
        (VOID)ProbeConfigWrite16(ctx, 0x04, (USHORT)((cmdsts & 0xffffu) | PCI_CMD_INTX_DISABLE));
    InterlockedExchange(&ctx->StormGuard, 1);
}

/* PASSIVE_LEVEL one-shot: receipt after 10 s, then after 60 s. */
VOID
ProbeEvtTimer(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PPROBE_CONTEXT ctx = ProbeGetContext(device);
    ULONG cmdsts = 0;
    ULONG count = (ULONG)InterlockedCompareExchange(&ctx->IsrCount, 0, 0);
    ctx->TimerShot++;
    ProbeWriteReceipt(device, ctx->TimerShot == 1 ? L"IsrCount10s" : L"IsrCount60s", count);
    ProbeWriteReceipt(device, L"StormGuard", (ULONG)InterlockedCompareExchange(&ctx->StormGuard, 0, 0));
    if (ctx->BusValid && NT_SUCCESS(ProbeConfigRead32(ctx, 0x04, &cmdsts)))
        ProbeWriteReceipt(device, L"CmdStatusAfter", cmdsts);
    if (ctx->TimerShot == 1)
        (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_SEC(50));
}

NTSTATUS
ProbeEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    PAGED_CODE();
    if (ctx->Interrupt && ctx->Timer && ctx->TimerShot == 0)
        (VOID)WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_SEC(10));
    return STATUS_SUCCESS;
}

/* Connect the line interrupt only when the function does not already assert INTx. */
static VOID ProbeConnectInterrupt(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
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
        ProbeWriteReceipt(Device, L"InterruptConnected", 0);
        return;
    }
    ProbeWriteReceipt(Device, L"InterruptRawVector", raw->u.Interrupt.Vector);
    ProbeWriteReceipt(Device, L"InterruptFlags", raw->Flags);
    ProbeWriteReceipt(Device, L"InterruptShare", raw->ShareDisposition);
    (VOID)ProbeConfigRead32(Ctx, 0x04, &cmdsts);
    ProbeWriteReceipt(Device, L"CmdStatusBefore", cmdsts);
    if ((cmdsts >> 16) & PCI_STS_INTX_PENDING) {
        ProbeWriteReceipt(Device, L"InterruptConnected", 0);
        ProbeWriteReceipt(Device, L"IntxPendingAtStart", 1);
        return;
    }
    ProbeWriteReceipt(Device, L"IntxPendingAtStart", 0);
    WDF_INTERRUPT_CONFIG_INIT(&config, ProbeEvtIsr, NULL);
    config.InterruptRaw = raw;
    config.InterruptTranslated = tr;
    status = WdfInterruptCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->Interrupt);
    if (!NT_SUCCESS(status))
        Ctx->Interrupt = NULL;
    ProbeWriteReceipt(Device, L"InterruptCreateStatus", (ULONG)status);
    ProbeWriteReceipt(Device, L"InterruptConnected", NT_SUCCESS(status) ? 1u : 0u);
}

NTSTATUS
ProbeEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                        _In_ WDFCMRESLIST ResourcesTranslated)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR bar0 = NULL;
    ULONG i, count, window = 0, chipRaw, ids = 0;
    const bcm_chip_desc *desc;
    bcm_chipid chip;
    NTSTATUS status;
    PROBE_STATUS verdict;

    PAGED_CODE();

    ProbeWriteReceipt(Device, L"ProbeVersion", PROBE_VERSION);
    ProbeWriteReceipt(Device, L"ChipTableVersion", BCM_CHIP_TABLE_VERSION);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d && d->Type == CmResourceTypeMemory) {
            bar0 = d;
            break;
        }
    }
    if (!bar0) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBar0);
        return STATUS_SUCCESS;
    }
    /* TCM: the next memory resource after BAR0 (brcmfmac pci_resource 2) */
    for (i = i + 1; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d && d->Type == CmResourceTypeMemory) {
            ProbeWriteReceipt(Device, L"TcmBarRawLength", d->u.Memory.Length);
            ctx->Tcm = MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            ctx->TcmLength = ctx->Tcm ? d->u.Memory.Length : 0;
            break;
        }
    }

    status = WdfFdoQueryForInterface(Device, &GUID_BUS_INTERFACE_STANDARD,
                                     (PINTERFACE)&ctx->Bus, sizeof(ctx->Bus), 1, NULL);
    if (!NT_SUCCESS(status)) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBusInterface);
        return STATUS_SUCCESS;
    }
    ctx->BusValid = TRUE;

    /* BT-1: the Bluetooth function binds for its receipt and line interrupt only. */
    if (NT_SUCCESS(ProbeConfigRead32(ctx, 0, &ids)) && (ids & 0xffffu) == BCM_PCI_VENDOR_BROADCOM &&
        bcm_chip_by_bt_device((uint16_t)(ids >> 16)) != NULL) {
        ULONG cmdsts = 0;
        ProbeWriteReceipt(Device, L"PciDevice", ids);
        (VOID)ProbeConfigRead32(ctx, 0x04, &cmdsts);
        ProbeWriteReceipt(Device, L"CmdStatus", cmdsts);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeBluetoothFunction);
        ProbeConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);
        return STATUS_SUCCESS;
    }

    /* Vendor (low 16) and device (high 16) ID select the chip-table row. */
    if (!NT_SUCCESS(ProbeConfigRead32(ctx, 0, &ids)) ||
        (ids & 0xffffu) != BCM_PCI_VENDOR_BROADCOM ||
        (desc = bcm_chip_by_wlan_device((uint16_t)(ids >> 16))) == NULL) {
        ProbeWriteReceipt(Device, L"PciDevice", ids);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeUnknownDevice);
        return STATUS_SUCCESS;
    }
    ProbeWriteReceipt(Device, L"PciDevice", ids);

    /* BAR0: the 4 KiB backplane window plus the fixed PCIe2 core view (rev 5 needs
     * BCM_PCIE_BAR0_MIN_MAP; brcmfmac maps 32 KiB). */
    ctx->Bar0Length = bar0->u.Memory.Length < 0x8000u ? bar0->u.Memory.Length : 0x8000u;
    if (ctx->Bar0Length < BCM_PCIE_BAR0_WINDOW_SIZE) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeNoBar0);
        return STATUS_SUCCESS;
    }
    ctx->Bar0 = MmMapIoSpaceEx(bar0->u.Memory.Start, ctx->Bar0Length,
                               PAGE_READWRITE | PAGE_NOCACHE);
    if (!ctx->Bar0) {
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeMapFailed);
        return STATUS_SUCCESS;
    }

    if (!NT_SUCCESS(ProbeConfigWrite32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, desc->enum_base)) ||
        !NT_SUCCESS(ProbeConfigRead32(ctx, BCM_PCIE_CFG_BAR0_WINDOW, &window)) ||
        window != desc->enum_base) {
        ProbeWriteReceipt(Device, L"WindowReadback", window);
        ProbeWriteReceipt(Device, L"ProbeStatus", ProbeWindowMismatch);
        return STATUS_SUCCESS;
    }

    chipRaw = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_CC_REG_CHIPID));
    chip = bcm_chipid_decode(chipRaw);
    verdict = bcm_chipid_check(desc, chipRaw) == 0 ? ProbeOk : ProbeUnexpectedChip;

    ProbeWriteReceipt(Device, L"WindowReadback", window);
    ProbeWriteReceipt(Device, L"ChipIdRaw", chipRaw);
    ProbeWriteReceipt(Device, L"ChipId", chip.id);
    ProbeWriteReceipt(Device, L"ChipRev", chip.rev);
    ProbeWriteReceipt(Device, L"SteppingKnown", bcm_chip_stepping(desc, chip.rev) != NULL);
    ProbeWriteReceipt(Device, L"ProbeStatus", verdict);
    if (verdict == ProbeOk)
        ProbeChipInventory(Device, ctx, desc);
    ProbeConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);
    return STATUS_SUCCESS;
}

NTSTATUS
ProbeEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    /* leave a started dongle quiet: whole-chip watchdog reset, ARM halted */
    if (ctx->FwStarted && ctx->Cores && ctx->Bar0 && ctx->BusValid) {
        bcm_bp bp;
        bp.ctx = ctx;
        bp.rd32 = ProbeBpRd32;
        bp.wr32 = ProbeBpWr32;
        bp.rd16 = ProbeBpRd16;
        bp.delay_us = ProbeBpDelay;
        ctx->WindowCached = ~0u;
        (VOID)bcm_bp_watchdog_reset(&bp, ctx->Cores);
        ctx->WindowCached = ~0u;
        (VOID)bcm_bp_cr4_set_passive(&bp, ctx->Cores);
        ctx->FwStarted = FALSE;
    }
    if (ctx->Cores) {
        ExFreePoolWithTag(ctx->Cores, PROBE_TAG);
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

NTSTATUS
ProbeEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;
    WDF_TIMER_CONFIG timerConfig;
    WDF_OBJECT_ATTRIBUTES timerAttributes;
    PPROBE_CONTEXT ctx;
    NTSTATUS status;
    ULONG cpu;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = ProbeEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = ProbeEvtReleaseHardware;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = ProbeEvtD0EntryPostInterruptsEnabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, PROBE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = ProbeGetContext(device);
    for (cpu = 0; cpu < 2; cpu++) {
        KeInitializeDpc(&ctx->GuardDpc[cpu], ProbeGuardDpc, ctx);
        KeSetImportanceDpc(&ctx->GuardDpc[cpu], HighImportance);
        KeSetTargetProcessorDpc(&ctx->GuardDpc[cpu], (CCHAR)cpu);
    }
    WDF_TIMER_CONFIG_INIT(&timerConfig, ProbeEvtTimer);
    timerConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttributes);
    timerAttributes.ParentObject = device;
    timerAttributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timerConfig, &timerAttributes, &ctx->Timer);
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, ProbeEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config,
                           WDF_NO_HANDLE);
}
