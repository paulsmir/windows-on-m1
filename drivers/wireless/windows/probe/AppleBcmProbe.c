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
#include "bcm_msgbuf.h"
#include "bcm_iovar.h"
#include "bcm_escan.h"

#define PROBE_VERSION 17u
/* Rev 17 (R6, first scan): StageMask 0x1000 (after 0x400) runs one PASSIVE escan, all
 * channels, no SSID, with the regulatory state the firmware holds after R5 (no country
 * is set).  Order from brcmfmac: GET scan_ver (feature attach; version 1 if unsupported),
 * event_msgs_ext probe and SET mask {E_IF, E_ESCAN_RESULT} (27-byte WCC mask, plain
 * event_msgs if ext is unsupported), C_UP 0, SET_INFRA 1 (brcmf_config_dongle), mpc 0,
 * "escan" (scan_param v1..v4 per scan_ver, brcmf_run_escan), event buffers re-posted
 * while results stream, mpc 1 after the final status.  8 event buffers
 * (BRCMF_MSGBUF_MAX_EVENTBUF_POST).  Results are parsed in the DPC exactly as
 * brcmf_cfg80211_escan_handler accepts them; receipts are counts only: records, unique
 * BSS (by BSSID + band, in a transient table that is zeroed afterwards), per band, a
 * channel histogram and RSSI min/max.  No SSID or BSSID is ever written anywhere, the
 * parsed event buffer is zeroed before it is re-posted, and no console snapshot is
 * taken after the scan. */
#define STAGE_SCAN 0x1000u
#define PROBE_BSS_MAX 128u
#define PROBE_CHAN_MAX 64u
typedef struct PROBE_BSS_ENTRY {
    UCHAR Bssid[6];
    UCHAR Band;
    UCHAR Channel;
    SHORT Rssi;
} PROBE_BSS_ENTRY;
/* Rev 16 (after EXP2516: GET "ver" answered).  R5 = identity and regulatory data, no radio
 * activity, after the proven "ver" ioctl, as brcmf_c_preinit_dcmds (Asahi common.c):
 *   0x400 STAGE_PREINIT: GET cur_etheraddr (MacNvramApplied), SET cur_etheraddr (the
 *         platform address, as brcmfmac does when it has one), GET again (MacMatches),
 *         GET revinfo (dcmd 98), GET clmver, SET mpc 1, SET_SCAN_CHANNEL_TIME and
 *         SET_SCAN_UNASSOC_TIME 40 ms, txbf 1 (errors ignored, as brcmfmac), and two
 *         read-only answers for R6: GET country, GET event_msgs.
 *   0x800 STAGE_BLOBS (with 0x400): clmload, txcapload and calload between revinfo and
 *         clmver, exactly brcmf_c_download_blob (1400-byte dload chunks, *_status read on
 *         failure).  Files: Parameters ClmFile / TxcapFile; calibration: Parameters CalBlob
 *         (REG_BINARY, device-unique, staged like the MAC; only its length is recorded).
 *         A missing CalBlob is skipped, as brcmfmac skips a missing cal blob.
 * Every ioctl re-posts the response buffer it consumed and any consumed event buffer
 * (brcmf_msgbuf_process_ioctl_complete / process_event).  The address is never a
 * receipt: MacNvramApplied / MacMatches are 0/1.
 * Explicit DMA bound (EXP2516 bench note): Parameters DmaWindowBase / DmaWindowLength
 * (the G3c window the HV uses, staged with the address); without them the msgbuf stage
 * refuses (MsgbufStatus 7), and a common buffer outside them refuses (MsgbufStatus 8),
 * both before any ring is described to the dongle. */
#define STAGE_PREINIT 0x400u
#define STAGE_BLOBS   0x800u
/* Rev 15 (after EXP2515: rings up, one INTx claimed, but the dongle never consumed the
 * control submit ring, no completion, no DMA at all).  Two StageMask behaviour bits, each
 * one brcmfmac contract the probe did not follow, selectable per restart in one package:
 *   0x100 STAGE_DMA_IDX: when the shared flags carry DMA_INDEX, ring indices live in host
 *         memory exactly as brcmf_pcie_init_ringbuffers: a block of
 *         (max_sub + max_compl) x idx_sz x 2 in the common buffer, its four block
 *         addresses written to ring info +20/+28/+36/+44, 16-bit index values in
 *         idx_sz-byte slots (4 when DMA_2B_IDX is clear).
 *   0x200 STAGE_PREINIT_ORDER: brcmfmac order - post the ioctl-response and event buffers
 *         (bell rung) BEFORE enabling the mailbox mask and THEN hostready
 *         (brcmf_msgbuf attach -> brcmf_pcie_preinit: intr_enable, hostready).
 * Diagnostics (no behaviour change): the first MAILBOXINT values the ISR claims
 * (FirstMbInt, MbIntLog), raw ring info (RingInfoRaw, RiMax*), shared trap address and
 * a second console snapshot after the ioctl wait (FwConsoleAfter), console text up to
 * 4 KiB. */
#define STAGE_DMA_IDX        0x100u
#define STAGE_PREINIT_ORDER  0x200u
#define PROBE_TEXT_MAX       4096u
/* Rev 14 (after EXP2513: the proxy reference download boots this firmware only with the
 * platform MAC appended, V6): the NVRAM image gets "macaddr=%pM" exactly as brcmfmac's
 * brcmf_fw_add_macaddr (any macaddr line of the file is dropped).  The address comes from
 * the service Parameters value MacAddress (REG_BINARY, 6 bytes) that the bench stages
 * from the ADT /arm-io/wlan local-mac-address at run time; it is never written to a
 * receipt.  Without a valid value the download stage refuses (DownloadStatus 12 =
 * DlNoMac) instead of booting the firmware into the 83-ms stop.  Every binary/text
 * receipt that carries dongle memory is passed through bcm_redact_mac first (raw bytes
 * zeroed, text form "xx:..."); the receipt MacRedactions counts the hits.  The production
 * source of the address is firmware (Mu/ACPI), see docs/drivers/wifi-bt/MAC_ADDRESS_PATH.md. */
/* Rev 13: StageMask bit 0x80 = read the OTP AFTER the watchdog reset round trip, just
 * before the download (brcmf_pcie_probe order: chip attach/reset, then
 * brcmf_pcie_read_otp, then the download); with 0x80 the early 0x04 position is skipped. */
#define STAGE_OTP_LINUX_ORDER 0x80u
/* Rev 12 (behaviour variable after EXP2508): StageMask bit 0x40 keeps the function's link
 * power management OFF across the firmware boot: LinkCtl ASPM (bits 1:0) and Enable Clock
 * PM (bit 8, CLKREQ#) cleared before the download and not restored.  Windows enabled them
 * on the endpoint (LinkCtl 0x0142) while its writes to the root port's LinkCtl are dropped
 * by the m1n1 filter, so endpoint and root port disagree during the boot - a state Linux
 * does not have.  DevCtl2 / LinkCtl2 are recorded for the next step. */
#define STAGE_LINKPM_OFF 0x40u
#define PCI_EXP_LNKCTL_CLKPM 0x100u
/* Rev 11 (after EXP2508: guard re-seeded to 0x00BED12F, not an image constant): the 256
 * seed bytes written below the NVRAM (BCryptGenRandom entropy) are also recorded as the
 * REG_BINARY receipt SeedBytes, so the firmware's guard can be compared with them.
 * Diagnostic only: remove once the seed path is settled. */
/* Rev 10 (after EXP2507: firmware console "RO overwritten 003728df" at 83 ms): read-only
 * post-timeout image diff.  After the poll every image word is compared with the file:
 * total changed words, a per-64-KiB histogram, the first 128 changes (address, file
 * value, TCM value) and TCM 0..0xFF (the reset-vector area) as REG_BINARY receipts. */
/* Rev 9 (after EXP2506, R3 timeout): read-only download diagnostics.  Before releasing
 * the CR4, every firmware word, the NVRAM image, the seed footer and the last word are
 * read back from TCM and compared (mismatch count, first offset, expected/actual); the
 * write and verify phases are timed.  After release the CR4 agent IOCTL/RESET_CTL are
 * read back; on a timeout the last 64 KiB of RAM and the first 4 KiB after the image are
 * stored as REG_BINARY receipts (firmware console text / trap data are expected there). */
/* Rev 8 (after EXP2501): registry markers did not survive the HV panic, so every stage
 * marker is also written as one byte to the function's config 0x3C (Interrupt Line, a
 * software scratch byte); the m1n1 ECAM filter prints it on the vUART ("guest marker"),
 * which survives any guest or HV failure.  At load start the guest MAIR_EL1 is sent the
 * same way (0xA0, eight bytes low first, 0xA1) and recorded: it tells which Device memory
 * types Windows has available for MmMapIoSpaceEx(PAGE_NOCACHE), without a fault.  The
 * original 0x3C value is restored at ReleaseHardware. */
#define CFG_INTLINE 0x3c
/* Rev 7 (after EXP2499): staged, crash-attributable bring-up in one package.  The service
 * Parameters value StageMask enables stages one at a time (default 0x01 = EROM + agent
 * states only); before each stage a "Stage" marker is written and the device key is
 * flushed (ZwFlushKey), so a crash names its step.  No core register is touched before
 * its agent shows clock on and out of reset (EXP2499: CR4 bank registers read while the
 * core was still in reset -> SError storm).
 *   0x01 EROM walk, agent states, PCIe capability      0x02 CR4 passive, TCM size
 *   0x04 OTP                                           0x08 watchdog reset round trip
 *   0x10 firmware download (needs 0x02|0x08)           0x20 msgbuf: first INTx/DMA, "ver"
 */
