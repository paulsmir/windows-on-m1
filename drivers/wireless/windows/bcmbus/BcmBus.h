/* SPDX-License-Identifier: MIT */
/*
 * BcmBus: the KMDF bus/firmware layer shared by AppleBcmProbe (the bench regression tool)
 * and the AppleBcmWlan WiFiCx miniport.  Extracted unchanged from AppleBcmProbe rev 17
 * (W1a, docs/drivers/wifi-bt/W1_WIFICX_SKELETON.md): BAR/TCM access, chip inventory and
 * reset, firmware download with the platform MAC, msgbuf host side with DMA indices, the
 * shared INTx ISR/DPC, ioctl/iovar, blob upload, preinit and passive escan.  Receipts keep
 * their names (registry, MAC/calibration redacted) so probe runs stay comparable.
 * OS-independent logic lives in drivers/wireless/common (host-tested).
 */
#ifndef BCM_BUS_H
#define BCM_BUS_H

#include <ntddk.h>
#include <wdf.h>

#include "bcm_bp.h"
#include "bcm_chip.h"
#include "bcm_msgbuf.h"
#include "bcm_iovar.h"
#include "bcm_escan.h"
#include "bcm_flow.h"
#include "bcm_pktid.h"
#include "bcm_reg.h"
#include "bcm_cc.h"
#include "bcm_join.h"

/* W4 4b data path pool sizes (also used inside BCM_BUS) */
#define BCM_RX_POOL    640u     /* >= max_rxbufpost (575, EXP2515) + slack */
#define BCM_RX_BUF_LEN 2048u    /* BRCMF_MSGBUF_MAX_PKT_SIZE */
#define BCM_FLOW_SLOTS 4u
#define BCM_TX_POOL    512u
#define BCM_RX_HEADROOM 64u     /* before the posted RX address: room for the 802.11 header */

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
/* W4 4b, no transmission (WIFI-W4-NOTX-RUNSHEET.md): RX buffer posts from the driver pool,
 * and one flowring CREATE/DELETE pair (no TX_POST is ever written by the probe). */
#define STAGE_RXPOST   0x2000u
#define STAGE_FLOWRING 0x4000u
/* W3 (manual country, variant 2; user decision 2026-11-16 "Да, Франция вручную"): after the
 * CLM, read the adapter property CountryCode (driver key, REG_SZ, "0"/absent = Not set),
 * SET `country` {ISO, 0, ISO}, GET it back; census of `chanspecs` + per_chan_info before
 * and after.  CountryState (BCM_CC_*) is the only key to active scan (BcmBusEscanRunEx)
 * and BcmTxPost.  Miniport only; the probe never sets a country. */
#define STAGE_COUNTRY  0x8000u
#define PROBE_BSS_MAX 128u
#define PROBE_CHAN_MAX 64u
/* 0.1.25.0 StallSnap layout (ULONG words): see BcmStallSnapshot */
#define BCM_STALL_SNAP_WORDS 56u
#define BCM_EV_HIST 96u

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
 *         failure).  Files: Parameters ClmFile / TxcapFile; calibration: ACPI WLAN.WCAL, else Parameters CalBlob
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

#define BCM_TAG 'pmcB'
#define PROBE_STORM_LIMIT 64

/* W2: per-result hook (DISPATCH_LEVEL, from the DPC) with the escan result data of one
 * accepted PARTIAL event; and a PASSIVE pump called every 20 ms while an escan runs. */
typedef VOID (*PFN_BCM_SCAN_HOOK)(_In_opt_ PVOID HookCtx, _In_reads_bytes_(Len) const UCHAR *EscanData, _In_ ULONG Len);
/* DISPATCH_LEVEL: one parsed firmware event (any type, scan armed or not) */
typedef VOID (*PFN_BCM_EVENT_HOOK)(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev);
/* DISPATCH: one received 802.3 frame in pool buffer Buf (Va/Len inside it).  Return TRUE
 * to keep the buffer (give it back later with BcmDataReturnRx), FALSE to return it now. */
typedef BOOLEAN (*PFN_BCM_RX_HOOK)(_In_opt_ PVOID HookCtx, _In_ ULONG Buf, _In_reads_bytes_(Len) PUCHAR Va,
                                   _In_ ULONG Len, _In_ USHORT Flags, _In_ UCHAR IfIdx);
/* DISPATCH: one TX_STATUS for the packet posted with Ctx */
typedef VOID (*PFN_BCM_TXSTATUS_HOOK)(_In_opt_ PVOID HookCtx, _In_opt_ PVOID PktCtx, _In_ USHORT FlowId,
                                      _In_ USHORT Status);
typedef VOID (*PFN_BCM_SCAN_PUMP)(_In_opt_ PVOID PumpCtx);

