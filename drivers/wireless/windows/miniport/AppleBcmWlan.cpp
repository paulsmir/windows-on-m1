// SPDX-License-Identifier: MIT
/*
 * AppleBcmWlan: WiFiCx (NetAdapterCx) miniport for the Apple BCM4378 wireless function,
 * rung W1 of docs/drivers/wifi-bt/NEXT_PLAN_WIFICX_BT.md (design:
 * docs/drivers/wifi-bt/W1_WIFICX_SKELETON.md).
 *
 * W1 scope: the shared bus/firmware layer (drivers/wireless/windows/bcmbus, the code the
 * AppleBcmProbe ladder proved on hardware) boots the dongle; this file registers the
 * device with WiFiCx, reports conservative capabilities, creates one NetAdapter with
 * placeholder queues, answers SET_ADAPTER_CONFIGURATION and TASK_SET_RADIO_STATE, and
 * completes every other WDI command as not supported while counting it per message ID
 * (the run's list of what W2 must implement).  No scan, no connect, no transmission, no
 * credentials.  The country gate holds: nothing here sets a country.
 *
 * WiFiCx ABI: WDK 10.0.26100 km/wificx/1.2/wificx.h, dot11wificxintf.h,
 * dot11wificxtypes.hpp; WDI TLV parsing with the WDK's TlvGeneratorParser
 * (wlan/2.0, WificxTLVGenParse.lib).
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <wificx.h>
#include <TlvGeneratorParser.hpp>
#include <net/virtualaddress.h>
#include <net/returncontext.h>
#include <net/wifi/exemptionaction.h>

extern "C" {
#include "BcmBus.h"
#include "bcm_frame.h"
#include "bcm_sae.h"
}

/* 0.1.70.3 (review): bcm_key_plan (common/bcm_join.c) takes the WDI key type as a number; pin the
 * values it uses to the WDK header (km/dot11wificxtypes.hpp 919-922, 10.0.26100) */
static_assert(WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY == 1, "bcm_key_plan: pairwise = 1");
static_assert(WDI_CIPHER_KEY_TYPE_GROUP_KEY == 2, "bcm_key_plan: group = 2");
static_assert(WDI_CIPHER_KEY_TYPE_IGTK == 3, "bcm_key_plan: IGTK = 3");
static_assert(WDI_CIPHER_KEY_TYPE_BIGTK == 4, "bcm_key_plan: BIGTK = 4 (refused)");

/* Allocator hooks the WDK TLV library (WificxTLVGenParse.lib) links against: the second
 * argument is TLV_CONTEXT.AllocationContext (unused here).  Nonpaged, zeroed. */
void * __cdecl operator new(size_t Size, size_t AllocationContext) noexcept
{
    UNREFERENCED_PARAMETER(AllocationContext);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, Size ? Size : 1, 'vlTB');
}

void __cdecl operator delete(void *Ptr) noexcept
{
    if (Ptr)
        ExFreePool(Ptr);
}

/* ArrayOfElements<T>::Cleanup (arrayofelements.hpp) uses delete[] on what operator new
 * (above) returned; sized forms are the C++14 variants the compiler may pick. */
void __cdecl operator delete[](void *Ptr) noexcept
{
    if (Ptr)
        ExFreePool(Ptr);
}

void __cdecl operator delete(void *Ptr, size_t Size) noexcept
{
    UNREFERENCED_PARAMETER(Size);
    if (Ptr)
        ExFreePool(Ptr);
}

void __cdecl operator delete[](void *Ptr, size_t Size) noexcept
{
    UNREFERENCED_PARAMETER(Size);
    if (Ptr)
        ExFreePool(Ptr);
}

#define WLAN_VERSION 70u
/* W2 rev 2 (after EXP2522: ABORT_TASK refused, one message ID beyond the table):
 * OID_WDI_ABORT_TASK handled as documented (a property: M3 success at once, then the target
 * task is ended as soon as possible - a running scan through brcmfmac's firmware scan abort
 * (BRCMF_C_SCAN with the request-less params), a queued scan dropped; the aborted scan's
 * SCAN_COMPLETE carries NDIS_STATUS_REQUEST_ABORTED, a status the docs do not name);
 * WDI_SET_LOCATION_PRIVACY (138) accepted and recorded (the driver performs no location
 * operations, 802.11mc/FTM is not implemented); the per-ID table covers every WDI ID
 * (0..255); bcmbus now clears the previous load's receipts. */
/* W2 (after EXP2521: adapter up; Windows sent TASK_SCAN x5, TASK_DOT11_RESET x2,
 * GET_STATISTICS, SET_ADAPTER_CONFIGURATION; no SET_RADIO_STATE): a PASSIVE command worker
 * (SendCommand runs at <= DISPATCH and must not block on firmware ioctls); the radio is
 * brought up at D0 (we report SoftwareRadioState on, and Windows sends SET_RADIO_STATE only
 * on a host toggle); TASK_SCAN -> the shared passive escan with BSS-entry live updates and
 * SCAN_COMPLETE; TASK_DOT11_RESET -> M3 + DOT11_RESET_COMPLETE; GET_STATISTICS -> one empty
 * PHY statistics entry, no peers.  W3: with the CountryCode property applied and read back
 * (BcmBusCountryApplied) a scan Windows allows to probe is ACTIVE; otherwise scans are
 * PASSIVE whatever AllowedScanType asks, because the country gate is closed: WDI's TASK_SCAN rule "the adapter must not violate regulatory
 * restrictions" with no known country means passive (no probe requests); results are
 * reported normally, capabilities claim nothing about active scanning; the request type is
 * counted in receipts. */
/* W1 rev 2 (after EXP2520): "cap" read with brcmfmac's MAX_CAPS_BUFFER_SIZE (768, feature.c)
 * instead of 199 bytes (EXP2520: BCME_BUFTOOSHORT -14); INF interface keywords moved to
 * NetAdapterCx install-section directives (see AppleBcmWlan.inf). */
#define WLAN_CAPS_BUFFER_SIZE 768u
/* Bus stages for the miniport: everything EXP2518 (R5b) proved, no scan:
 * EROM|PASSIVE|OTP|WDRESET|DOWNLOAD|MSGBUF|LINKPM_OFF|OTP_LINUX|DMA_IDX|PREINIT|BLOBS */
/* W3: + STAGE_COUNTRY (0x8000): the bus applies the CountryCode property after the CLM and
 * reads it back; BcmBusCountryApplied is the only key to active scan and to TX posts.  With
 * the property Not set the behaviour is exactly 0.1.9.0 (passive scans, no TX). */
#define WLAN_BUS_STAGES 0xADFFu   /* W4 4b: + STAGE_RXPOST (data buffer allocated at download) */
#define WLAN_MSGID_SLOTS 256u

#define WLAN_SCAN_TIMEOUT_MS 10000u
#define WLAN_BSS_BATCH 16u          /* entries per BSS_ENTRY_LIST indication */
#define WLAN_BSS_QUEUE_MAX 256u     /* pending entries; more are dropped and counted */
#define WLAN_FRAME_MAX 2048u

enum { WLAN_WORK_RADIO = 1, WLAN_WORK_SCAN = 2, WLAN_WORK_RESET = 3, WLAN_WORK_FLOW = 4,
       WLAN_WORK_CONNECT = 5, WLAN_WORK_KEYS = 6, WLAN_WORK_DISCONNECT = 7, WLAN_WORK_LINKDOWN = 8,
       WLAN_WORK_CHANSPEC = 9, WLAN_WORK_RECOVER = 10,
       WLAN_WORK_FWTRAP = 11,     /* 0.1.55.0 */
       WLAN_WORK_LINKQ = 12,      /* 0.1.65.0 (0.1.34.0 link quality, renumbered) */
       WLAN_WORK_DROPLINK = 13,   /* 0.1.65.0: bench one-shot DropLinkNow */
       WLAN_WORK_O2 = 14,         /* 0.1.67.x (0.1.38.0 O2 guard, renumbered; default off) */
       WLAN_WORK_SAE = 15,        /* U-FW TEST probe: the request in WLAN_CONTEXT.SaeProbe */
       WLAN_WORK_SAEGET = 16 };   /* Form 2 (GET only): device key SaeProbeNow */
/* 0.1.59.0: WLAN_WORK_SCAN Arg bit: a bench self-scan (device key ScanSelfNow), no WDI side */
#define WLAN_SCAN_SELF 0x80000000u

/* W5 (docs/drivers/wifi-bt/W5_CONNECT.md).  Connection state, owned by the worker; the DPC
 * event hook only reads it and signals LinkEvent / queues LINKDOWN. */
enum { WLAN_CONN_IDLE = 0, WLAN_CONN_CONNECTING = 1, WLAN_CONN_ASSOCIATED = 2, WLAN_CONN_DISCONNECTING = 3 };
#define WLAN_CONNECT_BSS_MAX 4u
#define WLAN_CONNECT_TIMEOUT_MS 10000u
#define WLAN_DISCONNECT_TIMEOUT_MS 2000u
#define WLAN_ASSOC_IES_MAX 512u
#define WLAN_LISTEN_INTERVAL 10u      /* not reported by the firmware; documented in the W5 note */
#define WLAN_RX_HOLD_MAX 16u          /* 0.1.12.0: frames held between link-up and the association result */

typedef struct WLAN_CONNECT_BSS {
    UCHAR Bssid[6];
    UINT32 Channel;
    WDI_BAND_ID Band;
    INT32 Rssi;                      /* 0.1.20.0: the entry's SignalInfo.RSSI (join order input) */
    ULONG FrameLen;                  /* beacon / probe response as Windows handed it back */
    UCHAR Frame[WLAN_FRAME_MAX];
} WLAN_CONNECT_BSS;

typedef struct WLAN_CONNECT {
    UCHAR Ssid[32];
    ULONG SsidLen;
    BOOLEAN Psk;                     /* RSNA_PSK + CCMP/CCMP; FALSE = open, no cipher */
    ULONG ConnClass;                 /* 0.1.64.0: bcm_conn_class (BCM_CONN_*) */
    BOOLEAN Supported;               /* the algorithms are ones the capabilities claim */
    BOOLEAN MfpHost;                 /* 0.1.70.3: Windows' ConnectionSettings.MFPEnabled */
    ULONG NBss;
    ULONG HostCount;                 /* 0.1.20.0: entries in Windows' list (first WLAN_CONNECT_BSS_MAX kept) */
    UCHAR Order[WLAN_CONNECT_BSS_MAX];   /* try order (bcm_join_order), host indexes */
    WLAN_CONNECT_BSS Bss[WLAN_CONNECT_BSS_MAX];
} WLAN_CONNECT, *PWLAN_CONNECT;

/* key material in flight from SendCommand to the worker: non-paged, zeroed before free */
typedef struct WLAN_KEY {
    BOOLEAN Delete;
    UINT32 Index, Flags;
    BOOLEAN HasPeer;
    UCHAR Peer[6];
    UCHAR Key[16];
    UINT32 RxivHi;
    USHORT RxivLo;
    BOOLEAN RxivSet;
} WLAN_KEY;
#define WLAN_KEYS_MAX 4u
typedef struct WLAN_KEYS {
    ULONG N;
    ULONG Refused;
    WLAN_KEY K[WLAN_KEYS_MAX];
} WLAN_KEYS, *PWLAN_KEYS;

typedef struct WLAN_WORK {
    LIST_ENTRY Link;
    ULONG Kind;
    ULONG Arg;                       /* RADIO: 1 on / 0 off; SCAN: 1 = Windows allows active;
                                      * DISCONNECT: 802.11 reason; LINKDOWN: firmware event */
    WDI_MESSAGE_HEADER Hdr;          /* request PortId / TransactionId for the M4 */
    PVOID Data;                      /* CONNECT: PWLAN_CONNECT; KEYS: PWLAN_KEYS (owned) */
    WIFIREQUEST Request;             /* KEYS: the set, completed by the worker */
} WLAN_WORK, *PWLAN_WORK;

typedef struct WLAN_BSS {
    LIST_ENTRY Link;
    WDI_MAC_ADDRESS Bssid;
    INT32 Rssi;
    UINT32 Channel;
    WDI_BAND_ID Band;
    ULONG FrameLen;
    UINT8 Frame[1];                  /* FrameLen bytes */
} WLAN_BSS, *PWLAN_BSS;

typedef struct WLAN_CONTEXT {
    NETADAPTER Adapter;
    BOOLEAN RadioOn;
    BOOLEAN CapsSet;
    BOOLEAN Prepared;                /* event mask, C_UP, SET_INFRA done this D0 */
    ULONG ScanVer;
    ULONG BeaconHeader;              /* Parameters WlanBeaconHeader: 0 (default, EXP2538) body, 1 full frame, 2 IEs only */
    WDFWORKITEM Work;
    WDFTIMER Live;                    /* 0.1.25.0: 1 s receipts (one-shot, re-armed) */
    volatile LONG LiveStop;
    volatile LONG LiveTicks;   /* 0.1.50.0: heartbeat marker every 8th tick */
    KSPIN_LOCK Lock;
    LIST_ENTRY Pending;              /* WLAN_WORK */
    LIST_ENTRY BssQueue;             /* WLAN_BSS, filled by the DPC hook */
    ULONG BssQueued;
    LONGLONG BssFirstTicks;
    USHORT ScanPort;
    UINT32 ScanTransaction;          /* TransactionId of the running scan task, 0 = none */
    volatile LONG Commands;
    volatile LONG Unsupported;
    volatile LONG PerId[WLAN_MSGID_SLOTS]; /* commands received, by WDI message ID */
    volatile LONG ScanTasks, ScanReqActive, ScanReqPassive, ScanReqAuto, ScanFinalLast;
    volatile LONG ScanDoneActive, ScanDonePassive;   /* W3: what the bus actually ran */
    volatile LONG BssReported, BssDropped, BssNoFrame, BssIndications, BssIndicationErrors;
    volatile LONG ResetTasks, StatsGets, RadioTasks;
    volatile LONG Aborts, AbortsRunning, AbortsQueued, AbortsNoTarget, AbortTargetId, AbortScanFw;
    volatile LONG LocationPrivacy;   /* last WDI_SET_LOCATION_PRIVACY value, -1 = never set */
    volatile LONG IdsBeyondTable;
    /* W4 4b data path */
    NETPACKETQUEUE TxQueue, RxQueue;
    volatile LONG Associated;        /* set by W5 association only; 0: TX dropped, never posted */
    UCHAR Bssid[6];                  /* the AP (W5); RX frames are built FromDS with it */
    KSPIN_LOCK RxPendLock;
    struct { USHORT Buf, Off, Len; } RxPend[BCM_RX_POOL];
    ULONG RxPendHead, RxPendCount;
    UCHAR FlowDa[4][6];              /* first DA seen per FIFO, for the create request */
    volatile LONG FlowWanted;        /* bit per FIFO: create requested */
    volatile LONG TxSeen, TxNotAssoc, TxIgnored, TxPosted, TxCompleted, TxBusy, TxNoFlow, TxTooBig;
    volatile LONG TxClass[4];        /* bcm_frame_classify: unknown, 802.11 data, 802.11 QoS, Ethernet */
    volatile LONG TxSnap, TxConvErr[6], TxExempt[3];
    volatile LONG RxSeen, RxNotAssoc, RxIndicated, RxPendFull, RxConvErr, RxReturned;
    volatile LONG FlowCreates, FlowCreateFail;
    /* W5 */
    volatile LONG ConnState;         /* WLAN_CONN_* */
    volatile LONG ConnTransaction;   /* TransactionId of the running connect, -1 aborted */
    KEVENT LinkEvent;                /* the DPC hook: a link class arrived while waiting */
    volatile LONG LinkClass, LinkEventType, LinkStatus, LinkReason;
    volatile LONG ConnectTasks, ConnectOk, ConnectFail, AssocResults, AssocLastStatus, AssocLastIhv;
    volatile LONG AssocIndicationErrors, KeysAdd, KeysAddFail, KeysRefused, KeysDel, DisconnectTasks;
    volatile LONG Disassociations, LinkDownEvents, RxEapol, ConnectAborts;
    volatile LONG RxEarly;           /* 0.1.12.0: link up, association result not yet indicated */
    volatile LONG RxHeld, RxEarlyFlushed;
    volatile LONG RxHoldOpenEv;      /* 0.1.23.0: event type that opened the last hold (0xff none) */
    volatile LONG64 LinkUpTime;      /* 0.1.30.0: interrupt time of the last connect's LINK up */
    ULONG FlowBind[4][2];            /* 0.1.30.0: per slot {creates << 8 | first-DA class, ms since LINK} */
    ULONG VarFlPrioMap[12];          /* 0.1.31.0: WlanBusVarStep record (bus:fl_prio_map) */
    ULONG VarH2dIdx[12];             /* 0.1.31.0: WlanBusVarStep record (bus:h2dindx_w_d2hdma) */
    /* 0.1.33.0 brcmfmac-difference keys, each a WLAN_KREC record: [0] key [1] action (0 none,
     * 1 apply, 2 restore, 3 skipped) [2..5] statuses of the writes in order (0xffffffff not
     * attempted) [6] read-back (0xffffffff none) [7] successful applies */
    ULONG KRoam[8], KWnm[8], KArpNd[8], KFakeFrag[8], KJoinPref[8], KWsecGtk[8];
    uint32_t WrRoam, WrWnm, WrArpNd, WrFakeFrag, WrJoinPref;
    ULONG VarAllAsBrcmfmac, VarWsecAfterGtk;
    UCHAR JoinPrefFirst[16];
    ULONG JoinPrefFirstLen;          /* 0xffffffff = not read yet */
    volatile LONG FwMoves, FwMoveSame, FwMoveOther, FwRoamAttempts;  /* 0.1.33.0, no address kept */
    /* night (1): link quality after association (LINK_STATE_CHANGE) and GET_STATISTICS */
    bcm_linkq LinkQ;
    bcm_sta_info StaLast;            /* the last sta_info of the joined BSS (counters only) */
    USHORT ConnPort;                 /* the port of the successful connect */
    volatile LONG LinkQPending, LinkQTicks;
    volatile LONG LinkQSamples, LinkQIndications, LinkQStaFw, LinkQRssiSrc, LinkQRssi, LinkQLast;
    volatile LONG LinkQGenStatus;    /* 0.1.70.1: the LINK_STATE_CHANGE generator's status (-1 = never ran) */
    volatile LONG LinkQStaLen, LinkQStaVerLen, LinkQRateSrc;   /* EXP2728: reply length, ver|len, rate source 1 sta_info / 2 GET_RATE */
    /* W6 R1: O2 guard (0.1.38.0; key O2Guard 1 = act, default 0 = receipts only) */
    bcm_o2 O2;
    ULONG VarO2Guard;
    volatile LONG O2Queued, O2Acted, O2NotAssoc;
    volatile LONG JoinChannel, JoinBand, JoinChanspec, JoinPhyIes;   /* 0.1.13.0: no address */
    volatile LONG JoinPm, JoinPmFw;   /* 0.1.25.0: firmware PM after the join, read-only */
    /* 0.1.27.0: last 8 WDI scan tasks, 8 words each: task number, associated, probing
     * allowed, firmware final, TX posted / statuses before, TX posted / statuses after */
    ULONG ScanRec[8][8];
    volatile LONG ScanAssocRuns;
    /* 0.1.29.0 run-time variants (device key, read at each scan / connect / stall) */
    ULONG VarScanAssocMode, VarStallRecover, VarJoinPm;
    /* 0.1.54.0 WORKAROUND RecreateAtScanEnd (not a fix): no mid-scan re-create (a ring created
     * during the scan is gated too, EXP2658-2663); one re-create at the scan end instead */
    ULONG VarRecreateAtScanEnd;
    volatile LONG ScanEndRecreates, StallRecoverSuppressedInScan, ScanEndRecreateMs;
    volatile LONG ScanEndRecreateAt;
    /* 0.1.55.0: firmware traps handled on this start, scans refused while trapped, last action */
    volatile LONG FwTraps, ScanRefusedFwDead;
    volatile LONG SelfScans;              /* 0.1.59.0 */
    /* 0.1.60.0: port authorization (device key ScbAuthorize, read at association) and the
     * peer's sta_info flags at association / keys / after each scan ([point][flags, ver, len,
     * fw]; flags 0xffffffff = no answer) */
    ULONG VarScbAuthorize, ScbKeyP, ScbKeyG, ScbSent;
    bcm_scb Scb;                          /* 0.1.63.0: production machine (bcm_scb_event) */
    ULONG RoamRefused;                    /* 0.1.64.0: RoamEngine / AllAsBrcmfmac roam refused (ScbAuthorize on) */
    volatile LONG ScbAuthoLost, ScbChecks;   /* 0.1.64.0: AUTHO clear after an accepted authorize; re-checks */
    volatile LONG DropLinkRuns;           /* 0.1.65.0: DropLinkNow carried out */
    volatile LONG ScbAuthoClear;          /* 0.1.66.0: clear AUTHO readings (before the debounce) */
    ULONG ConnBssOffered, ConnBssDistinct, ConnBss2G, ConnBss5G;   /* 0.1.65.0: counts only (D9) */
    ULONG ScbFallback;                    /* 0.1.63.0: authorize failed twice -> scan-end re-create */
    volatile LONG ScbAuthN, ScbAuthStatus, ScbAuthFw, ScbDeauthN, ScbDeauthStatus, ScbDeauthFw;
    ULONG StaInfo[3][4];
    volatile LONG StaInfoScanN;
    ULONG FwTrapActionLast;
    /* 0.1.32.0 variant TxHoldScan: no TX post from the escan to SCAN_COMPLETE while associated;
     * frames wait in the NetAdapter packet ring (in order, bounded by it, none dropped here) */
    ULONG VarTxHoldScan;
    volatile LONG TxHold;            /* 1 while an associated escan runs with the variant */
    volatile LONG TxHeldNow;         /* packets waiting at the last deferred Advance */
    volatile LONG TxHoldRuns, TxHoldDeferrals, TxHeldMax, TxHeldReleased, TxHeldReleasedLast;
    LONG PmWritten;                   /* -1: never written (firmware default) */
    ULONG PassiveTimeOrig, PassiveTimeSet; /* 0xffffffff: not read / not set */
    LONG PassiveTimeFw, JoinPmSetFw;
    ULONG ScanOneCsLast, ScanSkippedAssoc;
    volatile LONG RecoverRuns, RecoverProbeTicks;
    ULONG RecoverProbe[8];            /* posted/statuses before, after delete, at +5 s; flow */
    volatile LONG ConnHostBss, ConnN2g, ConnN5g, ConnN6g, ConnFirst, ConnJoinedIdx;  /* 0.1.20.0: counts / indexes only */
    UCHAR ConnList[WLAN_CONNECT_BSS_MAX * 4];   /* per kept entry {band 2/5/6, channel, RSSI int8, try rank} */
    volatile LONG ConnListLen;
    volatile LONG KeyFlagsPw, KeyFlagsGrp;  /* 0.1.22.0: wsec_key flags of the last pairwise / group add (0xff none) */
    volatile LONG TeardownKeyDeletes;        /* 0.1.21.0: group-slot deletes at teardown (3 per teardown) */
    /* 0.1.70.2: what Windows asked for in the last TASK_CONNECT (bcm_auth_mask / bcm_cipher_mask16:
     * unicast | multicast << 16), our class (0 refused, 1 open, 2 PSK; 0xff none yet), the MFP
     * class of the last BSS tried (0 none, 1 capable, 2 required, 0xff unknown), the SSID count
     * of the last scan request, and the idle seconds (no data TX posted) while associated */
    volatile LONG ConnAuthMask, ConnCipherMask, ConnClassLast, ConnBssMfp, ScanSsidCount, IdleLastMin;
    /* 0.1.70.3 (P3 PMF): the plan's "mfp" value of the last BSS tried (0xff = refused / none yet),
     * Windows' MFPEnabled of the last connect, IGTKs installed / refused, the last IGTK fw code */
    volatile LONG MfpPlan, MfpHost, KeysIgtk, KeysIgtkRefused, IgtkFw;
    volatile LONG ConnBssAkmMask;    /* 0.1.70.3 (review): the AP's AKM suites of the BSS tried (0 unknown) */
    bcm_idle Idle;
    volatile LONG ConnBtm, AssocExtCapBtm;   /* 0.1.19.0: Windows' connect BSSTransitionSupported (0xff unset); bit 19 of our request (0 none, 1 clear, 2 set) */
    volatile LONG ChanspecLast, ChanspecChanged, ChanspecReads;   /* 0.1.18.0: re-read after roam events / link down */
    volatile LONG LinkState, LinkSets;   /* 0.1.16.0: NetAdapter media state 0 unset/1 disconnected/2 connected */
    volatile LONG AssocIesStep, AssocIesFw;
    ULONG TxFormat;                  /* Parameters WlanTxFormat: 0 802.11 (default), 1 auto, 2 Ethernet */
    ULONG RxFormat;                  /* Parameters WlanRxFormat: 0 802.11+SNAP (default), 1 Ethernet */
    /* U-FW TEST probe (bcm_sae.h): the control device, the one pending request (owned by the
     * worker once queued), the event capture (codes only; the event address is not read) */
    WDFDEVICE SaeCdo;
    PVOID volatile SaeProbe;
    volatile LONG SaeActive, SaeRuns;
    KEVENT SaeEvent;
    KSPIN_LOCK SaeLock;
    bcm_sae_track SaeTrack;
    LONG64 SaeT0;
} WLAN_CONTEXT, *PWLAN_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLAN_CONTEXT, WlanGetContext)

typedef struct WLAN_QUEUE {
    NET_RING_COLLECTION const *Rings;
    BOOLEAN Rx;
    NETPACKETQUEUE Queue;
    WDFDEVICE Device;
    NET_EXTENSION VaExt, RcExt, ExemptExt;
    volatile UCHAR *Done;            /* TX: per packet-ring index, TX_STATUS seen */
    volatile LONG Gen;               /* TX: bumped at cancel; stale TX_STATUS ignored */
    volatile LONG Notify;
} WLAN_QUEUE, *PWLAN_QUEUE;
static WDFDEVICE g_WlanDevice;       /* one device (EvtReturnRxBuffer gets only the adapter) */
static const UCHAR g_Fifo2Prio[4] = {0, 1, 4, 6};   /* a priority that maps to each FIFO (prio2fifo) */
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLAN_QUEUE, WlanQueueGetContext)

extern "C" DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD WlanEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE WlanEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE WlanEvtReleaseHardware;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED WlanEvtD0ExitPreInterruptsDisabled;   /* 0.1.45.0 */
EVT_WDF_DEVICE_D0_EXIT WlanEvtD0Exit;
EVT_WDF_TIMER WlanEvtLiveTimer;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED WlanEvtD0EntryPostInterruptsEnabled;
EVT_WIFI_DEVICE_SEND_COMMAND WlanEvtSendCommand;
EVT_WIFI_DEVICE_CREATE_ADAPTER WlanEvtCreateAdapter;
EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE WlanEvtCreateWifiDirectDevice;
EVT_NET_ADAPTER_CREATE_TXQUEUE WlanEvtCreateTxQueue;
EVT_NET_ADAPTER_CREATE_RXQUEUE WlanEvtCreateRxQueue;
EVT_NET_ADAPTER_RETURN_RX_BUFFER WlanEvtReturnRxBuffer;
EVT_PACKET_QUEUE_ADVANCE WlanEvtQueueAdvance;
EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED WlanEvtQueueSetNotificationEnabled;
EVT_PACKET_QUEUE_CANCEL WlanEvtQueueCancel;
EVT_WDF_WORKITEM WlanEvtWork;

/* ---------------------------------------------------------------- capabilities -- */

/* W1: static, conservative.  2.4 GHz 1-13 and 5 GHz UNII channels as frequencies; the
 * firmware's country decides what is actually usable (W2 replaces this with the
 * firmware's own "chanspecs" list, W3 with the gated country). */