#define STAGE_EROM     0x01u
#define STAGE_PASSIVE  0x02u
#define STAGE_OTP      0x04u
#define STAGE_WDRESET  0x08u
#define STAGE_DOWNLOAD 0x10u
#define STAGE_MSGBUF   0x20u
/* Rev 6 (R4 = G4-3/G4-4): after the firmware is up, the msgbuf host side: shared-area
 * parse + host capabilities, a firmware console snapshot, one 32-bit WDF common buffer
 * holding the five common rings (TCM indices), scratch/ring-update buffers, the line
 * interrupt claimed on PCIe2 MAILBOXINT with a DPC draining the control-complete ring,
 * hostready, ioctl-response and event buffer posts, and one ioctl GET_VAR "ver".  First
 * real INTx (the claim count) and first real DMA (the completion and the version string
 * written by the dongle into host memory). */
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
    DlNoMac = 12,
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
    /* rev 6: msgbuf host side */
    ULONG SharedAddr, ShFlags, RamSize;
    WDFDMAENABLER DmaEnabler;
    WDFCOMMONBUFFER CommonBuffer;
    PUCHAR CbVa;
    ULONGLONG CbLa;
    bcm_mb_layout Mb;
    ULONG MbIntReg, MbMaskReg, MbIntBits, H2dMb0, H2dMb1;
    volatile LONG RingsUp;
    volatile LONG Claims;
    volatile LONG D2hItems;
    volatile LONG OtherItems;
    KEVENT IoctlDone;
    bcm_mb_completion Ioctl;
    ULONG StageMask;
    UCHAR Mac[6];              /* platform address (Parameters MacAddress); never a receipt */
    BOOLEAN MacValid;
    volatile LONG MacRedactions;
    volatile LONG FirstMbInt;
    volatile LONG MbIntLogN;
    ULONG MbIntLog[8];
    ULONG TransId;
    volatile LONG EventRepost;  /* bit n: event buffer 0x100 + n consumed */
    volatile LONG WlEvents;
    /* R6 scan state: written by the DPC while ScanActive, read after ScanDone */
    volatile LONG ScanActive;
    KEVENT ScanDone;
    ULONG ScanFinal, ScanRecords, ScanEvents, ScanParseErrors, ScanEtherType, BssCount;
    PROBE_BSS_ENTRY Bss[PROBE_BSS_MAX];
    UCHAR IntLineSaved;
    BOOLEAN IntLineValid;
} PROBE_CONTEXT, *PPROBE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PROBE_CONTEXT, ProbeGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ProbeEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE ProbeEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE ProbeEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED ProbeEvtD0EntryPostInterruptsEnabled;
EVT_WDF_INTERRUPT_ISR ProbeEvtIsr;
EVT_WDF_INTERRUPT_DPC ProbeEvtDpc;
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

/* Receipts never carry the platform address: a private copy of the data is redacted
 * (bcm_redact_mac) before it is written.  Without a copy buffer nothing is written. */
static PUCHAR ProbeRedactedCopy(_In_ WDFDEVICE Device, _In_reads_bytes_(Len) const VOID *Data, _In_ ULONG Len)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(Device);
    PUCHAR copy = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, Len ? Len : 1, PROBE_TAG);
    if (!copy)
        return NULL;
    RtlCopyMemory(copy, Data, Len);
    if (ctx->MacValid)
        InterlockedAdd(&ctx->MacRedactions, (LONG)bcm_redact_mac(copy, Len, ctx->Mac));
    return copy;
}

static VOID ProbeWriteReceiptBinary(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) PVOID Data,
                                    _In_ ULONG Len)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    PUCHAR copy = ProbeRedactedCopy(Device, Data, Len);
    if (!copy)
        return;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, Name);
        (VOID)WdfRegistryAssignValue(key, &name, REG_BINARY, Len, copy);
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(copy, PROBE_TAG);
}

static ULONG ProbeMsSince(_In_ LARGE_INTEGER T0)
{
    LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);
    return f.QuadPart ? (ULONG)(((t.QuadPart - T0.QuadPart) * 1000) / f.QuadPart) : 0;
}

/* Stage marker: written and the device key flushed, so a crash leaves the step on disk
 * together with every receipt written before it. */
static VOID ProbeMarker(_In_ PPROBE_CONTEXT Ctx, _In_ UCHAR Value);

static VOID ProbeStage(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    /* vUART breadcrumb first (survives anything): Stage = value, StageDone = value | 0x80;
     * sub-step 0x100 maps to 0x40 */
    ProbeMarker(ProbeGetContext(Device), (UCHAR)((Value & 0x3fu) | ((Value & 0x100u) ? 0x40u : 0u) |
                                                 (Name[5] == L'D' ? 0x80u : 0u)));
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE | KEY_READ,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    RtlInitUnicodeString(&name, Name);
    (VOID)WdfRegistryAssignULong(key, &name, Value);
    (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
}

static ULONG ProbeStageMask(_In_ WDFDEVICE Device)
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

static VOID ProbeMarker(_In_ PPROBE_CONTEXT Ctx, _In_ UCHAR Value)
{
    /* only once the original byte is saved (it is restored at ReleaseHardware) */
    if (Ctx->BusValid && Ctx->IntLineValid)
        (VOID)Ctx->Bus.SetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Value, CFG_INTLINE, 1);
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

    Ctx->StageMask = ProbeStageMask(Device);
    ProbeWriteReceipt(Device, L"StageMaskUsed", Ctx->StageMask);
    /* guest memory-attribute table, also on the vUART: 0xA0, MAIR_EL1 bytes low first, 0xA1 */
    if (!Ctx->IntLineValid &&
        Ctx->Bus.GetBusData(Ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &Ctx->IntLineSaved, CFG_INTLINE, 1) == 1)
        Ctx->IntLineValid = TRUE;
    {
        ULONG64 mair = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 0, 10, 2, 0));
        ULONG k;
        ProbeWriteReceipt(Device, L"MairEl1Low", (ULONG)mair);
        ProbeWriteReceipt(Device, L"MairEl1High", (ULONG)(mair >> 32));
        ProbeMarker(Ctx, 0xa0);
        for (k = 0; k < 8; k++)
            ProbeMarker(Ctx, (UCHAR)(mair >> (8 * k)));
        ProbeMarker(Ctx, 0xa1);
    }
    ProbeStage(Device, L"StageDone", 0);
    ProbeStage(Device, L"Stage", STAGE_EROM);
    cores = (bcm_bp_cores *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*cores), PROBE_TAG);
    if (!cores) {
        ProbeWriteReceipt(Device, L"EromStatus", (ULONG)BCM_BP_ERR_RANGE);
        return;
    }
    r = bcm_bp_erom_scan(&bp, Desc->enum_base, cores);
    ProbeWriteReceipt(Device, L"EromStatus", (ULONG)r);
    ProbeWriteReceipt(Device, L"CoreCount", cores->count);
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
            ProbeWriteReceipt(Device, named[i].rev, c ? c->rev : 0xffffffffu);
            ProbeWriteReceipt(Device, named[i].base, c ? c->base : 0);
            if (c && c->wrap) {
                ProbeWriteReceipt(Device, named[i].ioctl, bcm_bp_core_ioctl(&bp, c));
                ProbeWriteReceipt(Device, named[i].rst, bcm_bp_core_resetctl(&bp, c));
            }
        }
    }
    ProbeStage(Device, L"StageDone", STAGE_EROM);

    cap = ProbeFindCap(Ctx, PCI_CAP_ID_EXP);
    ProbeWriteReceipt(Device, L"PcieCap", cap);
    if (cap && NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 4, &v)))
        ProbeWriteReceipt(Device, L"DevCapFlr", (v & PCI_EXP_DEVCAP_FLR) ? 1u : 0u);
    if (cap && NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 8, &v)))
        ProbeWriteReceipt(Device, L"DevCtlSta", v);
    if (r != BCM_BP_OK) {
        ExFreePoolWithTag(cores, PROBE_TAG);
        return;
    }
    cr4 = bcm_bp_find(cores, BCM_COREID_ARM_CR4);
    Ctx->Cores = cores; /* kept for the release-time reset */

    /* 0x02: CR4 halted out of reset with its clock on (brcmf_chip_set_passive), then the
     * TCM size from its bank registers - only once its agent shows it accessible */
    if ((Ctx->StageMask & STAGE_PASSIVE) && cr4) {
        ProbeStage(Device, L"Stage", STAGE_PASSIVE);
        (VOID)bcm_bp_cr4_set_passive(&bp, cores);
        ProbeWriteReceipt(Device, L"Cr4IoctlPassive", bcm_bp_core_ioctl(&bp, cr4));
        ProbeWriteReceipt(Device, L"Cr4ResetCtlPassive", bcm_bp_core_resetctl(&bp, cr4));
        ProbeWriteReceipt(Device, L"Cr4Accessible", (ULONG)bcm_bp_core_accessible(&bp, cr4));
        ProbeStage(Device, L"Stage", STAGE_PASSIVE | 0x100u); /* bank registers next */
        Ctx->RamSize = bcm_bp_cr4_ramsize(&bp, cr4);
        ProbeWriteReceipt(Device, L"TcmRamSize", Ctx->RamSize);
        ProbeWriteReceipt(Device, L"TcmRamBase", Desc->tcm_rambase);
        ProbeStage(Device, L"StageDone", STAGE_PASSIVE);
    }

    /* 0x04: OTP from the table's core, only when that core is accessible */
    if ((Ctx->StageMask & STAGE_OTP) && !(Ctx->StageMask & STAGE_OTP_LINUX_ORDER)) {
        ProbeStage(Device, L"Stage", STAGE_OTP);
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
        ProbeStage(Device, L"StageDone", STAGE_OTP);
    }

    /* 0x08: whole-chip watchdog reset round trip (ASPM off around it), CR4 passive again */
    if (Ctx->StageMask & STAGE_WDRESET) {
        ProbeStage(Device, L"Stage", STAGE_WDRESET);
        if (cap)
            (VOID)ProbeConfigRead32(Ctx, cap + 0x10, &lnkctl);
        ProbeWriteReceipt(Device, L"LinkCtlBefore", lnkctl);
        if (cap)
            (VOID)ProbeConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & ~PCI_EXP_LNKCTL_ASPM & 0xffffu));
        r = bcm_bp_watchdog_reset(&bp, cores);
        ProbeWriteReceipt(Device, L"WdResetStatus", (ULONG)r);
        Ctx->WindowCached = ~0u;
        if (cap)
            (VOID)ProbeConfigWrite16(Ctx, cap + 0x10, (USHORT)(lnkctl & 0xffffu));
        (VOID)ProbeConfigRead32(Ctx, 0x04, &cmd);
        ProbeWriteReceipt(Device, L"CmdStatusAfterReset", cmd);
        (VOID)ProbeConfigRead32(Ctx, 0x10, &v);
        ProbeWriteReceipt(Device, L"Bar0AfterReset", v);
        ProbeStage(Device, L"Stage", STAGE_WDRESET | 0x100u); /* first backplane read after reset */
        chipAfter = ProbeBpRd32(Ctx, Desc->enum_base + BCM_CC_REG_CHIPID);
        ProbeWriteReceipt(Device, L"ChipIdAfterReset", chipAfter);
        ProbeWriteReceipt(Device, L"WdResetChipOk", bcm_chipid_check(Desc, chipAfter) == 0 ? 1u : 0u);
        if (cr4 && bcm_chipid_check(Desc, chipAfter) == 0) {
            (VOID)bcm_bp_cr4_set_passive(&bp, cores);
            ProbeWriteReceipt(Device, L"Cr4AccessibleAfterReset", (ULONG)bcm_bp_core_accessible(&bp, cr4));
        }
        ProbeStage(Device, L"StageDone", STAGE_WDRESET);
    }

    /* 0x80: OTP after the reset round trip (Linux order), right before the download */
    if (Ctx->StageMask & STAGE_OTP_LINUX_ORDER) {
        ProbeStage(Device, L"Stage", STAGE_OTP_LINUX_ORDER);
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
        ProbeStage(Device, L"StageDone", STAGE_OTP_LINUX_ORDER);
    }

    /* 0x40: endpoint link PM off for the firmware boot (single variable vs. 0x1F) */
    if (cap) {
        ULONG v2 = 0;
        if (NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 0x28, &v2)))
            ProbeWriteReceipt(Device, L"DevCtl2Sta2", v2);
        if (NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 0x30, &v2)))
            ProbeWriteReceipt(Device, L"LinkCtl2Sta2", v2);
        if (NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 0x10, &v2)))
            ProbeWriteReceipt(Device, L"LinkCtlAtDownload", v2);
        if (Ctx->StageMask & STAGE_LINKPM_OFF) {
            ProbeStage(Device, L"Stage", STAGE_LINKPM_OFF);
            (VOID)ProbeConfigWrite16(Ctx, cap + 0x10,
                                     (USHORT)(v2 & ~(PCI_EXP_LNKCTL_ASPM | PCI_EXP_LNKCTL_CLKPM) & 0xffffu));
            if (NT_SUCCESS(ProbeConfigRead32(Ctx, cap + 0x10, &v2)))
                ProbeWriteReceipt(Device, L"LinkCtlLinkPmOff", v2);
            ProbeStage(Device, L"StageDone", STAGE_LINKPM_OFF);
        }
    }

    /* 0x10: firmware download (needs the CR4 passive state and a fresh reset) */
    if ((Ctx->StageMask & (STAGE_DOWNLOAD | STAGE_PASSIVE | STAGE_WDRESET)) ==
        (STAGE_DOWNLOAD | STAGE_PASSIVE | STAGE_WDRESET)) {
        ProbeStage(Device, L"Stage", STAGE_DOWNLOAD);
        ProbeWriteReceipt(Device, L"DownloadStatus", (ULONG)ProbeDownload(Device, Ctx, Desc, &bp));
        ProbeStage(Device, L"StageDone", STAGE_DOWNLOAD);
    }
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

