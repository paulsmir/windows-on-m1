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

extern "C" {
#include "BcmBus.h"
}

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

#define WLAN_VERSION 2u
/* W1 rev 2 (after EXP2520): "cap" read with brcmfmac's MAX_CAPS_BUFFER_SIZE (768, feature.c)
 * instead of 199 bytes (EXP2520: BCME_BUFTOOSHORT -14); INF interface keywords moved to
 * NetAdapterCx install-section directives (see AppleBcmWlan.inf). */
#define WLAN_CAPS_BUFFER_SIZE 768u
/* Bus stages for the miniport: everything EXP2518 (R5b) proved, no scan:
 * EROM|PASSIVE|OTP|WDRESET|DOWNLOAD|MSGBUF|LINKPM_OFF|OTP_LINUX|DMA_IDX|PREINIT|BLOBS */
#define WLAN_BUS_STAGES 0xDFFu
#define WLAN_MSGID_SLOTS 128u

typedef struct WLAN_CONTEXT {
    NETADAPTER Adapter;
    BOOLEAN RadioOn;
    BOOLEAN CapsSet;
    volatile LONG Commands;
    volatile LONG Unsupported;
    volatile LONG PerId[WLAN_MSGID_SLOTS]; /* commands received, by WDI message ID */
} WLAN_CONTEXT, *PWLAN_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLAN_CONTEXT, WlanGetContext)

typedef struct WLAN_QUEUE {
    NET_RING_COLLECTION const *Rings;
    BOOLEAN Rx;
} WLAN_QUEUE, *PWLAN_QUEUE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLAN_QUEUE, WlanQueueGetContext)

extern "C" DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD WlanEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE WlanEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE WlanEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED WlanEvtD0EntryPostInterruptsEnabled;
EVT_WIFI_DEVICE_SEND_COMMAND WlanEvtSendCommand;
EVT_WIFI_DEVICE_CREATE_ADAPTER WlanEvtCreateAdapter;
EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE WlanEvtCreateWifiDirectDevice;
EVT_NET_ADAPTER_CREATE_TXQUEUE WlanEvtCreateTxQueue;
EVT_NET_ADAPTER_CREATE_RXQUEUE WlanEvtCreateRxQueue;
EVT_PACKET_QUEUE_ADVANCE WlanEvtQueueAdvance;
EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED WlanEvtQueueSetNotificationEnabled;
EVT_PACKET_QUEUE_CANCEL WlanEvtQueueCancel;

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
    sta.MFPCapable = 0;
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

/* C_UP / C_DOWN: firmware radio state (no scan, no association follows by itself). */
static LONG WlanSetUp(_In_ WDFDEVICE Device, _In_ BOOLEAN Up)
{
    PBCM_BUS bus = BcmBusGetContext(Device);
    UCHAR v[4] = {0, 0, 0, 0};
    LONG fw = 0;
    ULONG rl = 0;
    NTSTATUS st;
    if (!InterlockedCompareExchange(&bus->RingsUp, 0, 0))
        return (LONG)STATUS_DEVICE_NOT_READY;
    st = BcmIoctl(bus, Up ? BCM_C_UP : 3u /* BRCMF_C_DOWN */, v, sizeof(v), NULL, 0, &fw, &rl);
    return st == STATUS_SUCCESS ? fw : (LONG)st;
}

/* -------------------------------------------------------------- WDI commands -- */

static VOID WlanCompleteM3(_In_ WIFIREQUEST Request, _In_ NDIS_STATUS Status)
{
    UINT inLen = 0, outLen = 0;
    PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)WifiRequestGetInOutBuffer(Request, &inLen, &outLen);
    if (!hdr || outLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_BUFFER_TOO_SMALL, 0);
        return;
    }
    /* the response reuses the request's PortId / TransactionId */
    hdr->Status = Status;
    WifiRequestComplete(Request, Status == NDIS_STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED,
                        sizeof(WDI_MESSAGE_HEADER));
}

/* M4 for a task: a bare WDI_MESSAGE_HEADER (SET_RADIO_STATE_COMPLETE carries no TLV,
 * TlvGenerated_.hpp: EmptyMessageStructureType). */
static VOID WlanIndicateTaskComplete(_In_ WDFDEVICE Device, _In_ UINT16 IndicationId,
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

VOID WlanEvtSendCommand(_In_ WDFDEVICE Device, _In_ WIFIREQUEST Request)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    UINT16 id = WifiRequestGetMessageId(Request);
    UINT inLen = 0, outLen = 0;
    PWDI_MESSAGE_HEADER hdr = (PWDI_MESSAGE_HEADER)WifiRequestGetInOutBuffer(Request, &inLen, &outLen);

    InterlockedIncrement(&w->Commands);
    if (id < WLAN_MSGID_SLOTS)
        InterlockedIncrement(&w->PerId[id]);
    if (!hdr || inLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }

    switch (id) {
    case WDI_SET_ADAPTER_CONFIGURATION:
        /* W1: accepted and stored nowhere; the optional band blacklist (WDI_TLV_BAND_ID_LIST)
         * is honoured from W2 on. */
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        return;
    case WDI_TASK_SET_RADIO_STATE: {
        WDI_MESSAGE_HEADER req = *hdr;
        WDI_SET_RADIO_STATE_PARAMETERS params;
        TLV_CONTEXT ctx = {0, WifiDeviceGetOsWdiVersion(Device)};
        NDIS_STATUS ps = ParseWdiTaskSetRadioStateToIhv(inLen - sizeof(WDI_MESSAGE_HEADER),
                                                       (UINT8 const *)(hdr + 1), &ctx, &params);
        LONG fw;
        BcmWriteReceipt(Device, L"WlanRadioParse", (ULONG)ps);
        if (ps != NDIS_STATUS_SUCCESS) {
            WlanCompleteM3(Request, ps);
            return;
        }
        WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);
        fw = WlanSetUp(Device, params.SoftwareRadioState ? TRUE : FALSE);
        CleanupParsedWdiTaskSetRadioStateToIhv(&params);
        w->RadioOn = (fw == 0) && params.SoftwareRadioState;
        BcmWriteReceipt(Device, L"WlanRadioRequested", params.SoftwareRadioState ? 1u : 0u);
        BcmWriteReceipt(Device, L"WlanRadioFw", (ULONG)fw);
        WlanIndicateTaskComplete(Device, WDI_INDICATION_SET_RADIO_STATE_COMPLETE, &req,
                                 fw == 0 ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE);
        return;
    }
    default:
        /* not in W1: counted per ID (receipt WlanCmdIds) and refused */
        InterlockedIncrement(&w->Unsupported);
        WlanCompleteM3(Request, NDIS_STATUS_NOT_SUPPORTED);
        return;
    }
}