static WDI_CHANNEL_MAPPING_ENTRY g_Ch24[13];
static WDI_CHANNEL_MAPPING_ENTRY g_Ch5[25];
static const UINT32 g_Ch5Num[25] = {36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116,
                                    120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
static WDI_PHY_TYPE g_Phy24[] = {WDI_PHY_TYPE_HRDSSS, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT};
static WDI_PHY_TYPE g_Phy5[] = {WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT};
static UINT32 g_Width24[] = {20};
static UINT32 g_Width5[] = {20, 40, 80};
static WIFI_BAND_INFO g_Bands[2];
static WIFI_PHY_INFO g_Phys[5];
static DOT11_AUTH_CIPHER_PAIR g_Unicast[2];
static DOT11_AUTH_CIPHER_PAIR g_Multicast[2];

static VOID WlanAddRates(WIFI_PHY_INFO *Info, WDI_PHY_TYPE Type, const UINT16 *Rates, SIZE_T Count)
{
    SIZE_T i;
    RtlZeroMemory(Info, sizeof(*Info));
    Info->PhyType = Type;
    for (i = 0; i < Count && i < WDI_MAX_DATA_RATE_ENTRIES; i++) {
        Info->DataRateList[i].DataRateFlag = WDI_DATA_RATE_TX_RATE | WDI_DATA_RATE_RX_RATE;
        Info->DataRateList[i].DataRateValue = Rates[i]; /* 500 kb/s units */
    }
    Info->NumberDataRateEntries = i;
}

static NTSTATUS WlanSetCapabilities(_In_ WDFDEVICE Device)
{
    static const UINT16 dsss[] = {2, 4, 11, 22};
    static const UINT16 ofdm[] = {12, 18, 24, 36, 48, 72, 96, 108};
    WIFI_DEVICE_CAPABILITIES dev;
    WIFI_STATION_CAPABILITIES sta;
    WIFI_BAND_CAPABILITIES band;
    WIFI_PHY_CAPABILITIES phy;
    NTSTATUS status;
    ULONG i;

    for (i = 0; i < 13; i++) {
        g_Ch24[i].ChannelNumber = i + 1;
        g_Ch24[i].ChannelCenterFrequency = 2412 + 5 * i;
    }
    for (i = 0; i < 25; i++) {
        g_Ch5[i].ChannelNumber = g_Ch5Num[i];
        g_Ch5[i].ChannelCenterFrequency = 5000 + 5 * g_Ch5Num[i];
    }

    WIFI_DEVICE_CAPABILITIES_INIT(&dev);
    dev.HardwareRadioState = TRUE;
    dev.SoftwareRadioState = TRUE;
    dev.ActionFramesSupported = FALSE;
    dev.NumRxStreams = 1; /* W2 reads rxchain/txchain */
    dev.NumTxStreams = 1;
    dev.SAEAuthenticationSupported = FALSE; /* only once the firmware's "sae_ext" is proven (W1 records "cap") */
    dev.NumRadios = 1;
    status = WifiDeviceSetDeviceCapabilities(Device, &dev);
    BcmWriteReceipt(Device, L"WlanDevCapsStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;

    g_Unicast[0].AuthAlgoId = DOT11_AUTH_ALGO_80211_OPEN;
    g_Unicast[0].CipherAlgoId = DOT11_CIPHER_ALGO_NONE;
    g_Unicast[1].AuthAlgoId = DOT11_AUTH_ALGO_RSNA_PSK;
    g_Unicast[1].CipherAlgoId = DOT11_CIPHER_ALGO_CCMP;
    g_Multicast[0] = g_Unicast[0];
    g_Multicast[1] = g_Unicast[1];
    WIFI_STATION_CAPABILITIES_INIT(&sta);
    sta.ScanSSIDListSize = 4;
    sta.DesiredSSIDListSize = 1;
    sta.PrivacyExemptionListSize = 1;
    sta.KeyMappingTableSize = 4;
    sta.DefaultKeyTableSize = 4;
    sta.WEPKeyValueMaxLength = 0;
    sta.MaxNumPerSTA = 4;
    sta.SupportedQOSFlags = 0;
    sta.MFPCapable = 1;                      /* 0.1.70.3 (P3): PMF per BSS, WIFI-PMF-DESIGN.md */
    sta.NumSupportedUnicastAlgorithms = 2;
    sta.UnicastAlgorithmsList = g_Unicast;
    sta.NumSupportedMulticastDataAlgorithms = 2;
    sta.MulticastDataAlgorithmsList = g_Multicast;
    status = WifiDeviceSetStationCapabilities(Device, &sta);
    BcmWriteReceipt(Device, L"WlanStaCapsStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;

    RtlZeroMemory(g_Bands, sizeof(g_Bands));
    g_Bands[0].BandID = WDI_BAND_ID_2400;
    g_Bands[0].BandState = TRUE;
    g_Bands[0].NumValidPhyTypes = ARRAYSIZE(g_Phy24);
    g_Bands[0].ValidPhyTypeList = g_Phy24;
    g_Bands[0].NumValidChannelTypes = ARRAYSIZE(g_Ch24);
    g_Bands[0].ValidChannelTypes = g_Ch24;
    g_Bands[0].NumChannelWidths = ARRAYSIZE(g_Width24);
    g_Bands[0].ChannelWidthList = g_Width24;
    g_Bands[1].BandID = WDI_BAND_ID_5000;
    g_Bands[1].BandState = TRUE;
    g_Bands[1].NumValidPhyTypes = ARRAYSIZE(g_Phy5);
    g_Bands[1].ValidPhyTypeList = g_Phy5;
    g_Bands[1].NumValidChannelTypes = ARRAYSIZE(g_Ch5);
    g_Bands[1].ValidChannelTypes = g_Ch5;
    g_Bands[1].NumChannelWidths = ARRAYSIZE(g_Width5);
    g_Bands[1].ChannelWidthList = g_Width5;
    WIFI_BAND_CAPABILITIES_INIT(&band);
    band.NumBands = 2;
    band.BandInfoList = g_Bands;
    status = WifiDeviceSetBandCapabilities(Device, &band);
    BcmWriteReceipt(Device, L"WlanBandCapsStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;

    WlanAddRates(&g_Phys[0], WDI_PHY_TYPE_HRDSSS, dsss, ARRAYSIZE(dsss));
    WlanAddRates(&g_Phys[1], WDI_PHY_TYPE_ERP, ofdm, ARRAYSIZE(ofdm));
    WlanAddRates(&g_Phys[2], WDI_PHY_TYPE_OFDM, ofdm, ARRAYSIZE(ofdm));
    WlanAddRates(&g_Phys[3], WDI_PHY_TYPE_HT, ofdm, ARRAYSIZE(ofdm));
    WlanAddRates(&g_Phys[4], WDI_PHY_TYPE_VHT, ofdm, ARRAYSIZE(ofdm));
    WIFI_PHY_CAPABILITIES_INIT(&phy);
    phy.NumPhyTypes = ARRAYSIZE(g_Phys);
    phy.PhyInfoList = g_Phys;
    status = WifiDeviceSetPhyCapabilities(Device, &phy);
    BcmWriteReceipt(Device, L"WlanPhyCapsStatus", (ULONG)status);
    return status;
}

/* ------------------------------------------------------------ firmware facts -- */

/* GET iovar into Out; returns the dongle status or an NTSTATUS-as-LONG on transport errors. */
static LONG WlanGetVar(_In_ PBCM_BUS Bus, _In_ const char *Name, _Out_writes_bytes_(OutLen) UCHAR *Out,
                       _In_ ULONG OutLen, _Out_ ULONG *RespLen)
{
    UCHAR *io;
    SIZE_T n;
    LONG fw = 0;
    NTSTATUS st;
    *RespLen = 0;
    RtlZeroMemory(Out, OutLen);
    n = strlen(Name) + 1;
    if (n + OutLen > BCM_MB_IOCTL_REQ_LEN)
        return (LONG)STATUS_BUFFER_TOO_SMALL;
    /* brcmf_fil_iovar_data_get: "name\0" + a zeroed data area of the full output size */
    io = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, n + OutLen, 'vgWB');
    if (!io)
        return (LONG)STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(io, Name, n);
    st = BcmIoctl(Bus, BCM_C_GET_VAR, io, (ULONG)(n + OutLen), Out, OutLen, &fw, RespLen);
    ExFreePool(io);
    return st == STATUS_SUCCESS ? fw : (LONG)st;
}

/* After the bus is up (interrupts on): the facts W2/W6 need, as receipts only. */
static VOID WlanQueryFirmware(_In_ WDFDEVICE Device)
{
    PBCM_BUS bus = BcmBusGetContext(Device);
    UCHAR *out = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, WLAN_CAPS_BUFFER_SIZE + 1, 'pcWB');
    ULONG rl = 0;
    LONG fw;

    if (!out)
        return;
    fw = WlanGetVar(bus, "cap", out, WLAN_CAPS_BUFFER_SIZE, &rl);
    BcmWriteReceipt(Device, L"WlanCapFw", (ULONG)fw);
    BcmWriteReceipt(Device, L"WlanCapRespLen", rl);
    if (fw == 0) {
        out[WLAN_CAPS_BUFFER_SIZE] = 0;
        BcmWriteReceiptText(Device, L"WlanFwCap", out, (ULONG)strlen((const char *)out));
        /* brcmfmac feature.c brcmf_fwcap_map: "sae " = SAE in firmware, "sae_ext" = SAE
         * frames handled by the host supplicant (what WiFiCx's host-side SAE needs) */
        BcmWriteReceipt(Device, L"WlanCapSaeExt", strstr((const char *)out, "sae_ext") ? 1u : 0u);
        BcmWriteReceipt(Device, L"WlanCapSae", strstr((const char *)out, "sae ") ? 1u : 0u);
    }
    fw = WlanGetVar(bus, "txchain", out, 4, &rl);
    BcmWriteReceipt(Device, L"WlanTxChainFw", (ULONG)fw);
    if (fw == 0)
        BcmWriteReceipt(Device, L"WlanTxChain", (ULONG)out[0] | ((ULONG)out[1] << 8));
    fw = WlanGetVar(bus, "rxchain", out, 4, &rl);
    BcmWriteReceipt(Device, L"WlanRxChainFw", (ULONG)fw);
    if (fw == 0)
        BcmWriteReceipt(Device, L"WlanRxChain", (ULONG)out[0] | ((ULONG)out[1] << 8));
    ExFreePool(out);
}

/* -------------------------------------------------------------- WDI commands -- */

static TLV_CONTEXT WlanTlvContext(_In_ WDFDEVICE Device)
{
    TLV_CONTEXT ctx = {0, WifiDeviceGetOsWdiVersion(Device)};
    return ctx;
}

/* M3: the request's own header (PortId/TransactionId) with Status, plus optional TLVs. */
static VOID WlanCompleteM3Data(_In_ WIFIREQUEST Request, _In_ NDIS_STATUS Status,
                               _In_reads_bytes_opt_(TlvLen) const UINT8 *Tlvs, _In_ ULONG TlvLen)
{
    UINT inLen = 0, outLen = 0;
    PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)WifiRequestGetInOutBuffer(Request, &inLen, &outLen);
    ULONG need = sizeof(WDI_MESSAGE_HEADER) + TlvLen;
    if (!hdr || outLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_BUFFER_TOO_SMALL, 0);
        return;
    }
    if (outLen < need) {
        WifiRequestSetBytesNeeded(Request, need);
        WifiRequestComplete(Request, STATUS_BUFFER_OVERFLOW, 0);
        return;
    }
    hdr->Status = Status;
    if (TlvLen && Tlvs)
        RtlCopyMemory(hdr + 1, Tlvs, TlvLen);
    WifiRequestComplete(Request, Status == NDIS_STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED, need);
}

static VOID WlanCompleteM3(_In_ WIFIREQUEST Request, _In_ NDIS_STATUS Status)
{
    WlanCompleteM3Data(Request, Status, NULL, 0);
}

/* M4 / unsolicited indication: a bare WDI_MESSAGE_HEADER (the completions W2 sends carry
 * no TLV: TlvGenerated_.hpp EmptyMessageStructureType). */
static VOID WlanIndicateHeader(_In_ WDFDEVICE Device, _In_ UINT16 IndicationId,
                               _In_ const WDI_MESSAGE_HEADER *Request, _In_ NDIS_STATUS Status)
{
    WDFMEMORY mem = NULL;
    PWDI_MESSAGE_HEADER m;
    if (!NT_SUCCESS(WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'nlWB',
                                    sizeof(WDI_MESSAGE_HEADER), &mem, (PVOID *)&m)))
        return;
    RtlZeroMemory(m, sizeof(*m));
    m->PortId = Request->PortId;
    m->TransactionId = Request->TransactionId;
    m->Status = Status;
    WifiDeviceReceiveIndication(Device, IndicationId, mem);
    WdfObjectDelete(mem);
}

static ULONG WlanReadVar(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Max);   /* 0.1.29.0 */

static VOID WlanQueueWork(_In_ WDFDEVICE Device, _In_ ULONG Kind, _In_ ULONG Arg, _In_opt_ const WDI_MESSAGE_HEADER *Hdr)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PWLAN_WORK work = (PWLAN_WORK)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_WORK), 'kwWB');
    KIRQL irql;
    if (work) {
        work->Kind = Kind;
        work->Arg = Arg;
        if (Hdr)
            work->Hdr = *Hdr;
        KeAcquireSpinLock(&w->Lock, &irql);
        InsertTailList(&w->Pending, &work->Link);
        KeReleaseSpinLock(&w->Lock, irql);
    }
    WdfWorkItemEnqueue(w->Work); /* also flushes the counters (EXP2521 bench note) */
}

static BOOLEAN WlanQueueWorkData(_In_ WDFDEVICE Device, _In_ ULONG Kind, _In_ ULONG Arg,
                                 _In_opt_ const WDI_MESSAGE_HEADER *Hdr, _In_opt_ PVOID Data,
                                 _In_opt_ WIFIREQUEST Request)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PWLAN_WORK work = (PWLAN_WORK)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_WORK), 'kwWB');
    KIRQL irql;
    if (!work)
        return FALSE;
    work->Kind = Kind;
    work->Arg = Arg;
    work->Data = Data;
    work->Request = Request;
    if (Hdr)
        work->Hdr = *Hdr;
    KeAcquireSpinLock(&w->Lock, &irql);
    InsertTailList(&w->Pending, &work->Link);
    KeReleaseSpinLock(&w->Lock, irql);
    WdfWorkItemEnqueue(w->Work);
    return TRUE;
}

/* DISPATCH (DPC): one accepted escan result -> a queued BSS entry (copy; no SSID or BSSID
 * ever reaches a receipt). */
static VOID WlanScanHook(_In_opt_ PVOID HookCtx, _In_reads_bytes_(Len) const UCHAR *Data, _In_ ULONG Len)
{
    WDFDEVICE device = (WDFDEVICE)HookCtx;
    PWLAN_CONTEXT w;
    bcm_bss bss;
    PWLAN_BSS e;
    size_t fl;
    KIRQL irql;
    if (!device)
        return;
    w = WlanGetContext(device);
    if (bcm_escan_result_parse(Data, Len, &bss) != 0)
        return;
    if (!bss.ie_valid) {
        InterlockedIncrement(&w->BssNoFrame);
        return;
    }
    e = (PWLAN_BSS)ExAllocatePool2(POOL_FLAG_NON_PAGED, FIELD_OFFSET(WLAN_BSS, Frame) + WLAN_FRAME_MAX, 'sbWB');
    if (!e) {
        InterlockedIncrement(&w->BssDropped);
        return;
    }
    fl = bcm_bss_beacon_frame(Data, Len, &bss, e->Frame, WLAN_FRAME_MAX, (int)w->BeaconHeader);
    if (!fl) {
        ExFreePool(e);
        InterlockedIncrement(&w->BssNoFrame);
        return;
    }
    RtlCopyMemory(e->Bssid.Address, bss.bssid, 6);
    e->Rssi = bss.rssi;
    e->Channel = bss.channel;
    e->Band = bss.band == BCM_BAND_2G ? WDI_BAND_ID_2400 : bss.band == BCM_BAND_5G ? WDI_BAND_ID_5000
            : bss.band == BCM_BAND_6G ? WDI_BAND_ID_6000 : WDI_BAND_ID_UNKNOWN;
    e->FrameLen = (ULONG)fl;
    RtlSecureZeroMemory(&bss, sizeof(bss));
    KeAcquireSpinLock(&w->Lock, &irql);
    if (w->BssQueued >= WLAN_BSS_QUEUE_MAX) {
        KeReleaseSpinLock(&w->Lock, irql);
        RtlSecureZeroMemory(e, FIELD_OFFSET(WLAN_BSS, Frame) + WLAN_FRAME_MAX);
        ExFreePool(e);
        InterlockedIncrement(&w->BssDropped);
        return;
    }
    if (!w->BssQueued)
        w->BssFirstTicks = KeQueryInterruptTime();
    InsertTailList(&w->BssQueue, &e->Link);
    w->BssQueued++;
    KeReleaseSpinLock(&w->Lock, irql);
}

/* PASSIVE: up to WLAN_BSS_BATCH queued entries as one unsolicited BSS_ENTRY_LIST
 * indication (TransactionId 0).  Force = flush whatever is queued; otherwise only when 3
 * or more are queued or the oldest waited 500 ms (OID_WDI_TASK_SCAN live-update rule). */
static VOID WlanFlushBss(_In_ WDFDEVICE Device, _In_ BOOLEAN Force)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PWLAN_BSS batch[WLAN_BSS_BATCH];
    WDI_BSS_ENTRY_CONTAINER entries[WLAN_BSS_BATCH];
    ULONG n = 0, i, len = 0;
    UINT8 *buf = NULL;
    KIRQL irql;
    for (;;) {
        n = 0;
        KeAcquireSpinLock(&w->Lock, &irql);
        if (w->BssQueued && (Force || w->BssQueued >= 3 ||
                             KeQueryInterruptTime() - w->BssFirstTicks >= 500LL * 10000)) {
            while (n < WLAN_BSS_BATCH && !IsListEmpty(&w->BssQueue)) {
                batch[n++] = CONTAINING_RECORD(RemoveHeadList(&w->BssQueue), WLAN_BSS, Link);
                w->BssQueued--;
            }
            w->BssFirstTicks = KeQueryInterruptTime();
        }
        KeReleaseSpinLock(&w->Lock, irql);
        if (!n)
            return;
        {
            WDI_INDICATION_BSS_ENTRY_LIST_PARAMETERS ind;
            TLV_CONTEXT ctx = WlanTlvContext(Device);
            NDIS_STATUS gs;
            for (i = 0; i < n; i++) {
                entries[i].BSSID = batch[i]->Bssid;
                entries[i].Optional.BeaconFrame_IsPresent = 1;
                entries[i].BeaconFrame.SimpleAssign(batch[i]->Frame, batch[i]->FrameLen);
                entries[i].SignalInfo.RSSI = batch[i]->Rssi;
                entries[i].SignalInfo.LinkQuality = bcm_rssi_to_quality(batch[i]->Rssi);
                entries[i].ChannelInfo.ChannelNumber = batch[i]->Channel;
                entries[i].ChannelInfo.BandId = batch[i]->Band;
            }
            ind.Optional.DeviceDescriptor_IsPresent = 1;
            ind.DeviceDescriptor.SimpleAssign(entries, n);
            gs = GenerateWdiIndicationBssEntryListFromIhv(&ind, sizeof(WDI_MESSAGE_HEADER), &ctx, &len, &buf);
            ind.DeviceDescriptor.SimpleAssign(NULL, 0);
            for (i = 0; i < n; i++)
                entries[i].BeaconFrame.SimpleAssign(NULL, 0);
            if (gs == NDIS_STATUS_SUCCESS && buf && len >= sizeof(WDI_MESSAGE_HEADER)) {
                WDFMEMORY mem = NULL;
                PWDI_MESSAGE_HEADER m = (PWDI_MESSAGE_HEADER)buf;
                RtlZeroMemory(m, sizeof(*m));
                m->PortId = w->ScanPort;
                m->TransactionId = 0; /* unsolicited */
                m->Status = NDIS_STATUS_SUCCESS;
                if (NT_SUCCESS(WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES, buf, len, &mem))) {
                    WifiDeviceReceiveIndication(Device, WDI_INDICATION_BSS_ENTRY_LIST, mem);
                    WdfObjectDelete(mem);
                    InterlockedIncrement(&w->BssIndications);
                    InterlockedAdd(&w->BssReported, (LONG)n);
                } else {
                    InterlockedIncrement(&w->BssIndicationErrors);
                }
                RtlSecureZeroMemory(buf, len);
            } else {
                InterlockedIncrement(&w->BssIndicationErrors);
                BcmWriteReceipt(Device, L"WlanBssGenerateStatus", (ULONG)gs);
            }
            if (buf)
                FreeGenerated(buf);
            buf = NULL;
            for (i = 0; i < n; i++) {
                RtlSecureZeroMemory(batch[i], FIELD_OFFSET(WLAN_BSS, Frame) + batch[i]->FrameLen);
                ExFreePool(batch[i]);
            }
        }
    }
}

static VOID WlanScanPump(_In_opt_ PVOID PumpCtx)
{
    WDFDEVICE device = (WDFDEVICE)PumpCtx;
    PWLAN_CONTEXT w;
    if (!device)
        return;
    w = WlanGetContext(device);
    WlanFlushBss(device, FALSE);
}

static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev);

static VOID WlanSaeEvent(_In_ PWLAN_CONTEXT w, _In_ const bcm_event *Ev);
/* PASSIVE: radio on = the R6-proven sequence (scan_ver, event mask, C_UP, SET_INFRA). */
static NTSTATUS WlanRadioUp(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    NTSTATUS st;
    if (!InterlockedCompareExchange(&bus->RingsUp, 0, 0))
        return STATUS_DEVICE_NOT_READY;
    bus->WnmOff = TRUE;                           /* 0.1.19.0: the firmware's 802.11v off (WDI owns it) */
    st = BcmBusScanPrepare(Device, bus, &w->ScanVer);
    if (st == STATUS_SUCCESS) {
        /* W5: link events to the connect state machine (receive-only; transmits nothing) */
        bus->EventHookCtx = Device;
        bus->EventHook = WlanEventHook;
        (VOID)BcmBusLinkEvents(Device, bus);
        (VOID)BcmBusRoamOff(Device, bus);          /* 0.1.18.0: Windows owns roaming (WDI) */
        BcmBusScanVarsReceipt(Device, bus);         /* 0.1.42.0: GET-only firmware scan iovars */
    }
    w->Prepared = (st == STATUS_SUCCESS);
    w->RadioOn = w->Prepared;
    BcmWriteReceipt(Device, L"WlanRadioUpStatus", (ULONG)st);
    return st;
}