/* Parameters MacAddress: REG_BINARY of exactly 6 bytes, a unicast address that is not
 * all-zero.  The value itself is never written anywhere. */
static BOOLEAN ProbeParamMac(_In_ WDFDRIVER Driver, _Out_writes_bytes_(6) UCHAR *Mac)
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

/* PASSIVE_LEVEL (PrepareHardware): one 32-bit WDF common buffer for the msgbuf rings and
 * buffers; its logical address is the guest IPA, translated by the G3c identity DART
 * window (Windows has no IOMMU description for the port). */
static VOID ProbeDmaAlloc(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx, _In_ ULONG ShVersion)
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
    ProbeWriteReceipt(Device, L"CommonBufferStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        Ctx->CommonBuffer = NULL;
        return;
    }
    Ctx->CbVa = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(Ctx->CommonBuffer);
    Ctx->CbLa = (ULONGLONG)WdfCommonBufferGetAlignedLogicalAddress(Ctx->CommonBuffer).QuadPart;
}

/* R3: per-load reset, then the brcmfmac PCIe firmware download and shared-area poll. */
static DOWNLOAD_STATUS ProbeDownload(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx,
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
    cfg = ProbePcie2Rd(Ctx, mbInt);
    if (cfg != 0xffffffffu)
        ProbePcie2Wr(Ctx, mbInt, cfg);

    if (!NT_SUCCESS(ProbeParamPath(WdfDeviceGetDriver(Device), L"FirmwareFile", &fwPath)) ||
        !NT_SUCCESS(ProbeParamPath(WdfDeviceGetDriver(Device), L"NvramFile", &nvPath))) {
        st = DlNoFiles;
        goto out;
    }
    /* EXP2513: without the platform MAC this firmware stops at ~83 ms; refuse instead */
    Ctx->MacValid = ProbeParamMac(WdfDeviceGetDriver(Device), Ctx->Mac);
    ProbeWriteReceipt(Device, L"MacPresent", Ctx->MacValid ? 1u : 0u);
    if (!Ctx->MacValid) {
        st = DlNoMac;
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
    if (bcm_nvram_build_image_mac((const char *)nvText, nvTextLen, Ctx->Mac, nvImage, cap, &nvLen) != BCM_NVRAM_OK ||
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
    t0 = KeQueryPerformanceCounter(NULL);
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
    ProbeWriteReceiptBinary(Device, L"SeedBytes", seed, sizeof(seed));
    ProbeWriteReceipt(Device, L"SeedFooterAddr", plan.seed_footer_addr);
    ProbeTcmZero(Ctx, plan.clear_from, plan.clear_to);
    ProbeWriteReceipt(Device, L"DlWriteMs", ProbeMsSince(t0));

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
                ULONG act = ProbeTcmRd32(Ctx, chk[k].addr + i);
                if (act != exp) {
                    if (firstOff == 0xffffffffu) {
                        firstOff = chk[k].addr + i;
                        firstExp = exp;
                        firstAct = act;
                    }
                    kbad++;
                }
            }
            ProbeWriteReceipt(Device, chk[k].name, kbad);
            bad += kbad;
        }
        ProbeWriteReceipt(Device, L"VerifyBadTotal", bad);
        ProbeWriteReceipt(Device, L"VerifyFirstBadAddr", firstOff);
        ProbeWriteReceipt(Device, L"VerifyFirstBadExp", firstExp);
        ProbeWriteReceipt(Device, L"VerifyFirstBadAct", firstAct);
        ProbeWriteReceipt(Device, L"VerifySeedWord0", ProbeTcmRd32(Ctx, plan.seed_addr));
    }
    ProbeWriteReceipt(Device, L"DlVerifyMs", ProbeMsSince(t0));
    before = ProbeTcmRd32(Ctx, plan.last_word);
    ProbeWriteReceipt(Device, L"LastWordBefore", before);

    /* exit download state: reset vector to TCM 0, release the ARM */
    ProbeWriteReceipt(Device, L"ResetVector", (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) |
                                                 ((ULONG)fw[3] << 24));
    WRITE_REGISTER_ULONG((volatile ULONG *)Ctx->Tcm,
                         (ULONG)fw[0] | ((ULONG)fw[1] << 8) | ((ULONG)fw[2] << 16) | ((ULONG)fw[3] << 24));
    ProbeWriteReceipt(Device, L"TcmWord0AfterVector", ProbeTcmRd32(Ctx, 0));
    (VOID)bcm_bp_cr4_set_active(Bp, Ctx->Cores);
    Ctx->FwStarted = TRUE;
    ProbeWriteReceipt(Device, L"Cr4IoctlAfterRelease", bcm_bp_core_ioctl(Bp, cr4));
    ProbeWriteReceipt(Device, L"Cr4ResetCtlAfterRelease", bcm_bp_core_resetctl(Bp, cr4));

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
    ProbeWriteReceipt(Device, L"Cr4IoctlAfterPoll", bcm_bp_core_ioctl(Bp, cr4));
    ProbeWriteReceipt(Device, L"Cr4ResetCtlAfterPoll", bcm_bp_core_resetctl(Bp, cr4));
    if (shared == before) {
        st = DlTimeout;
        /* status-6 rung: RAM tail (console/trap area) and the 4 KiB after the image */
        {
            ULONG tailLen = 0x10000, headLen = 0x1000, i;
            PULONG tbuf = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, tailLen, PROBE_TAG);
            if (tbuf) {
                ULONG from = Desc->tcm_rambase + ramsize - tailLen;
                for (i = 0; i < tailLen / 4; i++)
                    tbuf[i] = ProbeTcmRd32(Ctx, from + 4 * i);
                ProbeWriteReceipt(Device, L"DumpTailAddr", from);
                ProbeWriteReceiptBinary(Device, L"DumpTail", tbuf, tailLen);
                for (i = 0; i < headLen / 4; i++)
                    tbuf[i] = ProbeTcmRd32(Ctx, ((plan.fw_addr + fwLen + 3) & ~3u) + 4 * i);
                ProbeWriteReceipt(Device, L"DumpAfterFwAddr", (plan.fw_addr + fwLen + 3) & ~3u);
                ProbeWriteReceiptBinary(Device, L"DumpAfterFw", tbuf, headLen);
                for (i = 0; i < 0x100 / 4; i++)
                    tbuf[i] = ProbeTcmRd32(Ctx, 4 * i);
                ProbeWriteReceiptBinary(Device, L"DumpTcm0", tbuf, 0x100);
                ExFreePoolWithTag(tbuf, PROBE_TAG);
            }
        }
        /* post-timeout image diff: which words did the running firmware (or anyone) change */
        {
            ULONG nb = (fwLen + 0xffffu) >> 16, i, changed = 0, nlist = 0;
            PULONG hist = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, nb * sizeof(ULONG), PROBE_TAG);
            PULONG list = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, 128 * 3 * sizeof(ULONG), PROBE_TAG);
            if (hist && list) {
                for (i = 0; i + 4 <= fwLen; i += 4) {
                    ULONG exp = (ULONG)fw[i] | ((ULONG)fw[i + 1] << 8) | ((ULONG)fw[i + 2] << 16) |
                                ((ULONG)fw[i + 3] << 24);
                    ULONG act = ProbeTcmRd32(Ctx, plan.fw_addr + i);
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
                ProbeWriteReceipt(Device, L"PostChangedWords", changed);
                ProbeWriteReceiptBinary(Device, L"PostChangedHist64K", hist, nb * sizeof(ULONG));
                ProbeWriteReceiptBinary(Device, L"PostChangedFirst128", list, nlist * 3 * sizeof(ULONG));
            }
            if (hist)
                ExFreePoolWithTag(hist, PROBE_TAG);
            if (list)
                ExFreePoolWithTag(list, PROBE_TAG);
        }
    } else if (shared < Desc->tcm_rambase || shared >= Desc->tcm_rambase + ramsize ||
               (SIZE_T)shared + 4 > Ctx->TcmLength) {
        st = DlBadShared;
    } else {
        ProbeWriteReceipt(Device, L"SharedFlags", ProbeTcmRd32(Ctx, shared));
        Ctx->SharedAddr = shared;
        Ctx->RamSize = ramsize;
        Ctx->Pcie2Rev = pcie->rev;
        ProbeDmaAlloc(Device, Ctx, ProbeTcmRd32(Ctx, shared) & BCM_SH_VERSION_MASK);
        st = DlSharedOk;
    }