/* ------------------------------------------------------- adapter and queues -- */

static VOID WlanReturnAll(_In_ PWLAN_QUEUE Q, _In_ BOOLEAN Ignore)
{
    NET_RING *pr = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(Q->Rings);
    UINT32 i;
    if (Ignore)
        for (i = pr->BeginIndex; i != pr->EndIndex; i = NetRingIncrementIndex(pr, i))
            NetRingGetPacketAtIndex(pr, i)->Ignore = 1;
    pr->BeginIndex = pr->EndIndex;
    fr->BeginIndex = fr->EndIndex;
}

VOID WlanEvtQueueAdvance(_In_ NETPACKETQUEUE Queue)
{
    PWLAN_QUEUE q = WlanQueueGetContext(Queue);
    /* W1: TX packets are returned (dropped, no data path until W4); RX buffers are kept
     * until cancel, nothing is ever indicated */
    if (!q->Rx)
        WlanReturnAll(q, FALSE);
}

VOID WlanEvtQueueSetNotificationEnabled(_In_ NETPACKETQUEUE Queue, _In_ BOOLEAN Enabled)
{
    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(Enabled);
}

VOID WlanEvtQueueCancel(_In_ NETPACKETQUEUE Queue)
{
    PWLAN_QUEUE q = WlanQueueGetContext(Queue);
    WlanReturnAll(q, q->Rx);
}

static NTSTATUS WlanCreateQueue(_In_ BOOLEAN Rx, _Inout_ PVOID Init)
{
    WDF_OBJECT_ATTRIBUTES attr;
    NET_PACKET_QUEUE_CONFIG cfg;
    NETPACKETQUEUE queue;
    NTSTATUS status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, WLAN_QUEUE);
    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, WlanEvtQueueAdvance, WlanEvtQueueSetNotificationEnabled, WlanEvtQueueCancel);
    status = Rx ? NetRxQueueCreate((NETRXQUEUE_INIT *)Init, &attr, &cfg, &queue)
                : NetTxQueueCreate((NETTXQUEUE_INIT *)Init, &attr, &cfg, &queue);
    if (!NT_SUCCESS(status))
        return status;
    WlanQueueGetContext(queue)->Rx = Rx;
    WlanQueueGetContext(queue)->Rings = Rx ? NetRxQueueGetRingCollection(queue) : NetTxQueueGetRingCollection(queue);
    return STATUS_SUCCESS;
}

NTSTATUS WlanEvtCreateTxQueue(_In_ NETADAPTER Adapter, _Inout_ NETTXQUEUE_INIT *TxQueueInit)
{
    UNREFERENCED_PARAMETER(Adapter);
    return WlanCreateQueue(FALSE, TxQueueInit);
}

NTSTATUS WlanEvtCreateRxQueue(_In_ NETADAPTER Adapter, _Inout_ NETRXQUEUE_INIT *RxQueueInit)
{
    UNREFERENCED_PARAMETER(Adapter);
    return WlanCreateQueue(TRUE, RxQueueInit);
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
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, 2048, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);

    status = WifiAdapterInitialize(adapter);
    BcmWriteReceipt(Device, L"WlanAdapterInit", (ULONG)status);
    if (!NT_SUCCESS(status))
        return status;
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
    bus->StageMaskFixed = WLAN_BUS_STAGES;
    status = BcmBusPrepareHardware(Device, Raw, Translated);
    if (!NT_SUCCESS(status))
        return status;
    if (!w->CapsSet) {
        status = WlanSetCapabilities(Device);
        w->CapsSet = NT_SUCCESS(status);
    }
    return status;
}

NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    BcmBusD0EntryPostInterruptsEnabled(Device); /* msgbuf up, ver, preinit + blobs */
    if (InterlockedCompareExchange(&BcmBusGetContext(Device)->RingsUp, 0, 0))
        WlanQueryFirmware(Device);
    return STATUS_SUCCESS;
}

NTSTATUS WlanEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Translated)
{
    PWLAN_CONTEXT w = WlanGetContext(Device);
    ULONG i, n = 0;
    UINT16 ids[WLAN_MSGID_SLOTS * 2];
    /* the run's list of WDI messages received: pairs {id, count} */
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
    if (w->RadioOn)
        (VOID)WlanSetUp(Device, FALSE);
    w->RadioOn = FALSE;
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