static VOID WlanWriteCounters(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    ULONG i, n = 0;
    UINT16 ids[WLAN_MSGID_SLOTS * 2];
    for (i = 0; i < WLAN_MSGID_SLOTS; i++) {
        LONG c = InterlockedCompareExchange(&w->PerId[i], 0, 0);
        if (c) {
            ids[n++] = (UINT16)i;
            ids[n++] = (UINT16)(c > 0xffff ? 0xffff : c);
        }
    }
    BcmWriteReceipt(Device, L"WlanCommands", (ULONG)w->Commands);
    BcmWriteReceipt(Device, L"WlanUnsupported", (ULONG)w->Unsupported);
    if (n)
        BcmWriteReceiptBinary(Device, L"WlanCmdIds", ids, n * sizeof(UINT16));
    BcmWriteReceipt(Device, L"WlanScanTasks", (ULONG)w->ScanTasks);
    BcmWriteReceipt(Device, L"WlanScanReqActive", (ULONG)w->ScanReqActive);
    BcmWriteReceipt(Device, L"WlanScanReqPassive", (ULONG)w->ScanReqPassive);
    BcmWriteReceipt(Device, L"WlanScanReqAuto", (ULONG)w->ScanReqAuto);
    BcmWriteReceipt(Device, L"WlanScanPerformedPassive", (ULONG)w->ScanDonePassive);
    BcmWriteReceipt(Device, L"WlanScanPerformedActive", (ULONG)w->ScanDoneActive);  /* W3: country applied only */
    BcmWriteReceipt(Device, L"WlanScanFinalLast", (ULONG)w->ScanFinalLast);
    BcmWriteReceipt(Device, L"WlanBssReported", (ULONG)w->BssReported);
    BcmWriteReceipt(Device, L"WlanBssIndications", (ULONG)w->BssIndications);
    BcmWriteReceipt(Device, L"WlanBssIndicationErrors", (ULONG)w->BssIndicationErrors);
    BcmWriteReceipt(Device, L"WlanBssDropped", (ULONG)w->BssDropped);
    BcmWriteReceipt(Device, L"WlanBssNoFrame", (ULONG)w->BssNoFrame);
    BcmWriteReceipt(Device, L"WlanBeaconHeader", w->BeaconHeader);
    BcmWriteReceipt(Device, L"WlanResetTasks", (ULONG)w->ResetTasks);
    BcmWriteReceipt(Device, L"WlanStatsGets", (ULONG)w->StatsGets);
    BcmWriteReceipt(Device, L"WlanRadioTasks", (ULONG)w->RadioTasks);
    BcmWriteReceipt(Device, L"WlanRadioOn", w->RadioOn ? 1u : 0u);
    BcmWriteReceipt(Device, L"WlanAborts", (ULONG)w->Aborts);
    BcmWriteReceipt(Device, L"WlanAbortsRunning", (ULONG)w->AbortsRunning);
    BcmWriteReceipt(Device, L"WlanAbortsQueued", (ULONG)w->AbortsQueued);
    BcmWriteReceipt(Device, L"WlanAbortsNoTarget", (ULONG)w->AbortsNoTarget);
    BcmWriteReceipt(Device, L"WlanAbortTargetId", (ULONG)w->AbortTargetId);
    BcmWriteReceipt(Device, L"WlanAbortScanFw", (ULONG)w->AbortScanFw);
    BcmWriteReceipt(Device, L"WlanLocationPrivacy", (ULONG)w->LocationPrivacy);
    BcmWriteReceipt(Device, L"WlanIdsBeyondTable", (ULONG)w->IdsBeyondTable);
    /* W4 4b data path: counts only (no frame bytes, no addresses) */
    BcmWriteReceipt(Device, L"WlanTxSeen", (ULONG)w->TxSeen);
    BcmWriteReceipt(Device, L"WlanTxNotAssoc", (ULONG)w->TxNotAssoc);
    BcmWriteReceipt(Device, L"WlanTxIgnored", (ULONG)w->TxIgnored);
    BcmWriteReceipt(Device, L"WlanTxPosted", (ULONG)w->TxPosted);
    BcmWriteReceipt(Device, L"WlanTxCompleted", (ULONG)w->TxCompleted);
    BcmWriteReceipt(Device, L"WlanTxBusy", (ULONG)w->TxBusy);
    BcmWriteReceipt(Device, L"WlanTxNoFlow", (ULONG)w->TxNoFlow);
    BcmWriteReceipt(Device, L"WlanTxSnap", (ULONG)w->TxSnap);
    BcmWriteReceiptBinary(Device, L"WlanTxClass", (PVOID)w->TxClass, (ULONG)sizeof(w->TxClass));
    BcmWriteReceiptBinary(Device, L"WlanTxConvErr", (PVOID)w->TxConvErr, (ULONG)sizeof(w->TxConvErr));
    BcmWriteReceiptBinary(Device, L"WlanTxExempt", (PVOID)w->TxExempt, (ULONG)sizeof(w->TxExempt));
    BcmWriteReceipt(Device, L"WlanRxSeen", (ULONG)w->RxSeen);
    BcmWriteReceipt(Device, L"WlanRxNotAssoc", (ULONG)w->RxNotAssoc);
    BcmWriteReceipt(Device, L"WlanRxIndicated", (ULONG)w->RxIndicated);
    BcmWriteReceipt(Device, L"WlanRxReturned", (ULONG)w->RxReturned);
    BcmWriteReceipt(Device, L"WlanRxPendFull", (ULONG)w->RxPendFull);
    BcmWriteReceipt(Device, L"WlanRxConvErr", (ULONG)w->RxConvErr);
    BcmWriteReceipt(Device, L"WlanFlowCreates", (ULONG)w->FlowCreates);
    BcmWriteReceipt(Device, L"WlanFlowCreateFail", (ULONG)w->FlowCreateFail);
    BcmWriteReceipt(Device, L"WlanAssociated", (ULONG)w->Associated);
    /* W5: counts and status codes only; never SSID, BSSID, MAC, key, PMK, nonce or EAPOL bytes */
    BcmWriteReceipt(Device, L"WlanConnState", (ULONG)w->ConnState);
    BcmWriteReceipt(Device, L"WlanConnectTasks", (ULONG)w->ConnectTasks);
    BcmWriteReceipt(Device, L"WlanConnectOk", (ULONG)w->ConnectOk);
    BcmWriteReceipt(Device, L"WlanConnectFail", (ULONG)w->ConnectFail);
    BcmWriteReceipt(Device, L"WlanConnectAborts", (ULONG)w->ConnectAborts);
    BcmWriteReceipt(Device, L"WlanAssocResults", (ULONG)w->AssocResults);
    BcmWriteReceipt(Device, L"WlanAssocLastStatus", (ULONG)w->AssocLastStatus);
    BcmWriteReceipt(Device, L"WlanAssocLastIhv", (ULONG)w->AssocLastIhv);
    BcmWriteReceipt(Device, L"WlanAssocIndicationErrors", (ULONG)w->AssocIndicationErrors);
    BcmWriteReceipt(Device, L"WlanKeysAdd", (ULONG)w->KeysAdd);
    BcmWriteReceipt(Device, L"WlanKeysAddFail", (ULONG)w->KeysAddFail);
    BcmWriteReceipt(Device, L"WlanKeysRefused", (ULONG)w->KeysRefused);
    BcmWriteReceipt(Device, L"WlanKeysDel", (ULONG)w->KeysDel);
    BcmWriteReceipt(Device, L"WlanDisconnectTasks", (ULONG)w->DisconnectTasks);
    BcmWriteReceipt(Device, L"WlanDisassociations", (ULONG)w->Disassociations);
    BcmWriteReceipt(Device, L"WlanLinkDownEvents", (ULONG)w->LinkDownEvents);
    BcmWriteReceipt(Device, L"WlanLinkLastEvent", (ULONG)w->LinkEventType);
    BcmWriteReceipt(Device, L"WlanLinkLastStatus", (ULONG)w->LinkStatus);
    BcmWriteReceipt(Device, L"WlanLinkLastReason", (ULONG)w->LinkReason);
    BcmWriteReceipt(Device, L"WlanRxEapol", (ULONG)w->RxEapol);
    BcmWriteReceipt(Device, L"WlanRxHeld", (ULONG)w->RxHeld);
    BcmWriteReceipt(Device, L"WlanJoinChannel", (ULONG)w->JoinChannel);
    BcmWriteReceipt(Device, L"WlanJoinBand", (ULONG)w->JoinBand);
    BcmWriteReceipt(Device, L"WlanJoinChanspec", (ULONG)w->JoinChanspec);
    BcmWriteReceipt(Device, L"WlanJoinPm", (ULONG)w->JoinPm);
    BcmWriteReceipt(Device, L"WlanJoinPmFw", (ULONG)w->JoinPmFw);
    BcmWriteReceiptBinary(Device, L"WlanScanRec", (PVOID)w->ScanRec, (ULONG)sizeof(w->ScanRec));
    BcmWriteReceipt(Device, L"WlanScanAssocRuns", (ULONG)w->ScanAssocRuns);
    BcmWriteReceipt(Device, L"WlanVarScanAssocMode", w->VarScanAssocMode);
    BcmWriteReceipt(Device, L"WlanVarRecreateAtScanEnd", w->VarRecreateAtScanEnd);   /* 0.1.54.0 workaround */
    BcmWriteReceipt(Device, L"WlanFwTraps", (ULONG)InterlockedCompareExchange(&w->FwTraps, 0, 0));   /* 0.1.55.0 */
    BcmWriteReceipt(Device, L"WlanSelfScans", (ULONG)InterlockedCompareExchange(&w->SelfScans, 0, 0));   /* 0.1.59.0 */
    BcmWriteReceipt(Device, L"WlanVarScbAuthorize", w->VarScbAuthorize);                     /* 0.1.60.0 */
    BcmWriteReceipt(Device, L"ScbAuthSent", (ULONG)InterlockedCompareExchange(&w->ScbAuthN, 0, 0));
    BcmWriteReceipt(Device, L"ScbAuthStatus", (ULONG)InterlockedCompareExchange(&w->ScbAuthStatus, 0, 0));
    BcmWriteReceipt(Device, L"ScbAuthFw", (ULONG)InterlockedCompareExchange(&w->ScbAuthFw, 0, 0));
    BcmWriteReceipt(Device, L"ScbDeauthSent", (ULONG)InterlockedCompareExchange(&w->ScbDeauthN, 0, 0));
    BcmWriteReceipt(Device, L"ScbDeauthStatus", (ULONG)InterlockedCompareExchange(&w->ScbDeauthStatus, 0, 0));
    BcmWriteReceipt(Device, L"ScbDeauthFw", (ULONG)InterlockedCompareExchange(&w->ScbDeauthFw, 0, 0));
    BcmWriteReceipt(Device, L"ScbAuthorized", w->Scb.authorized);      /* 0.1.63.0 */
    BcmWriteReceipt(Device, L"ScbAuthTries", w->Scb.sends);
    BcmWriteReceipt(Device, L"ScbFallback", w->ScbFallback);
    BcmWriteReceipt(Device, L"ScbRepairs", w->Scb.repairs);                /* 0.1.64.0 */
    BcmWriteReceipt(Device, L"ScbAuthoLost", (ULONG)InterlockedCompareExchange(&w->ScbAuthoLost, 0, 0));
    BcmWriteReceipt(Device, L"ScbChecks", (ULONG)InterlockedCompareExchange(&w->ScbChecks, 0, 0));
    BcmWriteReceipt(Device, L"ScbAuthoClear", (ULONG)InterlockedCompareExchange(&w->ScbAuthoClear, 0, 0));   /* 0.1.66.0 */
    BcmWriteReceipt(Device, L"WlanRoamRefused", w->RoamRefused);
    BcmWriteReceipt(Device, L"DropLinkRuns", (ULONG)InterlockedCompareExchange(&w->DropLinkRuns, 0, 0));   /* 0.1.65.0 */
    BcmWriteReceipt(Device, L"ConnBssOffered", w->ConnBssOffered);
    BcmWriteReceipt(Device, L"ConnBssDistinct", w->ConnBssDistinct);
    BcmWriteReceipt(Device, L"ConnBss2G", w->ConnBss2G);
    BcmWriteReceipt(Device, L"ConnBss5G", w->ConnBss5G);
    BcmWriteReceipt(Device, L"StaInfoAssoc", w->StaInfo[0][0]);
    BcmWriteReceipt(Device, L"StaInfoKeys", w->StaInfo[1][0]);
    BcmWriteReceipt(Device, L"StaInfoScan", w->StaInfo[2][0]);
    BcmWriteReceipt(Device, L"StaInfoScanN", (ULONG)InterlockedCompareExchange(&w->StaInfoScanN, 0, 0));
    BcmWriteReceiptBinary(Device, L"StaInfoRaw", (PVOID)w->StaInfo, (ULONG)sizeof(w->StaInfo));
    BcmWriteReceipt(Device, L"WlanScanRefusedFwDead", (ULONG)InterlockedCompareExchange(&w->ScanRefusedFwDead, 0, 0));
    BcmWriteReceipt(Device, L"ScanEndRecreates", (ULONG)InterlockedCompareExchange(&w->ScanEndRecreates, 0, 0));
    BcmWriteReceipt(Device, L"ScanEndRecreateMs", (ULONG)InterlockedCompareExchange(&w->ScanEndRecreateMs, 0, 0));
    BcmWriteReceipt(Device, L"StallRecoverSuppressedInScan",
                    (ULONG)InterlockedCompareExchange(&w->StallRecoverSuppressedInScan, 0, 0));
    BcmWriteReceipt(Device, L"WlanVarStallRecover", w->VarStallRecover);
    BcmWriteReceipt(Device, L"WlanVarJoinPm", w->VarJoinPm);
    BcmWriteReceipt(Device, L"WlanVarTxHoldScan", w->VarTxHoldScan);
    BcmWriteReceipt(Device, L"WlanTxHoldRuns", (ULONG)w->TxHoldRuns);
    BcmWriteReceipt(Device, L"WlanTxHoldDeferrals", (ULONG)w->TxHoldDeferrals);
    BcmWriteReceipt(Device, L"WlanTxHeldMax", (ULONG)w->TxHeldMax);
    BcmWriteReceipt(Device, L"WlanTxHeldReleased", (ULONG)w->TxHeldReleased);
    BcmWriteReceipt(Device, L"WlanTxHeldReleasedLast", (ULONG)w->TxHeldReleasedLast);
    BcmWriteReceipt(Device, L"WlanPmWritten", (ULONG)w->PmWritten);
    BcmWriteReceipt(Device, L"WlanJoinPmSetFw", (ULONG)w->JoinPmSetFw);
    BcmWriteReceipt(Device, L"WlanScanPassiveTimeOrig", w->PassiveTimeOrig);
    BcmWriteReceipt(Device, L"WlanScanPassiveTimeSet", w->PassiveTimeSet);
    BcmWriteReceipt(Device, L"WlanScanPassiveTimeFw", (ULONG)w->PassiveTimeFw);
    BcmWriteReceipt(Device, L"WlanScanOneCsLast", w->ScanOneCsLast);
    BcmWriteReceipt(Device, L"WlanScanSkippedAssoc", w->ScanSkippedAssoc);
    BcmWriteReceipt(Device, L"WlanStallRecoverRuns", (ULONG)w->RecoverRuns);
    BcmWriteReceiptBinary(Device, L"WlanFlowBind", (PVOID)w->FlowBind, (ULONG)sizeof(w->FlowBind));
    BcmWriteReceiptBinary(Device, L"WlanFlPrioMap", (PVOID)w->VarFlPrioMap, (ULONG)sizeof(w->VarFlPrioMap));
    BcmWriteReceiptBinary(Device, L"WlanH2dIdxD2hDma", (PVOID)w->VarH2dIdx, (ULONG)sizeof(w->VarH2dIdx));
    BcmWriteReceipt(Device, L"WlanFlowTidMode", (ULONG)BcmBusGetContext(Device)->FlowTidMode);
    BcmWriteReceipt(Device, L"WlanVarAllAsBrcmfmac", w->VarAllAsBrcmfmac);
    BcmWriteReceiptBinary(Device, L"WlanRoamEngine", (PVOID)w->KRoam, (ULONG)sizeof(w->KRoam));
    BcmWriteReceiptBinary(Device, L"WlanWnmDefault", (PVOID)w->KWnm, (ULONG)sizeof(w->KWnm));
    BcmWriteReceiptBinary(Device, L"WlanArpNd", (PVOID)w->KArpNd, (ULONG)sizeof(w->KArpNd));
    BcmWriteReceiptBinary(Device, L"WlanFakeFrag", (PVOID)w->KFakeFrag, (ULONG)sizeof(w->KFakeFrag));
    BcmWriteReceiptBinary(Device, L"WlanJoinPref", (PVOID)w->KJoinPref, (ULONG)sizeof(w->KJoinPref));
    BcmWriteReceiptBinary(Device, L"WlanWsecAfterGtk", (PVOID)w->KWsecGtk, (ULONG)sizeof(w->KWsecGtk));
    BcmWriteReceipt(Device, L"WlanFwMoves", (ULONG)w->FwMoves);
    BcmWriteReceipt(Device, L"WlanFwMoveSame", (ULONG)w->FwMoveSame);
    BcmWriteReceipt(Device, L"WlanFwMoveOther", (ULONG)w->FwMoveOther);
    BcmWriteReceipt(Device, L"WlanFwRoamAttempts", (ULONG)w->FwRoamAttempts);
    BcmWriteReceipt(Device, L"WlanLinkQSamples", (ULONG)w->LinkQSamples);
    BcmWriteReceipt(Device, L"WlanLinkQIndications", (ULONG)w->LinkQIndications);
    BcmWriteReceipt(Device, L"WlanLinkQGenStatus", (ULONG)w->LinkQGenStatus);
    BcmWriteReceipt(Device, L"WlanOsWdiVersion", (ULONG)WifiDeviceGetOsWdiVersion(Device));
    BcmWriteReceipt(Device, L"WlanLinkQStaLen", (ULONG)InterlockedCompareExchange(&w->LinkQStaLen, 0, 0));
    BcmWriteReceipt(Device, L"WlanLinkQStaVerLen", (ULONG)InterlockedCompareExchange(&w->LinkQStaVerLen, 0, 0));
    BcmWriteReceipt(Device, L"WlanLinkQRateSrc", (ULONG)InterlockedCompareExchange(&w->LinkQRateSrc, 0, 0));
    BcmWriteReceipt(Device, L"WlanLinkQStaFw", (ULONG)w->LinkQStaFw);
    BcmWriteReceipt(Device, L"WlanLinkQRssiSrc", (ULONG)w->LinkQRssiSrc);
    BcmWriteReceipt(Device, L"WlanLinkQRssi", (ULONG)w->LinkQRssi);
    BcmWriteReceipt(Device, L"WlanLinkQLast", (ULONG)w->LinkQLast);
    BcmWriteReceipt(Device, L"WlanVarO2Guard", w->VarO2Guard);
    BcmWriteReceipt(Device, L"WlanO2Queued", (ULONG)w->O2Queued);
    BcmWriteReceipt(Device, L"WlanO2Acted", (ULONG)w->O2Acted);
    BcmWriteReceipt(Device, L"WlanO2Suppressed", w->O2.suppressed);
    BcmWriteReceipt(Device, L"WlanO2NotAssoc", (ULONG)w->O2NotAssoc);
    BcmWriteReceiptBinary(Device, L"WlanStallRecoverProbe", (PVOID)w->RecoverProbe, (ULONG)sizeof(w->RecoverProbe));
    BcmWriteReceipt(Device, L"WlanJoinPhyIes", (ULONG)w->JoinPhyIes);
    BcmWriteReceipt(Device, L"WlanLinkState", (ULONG)w->LinkState);
    BcmWriteReceipt(Device, L"WlanLinkSets", (ULONG)w->LinkSets);
    BcmWriteReceipt(Device, L"WlanTeardownKeyDeletes", (ULONG)w->TeardownKeyDeletes);
    BcmWriteReceipt(Device, L"WlanKeyFlagsPw", (ULONG)w->KeyFlagsPw);
    BcmWriteReceipt(Device, L"WlanKeyFlagsGrp", (ULONG)w->KeyFlagsGrp);
    BcmWriteReceipt(Device, L"WlanConnBtm", (ULONG)w->ConnBtm);
    BcmWriteReceipt(Device, L"WlanConnAuthMask", (ULONG)w->ConnAuthMask);          /* 0.1.70.2 */
    BcmWriteReceipt(Device, L"WlanConnCipherMask", (ULONG)w->ConnCipherMask);
    BcmWriteReceipt(Device, L"WlanConnClass", (ULONG)w->ConnClassLast);
    BcmWriteReceipt(Device, L"WlanConnBssMfp", (ULONG)w->ConnBssMfp);
    BcmWriteReceipt(Device, L"WlanMfpPlan", (ULONG)w->MfpPlan);                    /* 0.1.70.3 */
    BcmWriteReceipt(Device, L"WlanConnBssAkmMask", (ULONG)w->ConnBssAkmMask);
    BcmWriteReceipt(Device, L"WlanMfpHost", (ULONG)w->MfpHost);
    BcmWriteReceipt(Device, L"KeysIgtk", (ULONG)w->KeysIgtk);
    BcmWriteReceipt(Device, L"KeysIgtkRefused", (ULONG)w->KeysIgtkRefused);
    BcmWriteReceipt(Device, L"IgtkFw", (ULONG)w->IgtkFw);
    BcmWriteReceipt(Device, L"WlanScanSsidCount", (ULONG)w->ScanSsidCount);
    BcmWriteReceipt(Device, L"WlanIdleSecLastMin", (ULONG)w->IdleLastMin);
    BcmWriteReceipt(Device, L"WlanIdleSecTotal", (ULONG)w->Idle.total);
    BcmWriteReceipt(Device, L"WlanConnHostBss", (ULONG)w->ConnHostBss);
    BcmWriteReceipt(Device, L"WlanConnN2g", (ULONG)w->ConnN2g);
    BcmWriteReceipt(Device, L"WlanConnN5g", (ULONG)w->ConnN5g);
    BcmWriteReceipt(Device, L"WlanConnN6g", (ULONG)w->ConnN6g);
    BcmWriteReceipt(Device, L"WlanConnFirst", (ULONG)w->ConnFirst);
    BcmWriteReceipt(Device, L"WlanConnJoinedIdx", (ULONG)w->ConnJoinedIdx);
    if (w->ConnListLen)
        BcmWriteReceiptBinary(Device, L"WlanConnList", (PVOID)w->ConnList, (ULONG)w->ConnListLen);
    BcmWriteReceipt(Device, L"WlanAssocExtCapBtm", (ULONG)w->AssocExtCapBtm);
    BcmWriteReceipt(Device, L"WlanChanspecLast", (ULONG)w->ChanspecLast);
    BcmWriteReceipt(Device, L"WlanChanspecChanged", (ULONG)w->ChanspecChanged);
    BcmWriteReceipt(Device, L"WlanChanspecReads", (ULONG)w->ChanspecReads);
    BcmWriteReceipt(Device, L"WlanAssocIesStep", (ULONG)w->AssocIesStep);
    BcmWriteReceipt(Device, L"WlanAssocIesFw", (ULONG)w->AssocIesFw);
    BcmWriteReceipt(Device, L"WlanRxEarlyFlushed", (ULONG)w->RxEarlyFlushed);
    BcmWriteReceipt(Device, L"WlanRxHoldOpenEv", (ULONG)w->RxHoldOpenEv);
    BcmWriteReceipt(Device, L"WlanTxFormat", w->TxFormat);
    BcmWriteReceipt(Device, L"WlanRxFormat", w->RxFormat);
    BcmDataWriteReceipts(Device, BcmBusGetContext(Device));
    BcmBusGoneReceipts(Device, BcmBusGetContext(Device));   /* 0.1.46.0 */
}

/* ------------------------------------------------------------ W5 association -- */

/* DISPATCH (bus DPC): every firmware event.  Link classes only (bcm_link_class, brcmfmac
 * order); event payloads and addresses are not kept. */
static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)
{
    WDFDEVICE device = (WDFDEVICE)HookCtx;
    PWLAN_CONTEXT w;
    uint32_t cls;
    LONG st;
    if (!device || !Ev)
        return;
    w = WlanGetContext(device);
    if (InterlockedCompareExchange(&w->SaeActive, 0, 0))   /* U-FW TEST probe: codes only */
        WlanSaeEvent(w, Ev);
    st = InterlockedCompareExchange(&w->ConnState, 0, 0);
    /* 0.1.18.0: every firmware event of a connect, in order: type, status, reason and whether
     * its address is a BSS other than the joined one (no address is kept) */
    if (st != WLAN_CONN_IDLE && Ev->event_type != BCM_E_ESCAN_RESULT && Ev->event_type != BCM_E_IF) {
        BcmBusTrace(BcmBusGetContext(device), BCM_KT_FW_EVENT, Ev->event_type,
                    bcm_fw_event_aux(Ev->status, Ev->reason, bcm_bss_differs(Ev->addr, w->Bssid)));
        if (st == WLAN_CONN_ASSOCIATED && bcm_event_is_roam(Ev->event_type))
            WlanQueueWork(device, WLAN_WORK_CHANSPEC, 1, NULL);
        if (st == WLAN_CONN_ASSOCIATED) {             /* 0.1.33.0: firmware-initiated moves */
            int mv = bcm_fw_move_class(Ev->event_type, Ev->status);
            if (mv == 1) {
                BOOLEAN other = bcm_bss_differs(Ev->addr, w->Bssid) ? TRUE : FALSE;
                InterlockedIncrement(&w->FwMoves);
                InterlockedIncrement(other ? &w->FwMoveOther : &w->FwMoveSame);
                if (other) {                              /* W6 R1: decided on the worker */
                    InterlockedIncrement(&w->O2Queued);
                    WlanQueueWork(device, WLAN_WORK_O2, 0, NULL);
                }
            } else if (mv == 2) {
                InterlockedIncrement(&w->FwRoamAttempts);
            }
        }
    }
    /* 0.1.23.0: hold the AP's first EAPOL from the attempt's first association event (the AP
     * sends M1 before the firmware's SET_SSID; it was dropped by the gate before) */
    if (st == WLAN_CONN_CONNECTING && bcm_rx_hold_opens(Ev->event_type, Ev->status, Ev->flags) &&
        InterlockedCompareExchange(&w->RxEarly, 1, 0) == 0)
        InterlockedExchange(&w->RxHoldOpenEv, (LONG)Ev->event_type);
    cls = bcm_link_class(Ev->event_type, Ev->status, Ev->flags);
    if (cls == BCM_LINK_OTHER)
        return;
    InterlockedExchange(&w->LinkEventType, (LONG)Ev->event_type);
    InterlockedExchange(&w->LinkStatus, (LONG)Ev->status);
    InterlockedExchange(&w->LinkReason, (LONG)Ev->reason);
    if (st == WLAN_CONN_CONNECTING || st == WLAN_CONN_DISCONNECTING) {
        if (st == WLAN_CONN_CONNECTING && cls == BCM_LINK_UP)
            InterlockedExchange(&w->RxEarly, 1);      /* hold the AP's first EAPOL (bench review a) */
        if (st == WLAN_CONN_CONNECTING && cls == BCM_LINK_UP)   /* 0.1.30.0 M1: flow create times */
            InterlockedExchange64(&w->LinkUpTime, (LONG64)KeQueryInterruptTime());
        InterlockedExchange(&w->LinkClass, (LONG)cls);
        KeSetEvent(&w->LinkEvent, IO_NO_INCREMENT, FALSE);
    } else if (st == WLAN_CONN_ASSOCIATED && cls == BCM_LINK_DOWN) {
        InterlockedIncrement(&w->LinkDownEvents);
        InterlockedExchange(&w->Associated, 0);      /* TX stops at once */
        WlanQueueWork(device, WLAN_WORK_LINKDOWN, Ev->event_type, NULL);
    }
}

/* 0.1.20.0 (EXP2551): reprioritise the host's entries.  Learn, OID_WDI_TASK_CONNECT: "The host
 * sorts the networks by RSSI, but the IHV component can use its own order for connection" and
 * "The port can reprioritize the entries if needed"; only host entries are used.  The order is
 * brcmfmac's default join preference (RSSI + 8 dB for 5 GHz), which is also where the
 * firmware moved by itself in EXP2549/2551.  Receipts: counts, bands, channels, RSSI only. */
static VOID WlanConnectOrder(_In_ PWLAN_CONTEXT w, _Inout_ PWLAN_CONNECT c)
{
    int32_t rssi[WLAN_CONNECT_BSS_MAX];
    uint32_t band[WLAN_CONNECT_BSS_MAX];
    ULONG i, n2 = 0, n5 = 0, n6 = 0;
    for (i = 0; i < c->NBss; i++) {
        rssi[i] = c->Bss[i].Rssi;
        band[i] = c->Bss[i].Band == WDI_BAND_ID_5000 ? BCM_JB_5G : c->Bss[i].Band == WDI_BAND_ID_6000 ? BCM_JB_6G : BCM_JB_2G;
        if (band[i] == BCM_JB_5G)
            n5++;
        else if (band[i] == BCM_JB_6G)
            n6++;
        else
            n2++;
        c->Order[i] = (UCHAR)i;
    }
    if (c->NBss && bcm_join_order(rssi, band, c->NBss, c->Order, sizeof(c->Order)) != c->NBss)
        for (i = 0; i < c->NBss; i++)
            c->Order[i] = (UCHAR)i;                        /* host order */
    InterlockedExchange(&w->ConnHostBss, (LONG)c->HostCount);
    InterlockedExchange(&w->ConnN2g, (LONG)n2);
    InterlockedExchange(&w->ConnN5g, (LONG)n5);
    InterlockedExchange(&w->ConnN6g, (LONG)n6);
    InterlockedExchange(&w->ConnFirst, c->NBss ? (LONG)c->Order[0] : 0xff);
    for (i = 0; i < c->NBss; i++) {
        ULONG k, rank = 0;
        for (k = 0; k < c->NBss; k++)
            if (c->Order[k] == i)
                rank = k;
        w->ConnList[i * 4 + 0] = (UCHAR)band[i];
        w->ConnList[i * 4 + 1] = (UCHAR)c->Bss[i].Channel;
        w->ConnList[i * 4 + 2] = (UCHAR)(INT8)(rssi[i] < -128 ? -128 : rssi[i] > 127 ? 127 : rssi[i]);
        w->ConnList[i * 4 + 3] = (UCHAR)rank;
    }
    InterlockedExchange(&w->ConnListLen, (LONG)(c->NBss * 4));
}

/* PASSIVE (worker), 0.1.18.0: the firmware's current chanspec after a roam-class event
 * (Why 1) or at link down (Why 2), compared with the chanspec read at the join */
static VOID WlanReadChanspec(_In_ WDFDEVICE Device, _In_ ULONG Why)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    ULONG cs = 0;
    if (BcmBusGetChanspec(BcmBusGetContext(Device), &cs) != STATUS_SUCCESS)
        cs = 0xffffffffu;
    InterlockedIncrement(&w->ChanspecReads);
    InterlockedExchange(&w->ChanspecLast, (LONG)cs);
    if (cs != 0xffffffffu && w->JoinChanspec && (LONG)(cs & 0xffffu) != (w->JoinChanspec & 0xffff))
        InterlockedIncrement(&w->ChanspecChanged);
    BcmBusTrace(BcmBusGetContext(Device), BCM_KT_CHANSPEC, Why, (USHORT)cs);
}

/* PASSIVE: wait for a link class (or an abort); 0 on timeout */
static LONG WlanWaitLink(_In_ PWLAN_CONTEXT w, _In_ ULONG TimeoutMs)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * (LONGLONG)TimeoutMs;
    if (KeWaitForSingleObject(&w->LinkEvent, Executive, KernelMode, FALSE, &t) != STATUS_SUCCESS)
        return BCM_LINK_OTHER;
    return InterlockedCompareExchange(&w->LinkClass, 0, 0);
}

static VOID WlanIndicateAssocResult(_In_ WDFDEVICE Device, _In_ USHORT PortId, _In_ const WLAN_CONNECT_BSS *B,
                                    _In_ BOOLEAN Psk, _In_ BOOLEAN PmfUsed, _In_ WDI_ASSOC_STATUS Status, _In_ ULONG Ihv,
                                    _In_reads_bytes_opt_(ReqLen) const UCHAR *ReqIes, _In_ ULONG ReqLen,
                                    _In_reads_bytes_opt_(RespLen) const UCHAR *RespIes, _In_ ULONG RespLen)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    WDI_INDICATION_ASSOCIATION_RESULT_LIST list;
    WDI_ASSOCIATION_RESULT_CONTAINER r;
    WDI_PHY_TYPE phy;
    TLV_CONTEXT ctx = WlanTlvContext(Device);
    UINT8 *buf = NULL;
    ULONG len = 0;
    NDIS_STATUS gs;
    UCHAR *req = NULL, *resp = NULL;
    SIZE_T reqLen = 0, respLen = 0;
    uint16_t capInfo = 0;
    const uint8_t *bies = NULL;
    size_t bieLen = 0;
    BOOLEAN hasBeacon = bcm_beacon_fixed(B->Frame, B->FrameLen, (int)w->BeaconHeader, &capInfo, &bies, &bieLen) >= 0;
    RtlCopyMemory(r.BSSID.Address, B->Bssid, 6);
    r.AssociationResultParameters.AssociationStatus = Status;
    r.AssociationResultParameters.StatusCode = 0;
    r.AssociationResultParameters.ReAssociation = FALSE;
    r.AssociationResultParameters.AuthAlgorithm = Psk ? WDI_AUTH_ALGO_RSNA_PSK : WDI_AUTH_ALGO_80211_OPEN;
    r.AssociationResultParameters.UnicastCipherAlgorithm = Psk ? WDI_CIPHER_ALGO_CCMP : WDI_CIPHER_ALGO_NONE;
    r.AssociationResultParameters.MulticastDataCipherAlgorithm = Psk ? WDI_CIPHER_ALGO_CCMP : WDI_CIPHER_ALGO_NONE;
    r.AssociationResultParameters.MulticastMgmtCipherAlgorithm = PmfUsed ? WDI_CIPHER_ALGO_BIP : WDI_CIPHER_ALGO_NONE;
    r.AssociationResultParameters.FourAddressSupported = FALSE;
    /* PSK: the host still runs the 4-way handshake and authorizes the port afterwards */
    r.AssociationResultParameters.PortAuthorized = Psk ? FALSE : TRUE;
    /* 0.1.13.0: the IEs may show HE (802.11ax AP); Windows only knows the PHYs the capabilities
     * advertise (2.4: up to HT, 5: up to VHT), so the reported PHY is clamped to those */
    phy = (WDI_PHY_TYPE)bcm_phy_from_ies(RespIes, RespLen, B->Band == WDI_BAND_ID_5000 ? 1 : 0);
    InterlockedExchange(&w->JoinPhyIes, (LONG)phy);
    phy = (WDI_PHY_TYPE)bcm_phy_clamp((uint32_t)phy, B->Band == WDI_BAND_ID_2400 ? 0 : 1);
    r.AssociationResultParameters.WMMQoSEnabled = (phy >= WDI_PHY_TYPE_HT) ? TRUE : FALSE;
    r.AssociationResultParameters.BandID = B->Band;
    r.AssociationResultParameters.IHVAssociationStatus = Ihv;
    r.ActivePhyTypeList.SimpleAssign(&phy, 1);
    if (Status == WDI_ASSOC_STATUS_SUCCESS) {
        req = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 4 + WLAN_ASSOC_IES_MAX, 'qaWB');
        resp = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 6 + WLAN_ASSOC_IES_MAX, 'raWB');
        if (req && ReqIes)
            reqLen = bcm_assoc_req_body(req, 4 + WLAN_ASSOC_IES_MAX, capInfo, WLAN_LISTEN_INTERVAL, ReqIes, ReqLen);
        if (resp && RespIes)
            respLen = bcm_assoc_resp_body(resp, 6 + WLAN_ASSOC_IES_MAX, capInfo, 0, RespIes, RespLen);
        if (reqLen) {
            r.Optional.AssociationRequestFrame_IsPresent = 1;
            r.AssociationRequestFrame.SimpleAssign(req, (UINT32)reqLen);
        }
        if (respLen) {
            r.Optional.AssociationResponseFrame_IsPresent = 1;
            r.AssociationResponseFrame.SimpleAssign(resp, (UINT32)respLen);
        }
    }
    if (hasBeacon) {
        /* the same form as the BSS entry, minus the MAC header (form 2 is IEs only as is) */
        ULONG skip = w->BeaconHeader == BCM_BEACON_FULL ? 24u : 0u;
        r.Optional.BeaconProbeResponse_IsPresent = 1;
        r.BeaconProbeResponse.SimpleAssign((UINT8 *)(B->Frame + skip), (UINT32)(B->FrameLen - skip));
    }
    list.AssociationResults.SimpleAssign(&r, 1);
    gs = GenerateWdiIndicationAssociationResultFromIhv(&list, sizeof(WDI_MESSAGE_HEADER), &ctx, &len, &buf);
    list.AssociationResults.SimpleAssign(NULL, 0);
    r.ActivePhyTypeList.SimpleAssign(NULL, 0);
    r.AssociationRequestFrame.SimpleAssign(NULL, 0);
    r.AssociationResponseFrame.SimpleAssign(NULL, 0);
    r.BeaconProbeResponse.SimpleAssign(NULL, 0);
    if (gs == NDIS_STATUS_SUCCESS && buf && len >= sizeof(WDI_MESSAGE_HEADER)) {
        WDFMEMORY mem = NULL;
        PWDI_MESSAGE_HEADER m = (PWDI_MESSAGE_HEADER)buf;
        RtlZeroMemory(m, sizeof(*m));
        m->PortId = PortId;
        m->TransactionId = 0;      /* unsolicited */
        m->Status = NDIS_STATUS_SUCCESS;
        if (NT_SUCCESS(WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES, buf, len, &mem))) {
            WifiDeviceReceiveIndication(Device, WDI_INDICATION_ASSOCIATION_RESULT, mem);
            WdfObjectDelete(mem);
            InterlockedIncrement(&w->AssocResults);
        } else {
            InterlockedIncrement(&w->AssocIndicationErrors);
        }
        RtlSecureZeroMemory(buf, len);
    } else {
        InterlockedIncrement(&w->AssocIndicationErrors);
        BcmWriteReceipt(Device, L"WlanAssocGenerateStatus", (ULONG)gs);
    }
    if (buf)
        FreeGenerated(buf);
    if (req) {
        RtlSecureZeroMemory(req, 4 + WLAN_ASSOC_IES_MAX);
        ExFreePool(req);
    }
    if (resp) {
        RtlSecureZeroMemory(resp, 6 + WLAN_ASSOC_IES_MAX);
        ExFreePool(resp);
    }
    InterlockedExchange(&w->AssocLastStatus, (LONG)Status);
    InterlockedExchange(&w->AssocLastIhv, (LONG)Ihv);
}

/* frames held for a connect that failed (or a peer that left) go back to the pool; the
 * buffers are returned outside RxPendLock (the bus DPC calls the RX hook under its own lock) */
static VOID WlanRxFlushPending(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    USHORT bufs[BCM_RX_POOL];
    ULONG n = 0, i;
    KIRQL irql;
    InterlockedExchange(&w->RxEarly, 0);
    KeAcquireSpinLock(&w->RxPendLock, &irql);
    while (w->RxPendCount && n < BCM_RX_POOL) {
        bufs[n++] = w->RxPend[w->RxPendHead].Buf;
        w->RxPendHead = (w->RxPendHead + 1u) % BCM_RX_POOL;
        w->RxPendCount--;
    }
    KeReleaseSpinLock(&w->RxPendLock, irql);
    for (i = 0; i < n; i++)
        BcmDataReturnRx(bus, bufs[i]);
    InterlockedAdd(&w->RxEarlyFlushed, (LONG)n);
}

/* held frames: indicate them now that Associated is set (after ASSOCIATION_RESULT) */
static VOID WlanRxKick(_In_ PWLAN_CONTEXT w)
{
    InterlockedExchange(&w->RxEarly, 0);
    if (w->RxQueue && w->RxPendCount &&
        InterlockedCompareExchange(&WlanQueueGetContext(w->RxQueue)->Notify, 0, 1) == 1)
        NetRxQueueNotifyMoreReceivedPacketsAvailable(w->RxQueue);
}

/* PASSIVE: the NetAdapter media state.  Learn (NetAdapterSetLinkState): the client "calls
 * NetAdapterSetLinkState when starting a net adapter, before it calls NetAdapterStart" and
 * again when the link changes.  Disconnected at start, connected after a successful
 * association result, disconnected when the peer is dropped (EXP2539: never set -> M1
 * delivered, Windows queued no TX). */
static VOID WlanSetLink(_In_opt_ NETADAPTER Adapter, _In_ BOOLEAN Connected, _In_ PWLAN_CONTEXT w)
{
    NET_ADAPTER_LINK_STATE ls;
    if (!Adapter)
        return;
    if (Connected)
        NET_ADAPTER_LINK_STATE_INIT(&ls, 866700000ull, MediaConnectStateConnected, MediaDuplexStateFull,
                                    NetAdapterPauseFunctionTypeUnsupported, NetAdapterAutoNegotiationFlagNone);
    else
        NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&ls);
    NetAdapterSetLinkState(Adapter, &ls);
    InterlockedExchange(&w->LinkState, Connected ? 2 : 1);
    InterlockedIncrement(&w->LinkSets);
}