out:
    RtlSecureZeroMemory(seed, sizeof(seed));
    ProbeWriteReceipt(Device, L"MacRedactions", (ULONG)InterlockedCompareExchange(&Ctx->MacRedactions, 0, 0));
    if (nvImage) {
        RtlSecureZeroMemory(nvImage, cap); /* carries the platform address */
        ExFreePoolWithTag(nvImage, PROBE_TAG);
    }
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

/* DIRQL.  Before the rings are up nothing of ours can be pending: never claim.  With the
 * rings up, claim exactly when the dongle's MAILBOXINT is non-zero: mask the mailbox
 * (the level line drops) and leave the work to the DPC.  Unclaimed entries still feed
 * the storm guard (the line is shared with the Bluetooth function). */
BOOLEAN
ProbeEvtIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);
    if (InterlockedCompareExchange(&ctx->RingsUp, 0, 0)) {
        ULONG st = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbIntReg));
        if (st != 0 && st != 0xffffffffu) {
            LONG n;
            WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->Bar0 + BCM_PCIE_BAR0_PCIE2 + ctx->MbMaskReg), 0);
            (VOID)InterlockedCompareExchange(&ctx->FirstMbInt, (LONG)st, 0);
            n = InterlockedIncrement(&ctx->MbIntLogN);
            if (n >= 1 && n <= 8)
                ctx->MbIntLog[n - 1] = st;
            InterlockedIncrement(&ctx->Claims);
            (VOID)WdfInterruptQueueDpcForIsr(Interrupt);
            return TRUE;
        }
    }
    if (InterlockedIncrement(&ctx->IsrCount) >= PROBE_STORM_LIMIT &&
        InterlockedExchange(&ctx->GuardQueued, 1) == 0) {
        /* A level storm re-enters this CPU at every EOI: run the guard elsewhere. */
        (VOID)KeInsertQueueDpc(&ctx->GuardDpc[KeGetCurrentProcessorNumberEx(NULL) == 0 ? 1 : 0],
                               NULL, NULL);
    }
    return FALSE;
}

static USHORT ProbeTcmRd16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Off)
{
    return READ_REGISTER_USHORT((volatile USHORT *)((PUCHAR)Ctx->Tcm + Off));
}
static VOID ProbeTcmWr16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Off, _In_ USHORT V)
{
    WRITE_REGISTER_USHORT((volatile USHORT *)((PUCHAR)Ctx->Tcm + Off), V);
}
static VOID ProbeTcmWr32(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Off, _In_ ULONG V)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Off), V);
}

/* Ring index access: TCM (brcmf_pcie_read/write_tcm16) or the host index region in the
 * common buffer (brcmf_pcie_read/write_idx), per the layout's idx_host. */
static USHORT ProbeIdxRd16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Addr)
{
    if (Ctx->Mb.idx_host) {
        KeMemoryBarrier();
        return *(volatile USHORT *)(Ctx->CbVa + Ctx->Mb.idx_off + Addr);
    }
    return ProbeTcmRd16(Ctx, Addr);
}
static VOID ProbeIdxWr16(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Addr, _In_ USHORT V)
{
    if (Ctx->Mb.idx_host) {
        *(volatile USHORT *)(Ctx->CbVa + Ctx->Mb.idx_off + Addr) = V;
        KeMemoryBarrier();
        return;
    }
    ProbeTcmWr16(Ctx, Addr, V);
}

/* DISPATCH_LEVEL (DPC): one firmware event while the R6 scan runs. */
static VOID ProbeScanEvent(_In_ PPROBE_CONTEXT Ctx, _In_reads_bytes_(Len) const UCHAR *Buf, _In_ ULONG Len)
{
    bcm_event ev;
    bcm_bss b;
    ULONG i;
    Ctx->ScanEvents++;
    if (bcm_event_parse(Buf, Len, &ev) != 0) {
        Ctx->ScanParseErrors++;
        return;
    }
    if (!Ctx->ScanEtherType)
        Ctx->ScanEtherType = ev.ethertype;
    if (ev.event_type != BCM_E_ESCAN_RESULT)
        return;
    if (ev.status != BCM_E_STATUS_PARTIAL) {
        Ctx->ScanFinal = ev.status;
        InterlockedExchange(&Ctx->ScanActive, 0);
        KeSetEvent(&Ctx->ScanDone, IO_NO_INCREMENT, FALSE);
        return;
    }
    if (bcm_escan_result_parse(ev.data, ev.datalen, &b) != 0) {
        Ctx->ScanParseErrors++;
        return;
    }
    Ctx->ScanRecords++;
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

/* DISPATCH_LEVEL: acknowledge MAILBOXINT, drain the control-complete ring, unmask. */
VOID
ProbeEvtDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    PPROBE_CONTEXT ctx = ProbeGetContext(WdfInterruptGetDevice(Interrupt));
    bcm_mb_ring *cc = &ctx->Mb.ring[BCM_RING_CTRL_COMPLETE];
    ULONG st, n;
    UNREFERENCED_PARAMETER(AssociatedObject);
    if (!InterlockedCompareExchange(&ctx->RingsUp, 0, 0))
        return;
    st = ProbePcie2Rd(ctx, ctx->MbIntReg);
    if (st && st != 0xffffffffu)
        ProbePcie2Wr(ctx, ctx->MbIntReg, st);
    cc->w = ProbeIdxRd16(ctx, cc->w_idx_addr);
    if (cc->w >= cc->max_item)
        cc->w = cc->r; /* bus noise: ignore */
    for (n = bcm_mb_ring_avail(cc); n; n--) {
        bcm_mb_completion d;
        bcm_mb_decode(ctx->CbVa + bcm_mb_ring_read_slot(cc), &d);
        InterlockedIncrement(&ctx->D2hItems);
        if (d.msgtype == BCM_MSG_IOCTL_CMPLT) {
            ctx->Ioctl = d;
            KeSetEvent(&ctx->IoctlDone, IO_NO_INCREMENT, FALSE);
        } else if (d.msgtype == BCM_MSG_WL_EVENT) {
            if (d.request_id >= 0x100u && d.request_id < 0x100u + BCM_MB_POSTED_EVENT) {
                PUCHAR eb = ctx->CbVa + ctx->Mb.event_buf_off[d.request_id - 0x100u];
                if (InterlockedCompareExchange(&ctx->ScanActive, 0, 0))
                    ProbeScanEvent(ctx, eb, d.event_len < BCM_MB_CTRL_BUF_LEN ? d.event_len : BCM_MB_CTRL_BUF_LEN);
                RtlZeroMemory(eb, BCM_MB_CTRL_BUF_LEN); /* no SSID/BSSID lingers in a re-posted buffer */
                InterlockedOr(&ctx->EventRepost, (LONG)(1u << (d.request_id - 0x100u)));
            }
            InterlockedIncrement(&ctx->WlEvents);
            InterlockedIncrement(&ctx->OtherItems);
        } else {
            InterlockedIncrement(&ctx->OtherItems);
        }
        bcm_mb_ring_consume(cc, 1);
    }
    ProbeIdxWr16(ctx, cc->r_idx_addr, (USHORT)cc->r);
    ProbePcie2Wr(ctx, ctx->MbMaskReg, ctx->MbIntBits);
}

/* REG_SZ receipt from device-written ASCII (printable bytes only, bounded). */
static VOID ProbeWriteReceiptText(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) const UCHAR *SrcRaw,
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
    red = ProbeRedactedCopy(Device, SrcRaw, Len);
    if (!red)
        return;
    Src = red;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        ExFreePoolWithTag(red, PROBE_TAG);
        return;
    }
    wide = (PWCHAR)ExAllocatePool2(POOL_FLAG_PAGED, (PROBE_TEXT_MAX + 1) * sizeof(WCHAR), PROBE_TAG);
    if (wide) {
        for (i = 0; i < Len && Src[i]; i++)
            wide[i] = (Src[i] >= 0x20 && Src[i] < 0x7f) ? (WCHAR)Src[i] : (Src[i] == '\n' ? L'|' : L'.');
        wide[i] = L'\0';
        RtlInitUnicodeString(&name, Name);
        RtlInitUnicodeString(&value, wide);
        (VOID)WdfRegistryAssignUnicodeString(key, &name, &value);
        ExFreePoolWithTag(wide, PROBE_TAG);
    }
    WdfRegistryClose(key);
    ExFreePoolWithTag(red, PROBE_TAG);
}