typedef enum PROBE_STATUS {
    BcmNotRun = 0,
    BcmOk = 1,
    BcmNoBar0 = 2,
    BcmMapFailed = 3,
    BcmNoBusInterface = 4,
    BcmWindowMismatch = 5,
    BcmUnexpectedChip = 6,
    BcmUnknownDevice = 7,
    BcmBluetoothFunction = 8,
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

typedef struct BCM_BUS {
    PVOID Bar0;
    SIZE_T Bar0Length;
    BUS_INTERFACE_STANDARD Bus;
    /* 0.1.68.0 (WIFI-RESET-CONTRACT): the PCI bus driver's reset interface (FunctionLevel =
     * FLR of this function; PlatformLevel only with ACPI _PRR/_PR3, absent today) */
    DEVICE_RESET_INTERFACE_STANDARD ResetIf;
    BOOLEAN ResetIfValid;
    ULONG ResetTypes;
    bcm_rcv Rcv;                          /* per-start recovery machine (bcm_rcv_event) */
    uint32_t IoctlTimeoutRun;             /* ioctls are serialized on the worker */
    volatile LONG IoctlTimeouts, IoctlFaultPending, InjectIoctl, InjectedTimeouts;
    volatile LONG IoctlFaultDue, IoctlFaultDueSource;   /* 0.1.68.1: report-only count (key IoctlTimeoutFault 1 acts) */
    ULONG IoctlFaultSource;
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
    /* 0.1.45.0 (EXP2613: a LiveTick TCM read after the function left D0 took an error
     * completion): HwStopped 1 = no path may touch BAR0/TCM (set first in the stop
     * sequence, cleared only by PrepareHardware); DxDone 1 = the chip was quiesced while
     * still in D0 (D0Exit), so ReleaseHardware must not touch it again */
    volatile LONG HwStopped;
    BOOLEAN DxDone;
    /* 0.1.46.0: 1 once the shared flags read all-ones twice (memory space off / chip gone):
     * the gate closes, ioctl waiters are released, nothing touches the device again until
     * the next PrepareHardware; IsrAllOnes counts unclaimed all-ones MAILBOXINT reads */
    volatile LONG DevGone, IsrAllOnes;
    ULONG DevGoneAtMs, DevGoneWhere;
    bcm_stop_plan StopPlan;          /* 0.1.48.0: decided in BcmBusStopReaders, used by QuiesceChip */
    ULONG StopD3Final;               /* 0.1.48.0: set by the client before BcmBusStopReaders */
    volatile LONG GuardFires;        /* 0.1.48.0: storm-guard actions (re-armed per start) */
    bcm_storm Storm;                 /* 0.1.49.0: every ISR entry, every state (under the ISR lock) */
    volatile LONG GuardLastReason, GuardLastAtMs;
    volatile LONG IsrEarly, IsrEarlyLast;   /* 0.1.51.0: start-window claims (ack + mask in the ISR) */
    /* 0.1.54.0: creation generation per TX flowring slot (RingSnap word b bits 16..29) and the
     * create ring size (Parameters FlowCreateMaxItems: 512 default, 256 = macOS) */
    ULONG FlowGen[4];
    ULONG FlowMaxItems;
    /* 0.1.55.0: firmware trap (shared trap address or FWHALT), once per start: every ioctl,
     * post and scan to the firmware stops; the miniport reports and restarts the function */
    bcm_fwhealth FwHealth;
    volatile LONG FwDead, FwDeadActed, FwDeadBells;   /* FwDeadBells: 0.1.56.0, doorbells suppressed */
    ULONG FwTrapRec[24], FwTrapRecValid;
    /* 0.1.57.0: HostTrapBuf (Parameters, device start): the macOS host trap buffer at
     * Mb.trap_off of the common buffer, published at shared +0x58/+0x5c; HostTrapUsed 0 off,
     * 1 in effect, 2 refused by the firmware flags; the live tick samples its first word */
    ULONG HostTrapBuf, HostTrapUsed, HostTrapWordLast, HostTrapDumped;
    /* 0.1.51.0: first unclaimed entry with the device reachable: what else could hold the
     * line (MAILBOXINT/MASK of both layouts and PCIE2 INTSTATUS/INTMASK at 0x20/0x24) */
    volatile LONG UnclaimedSnapTaken;
    ULONG UnclaimedSnap[7];
    volatile LONG Claims;
    volatile LONG D2hItems;
    volatile LONG OtherItems;
    /* 0.1.25.0 (W5 stall receipts): D2H mailbox data (DPC only), last data completions
     * (ms since the connect, 0xffffffff none), the 1 s stall detector and its snapshot */
    bcm_mbdata_counts MbData;
    ULONG MbDsEnterFirstMs, MbDsEnterLastMs;
    volatile LONG LastTxStatusMs, LastRxMs;
    volatile LONG DpcCount;
    volatile LONG MbDsAckSent, MbDsAckFail;    /* 0.1.26.0 */
    /* 0.1.27.0: TX status values, control-ring message types, data-ring other types,
     * firmware event types (counts only) */
    volatile LONG TxStatusHist[16], TxStatusLastNz;
    /* 0.1.69.0 (EXP2707): TX statuses per association and per-second bursts */
    ULONG TxHistPrev[16], TxHistAssocBase[16];
    LONG TxNzPrevTick, TxNzAssocBase, TxNzInScanAssocBase;
    volatile LONG TxNzInScan;            /* 0.1.69.1: non-zero TX statuses while a scan runs */
    ULONG AssocAtMs;
    volatile LONG AssocMarked;
    bcm_txburst TxBurst;
    volatile LONG CtrlTypeHist[32];
    volatile LONG DataOtherTypes, DataOtherTypeLast;
    volatile LONG EvTypeHist[BCM_EV_HIST];
    /* 0.1.28.0: escan channel list (census after the country step), TX doorbells */
    UINT16 ScanCs[BCM_CHAN_MAX];
    ULONG ScanCsN, ScanListLast;
    volatile LONG TxBells;
    UINT16 ScanOneCs;                  /* 0.1.29.0: non-zero = escan this chanspec only */
    ULONG ConsoleLater;                /* 0.1.29.0: ticks until the +5 s console tail */
    /* 0.1.30.0 M1: phase record of the last associated scan (leaf lock, never nested) */
    KSPIN_LOCK PhaseLock;
    bcm_phase Phase;
    ULONGLONG PhaseT0;                 /* interrupt time at the escan IOCTL */
    volatile LONG PhaseWant;           /* set by the miniport before an associated escan */
    volatile LONG PhaseOn;             /* Phase.armed != 0 */
    bcm_rsnap RSnap;                   /* 0.1.41.0: per-ring snapshot, under PhaseLock */
    ULONG PhaseHome;                   /* 0.1.41.0: home channel given at arm time */
    volatile LONG RingStatusN;         /* MSGBUF_TYPE_RING_STATUS items, any D2H ring */
    volatile LONG RingStatusLast;      /* status << 16 | ring id of the last one */
    UCHAR FlowTidMode;                 /* 0.1.31.0: 1 = bus:fl_prio_map 1 applied (create tid per macOS) */
    ULONG WnmBefore;                   /* 0.1.33.0: firmware wnm read at ScanPrepare (0xffffffff none) */
    /* 0.1.40.0 dialect keys (Parameters, read at device start) and trap watch */
    ULONG PhaseBits, HdrBit0, HdrMode, TrapSeen;
    /* 0.1.41.0 dialect keys (Parameters, read at device start; 0 = as before) */
    ULONG PktTxStatus, DsInbandDw, EventMaskMac;
    volatile LONG TxsTailNz, TxsTailLast, EvOther, EvOtherLast;
    /* 0.1.42.0 (WIFI-T2-OFFCHANNEL-HOST; Parameters, read at device start; 0 = off) */
    ULONG ScanHomeAwayMs, ScanEndDoorbell;
    volatile LONG ScanHomeAwaySets, ScanEndBells;
    /* 0.1.43.0 (review 0142 finding 2): the radio-up value (0xffffffff = unknown) and whether
     * a SET is outstanding; the SET is skipped when the original is unknown */
    ULONG ScanHomeAwayOrig, ScanHomeAwayDirty;
    /* 0.1.44.0 (WIFI-T2-ESCAN-PARAMS; Parameters, read at device start; 0 = as before):
     * EscanTimesMac 1 = macOS escan times; ScanLowPrio 1 = scan flag LOW_PRIO on an
     * associated escan (macOS only for requests marked low priority).  ScanAssoc is set by
     * the miniport before each escan. */
    ULONG EscanTimesMac, ScanLowPrio;
    BOOLEAN ScanAssoc;
    /* 0.1.45.0: ScanHomeAwayMs, EscanTimesMac and ScanLowPrio are set by the miniport before
     * every scan from the device key (as ScanAssocMode); ScanAssocModeUsed for the keys word */
    ULONG ScanAssocModeUsed;
    bcm_evlog EvLog;                  /* 0.1.45.0: last firmware event codes + ms, any time */
    ULONG EscanVerWant, EscanVerUsed, EscanVerFw;   /* 0.1.40.0: EscanParamsVer (0 = scan_ver) */
    bcm_stall Stall;
    ULONG StallSnap[BCM_STALL_SNAP_WORDS];
    ULONG StallSnapAtMs;
    KEVENT IoctlDone;
    bcm_mb_completion Ioctl;
    ULONG StageMask;
    ULONG StageMaskFixed;      /* non-zero: the driver's own mask (miniport); 0: registry */
    ULONG ClientVersion;       /* the client driver's revision (receipt ProbeVersion) */
    UCHAR Mac[6];              /* platform address (Parameters MacAddress); never a receipt */
    BOOLEAN MacValid;
    volatile LONG MacRedactions;
    volatile LONG FirstMbInt;
    volatile LONG MbIntLogN;
    ULONG MbIntLog[8];
    ULONG TransId;
    volatile LONG EventRepost;  /* bit n: event buffer 0x100 + n consumed */
    volatile LONG WlEvents;
    /* W3: BCM_CC_* after BcmPreinit; written once at D0 before any scan or TX path runs */
    volatile LONG CountryState;
    char CountryIso[2];
    /* 0.1.72.0 (WIFI-AUTO-COUNTRY): the automatic policy and this scan's votes, under CcLock
     * (votes arrive at DISPATCH from the escan DPC); counters for receipts */
    KSPIN_LOCK CcLock;
    bcm_cc_auto CcAuto;
    bcm_cc_votes CcVotes;
    volatile LONG CcAutoApplies, CcAutoRejects, CcAutoResets;
    volatile LONG TxCountryRefused;
    volatile LONG ScanActiveRuns, ScanActiveRefused;
    /* W5: association (bus side).  EAPOL drain under FlowLock; key bytes never stored here */
    bcm_eapol_pend Eapol;
    UCHAR TxEapol[BCM_TX_POOL];      /* 0, or 0x80 | EAPOL-Key class (TX_STATUS -> drain, trace) */
    LONG JoinVer;                    /* -2 not queried, -1 unknown (refused), 0 / 1 */
    BOOLEAN EventMsgsExt;            /* BcmBusScanPrepare's choice, reused for the link mask */
    volatile LONG ConnectRuns, ConnectRefused, KeysSet, KeysFailed, EapolDrainTimeouts;
    LONG ConnectStepLast, ConnectFwLast, KeyFwLast, DisassocFwLast;
    volatile LONG KeyFwRefusedLast;  /* 0.1.21.0: code of the last refused wsec_key (fw code or NTSTATUS) */
    /* 0.1.17.0 (EXP2545): handshake state (under FlowLock) and the ordered handshake trace
     * (KTraceLock, always taken last); classes, codes and milliseconds only */
    bcm_hs Hs;
    bcm_ktrace KTrace;
    KSPIN_LOCK KTraceLock;
    ULONGLONG KTraceT0;
    volatile LONG KDataTx, KDataRxU, KDataRxM, M4Holds, M4HoldTimeouts, TxStatusNonZero;
    /* 0.1.19.0 (EXP2549): set by the miniport only (the probe never sets it): ScanPrepare turns
     * the firmware's WNM (802.11v, incl. BSS transition) off before C_UP */
    BOOLEAN WnmOff;
    /* R6 scan state: written by the DPC while ScanActive, read after ScanDone */
    volatile LONG ScanActive;
    KEVENT ScanDone;
    ULONG ScanFinal, ScanRecords, ScanEvents, ScanParseErrors, ScanEtherType, BssCount;
    /* EXP2523: per-rule rejection counters for the whole load (not reset per scan):
     * [1..3] = -BCM_EVPARSE_*, [4..7] = 3 - BCM_RESPARSE_*; plus the non-identifying shape
     * of the first rejected event (no MAC/BSSID/SSID bytes). */
    ULONG ScanParseRule[8];
    ULONG ScanParseFirstRule, ScanParseFirstLen, ScanParseFirstEvType, ScanParseFirstStatus;
    ULONG ScanParseFirstDataLen, ScanParseFirstBufLen, ScanParseFirstBssCount, ScanParseFirstBiLen;
    ULONG ScanParseFirstOui;  /* bytes 19,20,21 + usr_subtype 23 of the event header */
    /* W2 rev 4 (EXP2524): unique sync_id per escan; stale ids dropped (bcm_scan_sm);
     * per-scan ring of the last BCM_SCAN_RING scans, BCM_SCAN_RING_W ULONGs each:
     * [0] scan number, [1] sync_id, [2] ScanMs, [3] partial records accepted,
     * [4] final status (0xffffffff: timeout), [5] sync_id of the ending event
     * (0xffffffff: none / no id), [6] data length of the ending event, [7] stale events
     * dropped during the scan, [8] events with no / unknown id accepted,
     * [9] ms from the last scan abort to this escan start (0xffffffff: no abort before) */
    bcm_scan_sm ScanSm;
    ULONG ScanEndId, ScanEndDataLen, ScanNumber;
    /* W2 rev 5 change A: host-side scan abort (brcmf_notify_escan_complete order) */
    volatile LONG ScanAbortReq;
    LARGE_INTEGER ScanT0;
    ULONG ScanStaleStatus, ScanStaleMs;
    ULONG ScanAbortHost, ScanAbortFwLast, ScanAbortAtMsLast, ScanAbortSinceMsLast;
    /* W2 rev 5 change B: event buffers re-posted from the DPC (brcmf_msgbuf_process_event
     * -> brcmf_msgbuf_rxbuf_event_post); CtrlLock serialises every control-submit ring
     * writer (DPC re-post, BcmPostBuffers, BcmIoctl; W4 flowring requests). */
    KSPIN_LOCK CtrlLock;
    volatile LONG EvRepostDpc, EvRepostPassive, EvWhileIdle, EvIdleLastType;
    PFN_BCM_EVENT_HOOK EventHook;  /* W4: every parsed firmware event at DISPATCH (NULL now) */
    PVOID EventHookCtx;
#define BCM_SCAN_RING 16u
#define BCM_SCAN_RING_W 13u   /* rev 5: [10] status of the first stale event (0xffffffff none),
                                 * [11] ms from scan start to it, [12] ms from scan start to a
                                 * host abort (0xffffffff none) */
    ULONG ScanRing[BCM_SCAN_RING][BCM_SCAN_RING_W];
    PROBE_BSS_ENTRY Bss[PROBE_BSS_MAX];
    /* W4 4b data path (BcmData*): one more 32-bit common buffer inside the G3c window =
     * RX pool (BCM_RX_POOL x 2048) + flowring slab (BCM_FLOW_SLOTS x 512 x 48) */
    WDFCOMMONBUFFER DataCb;
    PUCHAR DataVa;
    ULONGLONG DataLa;
    ULONG DataLen;
    ULONG WinBase, WinLen;              /* the staged DMA window, cached at msgbuf up */
    volatile LONG DataUp;
    ULONG MaxRxBufPost, RxDataOffset;
    KSPIN_LOCK RxLock;                  /* RXPOST submit ring, RX pool, RX pktids */
    KSPIN_LOCK FlowLock;                /* flow table, flowring rings, TX pktids */
    bcm_pktid_map RxIds, TxIds;
    bcm_pktid_entry *RxIdMem, *TxIdMem;
    USHORT *RxFree;                     /* pool buffer free stack */
    ULONG RxFreeTop;
    USHORT *TxFree;                     /* TX bounce slot free stack (FlowLock) */
    ULONG TxFreeTop;
    ULONG TxBellBatch;                  /* 0.1.76.0, set by the miniport: doorbell after this many packets (1 = each) */
    ULONG TxDeep;                       /* 0.1.76.0, set by the miniport: the bound of bcm_txq instead of the packet ring's */
    bcm_txq Txq;                        /* FlowLock: what waits in the radio's queue */
    ULONG TxUnrung[BCM_FLOW_SLOTS];     /* FlowLock: posted, not yet told to the firmware */
    ULONG TxInFlightMax;                /* FlowLock: most TX slots in use at once */
    ULONG RxFreeMin, RxPostedMin, RxStarved;   /* RxLock: low water of the RX pool */
    bcm_rxpost RxPost;
    bcm_flow_table Flows;
    bcm_mb_ring FlowRing[4];            /* BCM_FLOW_SLOTS: station = one flow per FIFO */
    KEVENT FlowDone;
    LONG FlowDoneStatus;
    USHORT FlowDoneId;
    volatile LONG RxCmplt, RxBadId, RxBadLen, RxMonitor, RxKept, RxDropped, RxPostFail;
    volatile LONG TxStatus, TxBadId, TxPosted, TxOutOfWindow, TxRingFull, FlowResp, FlowBadResp;
    volatile LONG64 RxBytes;
    PFN_BCM_RX_HOOK RxHook;             /* W4 miniport; NULL: buffer returned at once */
    PFN_BCM_TXSTATUS_HOOK TxStatusHook;
    PVOID DataHookCtx;
    PFN_BCM_SCAN_HOOK ScanHook;  /* NULL for the probe */
    PVOID ScanHookCtx;
    UCHAR IntLineSaved;
    BOOLEAN IntLineValid;
} BCM_BUS, *PBCM_BUS;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BCM_BUS, BcmBusGetContext)