static ULONG WlanReadVar(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Max);
/* 0.1.63.0: as WlanReadVar, but an absent value reads Default */
static ULONG WlanReadVarOr(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Max, _In_ ULONG Default)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = Default;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return Default;
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)) || v > Max)
        v = Default;
    WdfRegistryClose(key);
    return v;
}

static VOID WlanScbRun(_In_ WDFDEVICE Device, _In_ ULONG Actions);
/* 0.1.64.0 / 0.1.65.0, PASSIVE (worker): the AUTHO watch.  Called after a key install, after
 * each associated scan and from the 2-s link sample: an accepted authorize whose AUTHO the
 * firmware dropped is repaired once, then the fallback (bcm_scb_event AUTHO_LOST); an
 * unreadable sta_info is not a loss */
static VOID WlanScbCheck(_In_ WDFDEVICE Device, _In_ BOOLEAN Ok, _In_ ULONG Flags)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    ULONG a;
    if (!w->Scb.authorized)
        return;
    InterlockedIncrement(&w->ScbChecks);
    if (Ok && !(Flags & BCM_STA_AUTHO))
        InterlockedIncrement(&w->ScbAuthoClear);       /* 0.1.66.0: every clear reading */
    /* 0.1.66.0 (review W3): BCM_SCB_AUTHO_DEBOUNCE clear readings in a row make a loss; up to
     * BCM_SCB_MAX_REPAIRS repairs per association, then the fallback */
    a = bcm_scb_autho(&w->Scb, Ok ? 1u : 0u, (Flags & BCM_STA_AUTHO) ? 1u : 0u);
    if (a) {
        InterlockedIncrement(&w->ScbAuthoLost);
        WlanScbRun(Device, a);
    }
}

/* 0.1.60.0, PASSIVE (worker): the AP's sta_info flags (brcmfmac BRCMF_STA_*: AUTHO 0x20,
 * AUTHE 0x8, ASSOC 0x10, WME 0x2) at Point 0 association, 1 keys, 2 after a scan; no key */
static VOID WlanStaInfoRead(_In_ WDFDEVICE Device, _In_ ULONG Point)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    ULONG f = 0, v = 0, l = 0;
    LONG fw = 0;
    BOOLEAN ok;
    if (Point > 2)
        return;
    ok = BcmBusStaInfo(bus, w->Bssid, &f, &v, &l, &fw);
    w->StaInfo[Point][0] = ok ? f : 0xffffffffu;
    w->StaInfo[Point][1] = v;
    w->StaInfo[Point][2] = l;
    w->StaInfo[Point][3] = (ULONG)fw;
    if (Point == 2)
        InterlockedIncrement(&w->StaInfoScanN);
    if (Point >= 1)
        WlanScbCheck(Device, ok, f);
}

/* 0.1.63.0, PASSIVE (worker): carry out the port-authorization machine's actions.  An
 * authorize counts as accepted when the ioctl succeeded and the peer's sta_info does not deny
 * AUTHO (an unreadable sta_info does not deny); one retry, then the fallback. */
static VOID WlanScbRun(_In_ WDFDEVICE Device, _In_ ULONG Actions)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    ULONG a = Actions, guard;
    for (guard = 0; guard < 4 && a; guard++) {
        ULONG next = 0;
        if (a & BCM_SCBA_SEND_DEAUTH) {
            LONG dfw = 0;
            NTSTATUS ds = BcmBusScbAuthorize(bus, w->Bssid, FALSE, &dfw);
            InterlockedIncrement(&w->ScbDeauthN);
            InterlockedExchange(&w->ScbDeauthStatus, (LONG)ds);
            InterlockedExchange(&w->ScbDeauthFw, dfw);
        }
        if (a & BCM_SCBA_FALLBACK)
            w->ScbFallback = 1;
        if (a & BCM_SCBA_SEND_AUTH) {
            LONG afw = 0;
            ULONG f = 0, v = 0, l = 0;
            LONG sfw = 0;
            NTSTATUS as = BcmBusScbAuthorize(bus, w->Bssid, TRUE, &afw);
            BOOLEAN ok = as == STATUS_SUCCESS && afw == 0;
            w->ScbSent = 1;
            InterlockedIncrement(&w->ScbAuthN);
            InterlockedExchange(&w->ScbAuthStatus, (LONG)as);
            InterlockedExchange(&w->ScbAuthFw, afw);
            if (ok && BcmBusStaInfo(bus, w->Bssid, &f, &v, &l, &sfw) && !(f & BCM_STA_AUTHO))
                ok = FALSE;                                  /* the firmware says not authorized */
            next = bcm_scb_event(&w->Scb, ok ? BCM_SCBE_AUTH_OK : BCM_SCBE_AUTH_FAIL);
        }
        a = next;
    }
}

/* PASSIVE: remove the peer's state (W5 note 2): keys, flowrings, the TX gate */
static VOID WlanDropPeer(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    UCHAR kb[BCM_WSEC_KEY_LEN];
    LONG fw = 0;
    ULONG i;
    InterlockedExchange(&w->Associated, 0);
    WlanSetLink(w->Adapter, FALSE, w);
    WlanRxFlushPending(Device);
    /* 0.1.63.0: as brcmfmac when the port is cleared (wpa_supplicant at DISCONNECTED):
     * deauthorize after an accepted authorize of this association */
    WlanScbRun(Device, bcm_scb_event(&w->Scb, BCM_SCBE_DISASSOC));
    BcmBusAssocClear(bus);                         /* 0.1.69.0 */
    w->ScbSent = w->ScbKeyP = w->ScbKeyG = 0;
    if (BcmBusCountryApplied(bus)) {
        /* 0.1.21.0: every caller runs after the disassociation, so the firmware has already
         * dropped the peer and its pairwise key (the delete by peer address was refused at
         * every teardown, EXP2545-2554); only the default/group slots are cleared */
        uint32_t slots[4];
        size_t n = bcm_teardown_key_slots(0, slots, 4);
        for (i = 0; i < n; i++) {
            BOOLEAN peer = slots[i] == BCM_KEY_SLOT_PEER;
            if (bcm_wsec_key_build(kb, sizeof(kb), peer ? 0 : slots[i], NULL, 0, 0, peer ? BCM_KEY_PRIMARY : 0,
                                   peer ? w->Bssid : NULL, 0, 0, 0))
                (VOID)BcmBusSetKey(bus, kb, &fw);
        }
        InterlockedAdd(&w->TeardownKeyDeletes, (LONG)n);
        RtlSecureZeroMemory(kb, sizeof(kb));
    }
    BcmBusDeleteFlows(bus);
    InterlockedExchange(&w->FlowWanted, 0);
    InterlockedExchange(&w->ConnState, WLAN_CONN_IDLE);
}

/* Night (1), NDIS_STATUS_WDI_INDICATION_LINK_STATE_CHANGE (Learn): peer = the BSSID in
 * station mode, speeds in kbit/s, quality 0..100.
 * 0.1.70.1 (EXP2771 / EXP2728 L1-d: WlanLinkQLast set, WlanLinkQIndications 0): the WDI
 * model makes LinkInfo mandatory from WDI 2.0.5 (WiFiCxModel.xml, LINK_STATE_CHANGE:
 * WDI_TLV_LINK_INFO optional="false" multiContainer, versionAdded WDI_VERSION_2_0_5), and the
 * TLV context carries the OS's WDI version, so the indication without it was never generated.
 * One link (no MLO): one LinkInfo, LinkID 0 (bcm_link_info_fill).  The generator status and
 * the OS WDI version are receipts (WlanLinkQGenStatus, WlanOsWdiVersion). */
static VOID WlanIndicateLinkState(_In_ WDFDEVICE Device, _In_ USHORT PortId, _In_ ULONG TxKbps, _In_ ULONG RxKbps,
                                  _In_ UINT8 Quality, _In_ INT32 Rssi)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS d;
    WDI_LINK_INFO_CONTAINER li;
    bcm_link_info info;
    TLV_CONTEXT ctx = WlanTlvContext(Device);
    UINT8 *buf = NULL;
    ULONG len = 0;
    NDIS_STATUS gs;
    RtlCopyMemory(d.LinkStateChangeParameters.PeerMACAddress.Address, w->Bssid, 6);
    d.LinkStateChangeParameters.TxLinkSpeed = TxKbps;
    d.LinkStateChangeParameters.RxLinkSpeed = RxKbps;
    d.LinkStateChangeParameters.LinkQuality = Quality;
    bcm_link_info_fill(&info, (uint32_t)(InterlockedCompareExchange(&w->JoinChanspec, 0, 0) & 0xffff),
                       (uint32_t)InterlockedCompareExchange(&w->JoinChannel, 0, 0),
                       (uint32_t)InterlockedCompareExchange(&w->JoinBand, 0, 0), Rssi);
    RtlZeroMemory(&li, sizeof(li));
    li.LinkID = info.link_id;
    if (bus->MacValid)
        RtlCopyMemory(li.LocalLinkMACAddress.Address, bus->Mac, 6);
    RtlCopyMemory(li.PeerLinkMACAddress.Address, w->Bssid, 6);
    li.ChannelNumber = info.channel;
    li.BandId = (WDI_BAND_ID)info.band_id;
    li.RSSI = info.rssi;
    li.Bandwidth = info.bandwidth_mhz;
    li.TxMCS = 0;                                       /* not reported by sta_info */
    li.RxMCS = 0;
    d.LinkInfo.SimpleAssign(&li, 1);
    gs = GenerateWdiIndicationLinkStateChangeFromIhv(&d, sizeof(WDI_MESSAGE_HEADER), &ctx, &len, &buf);
    d.LinkInfo.SimpleAssign(NULL, 0);                   /* the element lives on this stack */
    RtlSecureZeroMemory(&li, sizeof(li));
    InterlockedExchange(&w->LinkQGenStatus, (LONG)gs);
    if (gs == NDIS_STATUS_SUCCESS && buf && len >= sizeof(WDI_MESSAGE_HEADER)) {
        WDFMEMORY mem = NULL;
        PWDI_MESSAGE_HEADER m = (PWDI_MESSAGE_HEADER)buf;
        RtlZeroMemory(m, sizeof(*m));
        m->PortId = PortId;
        m->Status = NDIS_STATUS_SUCCESS;
        if (NT_SUCCESS(WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES, buf, len, &mem))) {
            WifiDeviceReceiveIndication(Device, WDI_INDICATION_LINK_STATE_CHANGE, mem);
            WdfObjectDelete(mem);
            InterlockedIncrement(&w->LinkQIndications);
        }
    }
    if (buf)
        FreeGenerated(buf);
}

/* Night (1), PASSIVE worker: one link sample of the joined BSS, as brcmf_cfg80211_get_station:
 * sta_info for the peer (counters, rates, per-chain RSSI), GET_RSSI when sta_info has none;
 * LINK_STATE_CHANGE when bcm_linkq_update says it is due */
/* EXP2728 L1-d: this firmware's sta_info is 280 bytes (ver 4, len 0x118); the 2-s sample asked
 * with 256 and got no rate and no RSSI from it.  brcmfmac asks with sizeof(its structure). */
#define WLAN_STA_INFO_BUF 512u
static VOID WlanLinkSample(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    UCHAR out[WLAN_STA_INFO_BUF];
    bcm_sta_info si;
    LONG fw = 0;
    ULONG rl = 0;
    INT32 rssi = 0;
    BOOLEAN haveRssi = FALSE;
    UINT32 q;
    NTSTATUS st;
    InterlockedExchange(&w->LinkQPending, 0);
    if (InterlockedCompareExchange(&w->ConnState, 0, 0) != WLAN_CONN_ASSOCIATED)
        return;
    InterlockedIncrement(&w->LinkQSamples);
    st = BcmBusGetVarIn(bus, "sta_info", w->Bssid, 6, out, sizeof(out), &fw, &rl);
    InterlockedExchange(&w->LinkQStaFw, (LONG)(st != STATUS_SUCCESS ? (LONG)st : fw));
    InterlockedExchange(&w->LinkQStaLen, (LONG)rl);                       /* reply length */
    InterlockedExchange(&w->LinkQStaVerLen, (LONG)((ULONG)out[0] | (ULONG)out[1] << 8 |
                                                   (ULONG)out[2] << 16 | (ULONG)out[3] << 24));   /* ver | len << 16 */
    if (st == STATUS_SUCCESS && fw == 0 && bcm_sta_info_parse(out, rl < sizeof(out) ? rl : sizeof(out), &si) == 0) {
        uint32_t fl = 0, fv = 0, flen = 0;
        w->StaLast = si;
        /* 0.1.65.0: the 2-s sample carries the AUTHO watch (same sta_info answer) */
        if (bcm_sta_info_flags(out, rl < sizeof(out) ? rl : (ULONG)sizeof(out), &fl, &fv, &flen))
            WlanScbCheck(Device, TRUE, fl);
        if (si.has_rssi) {
            rssi = si.rssi;
            haveRssi = TRUE;
            InterlockedExchange(&w->LinkQRssiSrc, 1);
        }
    } else {
        RtlZeroMemory(&si, sizeof(si));
    }
    if (!haveRssi) {
        UCHAR sv[12];
        RtlZeroMemory(sv, sizeof(sv));
        fw = 0;
        if (BcmBusIoctlGet(bus, BCM_C_GET_RSSI_IOCTL, sv, sizeof(sv), &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 4) {
            rssi = (INT32)((ULONG)sv[0] | (ULONG)sv[1] << 8 | (ULONG)sv[2] << 16 | (ULONG)sv[3] << 24);
            haveRssi = TRUE;
            InterlockedExchange(&w->LinkQRssiSrc, 2);
        }
    }
    if (!haveRssi)
        return;                                        /* nothing measured: no indication */
    InterlockedExchange(&w->LinkQRssi, rssi);
    if (!si.tx_kbps) {
        /* EXP2728: no rate from sta_info - the current TX rate as brcmfmac's fallback
         * (BRCMF_C_GET_RATE, 500 kbit/s units); RX then follows R1 (unknown = the other) */
        ULONG rate = 0;
        LONG rfw = 0;
        if (BcmBusIntIoctl(bus, BCM_C_GET_RATE, FALSE, &rate, &rfw) == STATUS_SUCCESS && rfw == 0 && rate) {
            si.tx_kbps = rate * 500u;
            InterlockedExchange(&w->LinkQRateSrc, 2);
        }
    } else {
        InterlockedExchange(&w->LinkQRateSrc, 1);
    }
    q = bcm_rssi_to_quality(rssi);
    if (bcm_linkq_update(&w->LinkQ, q, si.tx_kbps, si.rx_kbps)) {
        InterlockedExchange(&w->LinkQLast, (LONG)(q | (w->LinkQ.tx / 1000u) << 8));
        WlanIndicateLinkState(Device, w->ConnPort, w->LinkQ.tx, w->LinkQ.rx, (UINT8)(q > 100u ? 100u : q), rssi);
    }
}

/* 0.1.66.0 (review): PortId = the connect port (w->ConnPort), as LINK_STATE_CHANGE - both
 * indications are documented on the Port object (Learn: NDIS_STATUS_WDI_INDICATION_DISASSOCIATION,
 * "a port disconnected from the network"; NDIS_STATUS_WDI_INDICATION_LINK_STATE_CHANGE) */
static VOID WlanIndicateDisassociation(_In_ WDFDEVICE Device, _In_ USHORT PortId, _In_ WDI_ASSOC_STATUS Reason)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    WDI_INDICATION_DISASSOCIATION_PARAMETERS d;
    TLV_CONTEXT ctx = WlanTlvContext(Device);
    UINT8 *buf = NULL;
    ULONG len = 0;
    RtlCopyMemory(d.DisconnectIndicationParameters.MacAddress.Address, w->Bssid, 6);
    d.DisconnectIndicationParameters.DisassociationWABIReason = Reason;
    if (GenerateWdiIndicationDisassociationFromIhv(&d, sizeof(WDI_MESSAGE_HEADER), &ctx, &len, &buf) == NDIS_STATUS_SUCCESS &&
        buf && len >= sizeof(WDI_MESSAGE_HEADER)) {
        WDFMEMORY mem = NULL;
        PWDI_MESSAGE_HEADER m = (PWDI_MESSAGE_HEADER)buf;
        RtlZeroMemory(m, sizeof(*m));
        m->PortId = PortId;
        m->TransactionId = 0;
        m->Status = NDIS_STATUS_SUCCESS;
        if (NT_SUCCESS(WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES, buf, len, &mem))) {
            WifiDeviceReceiveIndication(Device, WDI_INDICATION_DISASSOCIATION, mem);
            WdfObjectDelete(mem);
            InterlockedIncrement(&w->Disassociations);
        }
        RtlSecureZeroMemory(buf, len);
    }
    if (buf)
        FreeGenerated(buf);
}

/* 0.1.55.0, PASSIVE on the worker (serialised with scans and connects): a trapped firmware
 * (shared trap address or FWHALT).  An association is dropped and reported first, so Windows
 * never keeps a connected adapter that moves nothing; then the bus decides: restart the
 * function (WdfDeviceFailedAttemptRestart; at most FwTrapRestartMax per 30 min), give up
 * (WdfDeviceFailedNoRestart: the adapter leaves the UI instead of listing no networks), or
 * report only (Parameters FwTrapReportOnly 1, bench diagnosis: scans then fail visibly). */
static VOID WlanFwTrapped(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    InterlockedIncrement(&w->FwTraps);
    if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
        WlanDropPeer(Device);
        WlanIndicateDisassociation(Device, w->ConnPort, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
    }
    w->FwTrapActionLast = BcmBusFwTrapRecover(Device, bus);
}

/* PASSIVE worker: TASK_CONNECT (W5 note 2) */
/* 0.1.33.0: status word of one write (NTSTATUS when not success, else the firmware's) */
static ULONG WlanStatusWord(_In_ NTSTATUS St, _In_ LONG Fw)
{
    return (ULONG)(St != STATUS_SUCCESS ? (LONG)St : Fw);
}

static BOOLEAN WlanSetU32(_In_ PBCM_BUS bus, _In_ const char *Name, _In_ ULONG Value, _Out_ ULONG *Status)
{
    LONG fw = 0;
    ULONG v = Value;
    NTSTATUS st = BcmBusVarU32(bus, Name, TRUE, &v, &fw);
    *Status = WlanStatusWord(st, fw);
    return st == STATUS_SUCCESS && fw == 0;
}

static ULONG WlanGetU32(_In_ PBCM_BUS bus, _In_ const char *Name)
{
    LONG fw = 0;
    ULONG v = 0xffffffffu;
    NTSTATUS st = BcmBusVarU32(bus, Name, FALSE, &v, &fw);
    return (st == STATUS_SUCCESS && fw == 0) ? v : 0xffffffffu;
}

typedef struct _WLAN_KV { const char *Name; ULONG On; ULONG Off; } WLAN_KV;

/* 0.1.33.0: write a list of u32 iovars (On or Off values) in order, statuses to R[2..];
 * an apply that is refused part-way undoes the writes that succeeded, so a refused key
 * keeps the current behaviour */
static BOOLEAN WlanKvWrite(_In_ PBCM_BUS bus, _In_reads_(N) const WLAN_KV *Kv, _In_ ULONG N, _In_ BOOLEAN On,
                           _Inout_updates_(8) ULONG *R)
{
    ULONG i, j, dummy;
    for (i = 0; i < N && i < 4; i++) {
        if (!WlanSetU32(bus, Kv[i].Name, On ? Kv[i].On : Kv[i].Off, &R[2 + i])) {
            if (On)
                for (j = 0; j < i; j++)
                    (VOID)WlanSetU32(bus, Kv[j].Name, Kv[j].Off, &dummy);
            return FALSE;
        }
    }
    return TRUE;
}

/* 0.1.33.0: one list-of-iovars key: bcm_var_step decides apply / restore / none */
static VOID WlanKvKey(_In_ PBCM_BUS bus, _In_ ULONG Key, _Inout_ uint32_t *Written,
                      _In_reads_(N) const WLAN_KV *Kv, _In_ ULONG N, _In_opt_ const char *Readback,
                      _Inout_updates_(8) ULONG *R)
{
    int a = bcm_var_step(Key, Written);
    R[0] = Key;
    R[1] = (ULONG)a;
    if (a == BCM_VAR_NONE)
        return;
    if (!WlanKvWrite(bus, Kv, N, a == BCM_VAR_APPLY ? TRUE : FALSE, R)) {
        if (a == BCM_VAR_APPLY)
            *Written = 0;                             /* refused: nothing stays applied */
    } else if (a == BCM_VAR_APPLY) {
        R[7]++;
    }
    if (Readback)
        R[6] = WlanGetU32(bus, Readback);
}

/* 0.1.33.0, connect before the join: the brcmfmac differences of WIFI-T2-EXP2573 as run-time
 * keys (absent = 0 = 0.1.32.0), AllAsBrcmfmac = all six at once (bisect discriminator,
 * ATOMIC CONTRACT: none) */
static VOID WlanBrcmfmacKeys(_In_ WDFDEVICE Device, _In_ PWLAN_CONTEXT w, _In_ PBCM_BUS bus)
{
    static const WLAN_KV roam[2] = {{"bcn_timeout", 2u, BCM_ROAMOFF_BCN_TIMEOUT}, {"roam_off", 0u, 1u}};
    static const WLAN_KV arpnd[3] = {{"arp_ol", 0x9u, 0u}, {"arpoe", 1u, 0u}, {"ndoe", 1u, 0u}};
    ULONG all = WlanReadVar(Device, L"AllAsBrcmfmac", 1);
    ULONG v;
    int a;
    w->VarAllAsBrcmfmac = all;
    /* D1: brcmf_dongle_roam with roamoff 0 (bcn_timeout ROAM_ON 2, roam_off 0) */
    /* 0.1.64.0 (review S1): a firmware roam changes the peer without the authorization machine
     * (new peer unauthorized, stale BSSID) - the roam engine is refused while ScbAuthorize is on,
     * for RoamEngine and for the roam part of AllAsBrcmfmac; WlanRoamRefused records it */
    v = all ? 1u : WlanReadVar(Device, L"RoamEngine", 1);
    w->RoamRefused = v && !bcm_roam_engine_allowed(WlanReadVarOr(Device, L"ScbAuthorize", 1, 1), v) ? 1u : 0u;
    WlanKvKey(bus, w->RoamRefused ? 0u : v, &w->WrRoam, roam, 2, "roam_off", w->KRoam);
    /* D2: wnm back to the firmware value read at ScanPrepare (0 = ours) */
    v = all ? 1u : WlanReadVar(Device, L"WnmDefault", 1);
    if (v == 1 && bus->WnmBefore == 0xffffffffu) {
        w->KWnm[0] = v;
        w->KWnm[1] = 3;                               /* skipped: the firmware value is unknown */
    } else {
        WLAN_KV wnm[1] = {{"wnm", bus->WnmBefore, 0u}};
        WlanKvKey(bus, v, &w->WrWnm, wnm, 1, "wnm", w->KWnm);
    }
    /* D3: brcmf_configure_arp_nd_offload(true): AGENT | PEER_AUTO_REPLY, arpoe, ndoe */
    WlanKvKey(bus, all ? 1u : WlanReadVar(Device, L"ArpNdOffload", 1), &w->WrArpNd, arpnd, 3, "arpoe", w->KArpNd);
    /* D4: BRCMF_C_SET_FAKEFRAG 1 (an ioctl; no read-back) */
    v = all ? 1u : WlanReadVar(Device, L"FakeFrag", 1);
    a = bcm_var_step(v, &w->WrFakeFrag);
    w->KFakeFrag[0] = v;
    w->KFakeFrag[1] = (ULONG)a;
    if (a != BCM_VAR_NONE) {
        ULONG val = a == BCM_VAR_APPLY ? 1u : 0u;
        LONG fw = 0;
        NTSTATUS st = BcmBusIntIoctl(bus, BCM_C_SET_FAKEFRAG_IOCTL, TRUE, &val, &fw);
        w->KFakeFrag[2] = WlanStatusWord(st, fw);
        if (st == STATUS_SUCCESS && fw == 0 && a == BCM_VAR_APPLY)
            w->KFakeFrag[7]++;
        else if (a == BCM_VAR_APPLY)
            w->WrFakeFrag = 0;
    }
    /* D5: brcmf_c_set_joinpref_default; the firmware's own join_pref is read once and is
     * what a later 0 writes back */
    v = all ? 1u : WlanReadVar(Device, L"JoinPrefDefault", 1);
    if (w->JoinPrefFirstLen == 0xffffffffu) {
        LONG fw = 0;
        ULONG rl = 0;
        if (BcmBusVarBuf(bus, "join_pref", FALSE, w->JoinPrefFirst, sizeof(w->JoinPrefFirst), &fw, &rl) ==
                STATUS_SUCCESS && fw == 0)
            w->JoinPrefFirstLen = rl < sizeof(w->JoinPrefFirst) ? rl : (ULONG)sizeof(w->JoinPrefFirst);
        else
            w->JoinPrefFirstLen = 0;                  /* unreadable: a restore is skipped */
    }
    a = bcm_var_step(v, &w->WrJoinPref);
    w->KJoinPref[0] = v;
    w->KJoinPref[1] = (ULONG)a;
    if (a == BCM_VAR_RESTORE && w->JoinPrefFirstLen == 0) {
        w->KJoinPref[1] = 3;
    } else if (a != BCM_VAR_NONE) {
        UCHAR jp[16];
        ULONG len, rl = 0;
        LONG fw = 0;
        NTSTATUS st;
        if (a == BCM_VAR_APPLY) {
            len = (ULONG)bcm_join_pref_default(jp, sizeof(jp));
        } else {
            len = w->JoinPrefFirstLen;
            RtlCopyMemory(jp, w->JoinPrefFirst, len);
        }
        st = BcmBusVarBuf(bus, "join_pref", TRUE, jp, len, &fw, &rl);
        w->KJoinPref[2] = WlanStatusWord(st, fw);
        if (st == STATUS_SUCCESS && fw == 0 && a == BCM_VAR_APPLY)
            w->KJoinPref[7]++;
        else if (a == BCM_VAR_APPLY)
            w->WrJoinPref = 0;
        fw = 0;
        RtlZeroMemory(jp, sizeof(jp));
        if (BcmBusVarBuf(bus, "join_pref", FALSE, jp, 4, &fw, &rl) == STATUS_SUCCESS && fw == 0 && rl >= 4)
            w->KJoinPref[6] = (ULONG)jp[0] | (ULONG)jp[1] << 8 | (ULONG)jp[2] << 16 | (ULONG)jp[3] << 24;
    }
    /* D6: applied in WlanDoKeys after a group key */
    w->VarWsecAfterGtk = all ? 1u : WlanReadVar(Device, L"WsecAfterGtk", 1);
    w->KWsecGtk[0] = w->VarWsecAfterGtk;
}

/* 0.1.31.0: one bus u32 iovar variant at connect (macOS writes both after C_UP with no ring).
 * R: [0] key value  [1] first GET of this load  [2] its status  [3] GET at this connect
 *    [4] its status  [5] SET status (0xffffffff none)  [6] read-back  [7] its status
 *    [8] applied (key 1, SET accepted, read back 1)  [9] skipped, a ring open  [10] value we
 *    wrote last (0xffffffff none)  [11] connects.  Status = NTSTATUS when not success, else
 *    the firmware's.  Key 0 writes nothing unless an earlier 1 is to be undone (restores the
 *    first value read); a refused SET leaves the current behaviour.  TRUE = applied. */
static BOOLEAN WlanBusVarStep(_In_ WDFDEVICE Device, _In_ PBCM_BUS bus, _In_ PCWSTR Key, _In_ const char *Iovar,
                              _Inout_updates_(12) ULONG *R)
{
    ULONG v = WlanReadVar(Device, Key, 1), cur = 0xffffffffu, val, rb = 0xffffffffu;
    LONG fw = 0;
    NTSTATUS st;
    R[0] = v;
    R[8] = 0;
    R[11]++;
    st = BcmBusVarU32(bus, Iovar, FALSE, &cur, &fw);
    R[4] = (ULONG)(st != STATUS_SUCCESS ? (LONG)st : fw);
    R[3] = (st == STATUS_SUCCESS && fw == 0) ? cur : 0xffffffffu;
    if (R[2] == 0xffffffffu) {                        /* the firmware default, once per load */
        R[1] = R[3];
        R[2] = R[4];
    }
    if (v == 1)
        val = 1;
    else if (R[10] != 0xffffffffu && R[1] != 0xffffffffu && R[3] != R[1])
        val = R[1];                                   /* undo an earlier variant write */
    else
        return FALSE;                                 /* current behaviour: nothing written */
    if (BcmBusAnyFlowOpen(bus)) {
        R[9]++;                                       /* macOS sets it before any ring exists */
        return FALSE;
    }
    fw = 0;
    st = BcmBusVarU32(bus, Iovar, TRUE, &val, &fw);
    R[5] = (ULONG)(st != STATUS_SUCCESS ? (LONG)st : fw);
    if (st != STATUS_SUCCESS || fw != 0)
        return FALSE;                                 /* refused: current behaviour, status kept */
    R[10] = val;
    fw = 0;
    st = BcmBusVarU32(bus, Iovar, FALSE, &rb, &fw);
    R[7] = (ULONG)(st != STATUS_SUCCESS ? (LONG)st : fw);
    R[6] = (st == STATUS_SUCCESS && fw == 0) ? rb : 0xffffffffu;
    R[8] = (v == 1 && R[6] == 1u) ? 1u : 0u;
    return R[8] ? TRUE : FALSE;
}