static VOID ProbeRingBell(_In_ PPROBE_CONTEXT Ctx, _In_ bcm_mb_ring *Ring)
{
    ProbeIdxWr16(Ctx, Ring->w_idx_addr, (USHORT)Ring->w);
    ProbePcie2Wr(Ctx, Ctx->H2dMb0, 1);
}

/* Firmware console ring tail (TCM text ring), redacted by the text receipt writer. */
static VOID ProbeConsoleTail(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx, _In_ PCWSTR Name)
{
    ULONG con = ProbeTcmRd32(Ctx, Ctx->SharedAddr + BCM_SH_CONSOLE_ADDR), buf, size, widx, take, i;
    UCHAR *txt;
    if (!con || (SIZE_T)con + 20 > Ctx->TcmLength)
        return;
    buf = ProbeTcmRd32(Ctx, con + 8);
    size = ProbeTcmRd32(Ctx, con + 12);
    widx = ProbeTcmRd32(Ctx, con + 16);
    if (!size || size > 0x10000 || widx >= size || (SIZE_T)buf + size > Ctx->TcmLength)
        return;
    txt = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, PROBE_TEXT_MAX, PROBE_TAG);
    if (!txt)
        return;
    take = size < PROBE_TEXT_MAX - 1 ? size : PROBE_TEXT_MAX - 1;
    for (i = 0; i < take; i++)
        txt[i] = READ_REGISTER_UCHAR((volatile UCHAR *)((PUCHAR)Ctx->Tcm + buf + (widx + size - take + i) % size));
    txt[take] = 0;
    ProbeWriteReceiptText(Device, Name, txt, take);
    ExFreePoolWithTag(txt, PROBE_TAG);
}

static BOOLEAN ProbeParamUlong(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _Out_ ULONG *Value)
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
static VOID ProbePostBuffers(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG IoctlMask, _In_ ULONG EventMask)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    ULONG i, posted = 0;
    cs->r = ProbeIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item)
        return;
    for (i = 0; i < BCM_MB_POSTED_IOCTL + BCM_MB_POSTED_EVENT && bcm_mb_ring_space(cs); i++) {
        BOOLEAN ev = i >= BCM_MB_POSTED_IOCTL;
        ULONG k = ev ? i - BCM_MB_POSTED_IOCTL : i;
        if (!((ev ? EventMask : IoctlMask) & (1u << k)))
            continue;
        bcm_mb_encode_buf_post(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, ev,
                               ev ? 0x100u + k : 1u + k,
                               Ctx->CbLa + (ev ? Ctx->Mb.event_buf_off[k] : Ctx->Mb.ioctl_buf_off[k]),
                               (uint16_t)BCM_MB_CTRL_BUF_LEN);
        bcm_mb_ring_commit(cs, 1);
        posted++;
    }
    if (posted) {
        KeMemoryBarrier();
        ProbeRingBell(Ctx, cs);
    }
}

/* PASSIVE: one ioctl as brcmf_msgbuf_tx_ioctl + query_dcmd (input = output length = Len,
 * input capped at the request buffer), then the consumed response buffer and any consumed
 * event buffers are re-posted.  Returns STATUS_SUCCESS only for a completion with the
 * matching transaction id; *FwStatus is the dongle's status (0 = OK). */
static NTSTATUS ProbeIoctl(_In_ PPROBE_CONTEXT Ctx, _In_ ULONG Cmd, _In_reads_bytes_(Len) const UCHAR *Buf,
                           _In_ ULONG Len, _Out_writes_bytes_opt_(OutCap) UCHAR *Out, _In_ ULONG OutCap,
                           _Out_ LONG *FwStatus, _Out_ ULONG *RespLen)
{
    bcm_mb_ring *cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    PUCHAR req = Ctx->CbVa + Ctx->Mb.ioctl_req_off;
    ULONG inLen = Len < BCM_MB_IOCTL_REQ_LEN ? Len : BCM_MB_IOCTL_REQ_LEN, id, len;
    USHORT trans;
    LARGE_INTEGER timeout;
    NTSTATUS status;
    *FwStatus = 0;
    *RespLen = 0;
    if (Len > 0xffffu)
        return STATUS_INVALID_PARAMETER;
    cs->r = ProbeIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item || bcm_mb_ring_space(cs) < 1)
        return STATUS_DEVICE_BUSY;
    trans = (USHORT)(++Ctx->TransId & 0xffffu);
    RtlZeroMemory(req, BCM_MB_IOCTL_REQ_LEN);
    RtlCopyMemory(req, Buf, inLen);
    KeClearEvent(&Ctx->IoctlDone);
    bcm_mb_encode_ioctl(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, Cmd, trans,
                        (uint16_t)inLen, (uint16_t)Len, Ctx->CbLa + Ctx->Mb.ioctl_req_off);
    bcm_mb_ring_commit(cs, 1);
    KeMemoryBarrier();
    ProbeRingBell(Ctx, cs);
    timeout.QuadPart = -2000LL * 10000;
    status = KeWaitForSingleObject(&Ctx->IoctlDone, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS)
        return STATUS_IO_TIMEOUT;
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
        ProbePostBuffers(Ctx, 1u << (id - 1), (ULONG)InterlockedExchange(&Ctx->EventRepost, 0));
    }
    return Ctx->Ioctl.trans_id == trans ? STATUS_SUCCESS : STATUS_REQUEST_ABORTED;
}

/* Receipts <Name>Wait (NTSTATUS) and <Name>Fw (dongle status). */
static VOID ProbeStepReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR WaitName, _In_ PCWSTR FwName,
                             _In_ NTSTATUS Wait, _In_ LONG Fw)
{
    ProbeWriteReceipt(Device, WaitName, (ULONG)Wait);
    ProbeWriteReceipt(Device, FwName, (ULONG)Fw);
}

/* brcmf_c_download_blob: 1400-byte chunks; on a failure read <statvar>. */
static VOID ProbeBlob(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx, _In_ UCHAR *Io, _In_ ULONG IoCap,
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
        st = ProbeIoctl(Ctx, BCM_C_SET_VAR, Io, (ULONG)n, NULL, 0, &fw, &rl);
        chunks++;
        if (st != STATUS_SUCCESS || fw != 0)
            break;
        off += clen;
    }
    ProbeWriteReceipt(Device, ChunksName, chunks);
    ProbeWriteReceipt(Device, FwName, st == STATUS_SUCCESS ? (ULONG)fw : (ULONG)st);
    if (st != STATUS_SUCCESS || fw != 0) {
        UCHAR v[4] = {0, 0, 0, 0};
        LONG fw2 = 0;
        SIZE_T n = bcm_iovar_build(Io, IoCap, StatVar, v, sizeof(v));
        if (n && ProbeIoctl(Ctx, BCM_C_GET_VAR, Io, (ULONG)n, v, sizeof(v), &fw2, &rl) == STATUS_SUCCESS && fw2 == 0)
            ProbeWriteReceipt(Device, StatusName, (ULONG)v[0] | ((ULONG)v[1] << 8) | ((ULONG)v[2] << 16) | ((ULONG)v[3] << 24));
    }
}

static VOID ProbeFileBlob(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx, _In_ UCHAR *Io, _In_ ULONG IoCap,
                          _In_ PCWSTR Param, _In_ const char *LoadVar, _In_ const char *StatVar,
                          _In_ PCWSTR LenName, _In_ PCWSTR ChunksName, _In_ PCWSTR FwName, _In_ PCWSTR StatusName)
{
    WDFSTRING path = NULL;
    UNICODE_STRING us;
    UCHAR *data = NULL;
    ULONG len = 0;
    if (!NT_SUCCESS(ProbeParamPath(WdfDeviceGetDriver(Device), Param, &path))) {
        ProbeWriteReceipt(Device, LenName, 0);
        return;
    }
    WdfStringGetUnicodeString(path, &us);
    if (NT_SUCCESS(ProbeReadFile(&us, &data, &len)) && data && len) {
        ProbeWriteReceipt(Device, LenName, len);
        ProbeBlob(Device, Ctx, Io, IoCap, data, len, LoadVar, StatVar, ChunksName, FwName, StatusName);
    } else {
        ProbeWriteReceipt(Device, LenName, 0xffffffffu); /* configured but unreadable */
    }
    if (data)
        ExFreePoolWithTag(data, PROBE_TAG);
    WdfObjectDelete(path);
}