EVT_WDF_INTERRUPT_ISR BcmEvtIsr;
EVT_WDF_INTERRUPT_DPC BcmEvtDpc;
KDEFERRED_ROUTINE BcmGuardDpc;

/* driver event helpers */
VOID BcmBusInitDevice(_In_ PBCM_BUS Ctx);
NTSTATUS BcmBusPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw,
                               _In_ WDFCMRESLIST ResourcesTranslated);
VOID BcmBusD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device);
NTSTATUS BcmBusReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated);
/* 0.1.45.0 stop sequence, in this order (WDF guarantees the device is in D0 throughout):
 *  EvtDeviceD0ExitPreInterruptsDisabled: the client stops its own readers (timer, work
 *    items), then BcmBusStopReaders: HwStopped, DataUp 0, RingsUp 0, ISR barrier
 *    (WdfInterruptSynchronize), queued DPCs flushed, the post locks drained, mailbox masked;
 *  EvtDeviceD0Exit: BcmBusQuiesceChip (watchdog reset, CR4 passive) - the last chip access.
 * BcmBusReleaseHardware touches the chip only when no D0Exit ran since PrepareHardware. */
VOID BcmBusStopReaders(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
VOID BcmBusQuiesceChip(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
BOOLEAN BcmBusHwOk(_In_ PBCM_BUS Ctx);
/* 0.1.50.0: stop-path markers on the hypervisor log, independent of the registry.  The byte
 * is written to the function's Interrupt Line config register (BcmMarker, as the stage
 * breadcrumbs); m1n1 prints "HV: APCIE guest marker fn0 0x.." (at most 4096 per boot).
 * 0.1.53.0: the value arrives as 0 (pci.sys owns Interrupt Line), so the markers are read as
 * counts per burst.  Values chosen outside the stage scheme (stage low bits are 0 or one bit): */
#define BCM_MK_PREDISABLE_IN   0x33u   /* D0ExitPreInterruptsDisabled, first action */
#define BCM_MK_PREDISABLE_OUT  0x35u   /* ... last action */
#define BCM_MK_D0EXIT_IN       0x36u   /* D0Exit, first action */
#define BCM_MK_D0EXIT_OUT      0x37u   /* ... last action */
#define BCM_MK_RELEASE_IN      0x39u   /* ReleaseHardware, first action */
#define BCM_MK_TICK            0x3au   /* live tick heartbeat: first tick, then every 8th */
#define BCM_MK_TICK_STOPPED    0x3bu   /* a tick that found the stop already requested */
#define BCM_MK_D0ENTRY         0x3cu   /* D0EntryPostInterruptsEnabled (timer started) */
VOID BcmBusMarker(_In_ PBCM_BUS Ctx, _In_ UCHAR Value);
/* 0.1.54.0 (workaround RecreateAtScanEnd): TRUE when the last associated scan's record shows
 * the station flowring (slot 0) with TX posted during the scan and its device r unchanged from
 * EXIT to FINAL with items pending at FINAL (same ring generation).  Any IRQL <= DISPATCH. */
BOOLEAN BcmBusScanRingFrozenToFinal(_In_ PBCM_BUS Ctx);
/* 0.1.55.0: TRUE while the firmware is trapped (this start) */
BOOLEAN BcmBusFwDead(_In_ PBCM_BUS Ctx);
/* 0.1.55.0: TRUE exactly once per start, after the trap was seen: the caller acts on it */
BOOLEAN BcmBusFwDeadTake(_In_ PBCM_BUS Ctx);
/* 0.1.55.0, PASSIVE: the bounded recovery (volatile key FwTrapRecovery under the device key:
 * the trap record survives the restart, the budget survives until reboot).  Returns
 * BCM_FWR_*; RESTART / GIVE_UP call WdfDeviceSetFailed (AttemptRestart / NoRestart). */
ULONG BcmBusFwTrapRecover(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
ULONG BcmBusNowMs(_In_ PBCM_BUS Ctx);
VOID BcmBusGoneReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* 0.1.46.0 */
VOID BcmBusFlushReceipts(_In_ WDFDEVICE Device);                      /* 0.1.47.0 */

/* services for the client drivers */
VOID BcmWriteReceipt(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value);
VOID BcmWriteReceiptBinary(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) PVOID Data, _In_ ULONG Len);
VOID BcmWriteReceiptText(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_reads_bytes_(Len) const UCHAR *SrcRaw, _In_ ULONG Len);
VOID BcmStage(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Value);
ULONG BcmStageMask(_In_ WDFDEVICE Device);
/* PASSIVE: a DWORD of the service's Parameters key, which no start clears (the device key loses all values in PrepareHardware) */
ULONG BcmParamDwordOr(_In_ WDFDRIVER Driver, _In_ PCWSTR Name, _In_ ULONG Max, _In_ ULONG Default);
NTSTATUS BcmConfigRead32(_In_ PBCM_BUS Ctx, _In_ ULONG Offset, _Out_ PULONG Value);
/* <= DISPATCH, under CtrlLock; returns the event-buffer mask actually posted */
ULONG BcmPostBuffers(_In_ PBCM_BUS Ctx, _In_ ULONG IoctlMask, _In_ ULONG EventMask);
NTSTATUS BcmBusScanPrepare(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _Out_ ULONG *Ver);
VOID BcmBusWriteScanParseReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
/* the caller sent a BRCMF_C_SCAN abort: the next escan records the time since it */
VOID BcmBusNoteScanAbort(_In_ PBCM_BUS Ctx);
/* <= DISPATCH: ask the running BcmBusEscanRun to abort (host-side completion) */
VOID BcmBusRequestScanAbort(_In_ PBCM_BUS Ctx);
/* W4 4b data path */
/* (pool sizes: defined at the top, BCM_BUS uses BCM_TX_POOL) */
NTSTATUS BcmDataAlloc(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* PrepareHardware */
NTSTATUS BcmDataStart(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* after RingsUp: pool + RX fill */
VOID BcmDataStop(_In_ PBCM_BUS Ctx);
VOID BcmDataReturnRx(_In_ PBCM_BUS Ctx, _In_ ULONG Buf);           /* <= DISPATCH */
PUCHAR BcmRxBufVa(_In_ PBCM_BUS Ctx, _In_ ULONG Buf);              /* start of pool buffer Buf */
/* <= DISPATCH: the station flow for Prio on IfIdx: its id (BCM_FLOW_INVALID if none) and
 * whether it is open */
USHORT BcmFlowFind(_In_ PBCM_BUS Ctx, _In_ UCHAR Prio, _In_ UCHAR IfIdx, _Out_ BOOLEAN *Open);
/* PASSIVE: FLOW_RING_CREATE / DELETE and wait (2 s) for the completion; *FwStatus = its status */
NTSTATUS BcmFlowCreate(_In_ PBCM_BUS Ctx, _In_ UCHAR Prio, _In_ UCHAR IfIdx, _In_reads_(6) const UCHAR *Da,
                       _Out_ USHORT *FlowId, _Out_ LONG *FwStatus);
NTSTATUS BcmFlowDelete(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId, _Out_ LONG *FwStatus);
/* <= DISPATCH: one TX_POST on an open flowring (the 14-byte header inline, payload by
 * logical address, which must lie inside the DMA window).  Only the W4 miniport calls it. */
/* <= DISPATCH, TX bounce pool (BCM_TX_POOL x 2048 inside the window; OS packet memory can
 * lie anywhere in guest RAM, outside the DART window, so frames are always copied):
 * BcmTxSlotAlloc gives a slot's virtual address (NULL when none is free); BcmTxPost sends
 * Len bytes at Off in that slot as one TX_POST and owns the slot from then on (freed at
 * TX_STATUS); on failure the caller frees it with BcmTxSlotFree.  Only the W4 miniport
 * calls these. */
PUCHAR BcmTxSlotAlloc(_In_ PBCM_BUS Ctx, _Out_ ULONG *Slot);
VOID BcmTxSlotFree(_In_ PBCM_BUS Ctx, _In_ ULONG Slot);
NTSTATUS BcmTxPost(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId, _In_reads_(14) const UCHAR *EthHdr,
                   _In_ ULONG Slot, _In_ ULONG Off, _In_ USHORT DataLen, _In_ UCHAR Prio, _In_opt_ PVOID PktCtx);
/* <= DISPATCH, 0.1.76.0: the end of a send pass - tell the firmware about what is still unrung */
VOID BcmTxFlush(_In_ PBCM_BUS Ctx);
/* <= DISPATCH: a sender stopped by STATUS_DEVICE_BUSY or an empty pool may go on.  FlowId: the flow it was
 * stopped on (BCM_FLOW_INVALID: the pool only); a flow that is gone counts as room */
BOOLEAN BcmTxRoom(_In_ PBCM_BUS Ctx, _In_ USHORT FlowId);
VOID BcmDataWriteReceipts(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
#define BCM_SCAN_FINAL_HOST_ABORT 0xfffffffeu
ULONG BcmBusEscanRun(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG Ver, _In_ ULONG TimeoutMs,
                     _In_opt_ PFN_BCM_SCAN_PUMP Pump, _In_opt_ PVOID PumpCtx);
/* W3: Active is a request; the scan is active only when BcmBusCountryApplied, otherwise
 * it is the passive scan above (counted in ScanActiveRefused). */
ULONG BcmBusEscanRunEx(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ ULONG Ver, _In_ ULONG TimeoutMs,
                       _In_ BOOLEAN Active, _In_opt_ PFN_BCM_SCAN_PUMP Pump, _In_opt_ PVOID PumpCtx);
/* W5 (W5_CONNECT.md 2), PASSIVE, on the miniport's worker.  Every transmit-capable call
 * refuses with STATUS_INVALID_DEVICE_STATE unless BcmBusCountryApplied.
 * LinkEvents: event mask {IF, ESCAN_RESULT} + SET_SSID, AUTH, DEAUTH, DEAUTH_IND, ASSOC,
 * REASSOC, DISASSOC_IND, LINK (after BcmBusScanPrepare).
 * Connect: wpaie, auth 0, wsec, wpa_auth, mfp 0, sup_wpa 0, join (C_SET_SSID fallback for
 * join version 0); Psk FALSE = open network.  *Step = the failing step (0 = all accepted).
 * SetKey: waits for the EAPOL TX drain (<= 1 s), sends wsec_key, then zeroes its own buffers
 * and the shared ioctl request/response buffers.  Key: a built brcmf_wsec_key_le (164 B),
 * zeroed by the caller.
 * Disconnect: C_DISASSOC {reason, peer}.  DeleteFlows: every open flowring.
 * AssocIes: assoc_info (into a 512-byte buffer as brcmfmac, WL_ASSOC_INFO_MAX),
 * assoc_req_ies, assoc_resp_ies (IEs only); Step 1/2/3 = which GET failed (0 ok), Fw its
 * firmware status. */
NTSTATUS BcmBusLinkEvents(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
/* 0.1.18.0: firmware roam engine off (brcmf_dongle_roam, roamoff 1), after C_UP, PASSIVE */
NTSTATUS BcmBusRoamOff(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
NTSTATUS BcmBusConnect(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_(SsidLen) const UCHAR *Ssid,
                       _In_ ULONG SsidLen, _In_reads_(6) const UCHAR *Bssid, _In_ USHORT Chanspec,
                       _In_ BOOLEAN Psk, _Out_ ULONG *Step, _Out_ LONG *Fw);
NTSTATUS BcmBusSetKey(_In_ PBCM_BUS Ctx, _Inout_updates_bytes_(BCM_WSEC_KEY_LEN) UCHAR *Key, _Out_ LONG *Fw);
/* 0.1.17.0 (EXP2545).  Trace: IRQL <= DISPATCH, one event (BCM_KT_*).  TraceReset: at the
 * start of every connect (trace, handshake state, first-data flags).  M4Hold: PASSIVE,
 * before a pairwise key: when message 3 was received and its message 4 not yet posted,
 * wait (<= BCM_M4_HOLD_MS, inside the 1 s OID_WDI_SET_ADD_CIPHER_KEYS budget together with
 * the EAPOL drain) for that post; 0 not needed, 1 released by the M4 post, 2 timeout. */
#define BCM_M4_HOLD_MS 400u
VOID BcmBusTrace(_In_ PBCM_BUS Ctx, _In_ ULONG Kind, _In_ ULONG Cls, _In_ USHORT Aux);
VOID BcmBusTraceReset(_In_ PBCM_BUS Ctx);
ULONG BcmBusM4Hold(_In_ PBCM_BUS Ctx);
NTSTATUS BcmBusDisconnect(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Bssid, _In_ ULONG Reason, _Out_ LONG *Fw);
VOID BcmBusDeleteFlows(_In_ PBCM_BUS Ctx);
/* the firmware's current chanspec (GET "chanspec"): after link-up, the bandwidth it negotiated */
NTSTATUS BcmBusGetChanspec(_In_ PBCM_BUS Ctx, _Out_ ULONG *Chanspec);
/* 0.1.25.0: read-only WLC_GET_PM (85) */
NTSTATUS BcmBusGetPm(_In_ PBCM_BUS Ctx, _Out_ ULONG *Pm, _Out_ LONG *Fw);
/* 0.1.25.0, PASSIVE, once per second: stall detector, snapshot, live receipts */
/* 0.1.31.0: u32 iovar GET (Set FALSE, *Value out) or SET (*Value in); PASSIVE */
NTSTATUS BcmBusVarU32(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_ BOOLEAN Set, _Inout_ ULONG *Value,
                      _Out_ LONG *Fw);
BOOLEAN BcmBusAnyFlowOpen(_In_ PBCM_BUS Ctx);
/* Night (1): iovar GET whose request carries input (sta_info: the peer address first), and
 * a raw ioctl with a buffer (GET_RSSI scb_val); PASSIVE, serialised with every other ioctl
 * on the worker */
NTSTATUS BcmBusGetVarIn(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_reads_bytes_(InLen) const UCHAR *In,
                        _In_ ULONG InLen, _Out_writes_bytes_(OutLen) UCHAR *Out, _In_ ULONG OutLen, _Out_ LONG *Fw,
                        _Out_ ULONG *RespLen);
NTSTATUS BcmBusIoctlGet(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _Inout_updates_bytes_(Len) UCHAR *Buf, _In_ ULONG Len,
                        _Out_ LONG *Fw, _Out_ ULONG *RespLen);
#define BCM_C_GET_RSSI_IOCTL        127u   /* BRCMF_C_GET_RSSI, scb_val {le32 val, ea[6]} */
#define BCM_C_GET_RATE              12u    /* BRCMF_C_GET_RATE, current TX rate in 500 kbit/s units */
/* 0.1.33.0: buffer iovar GET (Set FALSE; *RespLen out) or SET; PASSIVE */
NTSTATUS BcmBusVarBuf(_In_ PBCM_BUS Ctx, _In_ const char *Name, _In_ BOOLEAN Set,
                      _Inout_updates_bytes_(Len) UCHAR *Buf, _In_ ULONG Len, _Out_ LONG *Fw, _Out_ ULONG *RespLen);  /* 0.1.31.0: any flowring slot not free */
VOID BcmBusPhaseArm(_In_ PBCM_BUS Ctx, _In_ ULONG HomeChan); /* 0.1.30.0: record the next escan */
VOID BcmBusPhaseComplete(_In_ PBCM_BUS Ctx);   /* 0.1.30.0: SCAN_COMPLETE indicated */
BOOLEAN BcmBusLiveTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* TRUE: a new stall episode */
/* 0.1.29.0: one integer ioctl, GET (Set FALSE, *Value out) or SET */
/* 0.1.60.0: port authorization (ioctl 121/122) and the peer's sta_info flags */
#define BCM_STA_INFO_BUF 320u
NTSTATUS BcmBusScbAuthorize(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Peer, _In_ BOOLEAN Authorize, _Out_ LONG *Fw);
BOOLEAN BcmBusStaInfo(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Peer, _Out_ ULONG *Flags, _Out_ ULONG *Ver,
                      _Out_ ULONG *Len, _Out_ LONG *Fw);
/* 0.1.68.0, PASSIVE: bench fault injection - the next N ioctls are treated as timed out
 * (device key FaultInjectIoctlTimeout, read by the miniport's live timer) */
VOID BcmBusInjectIoctlTimeouts(_In_ PBCM_BUS Ctx, _In_ ULONG N);
/* 0.1.69.0, PASSIVE: the association's TX-status base (Mark at association success, Clear at
 * the disassociation); the live tick records bursts relative to it */
VOID BcmBusAssocMark(_In_ PBCM_BUS Ctx);
VOID BcmBusAssocClear(_In_ PBCM_BUS Ctx);
NTSTATUS BcmBusIntIoctl(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _In_ BOOLEAN Set, _Inout_ ULONG *Value, _Out_ LONG *Fw);
/* 0.1.42.0: GET-only receipts of the firmware scan iovars (radio up, PASSIVE); the
 * ScanHomeAwayMs SET before an associated escan (PASSIVE); the ScanEndDoorbell discriminator
 * after SCAN_COMPLETE (any IRQL <= DISPATCH) */
VOID BcmBusScanVarsReceipt(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
VOID BcmBusScanHomeAway(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
VOID BcmBusScanHomeAwayRestore(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);   /* 0.1.43.0 */
VOID BcmBusScanEndDoorbell(_In_ PBCM_BUS Ctx);
#define BCM_C_GET_SCAN_PASSIVE_TIME 257u   /* brcmf fwil.h */
#define BCM_C_SET_SCAN_PASSIVE_TIME 258u
#define BCM_C_SET_PM_IOCTL          86u
#define BCM_C_SET_FAKEFRAG_IOCTL    219u   /* 0.1.33.0: BRCMF_C_SET_FAKEFRAG */
NTSTATUS BcmBusAssocIes(_In_ PBCM_BUS Ctx, _Out_writes_bytes_(ReqCap) UCHAR *Req, _In_ ULONG ReqCap, _Out_ ULONG *ReqLen,
                        _Out_writes_bytes_(RespCap) UCHAR *Resp, _In_ ULONG RespCap, _Out_ ULONG *RespLen,
                        _Out_ ULONG *Step, _Out_ LONG *Fw);
/* W3 gate: TRUE only when the configured country was SET and read back exactly. */
/* 0.1.72.0 automatic country (BcmBus.c, WIFI-AUTO-COUNTRY.md) */
VOID BcmBusCountryVote(_In_ PBCM_BUS Ctx, _In_reads_(6) const UCHAR *Bssid, _In_reads_bytes_(IesLen) const UCHAR *Ies,
                       _In_ ULONG IesLen);
VOID BcmBusCountryScanStart(_In_ PBCM_BUS Ctx);
VOID BcmBusCountryScanEnd(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_ BOOLEAN Associated);
BOOLEAN BcmBusCountryAtConnect(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx, _In_reads_bytes_opt_(IesLen) const UCHAR *Ies,
                               _In_ ULONG IesLen);
VOID BcmBusCountryRadioUp(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx);
BOOLEAN BcmBusCountryApplied(_In_ PBCM_BUS Ctx);
NTSTATUS BcmIoctl(_In_ PBCM_BUS Ctx, _In_ ULONG Cmd, _In_reads_bytes_(Len) const UCHAR *Buf,
                  _In_ ULONG Len, _Out_writes_bytes_opt_(OutCap) UCHAR *Out, _In_ ULONG OutCap,
                  _Out_ LONG *FwStatus, _Out_ ULONG *RespLen);

#endif