static VOID WlanDoConnect(_In_ WDFDEVICE Device, _In_ PWLAN_WORK Work)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    PWLAN_CONNECT c = (PWLAN_CONNECT)Work->Data;
    UCHAR *req = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, WLAN_ASSOC_IES_MAX, 'iaWB');
    UCHAR *resp = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, WLAN_ASSOC_IES_MAX, 'jaWB');
    NDIS_STATUS done = NDIS_STATUS_FAILURE;
    ULONG i;
    InterlockedExchange(&w->ConnTransaction, (LONG)Work->Hdr.TransactionId);
    InterlockedExchange(&w->ConnJoinedIdx, 0xff);
    /* 0.1.31.0 variants, macOS order (setupFirmware: h2dindx_w_d2hdma, then fl_prio_map), both
     * before the join with no ring open; key absent = 0 = 0.1.30.0 behaviour */
    (VOID)WlanBusVarStep(Device, bus, L"H2dIdxD2hDma", "bus:h2dindx_w_d2hdma", w->VarH2dIdx);
    {
        ULONG skips = w->VarFlPrioMap[9];
        BOOLEAN tid = WlanBusVarStep(Device, bus, L"FlowPrioMap", "bus:fl_prio_map", w->VarFlPrioMap);
        if (w->VarFlPrioMap[9] == skips)              /* a skipped step changed nothing: keep */
            bus->FlowTidMode = tid ? 1 : 0;
    }
    WlanBrcmfmacKeys(Device, w, bus);                 /* 0.1.33.0 */
    {
        /* 0.1.29.0 variant C (JoinPm): 2 = PM_FAST before the join, as brcmf_config_dongle
         * (cfg80211.c 8037-8038); 0 = CAM, written only to undo an earlier 2 so the
         * default stays the firmware's own (measured 0) */
        ULONG pm = WlanReadVar(Device, L"JoinPm", 2);
        if (pm == 1)
            pm = 0;
        w->VarJoinPm = pm;
        if (pm == 2 || (pm == 0 && w->PmWritten == 2)) {
            LONG pfw = 0;
            (VOID)BcmBusIntIoctl(bus, BCM_C_SET_PM_IOCTL, TRUE, &pm, &pfw);
            w->JoinPmSetFw = pfw;
            if (pfw == 0)
                w->PmWritten = (LONG)pm;
        }
    }
    for (i = 0; c && i < c->NBss; i++) {
        WLAN_CONNECT_BSS *b = &c->Bss[c->Order[i]];     /* 0.1.20.0: reprioritised host entries */
        WDI_ASSOC_STATUS as = WDI_ASSOC_STATUS_FAILURE;
        ULONG ihv = 0, step = 0, reqLen = 0, respLen = 0;
        LONG fw = 0, cls;
        const uint8_t *bies = NULL, *rsn = NULL;
        size_t bieLen = 0;
        uint16_t capInfo = 0;
        int mfp = 0;
        uint32_t fwMfp = 0, rsnCaps = 0, mfpRefuse = 0, akmMask = 0;
        USHORT cs = bcm_chanspec_20(b->Band == WDI_BAND_ID_5000 ? BCM_RB_5G : b->Band == WDI_BAND_ID_6000 ? BCM_RB_6G : BCM_RB_2G,
                                    b->Channel);
        if (InterlockedCompareExchange(&w->ConnTransaction, 0, 0) == -1) {
            done = NDIS_STATUS_REQUEST_ABORTED;
            break;
        }
        if (bcm_beacon_fixed(b->Frame, b->FrameLen, (int)w->BeaconHeader, &capInfo, &bies, &bieLen) >= 0 &&
            (rsn = bcm_ie_find(bies, bieLen, 0x30)) != NULL)
            mfp = bcm_rsn_mfp(rsn, 2u + (size_t)rsn[1]);
        InterlockedExchange(&w->ConnBssMfp, mfp < 0 ? 0xff : (LONG)mfp);   /* 0.1.70.2: also when then refused */
        /* 0.1.70.3 (P3, WIFI-PMF-DESIGN.md): the PMF plan of this BSS */
        fwMfp = 0;
        rsnCaps = 0;
        akmMask = rsn ? bcm_rsn_akm_mask(rsn, 2u + (size_t)rsn[1]) : 0u;          /* review: counts only */
        InterlockedExchange(&w->ConnBssAkmMask, (LONG)akmMask);
        mfpRefuse = c->Psk ? bcm_mfp_plan(mfp, c->MfpHost ? 1 : 0, &fwMfp, &rsnCaps) : 0u;
        if (!mfpRefuse && fwMfp && rsn && bcm_rsn_gmgmt_ok(rsn, 2u + (size_t)rsn[1]) != 1)
            mfpRefuse = 0x14u;                                 /* group management cipher not BIP-CMAC-128 */
        InterlockedExchange(&w->MfpPlan, mfpRefuse ? 0xff : (LONG)fwMfp);
        if (!c->Supported) {
            ihv = 0x10;                                        /* algorithms not claimed */
        } else if (!BcmBusCountryApplied(bus)) {
            ihv = 0x11;                                        /* W3 gate closed */
        } else if (!w->RadioOn || !w->Prepared) {
            as = WDI_ASSOC_STATUS_RADIO_OFF;
        } else if (c->Psk && bcm_akm_plan(akmMask)) {
            ihv = 0x15;                                        /* review: no AKM we can do (PSK) offered */
        } else if (mfpRefuse == 0x12u) {
            ihv = 0x12;                                        /* MFP required, Windows did not enable it */
        } else if (mfpRefuse) {
            ihv = 0x14;                                        /* 0.1.70.3: unsupported group mgmt cipher */
        } else if (!cs) {
            ihv = 0x13;
        } else {
            KeClearEvent(&w->LinkEvent);
            InterlockedExchange(&w->LinkClass, BCM_LINK_OTHER);
            InterlockedExchange(&w->ConnState, WLAN_CONN_CONNECTING);
            RtlCopyMemory(w->Bssid, b->Bssid, 6);
            if (BcmBusConnect(Device, bus, c->Ssid, c->SsidLen, b->Bssid, cs, c->Psk, fwMfp, rsnCaps, &step, &fw) != STATUS_SUCCESS) {
                ihv = 0x100 | step;
            } else {
                cls = WlanWaitLink(w, WLAN_CONNECT_TIMEOUT_MS);
                if (InterlockedCompareExchange(&w->ConnTransaction, 0, 0) == -1)
                    cls = BCM_LINK_OTHER;
                if (cls == BCM_LINK_UP) {
                    ULONG fcs = 0;
                    as = WDI_ASSOC_STATUS_SUCCESS;
                    /* which BSS was joined: channel and band of the entry, the firmware's
                     * negotiated chanspec (bandwidth) - never the address */
                    InterlockedExchange(&w->JoinChannel, (LONG)b->Channel);
                    InterlockedExchange(&w->JoinBand, (LONG)b->Band);
                    if (BcmBusGetChanspec(bus, &fcs) == STATUS_SUCCESS)
                        InterlockedExchange(&w->JoinChanspec, (LONG)fcs);
                    {
                        /* 0.1.25.0: the firmware's power-save mode as left after the join
                         * (we never set PM; brcmfmac sets PM_FAST after C_UP) */
                        ULONG pm = 0xffffffffu;
                        LONG pfw = 0;
                        (VOID)BcmBusGetPm(bus, &pm, &pfw);
                        InterlockedExchange(&w->JoinPm, (LONG)pm);
                        InterlockedExchange(&w->JoinPmFw, pfw);
                    }
                    if (req && resp) {
                        ULONG aiStep = 0;
                        LONG aiFw = 0;
                        (VOID)BcmBusAssocIes(bus, req, WLAN_ASSOC_IES_MAX, &reqLen, resp, WLAN_ASSOC_IES_MAX, &respLen,
                                             &aiStep, &aiFw);
                        InterlockedExchange(&w->AssocIesStep, (LONG)aiStep);
                        InterlockedExchange(&w->AssocExtCapBtm, aiStep == 0 ? bcm_extcap_btm(req, reqLen) : 0);
                        InterlockedExchange(&w->AssocIesFw, aiFw);
                    }
                } else {
                    as = cls == BCM_LINK_NONET ? WDI_ASSOC_STATUS_UNREACHABLE : WDI_ASSOC_STATUS_FAILURE;
                    ihv = 0x200 | (ULONG)cls;                   /* 0x200 = timeout / abort */
                }
            }
            if (as != WDI_ASSOC_STATUS_SUCCESS) {
                LONG dfw = 0;
                (VOID)BcmBusDisconnect(bus, b->Bssid, 3u, &dfw);   /* stop the firmware attempt */
                InterlockedExchange(&w->ConnState, WLAN_CONN_IDLE);
                WlanRxFlushPending(Device);                         /* held frames of this attempt */
            }
        }
        WlanIndicateAssocResult(Device, Work->Hdr.PortId, b, c->Psk, fwMfp ? TRUE : FALSE, as, ihv,
                                reqLen ? req : NULL, reqLen, respLen ? resp : NULL, respLen);
        BcmBusTrace(bus, BCM_KT_ASSOC_RESULT, (ULONG)as, 0);
        if (as == WDI_ASSOC_STATUS_SUCCESS) {
            InterlockedExchange(&w->ConnState, WLAN_CONN_ASSOCIATED);
            WlanSetLink(w->Adapter, TRUE, w);                   /* media connected, then TX gate */
            InterlockedExchange(&w->Associated, 1);            /* W4 TX gate (W3 still applies) */
            WlanRxKick(w);                                      /* held EAPOL, after the result */
            /* 0.1.60.0: per association - the key, the key state, the peer's flags now.
             * 0.1.63.0: ScbAuthorize on by default (device key 0 = off); an open association
             * is authorized here, a secured one once both keys are in */
            w->VarScbAuthorize = WlanReadVarOr(Device, L"ScbAuthorize", 1, 1);
            w->ScbSent = w->ScbKeyP = w->ScbKeyG = 0;
            w->ScbFallback = 0;
            RtlFillMemory(w->StaInfo, sizeof(w->StaInfo), 0xff);
            WlanStaInfoRead(Device, 0);
            bcm_scb_init(&w->Scb, w->VarScbAuthorize);
            {
                /* 0.1.69.0 (EXP2707): the link class of this association, no channel number,
                 * and the TX-status base for per-association counts and bursts */
                uint32_t band = 0, width = 0, dfs = 0;
                (VOID)bcm_chanspec_class((uint32_t)(InterlockedCompareExchange(&w->JoinChanspec, 0, 0) & 0xffff),
                                         &band, &width, &dfs);
                BcmWriteReceipt(Device, L"AssocChanClass", bcm_chanspec_pack(band, width, dfs));
                BcmBusAssocMark(bus);
            }
            WlanScbRun(Device, bcm_scb_event(&w->Scb, bcm_scb_assoc_event(c->ConnClass)));
            InterlockedExchange(&w->ConnJoinedIdx, (LONG)c->Order[i]);
            /* night (1): the first link sample right after the association */
            w->ConnPort = Work->Hdr.PortId;
            bcm_linkq_reset(&w->LinkQ);
            bcm_idle_reset(&w->Idle);                    /* 0.1.70.2: idle seconds of this association */
            InterlockedExchange(&w->IdleLastMin, 0);
            RtlZeroMemory(&w->StaLast, sizeof(w->StaLast));
            InterlockedExchange(&w->LinkQPending, 1);
            WlanQueueWork(Device, WLAN_WORK_LINKQ, 0, NULL);
            done = NDIS_STATUS_SUCCESS;
            break;
        }
    }
    if (done == NDIS_STATUS_SUCCESS)
        InterlockedIncrement(&w->ConnectOk);
    else
        InterlockedIncrement(&w->ConnectFail);
    if (done == NDIS_STATUS_REQUEST_ABORTED)
        InterlockedIncrement(&w->ConnectAborts);
    InterlockedExchange(&w->ConnTransaction, 0);
    WlanIndicateHeader(Device, WDI_INDICATION_CONNECT_COMPLETE, &Work->Hdr, done);
    if (req) {
        RtlSecureZeroMemory(req, WLAN_ASSOC_IES_MAX);
        ExFreePool(req);
    }
    if (resp) {
        RtlSecureZeroMemory(resp, WLAN_ASSOC_IES_MAX);
        ExFreePool(resp);
    }
}

/* PASSIVE worker: SET_ADD / SET_DELETE_CIPHER_KEYS; the set completes here */
static VOID WlanDoKeys(_In_ WDFDEVICE Device, _In_ PWLAN_WORK Work)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    PWLAN_KEYS k = (PWLAN_KEYS)Work->Data;
    UCHAR kb[BCM_WSEC_KEY_LEN];
    NDIS_STATUS st = NDIS_STATUS_SUCCESS;
    ULONG i;
    if (!k || k->Refused)
        st = NDIS_STATUS_NOT_SUPPORTED;
    /* 0.1.17.0 (EXP2545): a pairwise key never reaches the firmware between message 3 and
     * the post of message 4 (the firmware would encrypt M4); bounded, see BcmBusM4Hold */
    for (i = 0; k && st == NDIS_STATUS_SUCCESS && i < k->N; i++) {
        if (!k->K[i].Delete && k->K[i].HasPeer) {
            BcmBusM4Hold(bus);
            break;
        }
    }
    for (i = 0; k && st == NDIS_STATUS_SUCCESS && i < k->N; i++) {
        WLAN_KEY *e = &k->K[i];
        LONG fw = 0;
        if (!bcm_wsec_key_build(kb, sizeof(kb), e->Index, e->Delete ? NULL : e->Key, e->Delete ? 0 : 16,
                                e->Delete ? 0 : BCM_CRYPTO_ALGO_AES_CCM, e->Flags, e->HasPeer ? e->Peer : NULL,
                                e->RxivHi, e->RxivLo, e->RxivSet ? 1u : 0u) ||
            BcmBusSetKey(bus, kb, &fw) != STATUS_SUCCESS)
            st = NDIS_STATUS_FAILURE;
        RtlSecureZeroMemory(kb, sizeof(kb));
        if (!e->Delete && e->Index >= 4u) {                /* 0.1.70.3: IGTK (key id 4 / 5) */
            InterlockedExchange(&w->IgtkFw, st == NDIS_STATUS_SUCCESS ? (LONG)fw : (LONG)0xffffffffu);
            if (st == NDIS_STATUS_SUCCESS)
                InterlockedIncrement(&w->KeysIgtk);
        }
        /* review fix (0.1.33.0 dangling else): the counter comes from bcm_key_outcome, so
         * KeysAddFail counts failed adds only */
        switch (bcm_key_outcome(e->Delete ? 1 : 0, st == NDIS_STATUS_SUCCESS ? 1 : 0)) {
        case BCM_KEYOUT_DEL:
            InterlockedIncrement(&w->KeysDel);
            break;
        case BCM_KEYOUT_ADD:
            InterlockedIncrement(&w->KeysAdd);
            break;
        case BCM_KEYOUT_ADD_FAIL:
        default:
            InterlockedIncrement(&w->KeysAddFail);
            break;
        }
        if (!e->Delete && !e->HasPeer && st == NDIS_STATUS_SUCCESS && w->VarWsecAfterGtk == 1) {
            /* 0.1.33.0 D6, brcmf_cfg80211_add_key for a non-ext key: GET wsec, SET wsec | AES */
            ULONG ws = WlanGetU32(bus, "wsec");
            w->KWsecGtk[1] = BCM_VAR_APPLY;
            w->KWsecGtk[6] = ws;
            if (ws != 0xffffffffu && WlanSetU32(bus, "wsec", ws | 0x4u, &w->KWsecGtk[2]))
                w->KWsecGtk[7]++;
        }
    }
    if (k && st == NDIS_STATUS_SUCCESS &&
        InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
        /* 0.1.60.0: WDI gives no "port authorized"; the keys of the association are the
         * signal.  Both in -> the peer's flags, and with ScbAuthorize 1 the authorize once */
        for (i = 0; i < k->N; i++) {
            if (!k->K[i].Delete) {
                if (k->K[i].HasPeer)
                    w->ScbKeyP = 1;
                else
                    w->ScbKeyG = 1;
                /* 0.1.63.0: the machine authorizes once both are in; a rekey does nothing */
                WlanScbRun(Device, bcm_scb_event(&w->Scb, k->K[i].HasPeer ? BCM_SCBE_KEY_PTK : BCM_SCBE_KEY_GTK));
            }
        }
        /* 0.1.64.0: every key install once both are in (a rekey included) re-reads the flags;
         * StaInfoKeys is the last such read */
        if (w->ScbKeyP && w->ScbKeyG)
            WlanStaInfoRead(Device, 1);
    }
    if (k) {
        RtlSecureZeroMemory(k, sizeof(*k));
        ExFreePool(k);
        Work->Data = NULL;
    }
    WlanCompleteM3(Work->Request, st);
}

/* PASSIVE, 0.1.29.0: one run-time variant from the device key (where the receipts are),
 * read at each use so several variants run in one boot; Default when absent or > Max */
static ULONG WlanReadVar(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Max)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG v = 0;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 0;
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)) || v > Max)
        v = 0;
    WdfRegistryClose(key);
    return v;
}

/* PASSIVE (worker), 0.1.29.0 variant A4: the scan times as brcmf_dongle_scantime
 * (cfg80211.c 6928-6957: CHANNEL 40, UNASSOC 40, PASSIVE 120; we already set the first
 * two at preinit).  The firmware's own passive time is read once and restored when the
 * variant is off again, so one boot can alternate. */
static VOID WlanScanPassiveTime(_In_ PWLAN_CONTEXT w, _In_ PBCM_BUS bus, _In_ BOOLEAN Want)
{
    ULONG v;
    LONG fw = 0;
    if (w->PassiveTimeOrig == 0xffffffffu) {
        v = 0;
        if (BcmBusIntIoctl(bus, BCM_C_GET_SCAN_PASSIVE_TIME, FALSE, &v, &fw) == STATUS_SUCCESS && fw == 0)
            w->PassiveTimeOrig = v;
        else
            return;
    }
    v = Want ? 120u : w->PassiveTimeOrig;
    if ((Want && w->PassiveTimeSet == 120u) || (!Want && w->PassiveTimeSet == 0xffffffffu))
        return;
    (VOID)BcmBusIntIoctl(bus, BCM_C_SET_SCAN_PASSIVE_TIME, TRUE, &v, &fw);
    w->PassiveTimeFw = fw;
    if (fw == 0)
        w->PassiveTimeSet = Want ? 120u : 0xffffffffu;
}

/* PASSIVE (worker), 0.1.29.0 variant B: on a stall episode delete the station flowring(s);
 * the next TX frame asks for a new one (WlanWantFlow), so the probe at +5 s tells whether
 * a fresh ring is fetched (ring-specific) or not (the whole TX path stopped) */
static VOID WlanStallRecover(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    RtlFillMemory(w->RecoverProbe, sizeof(w->RecoverProbe), 0xff);
    w->RecoverProbe[0] = (ULONG)InterlockedCompareExchange(&bus->TxPosted, 0, 0);
    w->RecoverProbe[1] = (ULONG)InterlockedCompareExchange(&bus->TxStatus, 0, 0);
    BcmBusDeleteFlows(bus);
    w->RecoverProbe[2] = (ULONG)InterlockedCompareExchange(&bus->TxPosted, 0, 0);
    w->RecoverProbe[3] = (ULONG)InterlockedCompareExchange(&bus->TxStatus, 0, 0);
    InterlockedIncrement(&w->RecoverRuns);
    InterlockedExchange(&w->RecoverProbeTicks, 5);
    if (w->TxQueue)
        NetTxQueueNotifyMoreCompletedPacketsAvailable(w->TxQueue);  /* Advance asks for a flow */
}

/* 0.1.30.0 M1: a created flowring's first-DA class (never the address) and its create time
 * relative to the last connect's LINK up (signed ms; 0x7fffffff when no LINK was seen) */
static VOID WlanFlowBindRecord(_In_ PWLAN_CONTEXT w, _In_ USHORT Id, _In_reads_(6) const UCHAR *Da)
{
    LONG64 link = InterlockedCompareExchange64(&w->LinkUpTime, 0, 0);
    LONG64 ms;
    if (Id >= 4)
        return;
    ms = link ? ((LONG64)KeQueryInterruptTime() - link) / 10000 : 0x7fffffffLL;
    if (ms > 0x7fffffffLL)
        ms = 0x7fffffffLL;
    w->FlowBind[Id][0] = ((w->FlowBind[Id][0] >> 8) + 1u) << 8 | bcm_flow_da_class(Da, w->Bssid);
    w->FlowBind[Id][1] = (ULONG)(LONG)ms;
}

/* PASSIVE (worker), 0.1.27.0: one record per WDI scan task (counts only) */
static VOID WlanScanRecord(_In_ PWLAN_CONTEXT w, _In_ PBCM_BUS bus, _In_ BOOLEAN Assoc, _In_ ULONG Probe,
                           _In_ ULONG Final, _In_ ULONG TxPosted0, _In_ ULONG TxStatus0)
{
    ULONG n = (ULONG)InterlockedCompareExchange(&w->ScanTasks, 0, 0);
    ULONG *e = w->ScanRec[n % 8u];
    e[0] = n;
    e[1] = Assoc ? 1u : 0u;
    e[2] = Probe;
    e[3] = Final;
    e[4] = TxPosted0;
    e[5] = TxStatus0;
    e[6] = (ULONG)InterlockedCompareExchange(&bus->TxPosted, 0, 0);
    e[7] = (ULONG)InterlockedCompareExchange(&bus->TxStatus, 0, 0);
    if (Assoc)
        InterlockedIncrement(&w->ScanAssocRuns);
}

/* ------------------------------------------------- U-FW TEST probe (bench only) -- */
/* WIFI-WPA3-SAE-WORKAROUND-STUDY U-FW, approved for one bench step.  A control device that
 * admits only SYSTEM and Administrators (SDDL_DEVOBJ_SYS_ALL_ADM_ALL, FILE_DEVICE_SECURE_OPEN,
 * exclusive) takes one bcm_sae_req; the worker runs brcmfmac's FWSUP_SAE connect with it
 * (BcmBusSaeJoin), records codes only and disassociates.  The password exists only in the
 * tool's locked buffer, the I/O manager's non-paged system buffer (zeroed at once after the
 * copy), this non-paged probe block (zeroed right after the brcmf_wsec_pmk_le is built) and that
 * structure (zeroed by BcmBusSaeJoin right after the SET_WSEC_PMK ioctl, with the shared ioctl
 * DMA buffers).  Nothing of it, its length or the network name is ever recorded. */
#define IOCTL_BCM_SAE_TEST CTL_CODE(FILE_DEVICE_UNKNOWN, 0x9A0, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define WLAN_SAE_WAIT_MS 15000u          /* outcome events after the join */
#define WLAN_SAE_REASON_LEAVING 3u       /* 802.11 DEAUTH_LEAVING */
#define WLAN_C_GET_BSSID 23u             /* BRCMF_C_GET_BSSID */

typedef struct WLAN_SAE_PROBE {
    WDFREQUEST Request;                  /* completed by the worker (WlanSaeComplete) */
    bcm_sae_req Req;                     /* the request; pass[] zeroed once the PMK is built */
    UCHAR Pmk[BCM_WSEC_PMK_LEN];         /* brcmf_wsec_pmk_le, zeroed by BcmBusSaeJoin */
    bcm_sae_res Res;                     /* codes only */
} WLAN_SAE_PROBE, *PWLAN_SAE_PROBE;

typedef struct WLAN_SAE_CDO {
    WDFDEVICE Wlan;
} WLAN_SAE_CDO, *PWLAN_SAE_CDO;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLAN_SAE_CDO, WlanSaeCdoGetContext)

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL WlanSaeEvtIoctl;

static VOID WlanSaeRelease(_In_ __drv_freesMem(Mem) PWLAN_SAE_PROBE p)
{
    RtlSecureZeroMemory(p, sizeof(*p));
    ExFreePool(p);
}

static VOID WlanSaeComplete(_In_ __drv_freesMem(Mem) PWLAN_SAE_PROBE p, _In_ WDFREQUEST Request)
{
    PVOID out = NULL;
    size_t info = 0;
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(bcm_sae_res), &out, NULL)) && out) {
        RtlCopyMemory(out, &p->Res, sizeof(bcm_sae_res));
        info = sizeof(bcm_sae_res);
    }
    WlanSaeRelease(p);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, info);
}

/* DISPATCH (event DPC), while SaeActive: one firmware event into the tracker */
static VOID WlanSaeEvent(_In_ PWLAN_CONTEXT w, _In_ const bcm_event *Ev)
{
    KIRQL irql;
    ULONG ms;
    int done;
    KeAcquireSpinLock(&w->SaeLock, &irql);
    ms = (ULONG)(((LONG64)KeQueryInterruptTime() - w->SaeT0) / 10000);
    done = bcm_sae_track_event(&w->SaeTrack, Ev->event_type, Ev->status, ms);
    KeReleaseSpinLock(&w->SaeLock, irql);
    if (done)
        KeSetEvent(&w->SaeEvent, IO_NO_INCREMENT, FALSE);
}

static VOID WlanSaeReceipts(_In_ WDFDEVICE Device, _In_ const bcm_sae_res *r)
{
    BcmWriteReceipt(Device, L"SaeTestRuns", (ULONG)WlanGetContext(Device)->SaeRuns);
    BcmWriteReceipt(Device, L"SaeTestReject", r->reject);
    BcmWriteReceipt(Device, L"SaeTestStep", r->step);
    BcmWriteReceipt(Device, L"SaeTestVerdict", r->verdict);
    BcmWriteReceiptBinary(Device, L"SaeTestFw", (PVOID)r->fw, sizeof(r->fw));
    BcmWriteReceipt(Device, L"SaeTestStepFw", r->step <= BCM_SAE_STEPS ? (ULONG)r->fw[r->step] : 0xffffffffu);
    BcmWriteReceipt(Device, L"SaeTestAssocStatus", r->assoc_status);
    BcmWriteReceipt(Device, L"SaeTestAssocMs", r->assoc_ms);
    BcmWriteReceipt(Device, L"SaeTestSupStatus", r->sup_status);
    BcmWriteReceipt(Device, L"SaeTestSupMs", r->sup_ms);
    BcmWriteReceipt(Device, L"SaeTestDropEvent", r->drop_event);
    BcmWriteReceipt(Device, L"SaeTestEvents", r->events);
    BcmWriteReceipt(Device, L"SaeTestStaFlags", r->sta_flags);
    BcmWriteReceipt(Device, L"SaeTestStaFw", (ULONG)r->sta_fw);
    BcmWriteReceipt(Device, L"SaeTestHeldSec", r->held_s);
    BcmWriteReceipt(Device, L"SaeTestStaFlagsEnd", r->sta_flags_end);
    BcmWriteReceipt(Device, L"SaeTestDisassocFw", (ULONG)r->disassoc_fw);
    BcmWriteReceipt(Device, L"SaeTestClearFw", (ULONG)r->clear_fw);
    BcmWriteReceipt(Device, L"SaeTestTotalMs", r->total_ms);
}

/* PASSIVE, on the worker (serialised with every firmware ioctl and WDI task) */
static VOID WlanSaeRun(_In_ WDFDEVICE Device, _Inout_ PWLAN_SAE_PROBE p)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    bcm_sae_res *r = &p->Res;
    LONG64 t0 = (LONG64)KeQueryInterruptTime();
    LARGE_INTEGER to;
    bcm_sae_track t;
    UCHAR bssid[6];
    ULONG step = 0, f = 0, v = 0, l = 0, i;
    LONG fw = 0;
    BOOLEAN staOk = FALSE, haveBss = FALSE;
    SIZE_T built;
    KIRQL irql;
    InterlockedIncrement(&w->SaeRuns);
    RtlZeroMemory(bssid, sizeof(bssid));
    bcm_sae_track_init(&t);
    r->assoc_status = r->assoc_ms = r->sup_status = r->sup_ms = r->drop_event = BCM_SAE_NONE;
    r->sta_flags = r->sta_flags_end = BCM_SAE_NONE;
    if (InterlockedCompareExchange(&w->ConnState, 0, 0) != WLAN_CONN_IDLE) {
        r->reject = BCM_SAE_REJ_CONNECTED;
        goto wipe;
    }
    if (!w->RadioOn || !InterlockedCompareExchange(&bus->RingsUp, 0, 0)) {
        r->reject = BCM_SAE_REJ_RADIO;
        goto wipe;
    }
    if (!BcmBusCountryApplied(bus)) {
        r->reject = BCM_SAE_REJ_COUNTRY;
        goto wipe;
    }
    built = bcm_wsec_pmk_build(p->Pmk, sizeof(p->Pmk), p->Req.pass, p->Req.pass_len, BCM_WSEC_PASSPHRASE);
    RtlSecureZeroMemory(p->Req.pass, sizeof(p->Req.pass));
    if (!built) {
        r->reject = BCM_SAE_REJ_PASS_LEN;
        goto wipe;
    }
    KeAcquireSpinLock(&w->SaeLock, &irql);
    bcm_sae_track_init(&w->SaeTrack);
    w->SaeT0 = (LONG64)KeQueryInterruptTime();
    KeReleaseSpinLock(&w->SaeLock, irql);
    KeClearEvent(&w->SaeEvent);
    InterlockedExchange(&w->SaeActive, 1);
    (VOID)BcmBusSaeJoin(Device, bus, p->Req.ssid, p->Req.ssid_len, p->Pmk, p->Req.auth, &step, (LONG *)r->fw);
    r->step = step;
    if (!step) {
        to.QuadPart = -10000LL * WLAN_SAE_WAIT_MS;
        (VOID)KeWaitForSingleObject(&w->SaeEvent, Executive, KernelMode, FALSE, &to);
        KeAcquireSpinLock(&w->SaeLock, &irql);
        t = w->SaeTrack;
        KeReleaseSpinLock(&w->SaeLock, irql);
        /* the peer for sta_info / DISASSOC: BRCMF_C_GET_BSSID (memory only, never recorded) */
        haveBss = BcmBusIoctlGet(bus, WLAN_C_GET_BSSID, bssid, sizeof(bssid), &fw, &l) == STATUS_SUCCESS && !fw;
        if (!haveBss)
            RtlZeroMemory(bssid, sizeof(bssid));
        if (t.assoc_status == 0 && t.sup_status == BCM_FWSUP_COMPLETED) {
            if (haveBss)
                staOk = BcmBusStaInfo(bus, bssid, &f, &v, &l, &fw);
            r->sta_flags = staOk ? f : BCM_SAE_NONE;
            r->sta_fw = fw;
            for (i = 0; i < p->Req.hold_s; i++) {
                to.QuadPart = -10000LL * 1000;
                KeDelayExecutionThread(KernelMode, FALSE, &to);
                KeAcquireSpinLock(&w->SaeLock, &irql);
                t = w->SaeTrack;
                KeReleaseSpinLock(&w->SaeLock, irql);
                if (t.drop_event != BCM_SAE_NONE)
                    break;
                r->held_s = i + 1;
            }
            if (p->Req.hold_s && BcmBusStaInfo(bus, bssid, &f, &v, &l, &fw))
                r->sta_flags_end = f;
        }
    }
    InterlockedExchange(&w->SaeActive, 0);
    KeAcquireSpinLock(&w->SaeLock, &irql);
    t = w->SaeTrack;
    KeReleaseSpinLock(&w->SaeLock, irql);
    if (!step || step == BCM_SAE_STEP_JOIN) {
        (VOID)BcmBusDisconnect(bus, bssid, WLAN_SAE_REASON_LEAVING, &fw);
        r->disassoc_fw = fw;
        to.QuadPart = -10000LL * 300;
        KeDelayExecutionThread(KernelMode, FALSE, &to);
    }
    if (step == 0 || step >= BCM_SAE_STEP_PMK)
        (VOID)BcmBusSaeClear(bus, (LONG *)&p->Res.clear_fw);
    r->assoc_status = t.assoc_status;
    r->assoc_ms = t.assoc_ms;
    r->sup_status = t.sup_status;
    r->sup_ms = t.sup_ms;
    r->drop_event = t.drop_event;
    r->events = t.events;
    r->verdict = bcm_sae_verdict(&t, step, staOk ? 1 : 0, staOk ? r->sta_flags : 0);