/* R5: brcmf_c_preinit_dcmds after the proven "ver" (see the rev 16 note). */
static VOID ProbePreinit(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx)
{
    const ULONG cap = BCM_MB_IOCTL_REQ_LEN;
    UCHAR *io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, PROBE_TAG);
    UCHAR *out = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 512, PROBE_TAG);
    static const UCHAR zero[68] = {0};
    LONG fw = 0;
    ULONG rl = 0, k;
    NTSTATUS st;
    SIZE_T n;
    if (!io || !out) {
        ProbeWriteReceipt(Device, L"PreinitStatus", 2);
        goto done;
    }
    /* the response buffer "ver" consumed goes back first */
    if (Ctx->Ioctl.request_id >= 1 && Ctx->Ioctl.request_id <= BCM_MB_POSTED_IOCTL)
        ProbePostBuffers(Ctx, 1u << (Ctx->Ioctl.request_id - 1), (ULONG)InterlockedExchange(&Ctx->EventRepost, 0));

    /* identity: what the NVRAM gave, then the platform address set as brcmfmac does */
    n = bcm_iovar_build(io, cap, "cur_etheraddr", zero, 6);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    ProbeStepReceipt(Device, L"EtherGetWait", L"EtherGetFw", st, fw);
    ProbeWriteReceipt(Device, L"MacNvramApplied",
                      (st == STATUS_SUCCESS && fw == 0 && rl >= 6 && RtlCompareMemory(out, Ctx->Mac, 6) == 6) ? 1u : 0u);
    RtlSecureZeroMemory(out, 6);
    n = bcm_iovar_build(io, cap, "cur_etheraddr", Ctx->Mac, 6);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"EtherSetWait", L"EtherSetFw", st, fw);
    n = bcm_iovar_build(io, cap, "cur_etheraddr", zero, 6);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    ProbeWriteReceipt(Device, L"MacMatches",
                      (st == STATUS_SUCCESS && fw == 0 && rl >= 6 && RtlCompareMemory(out, Ctx->Mac, 6) == 6) ? 1u : 0u);
    RtlSecureZeroMemory(out, 6);
    RtlSecureZeroMemory(io, cap);

    /* revinfo (struct brcmf_rev_info_le, 17 x le32) */
    RtlZeroMemory(io, sizeof(zero));
    st = ProbeIoctl(Ctx, BCM_C_GET_REVINFO, io, sizeof(zero), out, sizeof(zero), &fw, &rl);
    ProbeStepReceipt(Device, L"RevinfoWait", L"RevinfoFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl >= sizeof(zero)) {
        static const PCWSTR names[17] = {L"RevVendorId", L"RevDeviceId", L"RevRadioRev", L"RevChipRev",
            L"RevCoreRev", L"RevBoardId", L"RevBoardVendor", L"RevBoardRev", L"RevDriverRev",
            L"RevUcodeRev", L"RevBus", L"RevChipNum", L"RevPhyType", L"RevPhyRev", L"RevAnaRev",
            L"RevChipPkg", L"RevNvramRev"};
        for (k = 0; k < 17; k++)
            ProbeWriteReceipt(Device, names[k], (ULONG)out[4 * k] | ((ULONG)out[4 * k + 1] << 8) |
                                                ((ULONG)out[4 * k + 2] << 16) | ((ULONG)out[4 * k + 3] << 24));
    }

    if (Ctx->StageMask & STAGE_BLOBS) {
        ProbeFileBlob(Device, Ctx, io, cap, L"ClmFile", "clmload", "clmload_status",
                      L"ClmLen", L"ClmChunks", L"ClmFw", L"ClmLoadStatus");
        ProbeFileBlob(Device, Ctx, io, cap, L"TxcapFile", "txcapload", "txcapload_status",
                      L"TxcapLen", L"TxcapChunks", L"TxcapFw", L"TxcapLoadStatus");
        {
            /* calibration: device-unique, Parameters CalBlob, only its length is recorded */
            WDFKEY key = NULL;
            UNICODE_STRING name;
            ULONG len = 0, type = 0;
            UCHAR *cal = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, 8192, PROBE_TAG);
            if (cal && NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(Device), KEY_READ,
                                                                    WDF_NO_OBJECT_ATTRIBUTES, &key))) {
                RtlInitUnicodeString(&name, L"CalBlob");
                if (!NT_SUCCESS(WdfRegistryQueryValue(key, &name, 8192, cal, &len, &type)) || type != REG_BINARY)
                    len = 0;
                WdfRegistryClose(key);
            }
            ProbeWriteReceipt(Device, L"CalLen", len);
            if (cal && len)
                ProbeBlob(Device, Ctx, io, cap, cal, len, "calload", "calload_status",
                          L"CalChunks", L"CalFw", L"CalLoadStatus");
            if (cal) {
                RtlSecureZeroMemory(cal, 8192);
                ExFreePoolWithTag(cal, PROBE_TAG);
            }
            RtlSecureZeroMemory(io, cap);
        }
    }

    /* clmver (text) */
    RtlZeroMemory(io, 256);
    (VOID)bcm_iovar_build(io, cap, "clmver", zero, 0);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, 256, out, 256, &fw, &rl);
    ProbeStepReceipt(Device, L"ClmVerWait", L"ClmVerFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl) {
        out[255] = 0;
        ProbeWriteReceiptText(Device, L"ClmVer", out, rl < 255 ? rl : 255);
    }
    /* mpc 1, scan channel / unassoc time 40 ms, txbf 1 (errors ignored by brcmfmac) */
    n = bcm_iovar_build_u32(io, cap, "mpc", 1);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"MpcWait", L"MpcFw", st, fw);
    io[0] = (UCHAR)BCM_DEFAULT_SCAN_TIME; io[1] = io[2] = io[3] = 0;
    st = ProbeIoctl(Ctx, BCM_C_SET_SCAN_CHANNEL_TIME, io, 4, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"ScanChTimeWait", L"ScanChTimeFw", st, fw);
    io[0] = (UCHAR)BCM_DEFAULT_SCAN_TIME; io[1] = io[2] = io[3] = 0;
    st = ProbeIoctl(Ctx, BCM_C_SET_SCAN_UNASSOC_TIME, io, 4, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"ScanUnassocTimeWait", L"ScanUnassocTimeFw", st, fw);
    n = bcm_iovar_build_u32(io, cap, "txbf", 1);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"TxbfWait", L"TxbfFw", st, fw);

    /* read-only answers for R6: country state after the CLM, event mask size */
    n = bcm_iovar_build(io, cap, "country", zero, 12);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 12, &fw, &rl);
    ProbeStepReceipt(Device, L"CountryWait", L"CountryFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0) {
        bcm_country c;
        if (bcm_country_parse(out, 12, &c) == 0) {
            ProbeWriteReceiptText(Device, L"CountryAbbrev", (const UCHAR *)c.abbrev, 4);
            ProbeWriteReceiptText(Device, L"CountryCcode", (const UCHAR *)c.ccode, 4);
            ProbeWriteReceipt(Device, L"CountryRev", (ULONG)c.rev);
        }
    }
    n = bcm_iovar_build(io, cap, "event_msgs", zero, 32);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 32, &fw, &rl);
    ProbeStepReceipt(Device, L"EventMsgsWait", L"EventMsgsFw", st, fw);
    ProbeWriteReceipt(Device, L"EventMsgsRespLen", rl);
    ProbeWriteReceipt(Device, L"WlEvents", (ULONG)InterlockedCompareExchange(&Ctx->WlEvents, 0, 0));
    ProbeWriteReceipt(Device, L"PreinitStatus", 1);
done:
    if (io) {
        RtlSecureZeroMemory(io, cap);
        ExFreePoolWithTag(io, PROBE_TAG);
    }
    if (out) {
        RtlSecureZeroMemory(out, 512);
        ExFreePoolWithTag(out, PROBE_TAG);
    }
}

/* R6: one passive escan (see the rev 17 note).  Receipts are counts only. */
static VOID ProbeScan(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx)
{
    const ULONG cap = BCM_MB_IOCTL_REQ_LEN;
    UCHAR *io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, PROBE_TAG);
    UCHAR out[8];
    static const UCHAR zero[8] = {0};
    static const uint32_t events[2] = {BCM_E_IF, BCM_E_ESCAN_RESULT};
    LONG fw = 0;
    ULONG rl = 0, ver = 1, ms = 0, i, k;
    BOOLEAN ext;
    NTSTATUS st;
    SIZE_T n;
    LARGE_INTEGER t0, delay, zeroWait;
    if (!io) {
        ProbeWriteReceipt(Device, L"ScanStatus", 2);
        return;
    }
    /* scan_ver (brcmf_feat_attach): struct {le16 version, le16 length, le16 major} */
    n = bcm_iovar_build(io, cap, "scan_ver", zero, 6);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 6, &fw, &rl);
    ProbeStepReceipt(Device, L"ScanVerWait", L"ScanVerFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0 && rl >= 6)
        ver = (ULONG)out[4] | ((ULONG)out[5] << 8);
    ProbeWriteReceipt(Device, L"ScanVerMajor", ver);
    /* event mask: event_msgs_ext when the firmware does not call it unsupported */
    n = bcm_iovar_build(io, cap, "event_msgs_ext", zero, 4);
    st = ProbeIoctl(Ctx, BCM_C_GET_VAR, io, (ULONG)n, out, 4, &fw, &rl);
    ext = (st == STATUS_SUCCESS && fw != BCM_FW_UNSUPPORTED);
    ProbeWriteReceipt(Device, L"EventMsgsExt", ext ? 1u : 0u);
    {
        UCHAR mask[4 + BCM_WCC_EVENT_MASK_LEN];
        SIZE_T ml = bcm_event_mask_build(mask, sizeof(mask), ext, events, 2);
        n = bcm_iovar_build(io, cap, ext ? "event_msgs_ext" : "event_msgs", mask, ml);
    }
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"EventMaskWait", L"EventMaskFw", st, fw);
    /* brcmf_config_dongle: C_UP 0 ... SET_INFRA 1 */
    RtlZeroMemory(io, 4);
    st = ProbeIoctl(Ctx, BCM_C_UP, io, 4, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"UpWait", L"UpFw", st, fw);
    io[0] = 1; io[1] = io[2] = io[3] = 0;
    st = ProbeIoctl(Ctx, BCM_C_SET_INFRA, io, 4, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"InfraWait", L"InfraFw", st, fw);
    if (ver < 1 || ver > 4) {
        ProbeWriteReceipt(Device, L"ScanStatus", 3); /* unknown scan_ver: no scan */
        goto done;
    }
    /* brcmf_do_escan: mpc 0, escan, mpc 1 after the final status */
    n = bcm_iovar_build_u32(io, cap, "mpc", 0);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"MpcOffWait", L"MpcOffFw", st, fw);
    Ctx->ScanFinal = 0xffffffffu;
    Ctx->ScanRecords = Ctx->ScanEvents = Ctx->ScanParseErrors = Ctx->ScanEtherType = Ctx->BssCount = 0;
    KeInitializeEvent(&Ctx->ScanDone, NotificationEvent, FALSE);
    InterlockedExchange(&Ctx->ScanActive, 1);
    {
        UCHAR prm[8 + 76];
        SIZE_T pl = bcm_escan_build(prm, sizeof(prm), ver);
        n = bcm_iovar_build(io, cap, "escan", prm, pl);
    }
    t0 = KeQueryPerformanceCounter(NULL);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"EscanWait", L"EscanFw", st, fw);
    if (st == STATUS_SUCCESS && fw == 0) {
        zeroWait.QuadPart = 0;
        for (ms = 0; ms < 15000; ms += 20) {
            ProbePostBuffers(Ctx, 0, (ULONG)InterlockedExchange(&Ctx->EventRepost, 0));
            if (KeWaitForSingleObject(&Ctx->ScanDone, Executive, KernelMode, FALSE, &zeroWait) == STATUS_SUCCESS)
                break;
            delay.QuadPart = -20LL * 10000;
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }
    InterlockedExchange(&Ctx->ScanActive, 0);
    KeMemoryBarrier();
    ProbeWriteReceipt(Device, L"ScanMs", ProbeMsSince(t0));
    ProbePostBuffers(Ctx, 0, (ULONG)InterlockedExchange(&Ctx->EventRepost, 0));
    n = bcm_iovar_build_u32(io, cap, "mpc", 1);
    st = ProbeIoctl(Ctx, BCM_C_SET_VAR, io, (ULONG)n, NULL, 0, &fw, &rl);
    ProbeStepReceipt(Device, L"MpcOnWait", L"MpcOnFw", st, fw);

    /* counts only */
    ProbeWriteReceipt(Device, L"ScanFinalStatus", Ctx->ScanFinal);
    ProbeWriteReceipt(Device, L"ScanEvents", Ctx->ScanEvents);
    ProbeWriteReceipt(Device, L"ScanParseErrors", Ctx->ScanParseErrors);
    ProbeWriteReceipt(Device, L"ScanEtherType", Ctx->ScanEtherType);
    ProbeWriteReceipt(Device, L"BssRecords", Ctx->ScanRecords);
    ProbeWriteReceipt(Device, L"BssUnique", Ctx->BssCount);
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
        ProbeWriteReceipt(Device, L"Bss2G", band[BCM_BAND_2G]);
        ProbeWriteReceipt(Device, L"Bss5G", band[BCM_BAND_5G]);
        ProbeWriteReceipt(Device, L"Bss6G", band[BCM_BAND_6G]);
        ProbeWriteReceipt(Device, L"BssOtherBand", band[BCM_BAND_OTHER]);
        ProbeWriteReceipt(Device, L"RssiMin", (ULONG)rmin);
        ProbeWriteReceipt(Device, L"RssiMax", (ULONG)rmax);
        ProbeWriteReceipt(Device, L"ChanHistEntries", nh);
        if (nh) /* pairs {band << 8 | channel, unique BSS count} */
            ProbeWriteReceiptBinary(Device, L"ChanHist", hist, nh * 2 * sizeof(USHORT));
    }
    ProbeWriteReceipt(Device, L"ScanStatus", 1);