wipe:
    RtlSecureZeroMemory(p->Req.pass, sizeof(p->Req.pass));
    RtlSecureZeroMemory(p->Pmk, sizeof(p->Pmk));
    RtlSecureZeroMemory(p->Req.ssid, sizeof(p->Req.ssid));
    RtlSecureZeroMemory(bssid, sizeof(bssid));
    if (r->reject)
        r->verdict = BCM_SAE_V_REJECTED;
    r->total_ms = (ULONG)(((LONG64)KeQueryInterruptTime() - t0) / 10000);
    WlanSaeReceipts(Device, r);
}

/* the control device's only request.  Any IRQL <= DISPATCH: nothing here waits; the worker
 * completes the request (WlanSaeComplete). */
static VOID WlanSaeEvtIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutputBufferLength,
                            _In_ size_t InputBufferLength, _In_ ULONG IoControlCode)
{
    WDFDEVICE dev = WlanSaeCdoGetContext(WdfIoQueueGetDevice(Queue))->Wlan;
    PWLAN_CONTEXT w;
    PWLAN_SAE_PROBE p;
    PVOID in = NULL;
    size_t got = 0;
    ULONG rej;
    if (IoControlCode != IOCTL_BCM_SAE_TEST || WdfRequestGetRequestorMode(Request) != UserMode) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, 1, &in, &got)) || !in) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);   /* no input: nothing to wipe */
        return;
    }
    p = (PWLAN_SAE_PROBE)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_SAE_PROBE), 'esWB');
    if (p && got == sizeof(p->Req))
        RtlCopyMemory(&p->Req, in, sizeof(p->Req));
    RtlSecureZeroMemory(in, InputBufferLength);
    if (!p) {
        WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    p->Request = Request;
    p->Res.magic = BCM_SAE_MAGIC_RES;
    p->Res.version = BCM_SAE_VERSION;
    if (InputBufferLength != sizeof(bcm_sae_req) || OutputBufferLength != sizeof(bcm_sae_res))
        rej = BCM_SAE_REJ_SIZE;
    else
        rej = bcm_sae_req_check(&p->Req, sizeof(p->Req));
    if (!rej && !dev)
        rej = BCM_SAE_REJ_RADIO;
    if (!rej) {
        w = WlanGetContext(dev);
        if (InterlockedCompareExchangePointer(&w->SaeProbe, p, NULL) != NULL) {
            rej = BCM_SAE_REJ_BUSY;
        } else if (!WlanQueueWorkData(dev, WLAN_WORK_SAE, 0, NULL, NULL, NULL)) {
            if (InterlockedCompareExchangePointer(&w->SaeProbe, NULL, p) == p)
                rej = BCM_SAE_REJ_BUSY;
            else
                return;                      /* a queued SAE task took it after all */
        } else {
            return;                          /* the worker owns p and the request now */
        }
    }
    p->Res.reject = rej;
    p->Res.verdict = BCM_SAE_V_REJECTED;
    if (dev)
        BcmWriteReceipt(dev, L"SaeTestReject", rej);
    WlanSaeComplete(p, Request);
}

static VOID WlanSaeCdoCreate(_In_ WDFDEVICE Device)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\AppleBcmWlanSaeTest");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\AppleBcmWlanSaeTest");
    PWDFDEVICE_INIT init;
    WDF_OBJECT_ATTRIBUTES a, qa;
    WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE cdo = NULL;
    NTSTATUS st;
    if (w->SaeCdo)
        return;
    init = WdfControlDeviceInitAllocate(WdfDeviceGetDriver(Device), &sddl);
    if (!init) {
        BcmWriteReceipt(Device, L"SaeTestCdo", (ULONG)STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    WdfDeviceInitSetExclusive(init, TRUE);
    WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, FALSE);
    st = WdfDeviceInitAssignName(init, &name);
    if (NT_SUCCESS(st)) {
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, WLAN_SAE_CDO);
        st = WdfDeviceCreate(&init, &a, &cdo);
    }
    if (!NT_SUCCESS(st)) {
        if (init)
            WdfDeviceInitFree(init);
        BcmWriteReceipt(Device, L"SaeTestCdo", (ULONG)st);
        return;
    }
    WlanSaeCdoGetContext(cdo)->Wlan = Device;
    st = WdfDeviceCreateSymbolicLink(cdo, &link);
    if (NT_SUCCESS(st)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
        qc.EvtIoDeviceControl = WlanSaeEvtIoctl;
        WDF_OBJECT_ATTRIBUTES_INIT(&qa);
        st = WdfIoQueueCreate(cdo, &qc, &qa, NULL);
    }
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(cdo);
        BcmWriteReceipt(Device, L"SaeTestCdo", (ULONG)st);
        return;
    }
    WdfControlFinishInitializing(cdo);
    w->SaeCdo = cdo;
    BcmWriteReceipt(Device, L"SaeTestCdo", 0);
}

/* after the worker is flushed: a request still parked (never taken) is answered, then the
 * control device goes */
static VOID WlanSaeCdoDelete(_In_ PWLAN_CONTEXT w)
{
    PWLAN_SAE_PROBE p = (PWLAN_SAE_PROBE)InterlockedExchangePointer(&w->SaeProbe, NULL);
    WDFDEVICE cdo = w->SaeCdo;
    if (p) {
        p->Res.reject = BCM_SAE_REJ_RADIO;
        p->Res.verdict = BCM_SAE_V_REJECTED;
        WlanSaeComplete(p, p->Request);
    }
    w->SaeCdo = NULL;
    if (cdo)
        WdfObjectDelete(cdo);
}

/* PASSIVE worker: tasks in arrival order; counters after every run. */
VOID WlanEvtWork(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PWLAN_CONTEXT w = WlanGetContext(device);
    PBCM_BUS bus = BcmBusGetContext(device);
    for (;;) {
        PWLAN_WORK work = NULL;
        KIRQL irql;
        KeAcquireSpinLock(&w->Lock, &irql);
        if (!IsListEmpty(&w->Pending))
            work = CONTAINING_RECORD(RemoveHeadList(&w->Pending), WLAN_WORK, Link);
        KeReleaseSpinLock(&w->Lock, irql);
        if (!work)
            break;
        switch (work->Kind) {
        case WLAN_WORK_RADIO: {
            NTSTATUS st = STATUS_SUCCESS;
            if (work->Arg && !w->RadioOn)
                st = WlanRadioUp(device);
            else if (!work->Arg && w->RadioOn) {
                UCHAR v[4] = {0, 0, 0, 0};
                LONG fw = 0;
                ULONG rl = 0;
                st = BcmIoctl(bus, 3u /* BRCMF_C_DOWN */, v, sizeof(v), NULL, 0, &fw, &rl);
                if (st == STATUS_SUCCESS && fw == 0) {
                    w->RadioOn = FALSE;
                    w->Prepared = FALSE; /* C_UP again on the next radio on */
                }
                BcmWriteReceipt(device, L"WlanRadioDownFw", st == STATUS_SUCCESS ? (ULONG)fw : (ULONG)st);
            }
            WlanIndicateHeader(device, WDI_INDICATION_SET_RADIO_STATE_COMPLETE, &work->Hdr,
                               NT_SUCCESS(st) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE);
            break;
        }
        case WLAN_WORK_SCAN: {
            ULONG final = 0xffffffffu;
            BOOLEAN aborted = FALSE;
            ULONG txp0 = (ULONG)InterlockedCompareExchange(&bus->TxPosted, 0, 0);
            ULONG txs0 = (ULONG)InterlockedCompareExchange(&bus->TxStatus, 0, 0);
            BOOLEAN assoc0 = InterlockedCompareExchange(&w->Associated, 0, 0) != 0;
            /* 0.1.29.0 variant A (ScanAssocMode, only while associated): 0 as before;
             * 1 no escan, SCAN_COMPLETE with no new entries (Windows keeps its own list);
             * 2 the home channel only; 3 passive; 4 brcmf_dongle_scantime passive time */
            ULONG mode = assoc0 ? WlanReadVar(device, L"ScanAssocMode", 4) : 0;
            /* 0.1.59.0: a bench self-scan runs this body with no WDI side (no BSS hook, no
             * flush, no SCAN_COMPLETE); Arg bit 0 = probing allowed, as Windows' wantActive */
            BOOLEAN self = (work->Arg & WLAN_SCAN_SELF) != 0;
            BOOLEAN probe = (work->Arg & 1u) && mode != 3 ? TRUE : FALSE;
            w->VarScanAssocMode = mode;
            w->VarRecreateAtScanEnd = 0;               /* 0.1.54.0: re-read below only for an escan */
            if (w->RadioOn && w->Prepared && InterlockedCompareExchange(&bus->RingsUp, 0, 0))
                WlanScanPassiveTime(w, bus, mode == 4 ? TRUE : FALSE);
            if (BcmBusFwDead(bus)) {
                /* 0.1.55.0: a trapped firmware scans nothing; report the failure, never an
                 * empty success (EXP2686: "No Wi-Fi networks found" with tasks succeeding) */
                final = 0xfffffffeu;
                InterlockedIncrement(&w->ScanRefusedFwDead);
            } else if (mode == 1) {
                final = 0;
                InterlockedIncrement((volatile LONG *)&w->ScanSkippedAssoc);
            } else if (w->RadioOn && w->Prepared && InterlockedCompareExchange(&bus->RingsUp, 0, 0)) {
                bus->ScanOneCs = mode == 2 ? (USHORT)bcm_chanspec_20(
                    w->JoinBand == WDI_BAND_ID_5000 ? BCM_RB_5G : w->JoinBand == WDI_BAND_ID_6000 ? BCM_RB_6G : BCM_RB_2G,
                    (uint32_t)w->JoinChannel) : (USHORT)0;
                w->ScanOneCsLast = bus->ScanOneCs;
                w->ScanPort = work->Hdr.PortId;
                InterlockedExchange(&bus->ScanAbortReq, 0);  /* before the transaction is visible */
                InterlockedExchange((volatile LONG *)&w->ScanTransaction, (LONG)(self ? 0u : work->Hdr.TransactionId));
                bus->ScanHookCtx = device;
                bus->ScanHook = self ? NULL : WlanScanHook;
                /* 0.1.32.0 variant TxHoldScan, read at each associated scan (0 = as before) */
                w->VarTxHoldScan = assoc0 ? WlanReadVar(device, L"TxHoldScan", 1) : 0;
                if (w->VarTxHoldScan == 1) {
                    InterlockedExchange(&w->TxHeldNow, 0);
                    InterlockedExchange(&w->TxHold, 1);
                    InterlockedIncrement(&w->TxHoldRuns);
                }
                {
                    /* W3: Arg = Windows allowed probing (ACTIVE_ONLY / AUTO); the bus honours it
                     * only with the country applied; DFS / CLM-passive channels stay passive
                     * in the firmware (brcmfmac: one scan_type per request) */
                    LONG a0 = InterlockedCompareExchange(&bus->ScanActiveRuns, 0, 0);
                    /* 0.1.40.0: EscanParamsVer read at each scan (0 = the scan_ver form) */
                    bus->EscanVerWant = WlanReadVar(device, L"EscanParamsVer", 4) == 3 ? 3u : 0u;
                    bus->ScanAssoc = assoc0;           /* 0.1.44.0: for EscanTimesMac / ScanLowPrio */
                    /* 0.1.45.0: the scan keys per scan from the device key (as ScanAssocMode),
                     * so one connect can carry several scans with one key changed between them */
                    bus->ScanHomeAwayMs = WlanReadVar(device, L"ScanHomeAwayMs", BCM_SCAN_HOME_AWAY_MAX);
                    bus->EscanTimesMac = WlanReadVar(device, L"EscanTimesMac", 1);
                    bus->ScanLowPrio = WlanReadVar(device, L"ScanLowPrio", 1);
                    bus->ScanAssocModeUsed = mode;
                    /* 0.1.54.0 workaround key, per scan (device key, default 0) */
                    w->VarRecreateAtScanEnd = assoc0 ? WlanReadVar(device, L"RecreateAtScanEnd", 1) : 0;
                    if (assoc0)
                        BcmBusScanHomeAway(device, bus);   /* 0.1.42.0: key ScanHomeAwayMs (0 = no set) */
                    if (assoc0)
                        BcmBusPhaseArm(bus, (ULONG)w->JoinChannel); /* 0.1.30.0 M1; 0.1.41.0 home */
                    final = BcmBusEscanRunEx(device, bus, w->ScanVer, WLAN_SCAN_TIMEOUT_MS,
                                             probe, WlanScanPump, device);
                    if (InterlockedCompareExchange(&bus->ScanActiveRuns, 0, 0) != a0)
                        InterlockedIncrement(&w->ScanDoneActive);
                    else
                        InterlockedIncrement(&w->ScanDonePassive);
                }
                bus->ScanHook = NULL;
                bus->ScanHookCtx = NULL;
                aborted = InterlockedExchange((volatile LONG *)&w->ScanTransaction, 0) == -1;
                InterlockedExchange(&bus->ScanAbortReq, 0);  /* an abort that missed the run */
                if (final == BCM_SCAN_FINAL_HOST_ABORT)
                    InterlockedExchange(&w->AbortScanFw, (LONG)bus->ScanAbortFwLast);
                if (!self)
                    WlanFlushBss(device, TRUE);
                bus->ScanOneCs = 0;
            }
            InterlockedExchange(&w->ScanFinalLast, (LONG)final);
            BcmBusPhaseComplete(bus);                  /* 0.1.30.0 M1: SCAN_COMPLETE follows */
            if (assoc0 && (w->VarRecreateAtScanEnd == 1 || w->ScbFallback) &&
                InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED &&
                BcmBusScanRingFrozenToFinal(bus)) {
                /* 0.1.54.0 WORKAROUND (not a fix): re-create the station flowring once, here,
                 * after the scan end - a ring created then is fetched (EXP2658-2663) */
                InterlockedExchange(&w->ScanEndRecreateAt, (LONG)BcmBusNowMs(bus));
                InterlockedIncrement(&w->ScanEndRecreates);
                WlanStallRecover(device);
            }
            BcmBusScanHomeAwayRestore(device, bus);    /* 0.1.43.0: only after a ScanHomeAwayMs SET */
            if (assoc0)
                BcmBusScanEndDoorbell(bus);            /* 0.1.42.0: key ScanEndDoorbell (discriminator) */
            if (InterlockedExchange(&w->TxHold, 0)) {   /* 0.1.32.0: release after COMPLETE */
                LONG held = InterlockedExchange(&w->TxHeldNow, 0);
                InterlockedExchange(&w->TxHeldReleasedLast, held);
                InterlockedExchangeAdd(&w->TxHeldReleased, held);
                if (w->TxQueue)
                    NetTxQueueNotifyMoreCompletedPacketsAvailable(w->TxQueue);  /* Advance posts them */
            }
            WlanScanRecord(w, bus, assoc0, (probe ? 1u : 0u) | (self ? 0x10u : 0u) | mode << 8, final, txp0, txs0);
            if (assoc0 && InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED)
                WlanStaInfoRead(device, 2);                /* 0.1.60.0: the peer's flags after the scan */
            BcmBusWriteScanParseReceipts(device, bus); /* EXP2523: per-rule parse counters */
            /* WDI: SCAN_COMPLETE after the last BSS entry; status from the firmware's final
             * ESCAN_RESULT (0 = success); an aborted scan reports NDIS_STATUS_REQUEST_ABORTED */
            if (!self)
                WlanIndicateHeader(device, WDI_INDICATION_SCAN_COMPLETE, &work->Hdr,
                                   aborted ? NDIS_STATUS_REQUEST_ABORTED
                                           : final == 0 ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE);
            else
                InterlockedIncrement(&w->SelfScans);
            break;
        }
        case WLAN_WORK_FLOW: {
            /* W4: flowrings on demand (brcmf_msgbuf_flowring_create_worker), one per FIFO */
            LONG want = InterlockedExchange(&w->FlowWanted, 0);
            ULONG f;
            for (f = 0; f < 4; f++) {
                USHORT id;
                LONG fw = 0;
                NTSTATUS fs;
                if (!(want & (1L << f)))
                    continue;
                fs = BcmFlowCreate(bus, g_Fifo2Prio[f], 0, w->FlowDa[f], &id, &fw);
                if (fs == STATUS_SUCCESS && fw == 0) {
                    InterlockedIncrement(&w->FlowCreates);
                    WlanFlowBindRecord(w, id, w->FlowDa[f]);  /* 0.1.30.0 M1 */
                } else
                    InterlockedIncrement(&w->FlowCreateFail);
            }
            if (w->TxQueue)
                NetTxQueueNotifyMoreCompletedPacketsAvailable(w->TxQueue);  /* Advance retries */
            break;
        }
        case WLAN_WORK_RESET:
            /* dot11 reset: scans and connects are serialized on this worker, so none is
             * running here.  W5: an association is torn down first (no indication). */
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) != WLAN_CONN_IDLE) {
                LONG fw = 0;
                (VOID)BcmBusDisconnect(bus, w->Bssid, 3u, &fw);
                WlanDropPeer(device);
            }
            WlanIndicateHeader(device, WDI_INDICATION_DOT11_RESET_COMPLETE, &work->Hdr, NDIS_STATUS_SUCCESS);
            break;
        case WLAN_WORK_CONNECT:
            WlanDoConnect(device, work);
            break;
        case WLAN_WORK_KEYS:
            WlanDoKeys(device, work);
            break;
        case WLAN_WORK_DISCONNECT:
            /* TASK_DISCONNECT: complete only after the disconnect activity (Learn) */
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
                LONG fw = 0;
                KeClearEvent(&w->LinkEvent);
                InterlockedExchange(&w->ConnState, WLAN_CONN_DISCONNECTING);
                InterlockedExchange(&w->Associated, 0);
                if (BcmBusDisconnect(bus, w->Bssid, work->Arg ? work->Arg : 3u, &fw) == STATUS_SUCCESS && fw == 0)
                    (VOID)WlanWaitLink(w, WLAN_DISCONNECT_TIMEOUT_MS);
                WlanDropPeer(device);
            }
            WlanIndicateHeader(device, WDI_INDICATION_DISCONNECT_COMPLETE, &work->Hdr, NDIS_STATUS_SUCCESS);
            break;
        case WLAN_WORK_CHANSPEC:
            WlanReadChanspec(device, work->Arg);
            break;
        case WLAN_WORK_RECOVER:
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED)
                WlanStallRecover(device);
            break;
        case WLAN_WORK_FWTRAP:
            WlanFwTrapped(device);                         /* 0.1.55.0 */
            break;
        case WLAN_WORK_LINKQ:
            WlanLinkSample(device);                  /* night (1) */
            break;
        case WLAN_WORK_DROPLINK:
            /* 0.1.65.0: as a link loss the network caused - the firmware leaves the BSS, then the
             * same order as LINKDOWN (peer cleared, DISASSOCIATION UNABLE_TO_MAINTAIN); the
             * firmware's own link-down event afterwards finds the state idle and does nothing */
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
                /* 0.1.66.0 (review W2): the same order as TASK_DISCONNECT, so the firmware's own
                 * link-down event is consumed here (DISCONNECTING) and cannot reach the next
                 * CONNECTING attempt */
                LONG dfw = 0;
                KeClearEvent(&w->LinkEvent);
                InterlockedExchange(&w->ConnState, WLAN_CONN_DISCONNECTING);
                InterlockedExchange(&w->Associated, 0);
                if (BcmBusDisconnect(bus, w->Bssid, 3u, &dfw) == STATUS_SUCCESS && dfw == 0)
                    (VOID)WlanWaitLink(w, WLAN_DISCONNECT_TIMEOUT_MS);
                InterlockedIncrement(&w->DropLinkRuns);
                WlanDropPeer(device);
                WlanIndicateDisassociation(device, w->ConnPort, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
            }
            break;
        case WLAN_WORK_O2:
            /* W6 R1 (O2, 0.1.38.0): the firmware moved to another BSS on its own, which the port
             * must not do (Learn, DISASSOCIATION) and which would leave the new peer unauthorized
             * (0.1.63.0 review S1).  Disassociate the firmware, clear the peer, report
             * ROAMING_BETTER_AP_FOUND; Windows' reconnect policy decides and the authorization
             * machine authorizes the new association.  Bounded by bcm_o2_allow.  0.1.67.1
             * (architect): OFF by default - it makes Windows roam on the driver's own judgement
             * and no measurement shows a case it would have saved; device key O2Guard 1 = act,
             * 0 / absent = receipts only.  When it acts: the TASK_DISCONNECT order so the
             * firmware's link-down is consumed (as DropLinkNow, review W2). */
            w->VarO2Guard = WlanReadVar(device, L"O2Guard", 1);
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) != WLAN_CONN_ASSOCIATED) {
                InterlockedIncrement(&w->O2NotAssoc);
            } else if (w->VarO2Guard == 1 &&
                       bcm_o2_allow(&w->O2, (uint32_t)(KeQueryInterruptTime() / 10000ull))) {
                LONG fw = 0;
                KeClearEvent(&w->LinkEvent);
                InterlockedExchange(&w->ConnState, WLAN_CONN_DISCONNECTING);
                InterlockedExchange(&w->Associated, 0);
                if (BcmBusDisconnect(bus, w->Bssid, 3u, &fw) == STATUS_SUCCESS && fw == 0)
                    (VOID)WlanWaitLink(w, WLAN_DISCONNECT_TIMEOUT_MS);
                WlanDropPeer(device);
                WlanIndicateDisassociation(device, w->ConnPort, WDI_ASSOC_STATUS_ROAMING_BETTER_AP_FOUND);
                InterlockedIncrement(&w->O2Acted);
            }
            break;
        case WLAN_WORK_SAE: {
            PWLAN_SAE_PROBE p = (PWLAN_SAE_PROBE)InterlockedExchangePointer(&w->SaeProbe, NULL);
            if (p) {
                WlanSaeRun(device, p);
                WlanSaeComplete(p, p->Request);
            }
            break;
        }
        case WLAN_WORK_SAEGET:
            BcmBusSaeFormTwo(device, bus);
            break;
        case WLAN_WORK_LINKDOWN:
            /* network-triggered: peer state cleared first, then DISASSOCIATION; never a roam */
            WlanReadChanspec(device, 2);                   /* 0.1.18.0: the channel at the drop */
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
                WlanDropPeer(device);
                WlanIndicateDisassociation(device, w->ConnPort,
                    work->Arg == BCM_E_DEAUTH || work->Arg == BCM_E_DEAUTH_IND ? WDI_ASSOC_STATUS_PEER_DEAUTHENTICATED
                    : work->Arg == BCM_E_DISASSOC_IND ? WDI_ASSOC_STATUS_PEER_DISASSOCIATED
                    : WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
            }
            break;
        default:
            break;
        }
        if (work->Data) {
            RtlSecureZeroMemory(work->Data, work->Kind == WLAN_WORK_KEYS ? sizeof(WLAN_KEYS) : sizeof(WLAN_CONNECT));
            ExFreePool(work->Data);
        }
        ExFreePool(work);
    }
    WlanWriteCounters(device);
}

VOID WlanEvtSendCommand(_In_ WDFDEVICE Device, _In_ WIFIREQUEST Request)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    UINT16 id = WifiRequestGetMessageId(Request);
    UINT inLen = 0, outLen = 0;
    PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)WifiRequestGetInOutBuffer(Request, &inLen, &outLen);
    TLV_CONTEXT ctx = WlanTlvContext(Device);

    InterlockedIncrement(&w->Commands);
    if (id < WLAN_MSGID_SLOTS)
        InterlockedIncrement(&w->PerId[id]);
    else
        InterlockedIncrement(&w->IdsBeyondTable);
    if (!hdr || inLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }

    switch (id) {
    case WDI_ABORT_TASK: {
        /* OID_WDI_ABORT_TASK: "a signal ... completed independently of task completion";
         * the IHV "must then attempt to complete the pending task as soon as possible" */
        WDI_TASK_ABORT_PARAMETERS params;
        NDIS_STATUS ps = ParseWdiAbortTaskToIhv(inLen - sizeof(WDI_MESSAGE_HEADER),
                                                (UINT8 const *)(hdr + 1), &ctx, &params);
        InterlockedIncrement(&w->Aborts);
        if (ps == NDIS_STATUS_SUCCESS) {
            UINT32 txid = params.CancelParameters.OriginalTransactionId;
            UINT16 target = (UINT16)(params.CancelParameters.OriginalTaskOID & 0xffffu);
            BOOLEAN found = FALSE;
            KIRQL irql;
            InterlockedExchange(&w->AbortTargetId, (LONG)target);
            if (target == WDI_TASK_SCAN) {
                /* a running scan: mark it; the bus drops the request, sends the firmware
                 * abort and returns at once (rev 5, brcmf_notify_escan_complete order) */
                if (txid && InterlockedCompareExchange((volatile LONG *)&w->ScanTransaction, -1, (LONG)txid) == (LONG)txid) {
                    BcmBusRequestScanAbort(BcmBusGetContext(Device));
                    InterlockedIncrement(&w->AbortsRunning);
                    found = TRUE;
                } else {
                    /* a queued scan: drop it and complete it as aborted */
                    PWLAN_WORK hit = NULL;
                    PLIST_ENTRY le;
                    KeAcquireSpinLock(&w->Lock, &irql);
                    for (le = w->Pending.Flink; le != &w->Pending; le = le->Flink) {
                        PWLAN_WORK cand = CONTAINING_RECORD(le, WLAN_WORK, Link);
                        if (cand->Kind == WLAN_WORK_SCAN && cand->Hdr.TransactionId == txid) {
                            RemoveEntryList(le);
                            hit = cand;
                            break;
                        }
                    }
                    KeReleaseSpinLock(&w->Lock, irql);
                    if (hit) {
                        WlanIndicateHeader(Device, WDI_INDICATION_SCAN_COMPLETE, &hit->Hdr, NDIS_STATUS_REQUEST_ABORTED);
                        ExFreePool(hit);
                        InterlockedIncrement(&w->AbortsQueued);
                        found = TRUE;
                    }
                }
            }
            if (target == WDI_TASK_CONNECT && txid &&
                InterlockedCompareExchange(&w->ConnTransaction, -1, (LONG)txid) == (LONG)txid) {
                /* W5: the worker stops between BSS entries or in its link wait */
                InterlockedExchange(&w->LinkClass, BCM_LINK_OTHER);
                KeSetEvent(&w->LinkEvent, IO_NO_INCREMENT, FALSE);
                InterlockedIncrement(&w->AbortsRunning);
                found = TRUE;
            }
            if (!found)
                InterlockedIncrement(&w->AbortsNoTarget); /* already complete, or not abortable */
            CleanupParsedWdiAbortTaskToIhv(&params);
        }
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS); /* "a status of NDIS_STATUS_SUCCESS" */
        WdfWorkItemEnqueue(w->Work);
        return;
    }
    case WDI_SET_LOCATION_PRIVACY: {
        /* restricts privacy-sensitive location operations (802.11mc); the driver performs
         * none, so the setting is accepted and recorded */
        WDI_SET_LOCATION_PRIVACY_PARAMETERS params;
        LONG v = -1;
        if (ParseWdiSetLocationPrivacyToIhv(inLen - sizeof(WDI_MESSAGE_HEADER), (UINT8 const *)(hdr + 1),
                                            &ctx, &params) == NDIS_STATUS_SUCCESS) {
            v = params.LocationAllowed;
            CleanupParsedWdiSetLocationPrivacyToIhv(&params);
        }
        InterlockedExchange(&w->LocationPrivacy, v);
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WdfWorkItemEnqueue(w->Work);
        return;
    }
    case WDI_SET_ADAPTER_CONFIGURATION:
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WdfWorkItemEnqueue(w->Work);
        return;
    case WDI_TASK_SET_RADIO_STATE: {
        WDI_MESSAGE_HEADER req = *hdr;
        WDI_SET_RADIO_STATE_PARAMETERS params;
        NDIS_STATUS ps = ParseWdiTaskSetRadioStateToIhv(inLen - sizeof(WDI_MESSAGE_HEADER),
                                                       (UINT8 const *)(hdr + 1), &ctx, &params);
        if (ps != NDIS_STATUS_SUCCESS) {
            WlanCompleteM3(Request, ps);
            return;
        }
        InterlockedIncrement(&w->RadioTasks);
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WlanQueueWork(Device, WLAN_WORK_RADIO, params.SoftwareRadioState ? 1u : 0u, &req);
        CleanupParsedWdiTaskSetRadioStateToIhv(&params);
        return;
    }
    case WDI_TASK_SCAN: {
        WDI_MESSAGE_HEADER req = *hdr;
        WDI_SCAN_PARAMETERS params;
        NDIS_STATUS ps = ParseWdiTaskScanToIhv(inLen - sizeof(WDI_MESSAGE_HEADER),
                                               (UINT8 const *)(hdr + 1), &ctx, &params);
        if (ps != NDIS_STATUS_SUCCESS) {
            WlanCompleteM3(Request, ps);
            return;
        }
        InterlockedIncrement(&w->ScanTasks);
        InterlockedExchange(&w->ScanSsidCount, (LONG)params.SSIDList.ElementCount);   /* 0.1.70.2 */
        if (params.ScanModeParameters.AllowedScanType == WDI_SCAN_TYPE_ACTIVE_ONLY)
            InterlockedIncrement(&w->ScanReqActive);
        else if (params.ScanModeParameters.AllowedScanType == WDI_SCAN_TYPE_PASSIVE_ONLY)
            InterlockedIncrement(&w->ScanReqPassive);
        else
            InterlockedIncrement(&w->ScanReqAuto);
        {
            ULONG wantActive = params.ScanModeParameters.AllowedScanType != WDI_SCAN_TYPE_PASSIVE_ONLY ? 1u : 0u;
            CleanupParsedWdiTaskScanToIhv(&params);
            WlanCompleteM3(Request, NDIS_STATUS_SUCCESS); /* "task started" */
            WlanQueueWork(Device, WLAN_WORK_SCAN, wantActive, &req);
        }
        return;
    }
    case WDI_TASK_DOT11_RESET: {
        WDI_MESSAGE_HEADER req = *hdr;
        InterlockedIncrement(&w->ResetTasks);
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WlanQueueWork(Device, WLAN_WORK_RESET, 0, &req);
        return;
    }
    case WDI_GET_STATISTICS: {
        /* property (Learn, Port scope): per-peer MAC and per-port PHY statistics.  Night (1):
         * while associated, one peer (the BSSID) and the PHY entry from the last sta_info
         * sample (worker, every 2 s; the OID never waits on the firmware); else zero */
        WDI_GET_STATISTICS_PARAMETERS stats;
        WDI_PHY_STATISTICS_CONTAINER phy;
        WDI_MAC_STATISTICS_CONTAINER mac;
        bcm_sta_info si = w->StaLast;                    /* counters only; a torn read is harmless */
        BOOLEAN peer = InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED && si.stats;
        UINT8 *buf = NULL;
        ULONG len = 0;
        NDIS_STATUS gs;
        RtlZeroMemory(&phy, sizeof(phy));
        RtlZeroMemory(&mac, sizeof(mac));
        if (peer) {
            RtlCopyMemory(mac.MACAddress.Address, w->Bssid, 6);
            mac.TransmittedFrameCount = si.tx_pkts;
            mac.ReceivedFrameCount = (UINT64)si.rx_ucast + si.rx_mcast;
            mac.DecryptSuccessCount = si.decrypt_ok;
            mac.DecryptFailureCount = si.decrypt_fail;
            phy.TransmittedFrameCount = si.tx_tot ? si.tx_tot : si.tx_pkts;
            phy.GroupTransmittedFrameCount = si.tx_mcast;
            phy.FailedCount = si.tx_failures;
            phy.ReceivedFrameCount = si.rx_tot ? (UINT64)si.rx_tot : (UINT64)si.rx_ucast + si.rx_mcast;
            phy.GroupReceivedFrameCount = si.rx_mcast;
            stats.PeerMACStatistics.SimpleAssign(&mac, 1);
        }
        stats.PhyStatistics.SimpleAssign(&phy, 1);
        gs = GenerateWdiGetStatisticsFromIhv(&stats, 0, &ctx, &len, &buf);
        stats.PhyStatistics.SimpleAssign(NULL, 0);
        stats.PeerMACStatistics.SimpleAssign(NULL, 0);
        InterlockedIncrement(&w->StatsGets);
        if (gs == NDIS_STATUS_SUCCESS && buf)
            WlanCompleteM3Data(Request, NDIS_STATUS_SUCCESS, buf, len);
        else
            WlanCompleteM3(Request, NDIS_STATUS_NOT_SUPPORTED);
        if (buf)
            FreeGenerated(buf);
        WdfWorkItemEnqueue(w->Work);
        return;
    }
    case WDI_TASK_CONNECT: {
        /* W5: copy what the worker needs, never block here.  Only the pairs the capabilities
         * claim: OPEN/NONE and RSNA_PSK/CCMP (WPA3 is not offered, W2 5). */
        WDI_MESSAGE_HEADER req = *hdr;
        WDI_TASK_CONNECT_PARAMETERS params;
        PWLAN_CONNECT c;
        NDIS_STATUS ps = ParseWdiTaskConnectToIhv(inLen - sizeof(WDI_MESSAGE_HEADER), (UINT8 const *)(hdr + 1), &ctx, &params);
        UINT32 i;
        if (ps != NDIS_STATUS_SUCCESS) {
            WlanCompleteM3(Request, ps);
            return;
        }
        InterlockedIncrement(&w->ConnectTasks);
        c = (PWLAN_CONNECT)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_CONNECT), 'ncWB');
        if (!c) {
            CleanupParsedWdiTaskConnectToIhv(&params);
            WlanCompleteM3(Request, NDIS_STATUS_RESOURCES);
            return;
        }
        {
            BOOLEAN psk = FALSE, open = FALSE, uc = FALSE, ucNone = FALSE, mc = FALSE, mcNone = FALSE;
            const WDI_CONNECT_PARAMETERS_CONTAINER *cp = &params.ConnectParameters;
            for (i = 0; i < cp->AuthenticationAlgorithms.ElementCount; i++) {
                psk = psk || cp->AuthenticationAlgorithms.pElements[i] == WDI_AUTH_ALGO_RSNA_PSK;
                open = open || cp->AuthenticationAlgorithms.pElements[i] == WDI_AUTH_ALGO_80211_OPEN;
            }
            for (i = 0; i < cp->UnicastCipherAlgorithms.ElementCount; i++) {
                uc = uc || cp->UnicastCipherAlgorithms.pElements[i] == WDI_CIPHER_ALGO_CCMP;
                ucNone = ucNone || cp->UnicastCipherAlgorithms.pElements[i] == WDI_CIPHER_ALGO_NONE;
            }
            for (i = 0; i < cp->MulticastCipherAlgorithms.ElementCount; i++) {
                mc = mc || cp->MulticastCipherAlgorithms.pElements[i] == WDI_CIPHER_ALGO_CCMP;
                mcNone = mcNone || cp->MulticastCipherAlgorithms.pElements[i] == WDI_CIPHER_ALGO_NONE;
            }
            InterlockedExchange(&w->ConnBtm, cp->ConnectionSettings.BSSTransitionSupported ? 1 : 0);
            c->MfpHost = cp->ConnectionSettings.MFPEnabled ? TRUE : FALSE;             /* 0.1.70.3 */
            InterlockedExchange(&w->MfpHost, c->MfpHost ? 1 : 0);
            {
                /* 0.1.70.2: the request as masks, before it is classified */
                uint32_t am = 0, um = 0, mm = 0, v;
                for (i = 0; i < cp->AuthenticationAlgorithms.ElementCount; i++) {
                    v = (uint32_t)cp->AuthenticationAlgorithms.pElements[i];
                    am |= bcm_auth_mask(&v, 1);
                }
                for (i = 0; i < cp->UnicastCipherAlgorithms.ElementCount; i++) {
                    v = (uint32_t)cp->UnicastCipherAlgorithms.pElements[i];
                    um |= bcm_cipher_mask16(&v, 1);
                }
                for (i = 0; i < cp->MulticastCipherAlgorithms.ElementCount; i++) {
                    v = (uint32_t)cp->MulticastCipherAlgorithms.pElements[i];
                    mm |= bcm_cipher_mask16(&v, 1);
                }
                InterlockedExchange(&w->ConnAuthMask, (LONG)am);
                InterlockedExchange(&w->ConnCipherMask, (LONG)(um | mm << 16));
            }
            /* 0.1.64.0: ADD A NEW AKM / CIPHER ONLY IN bcm_conn_class (common/bcm_join.c, with its
             * test row).  Rule: an unknown AKM is refused here at the connect, never authorized
             * early - an RSN connection classified as open would get SET_SCB_AUTHORIZE at the
             * association, before its EAP / 4-way (WlanScbRun, bcm_scb_assoc_event). */
            c->ConnClass = bcm_conn_class(psk, open, uc, ucNone, mc, mcNone);
            InterlockedExchange(&w->ConnClassLast, (LONG)c->ConnClass);              /* 0.1.70.2 */
            c->Psk = c->ConnClass == BCM_CONN_PSK ? TRUE : FALSE;
            c->Supported = c->ConnClass != BCM_CONN_REFUSED ? TRUE : FALSE;
            if (cp->SSIDList.ElementCount >= 1 && cp->SSIDList.pElements[0].ElementCount <= 32) {
                c->SsidLen = cp->SSIDList.pElements[0].ElementCount;
                RtlCopyMemory(c->Ssid, cp->SSIDList.pElements[0].pElements, c->SsidLen);
            }
            if (!c->SsidLen)
                c->Supported = FALSE;
        }
        w->ConnBssOffered = params.PreferredBSSEntryList.ElementCount;      /* 0.1.65.0 (D9) */
        for (i = 0; i < params.PreferredBSSEntryList.ElementCount && c->NBss < WLAN_CONNECT_BSS_MAX; i++) {
            const WDI_CONNECT_BSS_ENTRY_CONTAINER *e = &params.PreferredBSSEntryList.pElements[i];
            WLAN_CONNECT_BSS *b = &c->Bss[c->NBss++];
            const WDI_BYTE_BLOB *f = e->Optional.ProbeResponseFrame_IsPresent ? &e->ProbeResponseFrame
                                   : e->Optional.BeaconFrame_IsPresent ? &e->BeaconFrame : NULL;
            RtlCopyMemory(b->Bssid, e->BSSID.Address, 6);
            b->Channel = e->ChannelInfo.ChannelNumber;
            b->Band = e->ChannelInfo.BandId;
            b->Rssi = e->SignalInfo.RSSI;
            if (f && f->ElementCount <= WLAN_FRAME_MAX) {
                b->FrameLen = f->ElementCount;
                RtlCopyMemory(b->Frame, f->pElements, b->FrameLen);
            }
        }
        c->HostCount = params.PreferredBSSEntryList.ElementCount;
        {
            /* 0.1.65.0 (WIFI-DONE-PLAN D9): can this environment roam?  Counts only - distinct
             * BSSIDs and per band among the kept entries; no address is recorded */
            UCHAR macs[WLAN_CONNECT_BSS_MAX * 6];
            ULONG n2 = 0, n5 = 0;
            for (i = 0; i < c->NBss; i++) {
                RtlCopyMemory(macs + 6u * i, c->Bss[i].Bssid, 6);
                n2 += c->Bss[i].Band == WDI_BAND_ID_2400 ? 1u : 0u;
                n5 += c->Bss[i].Band == WDI_BAND_ID_5000 ? 1u : 0u;
            }
            w->ConnBssDistinct = bcm_bss_distinct(macs, c->NBss);
            w->ConnBss2G = n2;
            w->ConnBss5G = n5;
            RtlSecureZeroMemory(macs, sizeof(macs));
        }
        WlanConnectOrder(w, c);                       /* 0.1.20.0: brcmfmac join preference */
        CleanupParsedWdiTaskConnectToIhv(&params);
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS); /* "task started" */
        if (!WlanQueueWorkData(Device, WLAN_WORK_CONNECT, 0, &req, c, NULL)) {
            RtlSecureZeroMemory(c, sizeof(*c));
            ExFreePool(c);
            WlanIndicateHeader(Device, WDI_INDICATION_CONNECT_COMPLETE, &req, NDIS_STATUS_RESOURCES);
        }
        return;
    }
    case WDI_SET_ADD_CIPHER_KEYS:
    case WDI_SET_DELETE_CIPHER_KEYS: {
        /* W5: key bytes go from the parsed TLV straight into a non-paged WLAN_KEYS that the
         * worker turns into wsec_key and zeroes; nothing else stores or logs them */
        PWLAN_KEYS k = (PWLAN_KEYS)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_KEYS), 'ykWB');
        UINT32 i;
        if (!k) {
            WlanCompleteM3(Request, NDIS_STATUS_RESOURCES);
            return;
        }
        if (id == WDI_SET_ADD_CIPHER_KEYS) {
            WDI_SET_ADD_CIPHER_KEYS_PARAMETERS params;
            if (ParseWdiSetAddCipherKeysToIhv(inLen - sizeof(WDI_MESSAGE_HEADER), (UINT8 const *)(hdr + 1), &ctx,
                                              &params) != NDIS_STATUS_SUCCESS) {
                ExFreePool(k);
                WlanCompleteM3(Request, NDIS_STATUS_INVALID_PARAMETER);
                return;
            }
            for (i = 0; i < params.SetCipherKey.ElementCount; i++) {
                WDI_SET_ADD_CIPHER_KEYS_CONTAINER *e = &params.SetCipherKey.pElements[i];
                WLAN_KEY *d;
                int ccmp = e->CipherKeyTypeInfo.CipherAlgorithm == WDI_CIPHER_ALGO_CCMP && e->Optional.CCMPKey_IsPresent;
                /* 0.1.70.3: the IGTK (BIP-CMAC-128) for PMF */
                int igtk = e->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_IGTK;
                int bip = igtk && e->CipherKeyTypeInfo.CipherAlgorithm == WDI_CIPHER_ALGO_BIP && e->Optional.BIPKey_IsPresent;
                const WDI_PRIVATE_BYTE_BLOB *kblob = igtk ? &e->BIPKey : &e->CCMPKey;
                if (k->N >= WLAN_KEYS_MAX) {
                    k->Refused++;
                    break;
                }
                d = &k->K[k->N];
                if (bcm_key_plan(igtk ? bip : ccmp, (uint32_t)e->CipherKeyTypeInfo.KeyType,
                                 e->Optional.PeerMacAddress_IsPresent ? 1 : 0,
                                 e->Optional.CipherKeyID_IsPresent ? e->CipherKeyID.CipherKeyID : 0,
                                 (igtk ? bip : ccmp) ? kblob->ElementCount : 0, &d->Index, &d->Flags) != 0) {
                    k->Refused++;
                    InterlockedIncrement(&w->KeysRefused);
                    if (igtk || e->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_BIGTK)
                        InterlockedIncrement(&w->KeysIgtkRefused);
                    continue;
                }
                RtlCopyMemory(d->Key, kblob->pElements, 16);
                InterlockedExchange(e->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY ? &w->KeyFlagsPw : &w->KeyFlagsGrp,
                                    (LONG)d->Flags);                  /* 0.1.22.0: flags as sent */
                if (e->Optional.PeerMacAddress_IsPresent && e->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY) {
                    d->HasPeer = TRUE;
                    RtlCopyMemory(d->Peer, e->PeerMacAddress.Address, 6);
                }
                if (e->Optional.ReceiveSequenceCount_IsPresent) {
                    bcm_rsc_split(e->ReceiveSequenceCount.ReceiveSequenceCount, 6, &d->RxivHi, &d->RxivLo);
                    d->RxivSet = TRUE;
                }
                k->N++;
            }
            /* hygiene (c): the parser's copy of every key blob is zeroed by us before the
             * generated cleanup releases it (the parsed elements are writable driver memory) */
            for (i = 0; i < params.SetCipherKey.ElementCount; i++) {
                WDI_SET_ADD_CIPHER_KEYS_CONTAINER *z = &params.SetCipherKey.pElements[i];
                if (z->Optional.CCMPKey_IsPresent && z->CCMPKey.pElements)
                    RtlSecureZeroMemory(z->CCMPKey.pElements, z->CCMPKey.ElementCount);
                if (z->Optional.GCMPKey_IsPresent && z->GCMPKey.pElements)
                    RtlSecureZeroMemory(z->GCMPKey.pElements, z->GCMPKey.ElementCount);
                if (z->Optional.GCMP_256Key_IsPresent && z->GCMP_256Key.pElements)
                    RtlSecureZeroMemory(z->GCMP_256Key.pElements, z->GCMP_256Key.ElementCount);
                if (z->Optional.BIPKey_IsPresent && z->BIPKey.pElements)
                    RtlSecureZeroMemory(z->BIPKey.pElements, z->BIPKey.ElementCount);
                if (z->Optional.BIP_GMAC_256Key_IsPresent && z->BIP_GMAC_256Key.pElements)
                    RtlSecureZeroMemory(z->BIP_GMAC_256Key.pElements, z->BIP_GMAC_256Key.ElementCount);
                if (z->Optional.WEPKey_IsPresent && z->WEPKey.pElements)
                    RtlSecureZeroMemory(z->WEPKey.pElements, z->WEPKey.ElementCount);
                if (z->Optional.IHVKey_IsPresent && z->IHVKey.pElements)
                    RtlSecureZeroMemory(z->IHVKey.pElements, z->IHVKey.ElementCount);
            }
            CleanupParsedWdiSetAddCipherKeysToIhv(&params);
        } else {
            WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS params;
            if (ParseWdiSetDeleteCipherKeysToIhv(inLen - sizeof(WDI_MESSAGE_HEADER), (UINT8 const *)(hdr + 1), &ctx,
                                                 &params) != NDIS_STATUS_SUCCESS) {
                ExFreePool(k);
                WlanCompleteM3(Request, NDIS_STATUS_INVALID_PARAMETER);
                return;
            }
            for (i = 0; i < params.CipherKeyInfo.ElementCount && k->N < WLAN_KEYS_MAX; i++) {
                WDI_SET_DELETE_CIPHER_KEYS_CONTAINER *e = &params.CipherKeyInfo.pElements[i];
                WLAN_KEY *d = &k->K[k->N++];
                d->Delete = TRUE;
                if (e->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY && e->Optional.PeerMacAddress_IsPresent) {
                    d->Index = 0;
                    d->Flags = BCM_KEY_PRIMARY;
                    d->HasPeer = TRUE;
                    RtlCopyMemory(d->Peer, e->PeerMacAddress.Address, 6);
                } else {
                    d->Index = e->Optional.CipherKeyID_IsPresent ? e->CipherKeyID.CipherKeyID : 0;
                }
            }
            CleanupParsedWdiSetDeleteCipherKeysToIhv(&params);
        }
        if (!WlanQueueWorkData(Device, WLAN_WORK_KEYS, 0, hdr, k, Request)) {
            RtlSecureZeroMemory(k, sizeof(*k));
            ExFreePool(k);
            WlanCompleteM3(Request, NDIS_STATUS_RESOURCES);
        }
        return;                                       /* the worker completes the set */
    }
    case WDI_TASK_DISCONNECT: {
        WDI_MESSAGE_HEADER req = *hdr;
        WDI_TASK_DISCONNECT_PARAMETERS params;
        ULONG reason = 3u;                             /* deauth: leaving */
        if (ParseWdiTaskDisconnectToIhv(inLen - sizeof(WDI_MESSAGE_HEADER), (UINT8 const *)(hdr + 1), &ctx,
                                        &params) == NDIS_STATUS_SUCCESS) {
            if (params.DisconnectParameters.Disassociation80211Reason)
                reason = params.DisconnectParameters.Disassociation80211Reason;
            CleanupParsedWdiTaskDisconnectToIhv(&params);
        }
        InterlockedIncrement(&w->DisconnectTasks);
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WlanQueueWork(Device, WLAN_WORK_DISCONNECT, reason, &req);
        return;
    }
    case WDI_SET_PRIVACY_EXEMPTION_LIST:
    case WDI_SET_DEFAULT_KEY_ID:
    case WDI_SET_CONNECTION_QUALITY:
        /* accepted: EAPOL is never encrypted before keys exist (the firmware's wsec), the
         * group key index comes with SET_ADD_CIPHER_KEYS, no connection-quality policy */
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        WdfWorkItemEnqueue(w->Work);
        return;
    default:
        /* not in W2: counted per ID (receipt WlanCmdIds) and refused */
        InterlockedIncrement(&w->Unsupported);
        WlanCompleteM3(Request, NDIS_STATUS_NOT_SUPPORTED);
        WdfWorkItemEnqueue(w->Work);
        return;
    }
}

/* ------------------------------------------------------- adapter and queues -- */

/* W4 4b (W4_DATAPATH.md 3).  Windows frames on the data path are native 802.11 + LLC/SNAP
 * (NetPacketLayer2TypeIeee80211 in the WDK packet layout; classification counters confirm on
 * the first data boot); the firmware's are 802.3 (bcm_frame converts).  TX is always copied
 * into a bounce slot inside the DMA window (BcmTxSlotAlloc): OS packet memory may lie outside
 * it.  TX is dropped, never posted, until W5 sets Associated - no transmission is reachable
 * in W4.  Packets return to NetAdapter in ring order (Done flags per packet index). */

static VOID WlanReturnAll(_In_ PWLAN_QUEUE Q, _In_ BOOLEAN Ignore)
{
    NET_RING *pr = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(Q->Rings);
    UINT32 i;
    if (Ignore)
        for (i = pr->BeginIndex; i != pr->EndIndex; i = NetRingIncrementIndex(pr, i))
            NetRingGetPacketAtIndex(pr, i)->Ignore = 1;
    pr->BeginIndex = pr->NextIndex = pr->EndIndex;
    fr->BeginIndex = fr->NextIndex = fr->EndIndex;
}

/* DISPATCH (bus DPC): one TX_STATUS; PktCtx = gen << 16 | (packet index + 1) */
static VOID WlanTxStatusHook(_In_opt_ PVOID HookCtx, _In_opt_ PVOID PktCtx, _In_ USHORT FlowId, _In_ USHORT Status)
{
    WDFDEVICE device = (WDFDEVICE)HookCtx;
    PWLAN_CONTEXT w;
    PWLAN_QUEUE q;
    ULONG v = (ULONG)(ULONG_PTR)PktCtx, idx;
    UNREFERENCED_PARAMETER(FlowId);
    UNREFERENCED_PARAMETER(Status);
    if (!device)
        return;
    w = WlanGetContext(device);
    if (!w->TxQueue)
        return;
    q = WlanQueueGetContext(w->TxQueue);
    idx = (v & 0xffffu) - 1u;
    if ((LONG)(v >> 16) != (q->Gen & 0x7fff) || !q->Done ||
        idx >= NetRingCollectionGetPacketRing(q->Rings)->NumberOfElements)
        return;                                      /* stale: the queue was cancelled */
    q->Done[idx] = 1;
    InterlockedIncrement(&w->TxCompleted);
    if (InterlockedCompareExchange(&q->Notify, 0, 1) == 1)
        NetTxQueueNotifyMoreCompletedPacketsAvailable(w->TxQueue);
}

/* DISPATCH (bus DPC): one received 802.3 frame at Va inside pool buffer Buf (>= 64 bytes of
 * headroom before it): rewritten in place to 802.11 FromDS + SNAP and queued for the RX ring */
static BOOLEAN WlanRxHook(_In_opt_ PVOID HookCtx, _In_ ULONG Buf, _In_reads_bytes_(Len) PUCHAR Va,
                          _In_ ULONG Len, _In_ USHORT Flags, _In_ UCHAR IfIdx)
{
    WDFDEVICE device = (WDFDEVICE)HookCtx;
    PWLAN_CONTEXT w;
    PBCM_BUS bus;
    PUCHAR base;
    size_t off, len;
    KIRQL irql;
    BOOLEAN queued = FALSE, notify = FALSE;
    uint32_t gate;
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(IfIdx);
    if (!device)
        return FALSE;
    w = WlanGetContext(device);
    bus = BcmBusGetContext(device);
    InterlockedIncrement(&w->RxSeen);
    gate = bcm_rx_gate(InterlockedCompareExchange(&w->Associated, 0, 0) != 0,
                       InterlockedCompareExchange(&w->RxEarly, 0, 0) != 0, w->RxPendCount, WLAN_RX_HOLD_MAX);
    if (gate == BCM_RX_DROP || !w->RxQueue) {
        InterlockedIncrement(&w->RxNotAssoc);
        return FALSE;
    }
    if (Len >= 14 && Va[12] == 0x88 && Va[13] == 0x8e)
        InterlockedIncrement(&w->RxEapol);           /* a count only: no EAPOL byte is kept */
    base = BcmRxBufVa(bus, Buf);
    if (!base || Va < base) {
        InterlockedIncrement(&w->RxConvErr);
        return FALSE;
    }
    if (w->RxFormat == 1) {
        off = (size_t)(Va - base);                   /* fallback: the firmware's Ethernet frame */
        len = Len;
    } else if (bcm_frame_rx_rewrite(base, BCM_RX_BUF_LEN, (size_t)(Va - base), Len, w->Bssid, &off, &len) != 0) {
        InterlockedIncrement(&w->RxConvErr);
        return FALSE;
    }
    KeAcquireSpinLock(&w->RxPendLock, &irql);
    if (w->RxPendCount < BCM_RX_POOL) {
        ULONG i = (w->RxPendHead + w->RxPendCount) % BCM_RX_POOL;
        w->RxPend[i].Buf = (USHORT)Buf;
        w->RxPend[i].Off = (USHORT)off;
        w->RxPend[i].Len = (USHORT)len;
        w->RxPendCount++;
        queued = TRUE;
    }
    KeReleaseSpinLock(&w->RxPendLock, irql);
    if (!queued) {
        InterlockedIncrement(&w->RxPendFull);
        return FALSE;
    }
    if (gate == BCM_RX_HOLD) {
        InterlockedIncrement(&w->RxHeld);            /* indicated after the association result */
        return TRUE;
    }
    notify = InterlockedCompareExchange(&WlanQueueGetContext(w->RxQueue)->Notify, 0, 1) == 1;
    if (notify)
        NetRxQueueNotifyMoreReceivedPacketsAvailable(w->RxQueue);
    return TRUE;                                     /* kept until EvtReturnRxBuffer */
}

VOID WlanEvtReturnRxBuffer(_In_ NETADAPTER Adapter, _In_ NET_FRAGMENT_RETURN_CONTEXT_HANDLE RxReturnContext)
{
    ULONG buf = (ULONG)(ULONG_PTR)RxReturnContext;
    UNREFERENCED_PARAMETER(Adapter);
    if (!g_WlanDevice || !buf)
        return;
    InterlockedIncrement(&WlanGetContext(g_WlanDevice)->RxReturned);
    BcmDataReturnRx(BcmBusGetContext(g_WlanDevice), buf - 1u);
}

static VOID WlanRxAdvance(_In_ PWLAN_QUEUE Q)
{
    PWLAN_CONTEXT w = WlanGetContext(Q->Device);
    PBCM_BUS bus = BcmBusGetContext(Q->Device);
    NET_RING *pr = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(Q->Rings);
    KIRQL irql;
    /* 0.1.12.0: nothing is indicated before the association result (held frames wait) */
    if (!bcm_rx_may_indicate(InterlockedCompareExchange(&w->Associated, 0, 0) != 0))
        return;
    KeAcquireSpinLock(&w->RxPendLock, &irql);
    while (w->RxPendCount && pr->BeginIndex != pr->EndIndex && fr->BeginIndex != fr->EndIndex) {
        ULONG i = w->RxPendHead;
        UINT32 fi = fr->BeginIndex;
        NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
        frag->Capacity = w->RxPend[i].Len;
        frag->ValidLength = w->RxPend[i].Len;
        frag->Offset = 0;
        NetExtensionGetFragmentVirtualAddress(&Q->VaExt, fi)->VirtualAddress =
            BcmRxBufVa(bus, w->RxPend[i].Buf) + w->RxPend[i].Off;
        NetExtensionGetFragmentReturnContext(&Q->RcExt, fi)->Handle =
            (NET_FRAGMENT_RETURN_CONTEXT_HANDLE)(ULONG_PTR)(w->RxPend[i].Buf + 1u);
        RtlZeroMemory(&pkt->Layout, sizeof(pkt->Layout));
        pkt->Layout.Layer2Type = (UINT8)(w->RxFormat == 1 ? NetPacketLayer2TypeEthernet : NetPacketLayer2TypeIeee80211);
        pkt->FragmentIndex = fi;
        pkt->FragmentCount = 1;
        pkt->Ignore = 0;
        fr->BeginIndex = NetRingIncrementIndex(fr, fi);
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
        w->RxPendHead = (w->RxPendHead + 1u) % BCM_RX_POOL;
        w->RxPendCount--;
        InterlockedIncrement(&w->RxIndicated);
    }
    KeReleaseSpinLock(&w->RxPendLock, irql);
}

/* ask the worker to create the flowring for this FIFO (FLOW_RING_CREATE waits: PASSIVE) */
static VOID WlanWantFlow(_In_ PWLAN_QUEUE Q, _In_ UCHAR Fifo, _In_reads_(6) const UCHAR *Da)
{
    PWLAN_CONTEXT w = WlanGetContext(Q->Device);
    LONG bit = 1L << (Fifo & 3u);
    if (InterlockedOr(&w->FlowWanted, bit) & bit)
        return;
    RtlCopyMemory(w->FlowDa[Fifo & 3u], Da, 6);
    WlanQueueWork(Q->Device, WLAN_WORK_FLOW, 0, NULL);
}