done:
    RtlSecureZeroMemory(Ctx->Bss, sizeof(Ctx->Bss));
    Ctx->BssCount = 0;
    RtlSecureZeroMemory(io, cap);
    ExFreePoolWithTag(io, PROBE_TAG);
}

/* PASSIVE_LEVEL (D0EntryPostInterruptsEnabled): the msgbuf host side, then GET_VAR "ver". */
static VOID ProbeMsgbufUp(_In_ WDFDEVICE Device, _In_ PPROBE_CONTEXT Ctx)
{
    ULONG sh = Ctx->SharedAddr, ver, ri, ringmem, i;
    bcm_mb_ring *cs;
    NTSTATUS status;
    LARGE_INTEGER timeout;
    UCHAR *req;
    static const UCHAR verVar[] = "ver";

    Ctx->ShFlags = ProbeTcmRd32(Ctx, sh + BCM_SH_FLAGS);
    ver = Ctx->ShFlags & BCM_SH_VERSION_MASK;
    ProbeWriteReceipt(Device, L"ShVersion", ver);
    if (bcm_mb_make_layout(ver, &Ctx->Mb) != 0) {
        ProbeWriteReceipt(Device, L"MsgbufStatus", 2); /* unsupported version */
        return;
    }
    if (ver >= 6) {
        ProbeWriteReceipt(Device, L"ShFlags2", ProbeTcmRd32(Ctx, sh + BCM_SH_FLAGS2));
        ProbeTcmWr32(Ctx, sh + BCM_SH_HOST_CAP, bcm_mb_host_cap(Ctx->ShFlags));
        ProbeTcmWr32(Ctx, sh + BCM_SH_HOST_CAP2, 0);
    }

    /* firmware console tail before the host side (local receipt only) */
    ProbeConsoleTail(Device, Ctx, L"FwConsoleTail");

    /* host DMA buffer, created in PrepareHardware (ProbeDmaAlloc) */
    if (!Ctx->CommonBuffer || !Ctx->CbVa) {
        ProbeWriteReceipt(Device, L"MsgbufStatus", 3);
        return;
    }
    RtlZeroMemory(Ctx->CbVa, Ctx->Mb.total);
    ProbeWriteReceipt(Device, L"CommonBufferLa", (ULONG)Ctx->CbLa);
    ProbeWriteReceipt(Device, L"CommonBufferLaHigh", (ULONG)(Ctx->CbLa >> 32));
    ProbeWriteReceipt(Device, L"CommonBufferLength", Ctx->Mb.total);
    {
        /* explicit DMA bound: the G3c window the HV installed (staged by the bench);
         * nothing is described to the dongle unless the whole buffer lies inside it */
        ULONG wb = 0, wl = 0;
        BOOLEAN have = ProbeParamUlong(WdfDeviceGetDriver(Device), L"DmaWindowBase", &wb) &&
                       ProbeParamUlong(WdfDeviceGetDriver(Device), L"DmaWindowLength", &wl) && wl;
        ProbeWriteReceipt(Device, L"DmaWindowBase", wb);
        ProbeWriteReceipt(Device, L"DmaWindowLength", wl);
        if (!have) {
            ProbeWriteReceipt(Device, L"MsgbufStatus", 7);
            return;
        }
        if (Ctx->CbLa < wb || Ctx->CbLa + Ctx->Mb.total > (ULONGLONG)wb + wl) {
            ProbeWriteReceipt(Device, L"MsgbufStatus", 8);
            return;
        }
    }

    /* ring info: ring memory descriptors and TCM-resident indices */
    ri = ProbeTcmRd32(Ctx, sh + BCM_SH_RING_INFO_ADDR);
    if (!ri || (SIZE_T)ri + 64 > Ctx->TcmLength) {
        ProbeWriteReceipt(Device, L"MsgbufStatus", 4);
        return;
    }
    ringmem = ProbeTcmRd32(Ctx, ri + BCM_RI_RINGMEM);
    ProbeWriteReceipt(Device, L"RingInfoAddr", ri);
    ProbeWriteReceipt(Device, L"RingMemAddr", ringmem);
    {
        ULONG raw[16], k, w52 = ProbeTcmRd32(Ctx, ri + BCM_RI_MAX_FLOWRINGS),
              w56 = ProbeTcmRd32(Ctx, ri + BCM_RI_MAX_COMPLETION);
        ULONG maxFlow = w52 & 0xffffu, maxSub = w52 >> 16, maxCompl = w56 & 0xffffu;
        for (k = 0; k < 16; k++)
            raw[k] = ProbeTcmRd32(Ctx, ri + 4 * k);
        ProbeWriteReceiptBinary(Device, L"RingInfoRaw", raw, sizeof(raw));
        ProbeWriteReceipt(Device, L"RiMaxFlowrings", maxFlow);
        ProbeWriteReceipt(Device, L"RiMaxSubmission", maxSub);
        ProbeWriteReceipt(Device, L"RiMaxCompletion", maxCompl);
        if ((Ctx->StageMask & STAGE_DMA_IDX) && (Ctx->ShFlags & BCM_SH_DMA_INDEX)) {
            ULONG sz = (Ctx->ShFlags & BCM_SH_DMA_2B_IDX) ? 2u : 4u;
            ULONGLONG base = Ctx->CbLa + Ctx->Mb.idx_off;
            if (maxFlow > 512 || bcm_mb_set_dma_indices(&Ctx->Mb, maxSub, maxCompl, sz) != 0) {
                ProbeWriteReceipt(Device, L"MsgbufStatus", 6); /* index region does not fit */
                return;
            }
            /* brcmf_pcie_init_ringbuffers: the four block addresses into ring info */
            ProbeTcmWr32(Ctx, ri + BCM_RI_H2D_W_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_h2d_w));
            ProbeTcmWr32(Ctx, ri + BCM_RI_H2D_W_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_h2d_w) >> 32));
            ProbeTcmWr32(Ctx, ri + BCM_RI_H2D_R_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_h2d_r));
            ProbeTcmWr32(Ctx, ri + BCM_RI_H2D_R_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_h2d_r) >> 32));
            ProbeTcmWr32(Ctx, ri + BCM_RI_D2H_W_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_d2h_w));
            ProbeTcmWr32(Ctx, ri + BCM_RI_D2H_W_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_d2h_w) >> 32));
            ProbeTcmWr32(Ctx, ri + BCM_RI_D2H_R_IDX_HOSTADDR, (ULONG)(base + Ctx->Mb.idx_d2h_r));
            ProbeTcmWr32(Ctx, ri + BCM_RI_D2H_R_IDX_HOSTADDR + 4, (ULONG)((base + Ctx->Mb.idx_d2h_r) >> 32));
            ProbeWriteReceipt(Device, L"IdxMode", sz);
            ProbeWriteReceipt(Device, L"IdxBufLa", (ULONG)base);
            ProbeWriteReceipt(Device, L"IdxBufLen", Ctx->Mb.idx_len);
        } else {
            bcm_mb_set_tcm_indices(&Ctx->Mb, ProbeTcmRd32(Ctx, ri + BCM_RI_H2D_W_IDX_PTR),
                                   ProbeTcmRd32(Ctx, ri + BCM_RI_H2D_R_IDX_PTR),
                                   ProbeTcmRd32(Ctx, ri + BCM_RI_D2H_W_IDX_PTR),
                                   ProbeTcmRd32(Ctx, ri + BCM_RI_D2H_R_IDX_PTR));
            ProbeWriteReceipt(Device, L"IdxMode", 0);
        }
    }
    if (!ringmem || (SIZE_T)ringmem + BCM_RING_COUNT * BCM_RM_SIZE > Ctx->TcmLength) {
        ProbeWriteReceipt(Device, L"MsgbufStatus", 5);
        return;
    }
    for (i = 0; i < BCM_RING_COUNT; i++) {
        ULONG d = ringmem + i * BCM_RM_SIZE;
        ULONGLONG la = Ctx->CbLa + Ctx->Mb.ring[i].buf_off;
        ProbeTcmWr32(Ctx, d + BCM_RM_BASE_ADDR, (ULONG)la);
        ProbeTcmWr32(Ctx, d + BCM_RM_BASE_ADDR + 4, (ULONG)(la >> 32));
        ProbeTcmWr16(Ctx, d + BCM_RM_MAX_ITEM, (USHORT)Ctx->Mb.ring[i].max_item);
        ProbeTcmWr16(Ctx, d + BCM_RM_LEN_ITEMS, (USHORT)Ctx->Mb.ring[i].item_size);
    }
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_ADDR, (ULONG)(Ctx->CbLa + Ctx->Mb.scratch_off));
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_ADDR + 4, (ULONG)((Ctx->CbLa + Ctx->Mb.scratch_off) >> 32));
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_SCRATCH_LEN, BCM_MB_SCRATCH_LEN);
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_ADDR, (ULONG)(Ctx->CbLa + Ctx->Mb.ringupd_off));
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_ADDR + 4, (ULONG)((Ctx->CbLa + Ctx->Mb.ringupd_off) >> 32));
    ProbeTcmWr32(Ctx, sh + BCM_SH_DMA_RINGUPD_LEN, BCM_MB_RINGUPD_LEN);

    /* doorbells and mailbox interrupt bits (PCIe2 rev 64 moved them; DAR selects the
     * H2D mailbox pair) */
    if (Ctx->Pcie2Rev >= 64) {
        Ctx->MbIntReg = BCM_PCIE2_64_MAILBOXINT;
        Ctx->MbMaskReg = BCM_PCIE2_64_MAILBOXMASK;
        Ctx->MbIntBits = BCM_MB_64_INT_D2H_DB;
    } else {
        Ctx->MbIntReg = BCM_PCIE2_MAILBOXINT;
        Ctx->MbMaskReg = BCM_PCIE2_MAILBOXMASK;
        Ctx->MbIntBits = BCM_MB_INT_D2H_DB | BCM_MB_INT_FN0;
    }
    Ctx->H2dMb0 = (Ctx->ShFlags & BCM_SH_DAR) ? BCM_PCIE2_64_H2D_MAILBOX_0 : BCM_PCIE2_H2D_MAILBOX_0;
    Ctx->H2dMb1 = (Ctx->ShFlags & BCM_SH_DAR) ? BCM_PCIE2_64_H2D_MAILBOX_1 : BCM_PCIE2_H2D_MAILBOX_1;
    KeInitializeEvent(&Ctx->IoctlDone, NotificationEvent, FALSE);
    InterlockedExchange(&Ctx->RingsUp, 1);

    ProbeWriteReceipt(Device, L"PreinitOrder", (Ctx->StageMask & STAGE_PREINIT_ORDER) ? 1u : 0u);
    if (!(Ctx->StageMask & STAGE_PREINIT_ORDER)) {
        /* rev 6..14 order: hostready, mask, then the buffer posts */
        if (Ctx->ShFlags & BCM_SH_HOSTRDY_DB1)
            ProbePcie2Wr(Ctx, Ctx->H2dMb1, 1);
        ProbePcie2Wr(Ctx, Ctx->MbMaskReg, Ctx->MbIntBits);
    }

    /* ioctl-response and event buffers, then GET_VAR "ver" */
    cs = &Ctx->Mb.ring[BCM_RING_CTRL_SUBMIT];
    cs->r = ProbeIdxRd16(Ctx, cs->r_idx_addr);
    if (cs->r >= cs->max_item)
        cs->r = 0;
    for (i = 0; i < BCM_MB_POSTED_IOCTL + BCM_MB_POSTED_EVENT && bcm_mb_ring_space(cs); i++) {
        BOOLEAN ev = i >= BCM_MB_POSTED_IOCTL;
        ULONG off = ev ? Ctx->Mb.event_buf_off[i - BCM_MB_POSTED_IOCTL] : Ctx->Mb.ioctl_buf_off[i];
        bcm_mb_encode_buf_post(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, ev,
                               ev ? 0x100u + i : 1u + i, Ctx->CbLa + off, (uint16_t)BCM_MB_CTRL_BUF_LEN);
        bcm_mb_ring_commit(cs, 1);
    }
    KeMemoryBarrier();
    ProbeRingBell(Ctx, cs);
    if (Ctx->StageMask & STAGE_PREINIT_ORDER) {
        /* brcmf_pcie_preinit after the msgbuf buffer posts: intr_enable, then hostready */
        ProbePcie2Wr(Ctx, Ctx->MbMaskReg, Ctx->MbIntBits);
        if (Ctx->ShFlags & BCM_SH_HOSTRDY_DB1)
            ProbePcie2Wr(Ctx, Ctx->H2dMb1, 1);
    }

    req = Ctx->CbVa + Ctx->Mb.ioctl_req_off;
    RtlZeroMemory(req, BCM_MB_IOCTL_REQ_LEN);
    RtlCopyMemory(req, verVar, sizeof(verVar));
    bcm_mb_encode_ioctl(Ctx->CbVa + bcm_mb_ring_write_slot(cs), cs->item_size, BCM_C_GET_VAR, 1, 256, 256,
                        Ctx->CbLa + Ctx->Mb.ioctl_req_off);
    bcm_mb_ring_commit(cs, 1);
    KeMemoryBarrier();
    ProbeRingBell(Ctx, cs);
    ProbeWriteReceipt(Device, L"MsgbufStatus", 1); /* rings up, ioctl sent */

    timeout.QuadPart = -2000LL * 10000;
    status = KeWaitForSingleObject(&Ctx->IoctlDone, Executive, KernelMode, FALSE, &timeout);
    ProbeWriteReceipt(Device, L"IoctlWait", (ULONG)status);
    ProbeWriteReceipt(Device, L"MailboxClaims", (ULONG)InterlockedCompareExchange(&Ctx->Claims, 0, 0));
    ProbeWriteReceipt(Device, L"D2hItems", (ULONG)InterlockedCompareExchange(&Ctx->D2hItems, 0, 0));
    ProbeWriteReceipt(Device, L"D2hOtherItems", (ULONG)InterlockedCompareExchange(&Ctx->OtherItems, 0, 0));
    ProbeWriteReceipt(Device, L"FirstMbInt", (ULONG)InterlockedCompareExchange(&Ctx->FirstMbInt, 0, 0));
    {
        LONG n = InterlockedCompareExchange(&Ctx->MbIntLogN, 0, 0);
        if (n > 0)
            ProbeWriteReceiptBinary(Device, L"MbIntLog", Ctx->MbIntLog, (ULONG)(n < 8 ? n : 8) * sizeof(ULONG));
    }
    ProbeWriteReceipt(Device, L"ShTrapAddr", ProbeTcmRd32(Ctx, sh + 4));
    ProbeConsoleTail(Device, Ctx, L"FwConsoleAfter");
    if (status == STATUS_SUCCESS) {
        ULONG id = Ctx->Ioctl.request_id, len = Ctx->Ioctl.resp_len;
        ProbeWriteReceipt(Device, L"IoctlStatus", (ULONG)(LONG)Ctx->Ioctl.status);
        ProbeWriteReceipt(Device, L"IoctlRespLen", len);
        ProbeWriteReceipt(Device, L"IoctlPktId", id);
        if (id >= 1 && id <= BCM_MB_POSTED_IOCTL && len) {
            if (len > 255)
                len = 255;
            ProbeWriteReceiptText(Device, L"FwVersion", Ctx->CbVa + Ctx->Mb.ioctl_buf_off[id - 1], len);
        }
        Ctx->TransId = 1; /* "ver" used transaction 1 */
        if ((Ctx->StageMask & STAGE_PREINIT) && Ctx->Ioctl.status == 0 && Ctx->Ioctl.trans_id == 1) {
            ProbePreinit(Device, Ctx);
            if (Ctx->StageMask & STAGE_SCAN)
                ProbeScan(Device, Ctx);
        }
    } else {
        /* no interrupt: did the dongle complete anyway?  Separates INTx from firmware. */
        ProbeWriteReceipt(Device, L"CtrlCompleteWAfterTimeout",
                          ProbeIdxRd16(Ctx, Ctx->Mb.ring[BCM_RING_CTRL_COMPLETE].w_idx_addr));
        ProbeWriteReceipt(Device, L"CtrlSubmitRAfterTimeout", ProbeIdxRd16(Ctx, cs->r_idx_addr));
        ProbeWriteReceipt(Device, L"MailboxIntAfterTimeout", ProbePcie2Rd(Ctx, Ctx->MbIntReg));
    }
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
    if ((ctx->StageMask & STAGE_MSGBUF) && ctx->Interrupt && ctx->SharedAddr && ctx->Tcm &&
        !InterlockedCompareExchange(&ctx->RingsUp, 0, 0)) {
        ProbeStage(Device, L"Stage", STAGE_MSGBUF);
        ProbeMsgbufUp(Device, ctx);
        ProbeWriteReceipt(Device, L"MacRedactions", (ULONG)InterlockedCompareExchange(&ctx->MacRedactions, 0, 0));
        ProbeStage(Device, L"StageDone", STAGE_MSGBUF);
    }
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
    WDF_INTERRUPT_CONFIG_INIT(&config, ProbeEvtIsr, ProbeEvtDpc);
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
        ProbeStage(Device, L"StageDone", 0);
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
    /* leave a started dongle quiet: mailbox masked, whole-chip watchdog reset, ARM
     * halted; only then is the host DMA memory released */
    if (InterlockedExchange(&ctx->RingsUp, 0) && ctx->Bar0)
        ProbePcie2Wr(ctx, ctx->MbMaskReg, 0);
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
    if (ctx->IntLineValid && ctx->BusValid) {
        (VOID)ctx->Bus.SetBusData(ctx->Bus.Context, PCI_WHICHSPACE_CONFIG, &ctx->IntLineSaved, CFG_INTLINE, 1);
        ctx->IntLineValid = FALSE;
    }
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