static VOID WlanTxAdvance(_In_ PWLAN_QUEUE Q)
{
    PWLAN_CONTEXT w = WlanGetContext(Q->Device);
    PBCM_BUS bus = BcmBusGetContext(Q->Device);
    NET_RING *pr = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(Q->Rings);
    LONG gen = Q->Gen & 0x7fff;
    while (pr->NextIndex != pr->EndIndex) {
        UINT32 idx = pr->NextIndex;
        NET_PACKET *pkt;
        bcm_tx_frame t = {};
        PUCHAR bounce;
        ULONG slot, total = 0, k;
        BOOLEAN open, tooBig = FALSE;
        USHORT flow;
        int rc, cls;
        NTSTATUS st;
        UINT8 exAction = 0xff;
        if (InterlockedCompareExchange(&w->TxHold, 0, 0)) {
            /* 0.1.32.0 TxHoldScan: nothing posted, no bell; the packets stay in the ring in
             * order and Advance resumes when the scan task releases the hold */
            LONG held = (LONG)((pr->EndIndex - idx) & pr->ElementIndexMask);
            LONG mx;
            InterlockedIncrement(&w->TxHoldDeferrals);
            InterlockedExchange(&w->TxHeldNow, held);
            while ((mx = InterlockedCompareExchange(&w->TxHeldMax, 0, 0)) < held &&
                   InterlockedCompareExchange(&w->TxHeldMax, held, mx) != mx)
                ;
            break;
        }
        pkt = NetRingGetPacketAtIndex(pr, idx);
        InterlockedIncrement(&w->TxSeen);
        if (pkt->Ignore) {
            InterlockedIncrement(&w->TxIgnored);
            Q->Done[idx] = 1;
            pr->NextIndex = NetRingIncrementIndex(pr, idx);
            continue;
        }
        if (Q->ExemptExt.Enabled) {
            UINT8 ex = WifiExtensionGetExemptionAction(&Q->ExemptExt, idx)->ExemptionAction;
            exAction = ex;
            if (ex < 3)
                InterlockedIncrement(&w->TxExempt[ex]);  /* recorded; the firmware's wsec decides */
        }
        if (!InterlockedCompareExchange(&w->Associated, 0, 0) || !BcmBusCountryApplied(bus)) {
            /* the country gate (W3) and W5: nothing is posted before an association exists,
             * and never without an applied country (BcmTxPost refuses it as well) */
            InterlockedIncrement(&w->TxNotAssoc);
            Q->Done[idx] = 1;
            pr->NextIndex = NetRingIncrementIndex(pr, idx);
            continue;
        }
        bounce = BcmTxSlotAlloc(bus, &slot);
        if (!bounce) {
            InterlockedIncrement(&w->TxBusy);
            break;                                   /* backpressure: retried at TX_STATUS */
        }
        for (k = 0; k < pkt->FragmentCount; k++) {
            UINT32 fi = NetRingAdvanceIndex(fr, pkt->FragmentIndex, k);
            NET_FRAGMENT const *frag = NetRingGetFragmentAtIndex(fr, fi);
            PUCHAR va = (PUCHAR)NetExtensionGetFragmentVirtualAddress(&Q->VaExt, fi)->VirtualAddress + frag->Offset;
            ULONG len = (ULONG)frag->ValidLength;
            if (len > BCM_RX_BUF_LEN - total) {
                tooBig = TRUE;
                break;
            }
            RtlCopyMemory(bounce + total, va, len);
            total += len;
        }
        cls = tooBig ? BCM_FC_UNKNOWN : bcm_frame_classify(bounce, total);
        InterlockedIncrement(&w->TxClass[cls & 3]);
        if (!tooBig && bcm_frame_has_snap(bounce, total))
            InterlockedIncrement(&w->TxSnap);
        /* Parameters WlanTxFormat (fallback, default 0 = the W4 assumption) */
        if (tooBig)
            rc = BCM_FRAME_ETOOBIG;
        else if (w->TxFormat == 2 || (w->TxFormat == 1 && cls == BCM_FC_ETHERNET))
            rc = bcm_frame_tx_from_eth(bounce, total, &t);
        else
            rc = bcm_frame_tx_from_80211(bounce, total, &t);
        if (rc != 0) {
            InterlockedIncrement(&w->TxConvErr[(-rc) < 6 ? -rc : 0]);
            if (tooBig)
                InterlockedIncrement(&w->TxTooBig);
            BcmTxSlotFree(bus, slot);
            Q->Done[idx] = 1;
            pr->NextIndex = NetRingIncrementIndex(pr, idx);
            continue;
        }
        flow = BcmFlowFind(bus, t.prio, 0, &open);
        if (flow == BCM_FLOW_INVALID || !open) {
            if (flow == BCM_FLOW_INVALID)
                WlanWantFlow(Q, bcm_prio2fifo[t.prio & 7u], t.eth);
            InterlockedIncrement(&w->TxNoFlow);
            BcmTxSlotFree(bus, slot);
            break;                                   /* waits for the flowring (worker notifies) */
        }
        st = BcmTxPost(bus, flow, t.eth, slot, t.payload_off, (USHORT)t.payload_len, t.prio,
                       (PVOID)(ULONG_PTR)(((ULONG)gen << 16) | (idx + 1u)));
        if (st == STATUS_DEVICE_BUSY) {
            BcmTxSlotFree(bus, slot);
            InterlockedIncrement(&w->TxBusy);
            break;
        }
        if (!NT_SUCCESS(st)) {
            BcmTxSlotFree(bus, slot);
            Q->Done[idx] = 1;
        } else {
            InterlockedIncrement(&w->TxPosted);
            /* 0.1.17.0: Windows' exemption action of every EAPOL frame, in handshake order */
            if (t.eth[12] == 0x88 && t.eth[13] == 0x8e)
                BcmBusTrace(bus, BCM_KT_TX_EXEMPT, bcm_eapol_key_class(bounce + t.payload_off, t.payload_len), exAction);
        }
        pr->NextIndex = NetRingIncrementIndex(pr, idx);
    }
    /* in-order return of completed packets */
    while (pr->BeginIndex != pr->NextIndex && Q->Done[pr->BeginIndex]) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
        Q->Done[pr->BeginIndex] = 0;
        if (pkt->FragmentCount)
            fr->BeginIndex = NetRingAdvanceIndex(fr, pkt->FragmentIndex, pkt->FragmentCount);
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
    }
}

VOID WlanEvtQueueAdvance(_In_ NETPACKETQUEUE Queue)
{
    PWLAN_QUEUE q = WlanQueueGetContext(Queue);
    if (q->Rx)
        WlanRxAdvance(q);
    else
        WlanTxAdvance(q);
}

VOID WlanEvtQueueSetNotificationEnabled(_In_ NETPACKETQUEUE Queue, _In_ BOOLEAN Enabled)
{
    PWLAN_QUEUE q = WlanQueueGetContext(Queue);
    InterlockedExchange(&q->Notify, Enabled ? 1 : 0);
    if (Enabled && q->Rx && WlanGetContext(q->Device)->RxPendCount &&
        InterlockedCompareExchange(&q->Notify, 0, 1) == 1)
        NetRxQueueNotifyMoreReceivedPacketsAvailable(Queue);
}

VOID WlanEvtQueueCancel(_In_ NETPACKETQUEUE Queue)
{
    PWLAN_QUEUE q = WlanQueueGetContext(Queue);
    PWLAN_CONTEXT w = WlanGetContext(q->Device);
    if (q->Rx) {
        KIRQL irql;
        KeAcquireSpinLock(&w->RxPendLock, &irql);
        while (w->RxPendCount) {
            BcmDataReturnRx(BcmBusGetContext(q->Device), w->RxPend[w->RxPendHead].Buf);
            w->RxPendHead = (w->RxPendHead + 1u) % BCM_RX_POOL;
            w->RxPendCount--;
        }
        KeReleaseSpinLock(&w->RxPendLock, irql);
    } else {
        NET_RING *pr = NetRingCollectionGetPacketRing(q->Rings);
        InterlockedIncrement(&q->Gen);               /* later TX_STATUS for these is stale */
        if (q->Done)
            RtlZeroMemory((PVOID)q->Done, pr->NumberOfElements);
    }
    WlanReturnAll(q, q->Rx);
}

static VOID WlanEvtQueueDestroy(_In_ WDFOBJECT Object)
{
    PWLAN_QUEUE q = WlanQueueGetContext((NETPACKETQUEUE)Object);
    if (q->Device) {
        PWLAN_CONTEXT w = WlanGetContext(q->Device);
        if (q->Rx && w->RxQueue == q->Queue)
            w->RxQueue = NULL;
        if (!q->Rx && w->TxQueue == q->Queue)
            w->TxQueue = NULL;
    }
    if (q->Done) {
        ExFreePoolWithTag((PVOID)q->Done, 'qWcB');
        q->Done = NULL;
    }
}

static NTSTATUS WlanCreateQueue(_In_ NETADAPTER Adapter, _In_ BOOLEAN Rx, _Inout_ PVOID Init)
{
    WDF_OBJECT_ATTRIBUTES attr;
    NET_PACKET_QUEUE_CONFIG cfg;
    NET_EXTENSION_QUERY qy;
    NETPACKETQUEUE queue;
    PWLAN_QUEUE q;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Adapter);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, WLAN_QUEUE);
    attr.EvtDestroyCallback = WlanEvtQueueDestroy;
    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, WlanEvtQueueAdvance, WlanEvtQueueSetNotificationEnabled, WlanEvtQueueCancel);
    status = Rx ? NetRxQueueCreate((NETRXQUEUE_INIT *)Init, &attr, &cfg, &queue)
                : NetTxQueueCreate((NETTXQUEUE_INIT *)Init, &attr, &cfg, &queue);
    if (!NT_SUCCESS(status))
        return status;
    q = WlanQueueGetContext(queue);
    q->Rx = Rx;
    q->Queue = queue;
    q->Device = g_WlanDevice;
    q->Rings = Rx ? NetRxQueueGetRingCollection(queue) : NetTxQueueGetRingCollection(queue);
    NET_EXTENSION_QUERY_INIT(&qy, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    if (Rx)
        NetRxQueueGetExtension(queue, &qy, &q->VaExt);
    else
        NetTxQueueGetExtension(queue, &qy, &q->VaExt);
    if (Rx) {
        NET_EXTENSION_QUERY_INIT(&qy, NET_FRAGMENT_EXTENSION_RETURN_CONTEXT_NAME,
                                 NET_FRAGMENT_EXTENSION_RETURN_CONTEXT_VERSION_1, NetExtensionTypeFragment);
        NetRxQueueGetExtension(queue, &qy, &q->RcExt);
        if (!q->VaExt.Enabled || !q->RcExt.Enabled)
            return STATUS_NOT_SUPPORTED;
        WlanGetContext(q->Device)->RxQueue = queue;
    } else {
        NET_EXTENSION_QUERY_INIT(&qy, NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME,
                                 NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_VERSION_1, NetExtensionTypePacket);
        NetTxQueueGetExtension(queue, &qy, &q->ExemptExt);
        if (!q->VaExt.Enabled)
            return STATUS_NOT_SUPPORTED;
        q->Done = (volatile UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                    NetRingCollectionGetPacketRing(q->Rings)->NumberOfElements, 'qWcB');
        if (!q->Done)
            return STATUS_INSUFFICIENT_RESOURCES;
        WlanGetContext(q->Device)->TxQueue = queue;
    }
    BcmWriteReceipt(q->Device, Rx ? L"WlanRxQueueCreated" : L"WlanTxQueueCreated", 1);
    BcmWriteReceipt(q->Device, Rx ? L"WlanRxRingElements" : L"WlanTxRingElements",
                    NetRingCollectionGetPacketRing(q->Rings)->NumberOfElements);
    if (!Rx)
        BcmWriteReceipt(q->Device, L"WlanTxExemptExt", q->ExemptExt.Enabled ? 1u : 0u);
    return STATUS_SUCCESS;
}

NTSTATUS WlanEvtCreateTxQueue(_In_ NETADAPTER Adapter, _Inout_ NETTXQUEUE_INIT *TxQueueInit)
{
    return WlanCreateQueue(Adapter, FALSE, TxQueueInit);
}

NTSTATUS WlanEvtCreateRxQueue(_In_ NETADAPTER Adapter, _Inout_ NETRXQUEUE_INIT *RxQueueInit)
{
    return WlanCreateQueue(Adapter, TRUE, RxQueueInit);
}

NTSTATUS WlanEvtCreateAdapter(_In_ WDFDEVICE Device, _Inout_ NETADAPTER_INIT *AdapterInit)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    NET_ADAPTER_DATAPATH_CALLBACKS dp;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES ll;
    NET_ADAPTER_TX_CAPABILITIES tx;
    NET_ADAPTER_RX_CAPABILITIES rx;
    NETADAPTER adapter;
    NTSTATUS status;

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dp, WlanEvtCreateTxQueue, WlanEvtCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dp);
    status = NetAdapterCreate(AdapterInit, WDF_NO_OBJECT_ATTRIBUTES, &adapter);
    BcmWriteReceipt(Device, L"WlanAdapterCreate", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;

    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&ll, 866700000ull, 866700000ull);
    NetAdapterSetLinkLayerCapabilities(adapter, &ll);
    NetAdapterSetLinkLayerMtuSize(adapter, 1500);
    if (bus->MacValid) {
        NET_ADAPTER_LINK_LAYER_ADDRESS addr;
        NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&addr, 6, bus->Mac);
        NetAdapterSetPermanentLinkLayerAddress(adapter, &addr);
        NetAdapterSetCurrentLinkLayerAddress(adapter, &addr);
        RtlSecureZeroMemory(&addr, sizeof(addr));
    }
    BcmWriteReceipt(Device, L"WlanMacPresent", bus->MacValid ? 1u : 0u);
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);             /* fragments by virtual address: copied */
    NET_ADAPTER_RX_CAPABILITIES_INIT_DRIVER_MANAGED(&rx, WlanEvtReturnRxBuffer, BCM_RX_BUF_LEN, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);

    status = WifiAdapterInitialize(adapter);
    BcmWriteReceipt(Device, L"WlanAdapterInit", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;
    WlanSetLink(adapter, FALSE, w);                          /* before NetAdapterStart */
    status = NetAdapterStart(adapter);
    BcmWriteReceipt(Device, L"WlanAdapterStart", (ULONG)status);
    if (NT_SUCCESS(status))
        w->Adapter = adapter;
    return status;
}

NTSTATUS WlanEvtCreateWifiDirectDevice(_In_ WDFDEVICE Device, _Inout_ WIFIDIRECT_DEVICE_INIT *Init)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Init);
    return STATUS_NOT_SUPPORTED; /* no Wi-Fi Direct */
}

/* ------------------------------------------------------------ PnP and power -- */
/* PASSIVE_LEVEL callbacks; kept non-paged (C++ names cannot be placed with alloc_text). */

NTSTATUS WlanEvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Translated)
{
    PBCM_BUS bus = BcmBusGetContext(Device);
    PWLAN_CONTEXT w = WlanGetContext(Device);
    NTSTATUS status;
    bus->ClientVersion = 0x10000u | WLAN_VERSION; /* receipt ProbeVersion: 0x1xxxx = miniport */
    InterlockedExchange(&w->LinkQGenStatus, -1);   /* 0.1.70.1: no LINK_STATE_CHANGE generated yet */
    bus->StageMaskFixed = WLAN_BUS_STAGES;
    status = BcmBusPrepareHardware(Device, Raw, Translated);
    if (!NT_SUCCESS(status))
        return status;
    if (!w->CapsSet) {
        status = WlanSetCapabilities(Device);
        w->CapsSet = NT_SUCCESS(status);
    }
    if (NT_SUCCESS(status)) {
        BcmWriteReceipt(Device, L"SaeTestBuild", 1);     /* U-FW TEST package marker */
        WlanSaeCdoCreate(Device);
    }
    return status;
}

/* 0.1.25.0, PASSIVE: the bus's live receipts and stall detector, then every counter, once
 * per second, so the bench's per-second view is the driver's; re-armed until release */
VOID WlanEvtLiveTimer(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PWLAN_CONTEXT w = WlanGetContext(device);
    if (InterlockedCompareExchange(&w->LiveStop, 0, 0)) {
        BcmBusMarker(BcmBusGetContext(device), BCM_MK_TICK_STOPPED);   /* 0.1.50.0 */
        return;
    }
    if ((InterlockedIncrement(&w->LiveTicks) & 7) == 1)
        BcmBusMarker(BcmBusGetContext(device), BCM_MK_TICK);           /* 0.1.50.0: first, then every 8th */
    {
        PBCM_BUS bus = BcmBusGetContext(device);
        /* 0.1.29.0 variant B (StallRecover 1): a new stall episode on the associated link
         * goes to the worker (flow delete waits: PASSIVE, serialised with the tasks) */
        if (BcmBusLiveTick(device, bus)) {
            w->VarStallRecover = WlanReadVar(device, L"StallRecover", 1);
            if ((w->VarRecreateAtScanEnd == 1 || w->ScbFallback) && InterlockedCompareExchange(&bus->ScanActive, 0, 0)) {
                /* 0.1.54.0 workaround: no mid-scan re-create; the scan end does it once */
                InterlockedIncrement(&w->StallRecoverSuppressedInScan);
            } else if (w->VarStallRecover == 1 &&
                       InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED) {
                WlanQueueWork(device, WLAN_WORK_RECOVER, 0, NULL);
            }
        }
        if (BcmBusFwDeadTake(bus))
            WlanQueueWork(device, WLAN_WORK_FWTRAP, 0, NULL);   /* 0.1.55.0: once per start */
        if (WlanReadVar(device, L"ScanSelfNow", 1) == 1) {
            /* 0.1.59.0: bench trigger (24H2 gates WlanScan behind location consent): consumed
             * here, one self-scan on the worker, serialised with Windows' own scans */
            BcmWriteReceipt(device, L"ScanSelfNow", 0);
            WlanQueueWork(device, WLAN_WORK_SCAN, WLAN_SCAN_SELF | 1u, NULL);
        }
        if (WlanReadVar(device, L"SaeProbeNow", 1) == 1) {
            /* Form 2 (WIFI-SAE-PROBE): GET-only host-auth iovar probe, codes only */
            BcmWriteReceipt(device, L"SaeProbeNow", 0);
            WlanQueueWork(device, WLAN_WORK_SAEGET, 0, NULL);
        }
        if (WlanReadVar(device, L"DropLinkNow", 1) == 1) {
            /* 0.1.65.0: bench trigger for an AP-side link loss (WIFI-DONE-PLAN D7): consumed here,
             * carried out on the worker; Windows must reconnect by itself */
            BcmWriteReceipt(device, L"DropLinkNow", 0);
            if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED)
                WlanQueueWork(device, WLAN_WORK_DROPLINK, 0, NULL);
        }
        {
            /* 0.1.68.0 (WIFI-RESET-CONTRACT R1, bench): device key FaultInjectIoctlTimeout N
             * (1..10) = the next N ioctls are treated as timed out; 3 in a row are a firmware
             * fault through the normal planner (FwTrapReportOnly / budget / RecoverStopReset).
             * 0.1.68.1: acts only with Parameters IoctlTimeoutFault 1 (else IoctlFaultDue only) */
            ULONG n = WlanReadVar(device, L"FaultInjectIoctlTimeout", 10);
            if (n) {
                BcmWriteReceipt(device, L"FaultInjectIoctlTimeout", 0);
                BcmBusInjectIoctlTimeouts(bus, n);
            }
        }
        {
            /* 0.1.54.0: time from the scan-end re-create to the first TX_STATUS after it */
            LONG at = InterlockedCompareExchange(&w->ScanEndRecreateAt, 0, 0);
            LONG last = InterlockedCompareExchange(&bus->LastTxStatusMs, 0, 0);
            if (at && last >= 0 && (ULONG)last >= (ULONG)at) {
                InterlockedExchange(&w->ScanEndRecreateMs, (LONG)((ULONG)last - (ULONG)at));
                InterlockedExchange(&w->ScanEndRecreateAt, 0);
            }
        }
        if (InterlockedCompareExchange(&w->RecoverProbeTicks, 0, 0) > 0 &&
            InterlockedDecrement(&w->RecoverProbeTicks) == 0) {
            KIRQL irql;
            USHORT f;
            w->RecoverProbe[4] = (ULONG)InterlockedCompareExchange(&bus->TxPosted, 0, 0);
            w->RecoverProbe[5] = (ULONG)InterlockedCompareExchange(&bus->TxStatus, 0, 0);
            KeAcquireSpinLock(&bus->FlowLock, &irql);
            for (f = 0; f < BCM_FLOW_SLOTS; f++) {
                if (bcm_flow_is_open(&bus->Flows, f)) {
                    w->RecoverProbe[6] = f;
                    w->RecoverProbe[7] = bus->FlowRing[f].w;  /* host w of the new ring */
                    break;
                }
            }
            KeReleaseSpinLock(&bus->FlowLock, irql);
        }
    }
    /* 0.1.70.2: idle seconds while associated (no data frame posted in that second) */
    if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED)
        InterlockedExchange(&w->IdleLastMin, (LONG)bcm_idle_tick(&w->Idle,
                            (uint32_t)InterlockedCompareExchange(&BcmBusGetContext(device)->TxPosted, 0, 0)));
    /* night (1): a link sample every 2 s while associated, one at a time on the worker */
    if (InterlockedCompareExchange(&w->ConnState, 0, 0) == WLAN_CONN_ASSOCIATED &&
        (InterlockedIncrement(&w->LinkQTicks) & 1) == 0 &&
        InterlockedCompareExchange(&w->LinkQPending, 1, 0) == 0)
        WlanQueueWork(device, WLAN_WORK_LINKQ, 0, NULL);
    WlanWriteCounters(device);
    if (!InterlockedCompareExchange(&w->LiveStop, 0, 0))
        (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(1000));
}

NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    BcmBusD0EntryPostInterruptsEnabled(Device); /* msgbuf up, ver, preinit + blobs */
    if (InterlockedCompareExchange(&BcmBusGetContext(Device)->RingsUp, 0, 0)) {
        WlanQueryFirmware(Device);
        /* SoftwareRadioState is reported on: the radio is up when the adapter is (R6 sequence) */
        (VOID)WlanRadioUp(Device);
        {
            /* W4 4b: data path hooks, then the RX pool (proven no-transmit in EXP2527) */
            PBCM_BUS bus = BcmBusGetContext(Device);
            NTSTATUS ds;
            bus->DataHookCtx = Device;
            bus->RxHook = WlanRxHook;
            bus->TxStatusHook = WlanTxStatusHook;
            ds = BcmDataStart(Device, bus);
            BcmWriteReceipt(Device, L"WlanDataStart", (ULONG)ds);
        }
    }
    WlanWriteCounters(Device);
    BcmBusMarker(BcmBusGetContext(Device), BCM_MK_D0ENTRY);             /* 0.1.50.0 */
    if (WlanGetContext(Device)->Live) {
        InterlockedExchange(&WlanGetContext(Device)->LiveTicks, 0);
        InterlockedExchange(&WlanGetContext(Device)->LiveStop, 0);
        (VOID)WdfTimerStart(WlanGetContext(Device)->Live, WDF_REL_TIMEOUT_IN_MS(1000));
    }
    return STATUS_SUCCESS;
}

/* 0.1.45.0 (EXP2613: BcmBusLiveTick read TCM after the function left D0 at an ordered guest
 * restart; the 1 s live timer was stopped only in ReleaseHardware, which a restart never
 * reaches).  The client's readers stop and are waited for here, in D0 with interrupts still
 * connected: live timer (wait), work item (flush), then the bus readers (ISR barrier, DPCs,
 * post locks, mailbox mask).  The chip is reset in WlanEvtD0Exit, after interrupts are off. */
static VOID WlanStopClientReaders(_In_ PWLAN_CONTEXT w)
{
    if (w->Live) {
        InterlockedExchange(&w->LiveStop, 1);
        (VOID)WdfTimerStop(w->Live, TRUE);   /* waits for a running tick */
    }
    if (w->Work)
        WdfWorkItemFlush(w->Work);           /* waits for a running task */
}

NTSTATUS WlanEvtD0ExitPreInterruptsDisabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    BcmBusMarker(bus, BCM_MK_PREDISABLE_IN);  /* 0.1.50.0: first action */
    BcmBusMarker(bus, (UCHAR)(0x40u | (TargetState & 0xfu)));   /* 0.1.50.0: target state (value not logged: count only) */
    WlanStopClientReaders(w);
    bus->StopD3Final = TargetState == WdfPowerDeviceD3Final ? 1u : 0u;   /* 0.1.48.0: for the stop plan */
    BcmBusStopReaders(Device, bus);
    BcmWriteReceipt(Device, L"WlanD0ExitTarget", (ULONG)TargetState);
    BcmBusMarker(bus, BCM_MK_PREDISABLE_OUT); /* 0.1.50.0: last action */
    return STATUS_SUCCESS;
}

NTSTATUS WlanEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PBCM_BUS bus = BcmBusGetContext(Device);
    BcmBusMarker(bus, BCM_MK_D0EXIT_IN);      /* 0.1.50.0: first action */
    /* The whole-chip watchdog reset (it also resets the Bluetooth function fn1) runs only for
     * D3Final.  EXP2639: an ordered system restart arrives as D3Final too, so the quiesce
     * order matters there (0.1.52.0: ARM halted first, the watchdog armed last, no read after).
     * WDF_POWER_DEVICE_STATE: D3 = 4, D3Final = 5; compared by name, never by number. */
    if (TargetState == WdfPowerDeviceD3Final)
        BcmBusQuiesceChip(Device, bus);      /* still D0, interrupts off */
    bus->DxDone = TRUE;
    WlanWriteCounters(Device);
    BcmBusFlushReceipts(Device);             /* 0.1.47.0: the stop record survives a restart */
    BcmBusMarker(bus, BCM_MK_D0EXIT_OUT);     /* 0.1.50.0: last action */
    return STATUS_SUCCESS;
}

NTSTATUS WlanEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Translated)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    PBCM_BUS bus = BcmBusGetContext(Device);
    KIRQL irql;
    WlanStopClientReaders(w);                /* no tick or task reads the bus below */
    WlanSaeCdoDelete(w);                     /* U-FW TEST: after the worker flush */
    bus->ScanHook = NULL;
    bus->ScanHookCtx = NULL;
    bus->EventHook = NULL;
    bus->EventHookCtx = NULL;
    InterlockedExchange(&w->ConnState, WLAN_CONN_IDLE);
    BcmDataStop(bus);
    bus->RxHook = NULL;
    bus->TxStatusHook = NULL;
    bus->DataHookCtx = NULL;
    InterlockedExchange(&w->Associated, 0);
    KeAcquireSpinLock(&w->Lock, &irql);
    while (!IsListEmpty(&w->BssQueue)) {
        PWLAN_BSS e = CONTAINING_RECORD(RemoveHeadList(&w->BssQueue), WLAN_BSS, Link);
        RtlSecureZeroMemory(e, FIELD_OFFSET(WLAN_BSS, Frame) + e->FrameLen);
        ExFreePool(e);
    }
    w->BssQueued = 0;
    KeReleaseSpinLock(&w->Lock, irql);
    WlanWriteCounters(Device);
    w->RadioOn = FALSE;
    w->Prepared = FALSE;
    return BcmBusReleaseHardware(Device, Translated);
}

NTSTATUS WlanEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WIFI_DEVICE_CONFIG cfg;
    WDFDEVICE device;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(Driver);

    status = NetDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(status))
        return status;
    status = WifiDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(status))
        return status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = WlanEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = WlanEvtReleaseHardware;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = WlanEvtD0EntryPostInterruptsEnabled;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = WlanEvtD0ExitPreInterruptsDisabled;   /* 0.1.45.0 */
    pnp.EvtDeviceD0Exit = WlanEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, BCM_BUS);
    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status))
        return status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, WLAN_CONTEXT);
    status = WdfObjectAllocateContext(device, &attr, NULL);
    if (!NT_SUCCESS(status))
        return status;
    BcmBusInitDevice(BcmBusGetContext(device));
    {
        PWLAN_CONTEXT w = WlanGetContext(device);
        WDF_WORKITEM_CONFIG wc;
        WDF_OBJECT_ATTRIBUTES wa;
        WDFKEY key = NULL;
        UNICODE_STRING name;
        ULONG v = BCM_BEACON_BODY;
        KeInitializeSpinLock(&w->Lock);
        KeInitializeSpinLock(&w->RxPendLock);
        KeInitializeEvent(&w->LinkEvent, NotificationEvent, FALSE);
        KeInitializeEvent(&w->SaeEvent, NotificationEvent, FALSE);   /* U-FW TEST */
        KeInitializeSpinLock(&w->SaeLock);
        g_WlanDevice = device;
        w->LocationPrivacy = -1;
        InitializeListHead(&w->Pending);
        InitializeListHead(&w->BssQueue);
        WDF_WORKITEM_CONFIG_INIT(&wc, WlanEvtWork);
        wc.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wa);
        wa.ParentObject = device;
        status = WdfWorkItemCreate(&wc, &wa, &w->Work);
        if (!NT_SUCCESS(status))
            return status;
        {
            /* 0.1.25.0: passive one-shot timer (a passive timer cannot be periodic) */
            WDF_TIMER_CONFIG tc;
            WDF_OBJECT_ATTRIBUTES ta;
            WDF_TIMER_CONFIG_INIT(&tc, WlanEvtLiveTimer);
            tc.AutomaticSerialization = FALSE;
            WDF_OBJECT_ATTRIBUTES_INIT(&ta);
            ta.ParentObject = device;
            ta.ExecutionLevel = WdfExecutionLevelPassive;
            status = WdfTimerCreate(&tc, &ta, &w->Live);
            if (!NT_SUCCESS(status))
                return status;
        }
        /* Parameters WlanBeaconHeader: the WDI beacon blob as the frame body (0, default), with
         * the 802.11 header (1) or the IEs only (2).  The docs only say "specifies the beacon
         * frame"; measured EXP2537/2538: form 1 -> Windows lists only "Hidden Network", form 0
         * -> named networks.  Anything else -> 0. */
        if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(device), KEY_READ,
                                                         WDF_NO_OBJECT_ATTRIBUTES, &key))) {
            ULONG tf = 0, rf = 0;
            RtlInitUnicodeString(&name, L"WlanBeaconHeader");
            if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
                v = BCM_BEACON_BODY;
            /* 0.1.12.0 fallback switches (default 0 = the W4 frame-format assumption):
             * WlanTxFormat 0 802.11+SNAP only, 1 auto by classification, 2 Ethernet only;
             * WlanRxFormat 0 802.11+SNAP rewrite (Layer2 802.11), 1 Ethernet as received */
            RtlInitUnicodeString(&name, L"WlanTxFormat");
            if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &tf)) || tf > 2)
                tf = 0;
            RtlInitUnicodeString(&name, L"WlanRxFormat");
            if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &rf)) || rf > 1)
                rf = 0;
            w->TxFormat = tf;
            w->RxFormat = rf;
            WdfRegistryClose(key);
        }
        w->BeaconHeader = v <= BCM_BEACON_IES ? v : BCM_BEACON_BODY;
        w->ConnBtm = 0xff;                        /* 0.1.19.0: no connect parsed yet */
        w->ConnClassLast = w->ConnBssMfp = 0xff;  /* 0.1.70.2: none yet */
        w->MfpPlan = w->MfpHost = 0xff;           /* 0.1.70.3: none yet */
        w->KeyFlagsPw = w->KeyFlagsGrp = 0xff;    /* 0.1.22.0: no key added yet */
        w->RxHoldOpenEv = 0xff;                   /* 0.1.23.0 */
        {
            ULONG k;
            for (k = 0; k < 4; k++) {
                w->FlowBind[k][0] = 0;                /* BCM_DA_NONE, no create */
                w->FlowBind[k][1] = 0x7fffffffu;      /* no LINK */
            }
            for (k = 0; k < 8; k++) {                 /* 0.1.33.0: nothing attempted yet */
                ULONG kinit = (k == 0 || k == 1 || k == 7) ? 0u : 0xffffffffu;
                w->KRoam[k] = w->KWnm[k] = w->KArpNd[k] = w->KFakeFrag[k] = w->KJoinPref[k] = w->KWsecGtk[k] = kinit;
            }
            w->JoinPrefFirstLen = 0xffffffffu;
            for (k = 0; k < 12; k++)                  /* 0.1.31.0: nothing read or written yet */
                w->VarFlPrioMap[k] = w->VarH2dIdx[k] = (k == 0 || k == 8 || k == 9 || k == 11) ? 0 : 0xffffffffu;
        }
        w->JoinPm = w->JoinPmFw = -1;             /* 0.1.25.0: not read yet */
        w->PmWritten = -1;                        /* 0.1.29.0 */
        w->PassiveTimeOrig = w->PassiveTimeSet = 0xffffffffu;
        RtlFillMemory(w->RecoverProbe, sizeof(w->RecoverProbe), 0xff);
    }

    WIFI_DEVICE_CONFIG_INIT(&cfg, WDI_VERSION_LATEST, WlanEvtSendCommand, WlanEvtCreateAdapter,
                            WlanEvtCreateWifiDirectDevice);
    return WifiDeviceInitialize(device, &cfg);
}

extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, WlanEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
