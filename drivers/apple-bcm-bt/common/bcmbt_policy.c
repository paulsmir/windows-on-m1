/* SPDX-License-Identifier: MIT */
/* See bcmbt_policy.h.  DEFAULT DENY: only the opcodes below reach the chip in
 * RECEIVE_ONLY mode.  Each entry is a command whose effect is local to the controller
 * by its definition (a read of local state, Reset, an event mask, a local parameter or
 * list that only an air procedure would use, local cryptography, or a cancel that stops
 * one), never a command that starts an air procedure or addresses a connection.
 * Opcode = (group << 10) | command, numbers and names from the IOBluetooth SDK header
 * (column 3); the per-command air semantics are the Bluetooth Core specification's,
 * which is not on this host (DOWNLOADS WANTED) - the list is deliberately narrow. */
#include "bcmbt_policy.h"
#include "bcmbt_hci.h"

#include <string.h>

#define OP(g, c) ((uint16_t)(((g) << 10) | (c)))

static const bcmbt_allow allow[] = {
    /* Link Control (0x01): only the cancels, which stop an air procedure */
    { OP(0x01, 0x0002), BCMBT_ALLOW, "InquiryCancel" },
    { OP(0x01, 0x0004), BCMBT_ALLOW, "ExitPeriodicInquiryMode" },
    /* Link Policy (0x02): local defaults only */
    { OP(0x02, 0x000E), BCMBT_ALLOW, "ReadDefaultLinkPolicySettings" },
    { OP(0x02, 0x000F), BCMBT_ALLOW, "WriteDefaultLinkPolicySettings" },
    /* Host Controller & Baseband (0x03): reset, masks, local reads, local parameters */
    { OP(0x03, 0x0001), BCMBT_ALLOW, "SetEventMask" },
    { OP(0x03, 0x0003), BCMBT_ALLOW, "Reset" },
    { OP(0x03, 0x0005), BCMBT_ALLOW_EVENT_FILTER, "SetEventFilter" },
    { OP(0x03, 0x0009), BCMBT_ALLOW, "ReadPINType" },
    { OP(0x03, 0x000A), BCMBT_ALLOW, "WritePINType" },
    { OP(0x03, 0x000D), BCMBT_ALLOW, "ReadStoredLinkKey" },
    { OP(0x03, 0x0013), BCMBT_ALLOW, "ChangeLocalName" },
    { OP(0x03, 0x0014), BCMBT_ALLOW, "ReadLocalName" },
    { OP(0x03, 0x0015), BCMBT_ALLOW, "ReadConnectionAcceptTimeout" },
    { OP(0x03, 0x0016), BCMBT_ALLOW, "WriteConnectionAcceptTimeout" },
    { OP(0x03, 0x0017), BCMBT_ALLOW, "ReadPageTimeout" },
    { OP(0x03, 0x0018), BCMBT_ALLOW, "WritePageTimeout" },
    { OP(0x03, 0x0019), BCMBT_ALLOW, "ReadScanEnable" },
    { OP(0x03, 0x001A), BCMBT_ALLOW_SCAN_OFF, "WriteScanEnable" },
    { OP(0x03, 0x001B), BCMBT_ALLOW, "ReadPageScanActivity" },
    { OP(0x03, 0x001C), BCMBT_ALLOW, "WritePageScanActivity" },
    { OP(0x03, 0x001D), BCMBT_ALLOW, "ReadInquiryScanActivity" },
    { OP(0x03, 0x001E), BCMBT_ALLOW, "WriteInquiryScanActivity" },
    { OP(0x03, 0x001F), BCMBT_ALLOW, "ReadAuthenticationEnable" },
    { OP(0x03, 0x0020), BCMBT_ALLOW, "WriteAuthenticationEnable" },
    { OP(0x03, 0x0023), BCMBT_ALLOW, "ReadClassOfDevice" },
    { OP(0x03, 0x0024), BCMBT_ALLOW, "WriteClassOfDevice" },
    { OP(0x03, 0x0025), BCMBT_ALLOW, "ReadVoiceSetting" },
    { OP(0x03, 0x0026), BCMBT_ALLOW, "WriteVoiceSetting" },
    { OP(0x03, 0x0031), BCMBT_ALLOW, "SetHostControllerToHostFlowControl" },
    { OP(0x03, 0x0033), BCMBT_ALLOW, "HostBufferSize" },
    { OP(0x03, 0x0038), BCMBT_ALLOW, "ReadNumberOfSupportedIAC" },
    { OP(0x03, 0x0039), BCMBT_ALLOW, "ReadCurrentIACLAP" },
    { OP(0x03, 0x0042), BCMBT_ALLOW, "ReadInquiryScanType" },
    { OP(0x03, 0x0043), BCMBT_ALLOW, "WriteInquiryScanType" },
    { OP(0x03, 0x0044), BCMBT_ALLOW, "ReadInquiryMode" },
    { OP(0x03, 0x0045), BCMBT_ALLOW, "WriteInquiryMode" },
    { OP(0x03, 0x0046), BCMBT_ALLOW, "ReadPageScanType" },
    { OP(0x03, 0x0047), BCMBT_ALLOW, "WritePageScanType" },
    { OP(0x03, 0x0051), BCMBT_ALLOW, "ReadExtendedInquiryResponse" },
    { OP(0x03, 0x0052), BCMBT_ALLOW, "WriteExtendedInquiryResponse" },
    { OP(0x03, 0x0055), BCMBT_ALLOW, "ReadSimplePairingMode" },
    { OP(0x03, 0x0056), BCMBT_ALLOW, "WriteSimplePairingMode" },
    { OP(0x03, 0x0057), BCMBT_ALLOW, "ReadLocalOOBData" },
    { OP(0x03, 0x0058), BCMBT_ALLOW, "ReadInquiryResponseTransmitPower" },
    { OP(0x03, 0x005A), BCMBT_ALLOW, "ReadDefaultErroneousDataReporting" },
    { OP(0x03, 0x005B), BCMBT_ALLOW, "WriteDefaultErroneousDataReporting" },
    { OP(0x03, 0x0063), BCMBT_ALLOW, "SetEventMaskPageTwo" },
    { OP(0x03, 0x006C), BCMBT_ALLOW, "ReadLEHostSupported" },
    { OP(0x03, 0x006D), BCMBT_ALLOW, "WriteLEHostSupported" },
    { OP(0x03, 0x0079), BCMBT_ALLOW, "ReadSecureConnectionsHostSupport" },
    { OP(0x03, 0x007A), BCMBT_ALLOW, "WriteSecureConnectionsHostSupport" },
    { OP(0x03, 0x007D), BCMBT_ALLOW, "ReadLocalOOBExtendedData" },
    /* Informational (0x04): fixed local parameters */
    { OP(0x04, 0x0001), BCMBT_ALLOW, "ReadLocalVersionInformation" },
    { OP(0x04, 0x0002), BCMBT_ALLOW, "ReadLocalSupportedCommands" },
    { OP(0x04, 0x0003), BCMBT_ALLOW, "ReadLocalSupportedFeatures" },
    { OP(0x04, 0x0004), BCMBT_ALLOW, "ReadLocalExtendedFeatures" },
    { OP(0x04, 0x0005), BCMBT_ALLOW, "ReadBufferSize" },
    { OP(0x04, 0x0009), BCMBT_ALLOW, "ReadDeviceAddress" },
    { OP(0x04, 0x000A), BCMBT_ALLOW, "ReadDataBlockSize" },
    { OP(0x04, 0x000B), BCMBT_ALLOW, "ReadLocalSupportedCodecs" },
    { OP(0x04, 0x0007), BCMBT_ALLOW, "ReadCountryCode" },          /* deprecated, local read */
    /* Not in the macOS 15.5 SDK header (newer than it).  Source: issued by the Windows
     * stack at init in EXP2587 (first refused opcode, adapter failed without it); an
     * Informational-group read of local pairing options; architect classification
     * 2026-11-17.  A leading '-' marks a name absent from the SDK. */
    { OP(0x04, 0x000C), BCMBT_ALLOW, "-ReadLocalSimplePairingOptions" },
    /* Low Energy (0x08): masks, local reads, local lists/keys/crypto, scan control */
    { OP(0x08, 0x0001), BCMBT_ALLOW, "LESetEventMask" },
    { OP(0x08, 0x0002), BCMBT_ALLOW, "LEReadBufferSize" },
    { OP(0x08, 0x0003), BCMBT_ALLOW, "LEReadLocalSupportedFeatures" },
    { OP(0x08, 0x0005), BCMBT_ALLOW, "LESetRandomAddress" },
    { OP(0x08, 0x0007), BCMBT_ALLOW, "LEReadAdvertisingChannelTxPower" },
    { OP(0x08, 0x000B), BCMBT_ALLOW_LE_SCAN_PRM, "LESetScanParameters" },
    { OP(0x08, 0x000C), BCMBT_ALLOW_LE_SCAN_EN, "LESetScanEnable" },
    { OP(0x08, 0x000F), BCMBT_ALLOW, "LEReadWhiteListSize" },
    { OP(0x08, 0x0010), BCMBT_ALLOW, "LEClearWhiteList" },
    { OP(0x08, 0x0011), BCMBT_ALLOW, "LEAddDeviceToWhiteList" },
    { OP(0x08, 0x0012), BCMBT_ALLOW, "LERemoveDeviceFromWhiteList" },
    { OP(0x08, 0x0014), BCMBT_ALLOW, "LESetHostChannelClassification" },
    { OP(0x08, 0x0017), BCMBT_ALLOW, "LEEncrypt" },
    { OP(0x08, 0x0018), BCMBT_ALLOW, "LERand" },
    { OP(0x08, 0x001C), BCMBT_ALLOW, "LEReadSupportedStates" },
    { OP(0x08, 0x0023), BCMBT_ALLOW, "LEReadSuggestedDefaultDataLength" },
    { OP(0x08, 0x0024), BCMBT_ALLOW, "LEWriteSuggestedDefaultDataLength" },
    { OP(0x08, 0x0027), BCMBT_ALLOW, "LEAddDeviceToResolvingList" },
    { OP(0x08, 0x0028), BCMBT_ALLOW, "LERemoveDeviceFromResolvingList" },
    { OP(0x08, 0x0029), BCMBT_ALLOW, "LEClearResolvingList" },
    { OP(0x08, 0x002A), BCMBT_ALLOW, "LEReadResolvingListSize" },
    { OP(0x08, 0x002D), BCMBT_ALLOW, "LESetAddressResolutionEnable" },
    { OP(0x08, 0x002E), BCMBT_ALLOW, "LESetResolvablePrivateAddressTimeout" },
    { OP(0x08, 0x002F), BCMBT_ALLOW, "LEReadMaximumDataLength" },
    { OP(0x08, 0x0031), BCMBT_ALLOW, "LESetDefaultPhy" },
    { OP(0x08, 0x003A), BCMBT_ALLOW, "LEReadMaximumAdvertisingDataLength" },
    { OP(0x08, 0x003B), BCMBT_ALLOW, "LEReadNumberofSupportedAdvertisingSets" },
    { OP(0x08, 0x003C), BCMBT_ALLOW, "LERemoveAdvertisingSet" },
    { OP(0x08, 0x003D), BCMBT_ALLOW, "LEClearAdvertisingSets" },
    { OP(0x08, 0x0041), BCMBT_ALLOW_LE_XSCAN_PRM, "LESetExtendedScanParameters" },
    { OP(0x08, 0x0042), BCMBT_ALLOW_LE_XSCAN_EN, "LESetExtendedScanEnable" },
    { OP(0x08, 0x004A), BCMBT_ALLOW, "LEReadPeriodicAdvertiserListSize" },
    { OP(0x08, 0x004B), BCMBT_ALLOW, "LEReadTransmitPower" },
    { OP(0x08, 0x004C), BCMBT_ALLOW, "LEReadRFPathCompensation" },
    { OP(0x08, 0x004E), BCMBT_ALLOW, "LESetPrivacyMode" },
};

/* DISCOVERY tier (RadioPolicy 2): inquiry; LE active scan is handled by the scan rules. */
static const bcmbt_allow allow_discovery[] = {
    { OP(0x01, 0x0001), BCMBT_ALLOW, "Inquiry" },
    /* EXP2598 (open policy): the stack issued 0x0C59 immediately before every Inquiry;
     * it sets the transmit power of the inquiry procedure only (0.0.9.0) */
    { OP(0x03, 0x0059), BCMBT_ALLOW, "WriteInquiryResponseTransmitPower" },
};

/* PAIRING tier (RadioPolicy 3), on top of DISCOVERY.  BR/EDR connection setup and
 * security, remote reads of a connected peer, link policy of a connection; LE central
 * connection, encryption and the SMP crypto helpers.  Not here: advertising, inquiry scan,
 * SCO/eSCO, sniff/hold/park, periodic advertising, test modes, vendor commands. */
static const bcmbt_allow allow_pairing[] = {
    { OP(0x01, 0x0005), BCMBT_ALLOW, "CreateConnection" },
    { OP(0x01, 0x0006), BCMBT_ALLOW, "Disconnect" },
    { OP(0x01, 0x0008), BCMBT_ALLOW, "CreateConnectionCancel" },
    { OP(0x01, 0x0009), BCMBT_ALLOW_ACCEPT_ACL, "AcceptConnectionRequest" },
    { OP(0x01, 0x000A), BCMBT_ALLOW, "RejectConnectionRequest" },
    { OP(0x01, 0x000B), BCMBT_ALLOW, "LinkKeyRequestReply" },
    { OP(0x01, 0x000C), BCMBT_ALLOW, "LinkKeyRequestNegativeReply" },
    { OP(0x01, 0x000D), BCMBT_ALLOW, "PINCodeRequestReply" },
    { OP(0x01, 0x000E), BCMBT_ALLOW, "PINCodeRequestNegativeReply" },
    { OP(0x01, 0x000F), BCMBT_ALLOW, "ChangeConnectionPacketType" },
    { OP(0x01, 0x0011), BCMBT_ALLOW, "AuthenticationRequested" },
    { OP(0x01, 0x0013), BCMBT_ALLOW, "SetConnectionEncryption" },
    { OP(0x01, 0x0019), BCMBT_ALLOW, "RemoteNameRequest" },
    { OP(0x01, 0x001A), BCMBT_ALLOW, "RemoteNameRequestCancel" },
    { OP(0x01, 0x001B), BCMBT_ALLOW, "ReadRemoteSupportedFeatures" },
    { OP(0x01, 0x001C), BCMBT_ALLOW, "ReadRemoteExtendedFeatures" },
    { OP(0x01, 0x001D), BCMBT_ALLOW, "ReadRemoteVersionInformation" },
    { OP(0x01, 0x001F), BCMBT_ALLOW, "ReadClockOffset" },
    { OP(0x01, 0x002B), BCMBT_ALLOW, "IOCapabilityRequestReply" },
    { OP(0x01, 0x002C), BCMBT_ALLOW, "UserConfirmationRequestReply" },
    { OP(0x01, 0x002D), BCMBT_ALLOW, "UserConfirmationRequestNegativeReply" },
    { OP(0x01, 0x002E), BCMBT_ALLOW, "UserPasskeyRequestReply" },
    { OP(0x01, 0x002F), BCMBT_ALLOW, "UserPasskeyRequestNegativeReply" },
    { OP(0x01, 0x0030), BCMBT_ALLOW, "RemoteOOBDataRequestReply" },
    { OP(0x01, 0x0033), BCMBT_ALLOW, "RemoteOOBDataRequestNegativeReply" },
    { OP(0x01, 0x0034), BCMBT_ALLOW, "IOCapabilityRequestNegativeReply" },
    { OP(0x01, 0x0045), BCMBT_ALLOW, "RemoteOOBExtendedDataRequestReply" },
    { OP(0x02, 0x0009), BCMBT_ALLOW, "RoleDiscovery" },
    { OP(0x02, 0x000C), BCMBT_ALLOW, "ReadLinkPolicySettings" },
    { OP(0x02, 0x000D), BCMBT_ALLOW, "WriteLinkPolicySettings" },
    /* 0.0.14.0 (B7-mouse): maintenance of a connection the user created.  A HID link is
     * normally put in sniff by the host (power), its supervision / flush timeouts set and
     * its role fixed; all act only on an existing link and start no new air procedure.
     * Refusing them leaves the link active but drives BthPort through refusal paths that
     * were never exercised (UNVERIFIED how it reacts), so the pairing tier admits them. */
    { OP(0x02, 0x0003), BCMBT_ALLOW, "SniffMode" },
    { OP(0x02, 0x0004), BCMBT_ALLOW, "ExitSniffMode" },
    { OP(0x02, 0x0011), BCMBT_ALLOW, "SniffSubrating" },
    { OP(0x02, 0x000B), BCMBT_ALLOW, "SwitchRole" },
    { OP(0x03, 0x0027), BCMBT_ALLOW, "ReadAutomaticFlushTimeout" },
    { OP(0x03, 0x0028), BCMBT_ALLOW, "WriteAutomaticFlushTimeout" },
    { OP(0x03, 0x0036), BCMBT_ALLOW, "ReadLinkSupervisionTimeout" },
    { OP(0x03, 0x0037), BCMBT_ALLOW, "WriteLinkSupervisionTimeout" },
    /* 0.0.15.0 (EXP2664): pure reads of an existing link's state, no air procedure.
     * Windows sent LE Read Channel Map right after an LE connection; its refusal was
     * followed by BthMini event 5 and an SMP time-out on both attempts. */
    { OP(0x08, 0x0015), BCMBT_ALLOW, "LEReadChannelMap" },
    { OP(0x05, 0x0005), BCMBT_ALLOW, "ReadRSSI" },
    { OP(0x05, 0x0003), BCMBT_ALLOW, "GetLinkQuality" },
    { OP(0x03, 0x002D), BCMBT_ALLOW, "ReadTransmitPowerLevel" },
    /* 0.0.10.0 (review finding 6): key material written into the controller (possibly
     * non-volatile) is not a receive-only action; EXP2596/EXP2599 show the stack never sent
     * either at tier 1 */
    { OP(0x03, 0x0011), BCMBT_ALLOW, "WriteStoredLinkKey" },
    { OP(0x03, 0x0012), BCMBT_ALLOW, "DeleteStoredLinkKey" },
    /* 0.0.10.0 (review finding 7, opcode corrected: SDK group HostController 0x03, command
     * 0x0060 = 0x0C60): SSP passkey entry keypress notifications to the peer during a
     * pairing exchange */
    { OP(0x03, 0x0060), BCMBT_ALLOW, "SendKeypressNotification" },
    /* 0.0.12.0 (B7 walk-through): host-to-controller flow control accounting for received
     * ACL data.  Tier 1 admits Set_Controller_To_Host_Flow_Control (0x0C31); a stack that
     * enables it must send this for every received packet or the controller stops sending
     * data.  EXP2598 shows BthPort sends Host_Buffer_Size but not 0x0C31, so this is not
     * expected; it has no Command Complete and holds no command credit. */
    { OP(0x03, 0x0035), BCMBT_ALLOW, "HostNumberOfCompletedPackets" },
    /* Status group, read of a connection's key size (0.0.9.0, review before B7): a host
     * checks it after encryption is enabled (key-size downgrade defence); refusing it
     * could make the stack drop a just-paired link.  Hypothesis from the command's name
     * and purpose; B7 log confirms or removes it. */
    { OP(0x05, 0x0008), BCMBT_ALLOW, "ReadEncryptionKeySize" },
    { OP(0x08, 0x000D), BCMBT_ALLOW, "LECreateConnection" },
    { OP(0x08, 0x000E), BCMBT_ALLOW, "LECreateConnectionCancel" },
    { OP(0x08, 0x0013), BCMBT_ALLOW, "LEConnectionUpdate" },
    { OP(0x08, 0x0016), BCMBT_ALLOW, "LEReadRemoteUsedFeatures" },
    { OP(0x08, 0x0019), BCMBT_ALLOW, "LEStartEncryption" },
    { OP(0x08, 0x001A), BCMBT_ALLOW, "LELongTermKeyRequestReply" },
    { OP(0x08, 0x001B), BCMBT_ALLOW, "LELongTermKeyRequestNegativeReply" },
    { OP(0x08, 0x0020), BCMBT_ALLOW, "LERemoteConnectionParameterRequestReply" },
    { OP(0x08, 0x0021), BCMBT_ALLOW, "LERemoteConnectionParameterRequestNegativeReply" },
    { OP(0x08, 0x0022), BCMBT_ALLOW, "LESetDataLength" },
    { OP(0x08, 0x0025), BCMBT_ALLOW, "LEReadLocalP256PublicKey" },
    { OP(0x08, 0x0026), BCMBT_ALLOW, "LEGenerateDHKey" },
    { OP(0x08, 0x0030), BCMBT_ALLOW, "LEReadPhy" },
    { OP(0x08, 0x0032), BCMBT_ALLOW, "LESetPhy" },
    { OP(0x08, 0x0043), BCMBT_ALLOW, "LEExtendedCreateConnection" },
};

/* HOST tier (RadioPolicy 4, 0.0.20.0), on top of PAIRING: the host becomes discoverable
 * (Write_Scan_Enable 1/3 by the SCAN_OFF rule, IAC LAP) and may advertise in LE.  Still not
 * here: vendor, test, periodic advertising/sync, CTE, isochronous, CSB/sync train, SCO/eSCO
 * (proposal bt-refused-counter-full-host-tier.md section 3). */
static const bcmbt_allow allow_host[] = {
    { OP(0x03, 0x003A), BCMBT_ALLOW, "WriteCurrentIACLAP" },
    { OP(0x08, 0x0006), BCMBT_ALLOW, "LESetAdvertisingParameters" },
    { OP(0x08, 0x0008), BCMBT_ALLOW, "LESetAdvertisingData" },
    { OP(0x08, 0x0009), BCMBT_ALLOW, "LESetScanResponseData" },
    { OP(0x08, 0x000A), BCMBT_ALLOW, "LESetAdvertiseEnable" },
    { OP(0x08, 0x002B), BCMBT_ALLOW, "LEReadPeerResolvableAddress" },
    { OP(0x08, 0x002C), BCMBT_ALLOW, "LEReadLocalResolvableAddress" },
    { OP(0x08, 0x0035), BCMBT_ALLOW, "LESetAdvertisingSetRandomAddress" },
    { OP(0x08, 0x0036), BCMBT_ALLOW, "LESetExtendedAdvertisingParameters" },
    { OP(0x08, 0x0037), BCMBT_ALLOW, "LESetExtendedAdvertisingData" },
    { OP(0x08, 0x0038), BCMBT_ALLOW, "LESetExtendedScanResponseData" },
    { OP(0x08, 0x0039), BCMBT_ALLOW, "LESetExtendedAdvertisingEnableCommand" },
};

#define NELEM(a) (sizeof(a) / sizeof((a)[0]))

const bcmbt_allow *bcmbt_policy_tier_list(bcmbt_policy_mode tier, size_t *count)
{
    const bcmbt_allow *l = NULL;
    size_t n = 0;
    if (tier == BCMBT_POLICY_DISCOVERY) {
        l = allow_discovery;
        n = NELEM(allow_discovery);
    } else if (tier == BCMBT_POLICY_PAIRING) {
        l = allow_pairing;
        n = NELEM(allow_pairing);
    } else if (tier == BCMBT_POLICY_HOST) {
        l = allow_host;
        n = NELEM(allow_host);
    }
    if (count)
        *count = n;
    return l;
}

bcmbt_policy_mode bcmbt_policy_mode_from_reg(uint32_t v)
{
    switch (v) {
    case 0: return BCMBT_POLICY_OPEN;
    case 2: return BCMBT_POLICY_DISCOVERY;
    case 3: return BCMBT_POLICY_PAIRING;
    case 4: return BCMBT_POLICY_HOST;
    default: return BCMBT_POLICY_RECEIVE_ONLY;
    }
}

const bcmbt_allow *bcmbt_policy_allow_list(size_t *count)
{
    if (count)
        *count = NELEM(allow);
    return allow;
}

/* Refusal event (0.0.12.0): a command that the controller answers with Command Status
 * (it starts a procedure and completes with a later event) is refused with Command Status,
 * every other one with Command Complete.  The list is the Core specification's as recalled
 * (not on this host, UNVERIFIED): until 0.0.11.0 the whole Link Control group was treated
 * as Command Status and Link Policy as Command Complete, wrong for the cancels/replies and
 * for Sniff/QoS/Switch Role, which the stack may send at the pairing tier. */
int bcmbt_policy_refusal_is_status(uint16_t op)
{
    static const uint16_t st[] = {
        /* Link Control */
        OP(0x01, 0x0001), OP(0x01, 0x0005), OP(0x01, 0x0006), OP(0x01, 0x0007), OP(0x01, 0x0009),
        OP(0x01, 0x000A), OP(0x01, 0x000F), OP(0x01, 0x0011), OP(0x01, 0x0013), OP(0x01, 0x0015),
        OP(0x01, 0x0017), OP(0x01, 0x0019), OP(0x01, 0x001B), OP(0x01, 0x001C), OP(0x01, 0x001D),
        OP(0x01, 0x001F), OP(0x01, 0x0028), OP(0x01, 0x0029), OP(0x01, 0x002A), OP(0x01, 0x003D),
        OP(0x01, 0x003E), OP(0x01, 0x003F), OP(0x01, 0x0043), OP(0x01, 0x0044),
        /* Link Policy */
        OP(0x02, 0x0001), OP(0x02, 0x0003), OP(0x02, 0x0004), OP(0x02, 0x0005), OP(0x02, 0x0006),
        OP(0x02, 0x0007), OP(0x02, 0x000B), OP(0x02, 0x0010),
        OP(0x02, 0x0031), OP(0x02, 0x0032),   /* Accept/Reject Sniff Request (0.0.13.0) */
        /* Host Controller & Baseband */
        OP(0x03, 0x0053), OP(0x03, 0x005F),
        /* Low Energy */
        OP(0x08, 0x000D), OP(0x08, 0x0013), OP(0x08, 0x0016), OP(0x08, 0x0019), OP(0x08, 0x0025),
        OP(0x08, 0x0026), OP(0x08, 0x0032), OP(0x08, 0x0043), OP(0x08, 0x0044),
    };
    size_t i;
    for (i = 0; i < sizeof(st) / sizeof(st[0]); i++)
        if (st[i] == op)
            return 1;
    return 0;
}

/* Num_HCI_Command_Packets for a synthesized refusal (0.0.10.0, review finding 1): the
 * controller's last reported credit minus the commands admitted to it since, never more */
uint8_t bcmbt_policy_credit(const bcmbt_policy *p)
{
    return p->ncmd_last > p->sent_since ? (uint8_t)(p->ncmd_last - p->sent_since) : 0u;
}

/* Return parameters after Status of a Command-Complete-class opcode, for a refusal of
 * full length (0.0.15.0, EXP2664: BthMini event 5 "expected an HCI event with a certain
 * size" after a status-only refusal of LE Read Channel Map).  extra = bytes after Status;
 * echo = what follows Status and is copied from the command (Core specification rule for
 * error returns as recalled: the Connection_Handle / BD_ADDR of the command is returned;
 * everything else zero).  Sizes are the Core specification's as recalled, UNVERIFIED (not
 * on this host).  Opcodes not listed return Status only. */
typedef struct { uint16_t op; uint8_t extra; uint8_t echo; } ret_layout;
static const ret_layout ret_tab[] = {
    /* Link Control */
    { OP(0x01, 0x0008), 6, BCMBT_ECHO_BDADDR },   /* Create Connection Cancel */
    { OP(0x01, 0x000B), 6, BCMBT_ECHO_BDADDR },   /* Link Key Request Reply */
    { OP(0x01, 0x000C), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x000D), 6, BCMBT_ECHO_BDADDR },   /* PIN Code Request Reply */
    { OP(0x01, 0x000E), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x001A), 6, BCMBT_ECHO_BDADDR },   /* Remote Name Request Cancel */
    { OP(0x01, 0x0020), 7, BCMBT_ECHO_HANDLE },   /* Read LMP Handle: handle, lmp handle, reserved(4) */
    { OP(0x01, 0x002B), 6, BCMBT_ECHO_BDADDR },   /* IO Capability Request Reply */
    { OP(0x01, 0x002C), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x002D), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x002E), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x002F), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x0030), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x0033), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x0034), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x0040), 6, BCMBT_ECHO_BDADDR },   /* Truncated Page Cancel */
    { OP(0x01, 0x0045), 6, BCMBT_ECHO_BDADDR },
    { OP(0x01, 0x0041), 3, BCMBT_ECHO_NONE },     /* Set Connectionless Peripheral Broadcast: LT_ADDR, interval(2) (0.0.16.0) */
    { OP(0x01, 0x0042), 7, BCMBT_ECHO_BDADDR },   /* ... Broadcast Receive: BD_ADDR, LT_ADDR */
    /* Link Policy */
    { OP(0x02, 0x0009), 3, BCMBT_ECHO_HANDLE },   /* Role Discovery: handle, role */
    { OP(0x02, 0x000C), 4, BCMBT_ECHO_HANDLE },   /* Read Link Policy: handle, settings(2) */
    { OP(0x02, 0x000D), 2, BCMBT_ECHO_HANDLE },
    { OP(0x02, 0x000E), 2, BCMBT_ECHO_NONE },     /* Read Default Link Policy: settings(2) */
    { OP(0x02, 0x0011), 2, BCMBT_ECHO_HANDLE },   /* Sniff Subrating */
    /* Host Controller & Baseband */
    { OP(0x03, 0x0008), 2, BCMBT_ECHO_HANDLE },   /* Flush */
    { OP(0x03, 0x000D), 4, BCMBT_ECHO_NONE },     /* Read Stored Link Key: max(2), num(2) */
    { OP(0x03, 0x0011), 1, BCMBT_ECHO_NONE },     /* Write Stored Link Key: num written */
    { OP(0x03, 0x0012), 2, BCMBT_ECHO_NONE },     /* Delete Stored Link Key: num deleted */
    { OP(0x03, 0x0027), 4, BCMBT_ECHO_HANDLE },   /* Read Automatic Flush Timeout */
    { OP(0x03, 0x0028), 2, BCMBT_ECHO_HANDLE },
    { OP(0x03, 0x002D), 3, BCMBT_ECHO_HANDLE },   /* Read Transmit Power Level: handle, level */
    { OP(0x03, 0x0036), 4, BCMBT_ECHO_HANDLE },   /* Read Link Supervision Timeout */
    { OP(0x03, 0x0037), 2, BCMBT_ECHO_HANDLE },
    { OP(0x03, 0x0060), 6, BCMBT_ECHO_BDADDR },   /* Send Keypress Notification */
    /* 0.0.16.0: refusal-layout gap walk (run sheet after 0.0.15.0) */
    { OP(0x03, 0x0021), 1, BCMBT_ECHO_NONE },     /* Read Encryption Mode */
    { OP(0x03, 0x0029), 1, BCMBT_ECHO_NONE },     /* Read Number Of Broadcast Retransmissions */
    { OP(0x03, 0x002B), 1, BCMBT_ECHO_NONE },     /* Read Hold Mode Activity */
    { OP(0x03, 0x002E), 1, BCMBT_ECHO_NONE },     /* Read SCO Flow Control Enable */
    { OP(0x03, 0x003B), 1, BCMBT_ECHO_NONE },     /* Read Page Scan Period Mode */
    { OP(0x03, 0x003D), 1, BCMBT_ECHO_NONE },     /* Read Page Scan Mode */
    { OP(0x03, 0x0048), 1, BCMBT_ECHO_NONE },     /* Read AFH Channel Assessment Mode */
    { OP(0x03, 0x0061), 2, BCMBT_ECHO_NONE },     /* Read Logical Link Accept Timeout */
    { OP(0x03, 0x0064), 5, BCMBT_ECHO_NONE },     /* Read Location Data */
    { OP(0x03, 0x0066), 1, BCMBT_ECHO_NONE },     /* Read Flow Control Mode */
    { OP(0x03, 0x0068), 5, BCMBT_ECHO_HANDLE },   /* Read Enhanced Transmit Power Level: handle, 3 levels */
    { OP(0x03, 0x0069), 4, BCMBT_ECHO_NONE },     /* Read Best Effort Flush Timeout */
    { OP(0x03, 0x0074), 1, BCMBT_ECHO_NONE },     /* Set Reserved LT_ADDR: LT_ADDR */
    { OP(0x03, 0x0075), 1, BCMBT_ECHO_NONE },     /* Delete Reserved LT_ADDR */
    { OP(0x03, 0x0076), 1, BCMBT_ECHO_NONE },     /* Set Connectionless Peripheral Broadcast Data */
    { OP(0x03, 0x0077), 7, BCMBT_ECHO_NONE },     /* Read Synchronization Train Parameters */
    { OP(0x03, 0x0078), 2, BCMBT_ECHO_NONE },     /* Write Synchronization Train Parameters: interval */
    { OP(0x03, 0x007B), 4, BCMBT_ECHO_HANDLE },   /* Read Authenticated Payload Timeout */
    { OP(0x03, 0x007C), 2, BCMBT_ECHO_HANDLE },   /* Write Authenticated Payload Timeout */
    { OP(0x03, 0x007E), 2, BCMBT_ECHO_NONE },     /* Read Extended Page Timeout */
    { OP(0x03, 0x0080), 2, BCMBT_ECHO_NONE },     /* Read Extended Inquiry Length */
    /* Status parameters */
    { OP(0x05, 0x0001), 4, BCMBT_ECHO_HANDLE },   /* Read Failed Contact Counter */
    { OP(0x05, 0x0002), 2, BCMBT_ECHO_HANDLE },
    { OP(0x05, 0x0003), 3, BCMBT_ECHO_HANDLE },   /* Read Link Quality: handle, quality */
    { OP(0x05, 0x0005), 3, BCMBT_ECHO_HANDLE },   /* Read RSSI: handle, rssi */
    { OP(0x05, 0x0006), 13, BCMBT_ECHO_HANDLE },  /* Read AFH Channel Map: handle, mode, map(10) */
    { OP(0x05, 0x0007), 8, BCMBT_ECHO_HANDLE },   /* Read Clock: handle, clock(4), accuracy(2) */
    { OP(0x05, 0x0008), 3, BCMBT_ECHO_HANDLE },   /* Read Encryption Key Size */
    { OP(0x05, 0x000B), 1, BCMBT_ECHO_NONE },     /* Write Remote AMP ASSOC: physical link handle (0.0.16.0) */
    /* Testing */
    { OP(0x06, 0x0001), 1, BCMBT_ECHO_NONE },     /* Read Loopback Mode (0.0.16.0) */
    /* Low Energy */
    { OP(0x08, 0x0015), 7, BCMBT_ECHO_HANDLE },   /* LE Read Channel Map: handle, map(5) */
    { OP(0x08, 0x001A), 2, BCMBT_ECHO_HANDLE },   /* LE LTK Request Reply */
    { OP(0x08, 0x001B), 2, BCMBT_ECHO_HANDLE },
    { OP(0x08, 0x0020), 2, BCMBT_ECHO_HANDLE },   /* LE Remote Conn Param Request Reply */
    { OP(0x08, 0x0021), 2, BCMBT_ECHO_HANDLE },
    { OP(0x08, 0x001F), 2, BCMBT_ECHO_NONE },     /* LE Test End: packet count (0.0.16.0) */
    { OP(0x08, 0x0022), 2, BCMBT_ECHO_HANDLE },   /* LE Set Data Length */
    { OP(0x08, 0x002B), 6, BCMBT_ECHO_NONE },     /* LE Read Peer Resolvable Address: RPA (zeros, 0.0.16.0) */
    { OP(0x08, 0x002C), 6, BCMBT_ECHO_NONE },     /* LE Read Local Resolvable Address */
    { OP(0x08, 0x0030), 4, BCMBT_ECHO_HANDLE },   /* LE Read PHY: handle, tx, rx */
    { OP(0x08, 0x0036), 1, BCMBT_ECHO_NONE },     /* LE Set Ext Adv Parameters: selected tx power */
    { OP(0x08, 0x003A), 2, BCMBT_ECHO_NONE },     /* LE Read Maximum Advertising Data Length (0.0.16.0) */
    { OP(0x08, 0x003B), 1, BCMBT_ECHO_NONE },     /* LE Read Number of Supported Advertising Sets */
    { OP(0x08, 0x004B), 2, BCMBT_ECHO_NONE },     /* LE Read Transmit Power: min, max */
};

int bcmbt_policy_refusal_layout(uint16_t op, uint8_t *extra, uint8_t *echo)
{
    size_t i;
    *extra = 0;
    *echo = BCMBT_ECHO_NONE;
    if (bcmbt_policy_refusal_is_status(op))
        return 1;
    for (i = 0; i < sizeof(ret_tab) / sizeof(ret_tab[0]); i++) {
        if (ret_tab[i].op == op) {
            *extra = ret_tab[i].extra;
            *echo = ret_tab[i].echo;
            break;
        }
    }
    return 0;
}

static int synth(const uint8_t *cmd, size_t cmd_len, uint16_t opcode, uint8_t ncmd, uint8_t *resp,
                 size_t cap, size_t *len)
{
    uint8_t extra, echo;
    size_t n, have;
    if (!resp || !len || cap < 6)
        return BCMBT_E_INVAL;
    if (bcmbt_policy_refusal_layout(opcode, &extra, &echo)) {
        resp[0] = 0x0f; resp[1] = 4; resp[2] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED; resp[3] = ncmd;
        bcmbt_put16(resp + 4, opcode);
        *len = 6;
        return 0;
    }
    if (cap < 6u + extra)
        return BCMBT_E_INVAL;
    resp[0] = 0x0e; resp[1] = (uint8_t)(4u + extra); resp[2] = ncmd;
    bcmbt_put16(resp + 3, opcode);
    resp[5] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED;
    memset(resp + 6, 0, extra);
    n = echo == BCMBT_ECHO_HANDLE ? 2u : echo == BCMBT_ECHO_BDADDR ? 6u : 0u;
    have = cmd_len > 3u ? cmd_len - 3u : 0u;
    if (n && have >= n)
        memcpy(resp + 6, cmd + 3, n);   /* the command's own handle / address */
    *len = 6u + extra;
    return 0;
}

void bcmbt_policy_init(bcmbt_policy *p, bcmbt_policy_mode mode, int passive_scan_allowed)
{
    memset(p, 0, sizeof(*p));
    p->mode = mode;
    p->passive_scan_allowed = passive_scan_allowed ? 1u : 0u;
    p->ncmd_last = 1;   /* the stack starts after setup with the controller idle */
}

/* LE Set Extended Scan Parameters: own_addr(1) filter(1) phys(1), then per set PHY:
 * type(1) interval(2) window(2).  Returns 1 active, 0 passive, -1 malformed. */
static int ext_scan_active(const uint8_t *pr, size_t plen)
{
    size_t i, n = 0;
    if (plen < 3)
        return -1;
    for (i = 0; i < 8; i++)
        n += (pr[2] >> i) & 1u;
    if (n == 0 || plen != 3u + 5u * n)
        return -1;
    for (i = 0; i < n; i++)
        if (pr[3 + 5 * i] != 0)
            return 1;
    return 0;
}

static void pend(uint8_t *n, uint8_t *act, int active)
{
    if (*n != 0xffu)
        (*n)++;
    if (active)
        *act = 1;
}

static void confirm(uint8_t *known, uint8_t *act, uint8_t *n, uint8_t *pact, uint8_t status)
{
    if (status == 0) {
        /* a completion nobody admitted (n == 0) leaves the type unknown */
        *known = *n != 0;
        *act = *n != 0 ? *pact : 0;
    }
    if (*n != 0 && --(*n) == 0)
        *pact = 0;
}

void bcmbt_policy_event(bcmbt_policy *p, const uint8_t *ev, size_t len)
{
    bcmbt_cmd_status s;
    if (!p || !ev)
        return;
    /* receipts (0.0.14.0, B7-mouse reconnection and LE PHY questions); counts only */
    if (len >= 3 && (size_t)ev[1] + 2u == len) {
        if (ev[0] == 0x04 && len == 12)                       /* Connection Request */
            p->diag.conn_req[ev[11] < 3u ? ev[11] : 3u]++;
        else if (ev[0] == 0x03 && len == 13 && ev[2] == 0)    /* Connection Complete, ok */
            p->diag.conn_complete_ok++;
        else if (ev[0] == 0x3e && (ev[2] == 0x01 || ev[2] == 0x0a) && len >= 4 && ev[3] == 0)
            p->diag.le_conn_complete_ok++;                    /* LE (Enhanced) Conn. Complete */
        else if (ev[0] == 0x3e && ev[2] == 0x0d)
            p->diag.le_ext_adv_reports++;                     /* LE Extended Advertising Report */
        else if (ev[0] == 0x14 && len == 8)                   /* Mode Change: 0 active, 2 sniff */
            p->diag.mode_change[ev[5] < 3u ? ev[5] : 3u]++;
    }
    /* Connection Request / (Synchronous) Connection Complete: pending-connection table */
    if (bcmbt_conn_event(&p->conn, ev, len))
        return;
    if (bcmbt_hci_parse_cmd_event(ev, len, &s) != 1)
        return;
    /* every Command Complete/Status (opcode 0 included) carries the controller's credit */
    p->ncmd_last = s.ncmd;
    p->sent_since = 0;
    p->ev_gen++;
    /* only a Command Complete carrying a status byte confirms; a Command Status can only
     * report a failure (it ends that pending command, the recorded type stays) */
    if (s.is_complete ? len < 6 : s.status == 0)
        return;
    if (s.opcode == OP(0x08, 0x000B))
        confirm(&p->legacy_known, &p->legacy_active, &p->legacy_pend_n, &p->legacy_pend_active, s.status);
    else if (s.opcode == OP(0x08, 0x0041))
        confirm(&p->ext_known, &p->ext_active, &p->ext_pend_n, &p->ext_pend_active, s.status);
}

static const bcmbt_allow *find_in(const bcmbt_allow *l, size_t n, uint16_t op)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (l[i].opcode == op)
            return &l[i];
    return NULL;
}

/* Tiers are cumulative: HOST includes PAIRING includes DISCOVERY includes RECEIVE_ONLY. */
static int at_least_pairing(bcmbt_policy_mode m)
{
    return m == BCMBT_POLICY_PAIRING || m == BCMBT_POLICY_HOST;
}

static const bcmbt_allow *lookup(bcmbt_policy_mode mode, uint16_t op)
{
    const bcmbt_allow *a = find_in(allow, NELEM(allow), op);
    if (!a && (mode == BCMBT_POLICY_DISCOVERY || at_least_pairing(mode)))
        a = find_in(allow_discovery, NELEM(allow_discovery), op);
    if (!a && at_least_pairing(mode))
        a = find_in(allow_pairing, NELEM(allow_pairing), op);
    if (!a && mode == BCMBT_POLICY_HOST)
        a = find_in(allow_host, NELEM(allow_host), op);
    return a;
}

static int scan_tier(const bcmbt_policy *p)
{
    return p->mode == BCMBT_POLICY_DISCOVERY || at_least_pairing(p->mode);
}

static int refuse(bcmbt_policy *p, uint16_t op, uint8_t *resp, size_t cap, size_t *len)
{
    p->refused++;
    return synth(p->cur_cmd, p->cur_len, op, bcmbt_policy_credit(p), resp, cap, len) == 0 ? 0 : BCMBT_E_INVAL;
}

/* Set_Event_Filter: Filter_Type 0x02 (connection setup) only with Auto_Accept_Flag 0x01 (do
 * not auto-accept) and an exact length per condition type (0x00 all: 3, 0x01 class of
 * device: 9, 0x02 address: 9); other filter types pass (clear, inquiry result). */
static int event_filter_ok(const uint8_t *pr, uint8_t plen)
{
    if (plen < 1)
        return 0;
    if (pr[0] != 0x02)
        return 1;
    if (plen < 2)
        return 0;
    if (!((pr[1] == 0x00 && plen == 3) || ((pr[1] == 0x01 || pr[1] == 0x02) && plen == 9)))
        return 0;
    return pr[plen - 1] == 0x01;
}

static int check_inner(bcmbt_policy *p, const uint8_t *cmd, size_t len,
                       uint8_t *resp, size_t cap, size_t *resp_len)
{
    const bcmbt_allow *a;
    const uint8_t *pr;
    uint16_t op;
    uint8_t plen;
    int r;

    if (!p || !cmd || !resp_len || len < 2)
        return BCMBT_E_INVAL;
    *resp_len = 0;
    op = bcmbt_get16(cmd);
    if (len < 3 || (size_t)cmd[2] + 3u != len)
        return p->mode == BCMBT_POLICY_OPEN ? BCMBT_E_INVAL : refuse(p, op, resp, cap, resp_len);
    plen = cmd[2];
    pr = cmd + 3;

    /* scan type: an admitted parameter command only becomes pending; the controller's
     * Command Complete (bcmbt_policy_event) confirms it.  Tracked in both modes. */
    if (op == OP(0x08, 0x0041)) {
        r = ext_scan_active(pr, plen);
        if (r < 0) {
            if (p->mode != BCMBT_POLICY_OPEN)
                return refuse(p, op, resp, cap, resp_len);
        } else {
            pend(&p->ext_pend_n, &p->ext_pend_active, r);
        }
    } else if (op == OP(0x08, 0x000B) && plen == 7) {
        pend(&p->legacy_pend_n, &p->legacy_pend_active, pr[0] != 0);
    } else if (op == OP(0x03, 0x0003)) {
        /* Reset returns the scan parameters to the controller default: unknown again */
        p->legacy_known = p->legacy_active = p->legacy_pend_n = p->legacy_pend_active = 0;
        p->ext_known = p->ext_active = p->ext_pend_n = p->ext_pend_active = 0;
    }
    if (p->mode == BCMBT_POLICY_OPEN)
        return 1;

    /* receipt: which Write_Scan_Enable values the stack asks for (0 none, 1 inquiry scan,
     * 2 page scan, 3 both), admitted or not */
    if (op == OP(0x03, 0x001A) && plen == 1 && pr[0] < 4u)
        p->scan_en_req[pr[0]]++;
    a = lookup(p->mode, op);
    if (!a)
        return refuse(p, op, resp, cap, resp_len);   /* default deny, vendor range included */
    switch (a->rule) {
    case BCMBT_ALLOW:
    case BCMBT_ALLOW_LE_XSCAN_PRM:
        return 1;
    case BCMBT_ALLOW_LE_SCAN_PRM:
        return plen == 7 ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_EVENT_FILTER:
        return event_filter_ok(pr, plen) ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_ACCEPT_ACL:
        return (plen == 7 && bcmbt_conn_accept_ok(&p->conn, pr)) ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_SCAN_OFF:
        /* 0 = no scan; PAIRING also 2 = page scan only (connectable, not discoverable);
         * HOST any of 0-3 (1/3 = inquiry scan: discoverable) */
        return (plen == 1 && (pr[0] == 0 || (p->mode == BCMBT_POLICY_PAIRING && pr[0] == 2) ||
                              (p->mode == BCMBT_POLICY_HOST && pr[0] <= 3)))
                   ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_LE_SCAN_EN:
        /* DISCOVERY/PAIRING allow an active scan, so any scan type may be enabled */
        if (plen == 2 && (pr[0] == 0 || scan_tier(p) ||
                          (p->passive_scan_allowed && p->legacy_known && !p->legacy_active)))
            return 1;
        return refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_LE_XSCAN_EN:
        if (plen == 6 && (pr[0] == 0 || scan_tier(p) ||
                          (p->passive_scan_allowed && p->ext_known && !p->ext_active)))
            return 1;
        return refuse(p, op, resp, cap, resp_len);
    default:
        return refuse(p, op, resp, cap, resp_len);
    }
}

int bcmbt_policy_check(bcmbt_policy *p, const uint8_t *cmd, size_t len,
                       uint8_t *resp, size_t cap, size_t *resp_len)
{
    int r;
    if (!p)
        return BCMBT_E_INVAL;
    p->cur_cmd = cmd;      /* for refuse(): handle / address echo */
    p->cur_len = len;
    r = check_inner(p, cmd, len, resp, cap, resp_len);
    p->cur_cmd = NULL;
    p->cur_len = 0;
    if (r != 1)
        return r;
    if (p->sent_since != 0xffu && bcmbt_get16(cmd) != OP(0x03, 0x0035))
        p->sent_since++;   /* one more command holding a controller credit (0x0C35 holds none) */
    /* receipts: admitted Accept, and LE commands that ask for the Coded PHY (bit 2), which
     * Linux marks broken on the 4378 (layouts UNVERIFIED recall: 2041 Scanning_PHYs at
     * param 2, 2043 Initiating_PHYs at param 9, 2031 TX/RX at 1/2, 2032 TX/RX at 3/4) */
    {
        uint16_t op = bcmbt_get16(cmd);
        const uint8_t *pr = cmd + 3;
        size_t plen = len - 3u;
        if (op == OP(0x01, 0x0009))
            p->diag.accept_admitted++;
        else if (op == OP(0x08, 0x0041) && plen >= 3 && (pr[2] & 0x04u))
            p->diag.le_coded_asked++;
        else if (op == OP(0x08, 0x0043) && plen >= 10 && (pr[9] & 0x04u))
            p->diag.le_coded_asked++;
        else if (op == OP(0x08, 0x0031) && plen >= 3 && ((pr[1] | pr[2]) & 0x04u))
            p->diag.le_coded_asked++;
        else if (op == OP(0x08, 0x0032) && plen >= 5 && ((pr[3] | pr[4]) & 0x04u))
            p->diag.le_coded_asked++;
        if (op == OP(0x08, 0x0041) || op == OP(0x08, 0x0042) || op == OP(0x08, 0x0043))
            p->diag.le_ext_cmds++;
    }
    /* admitted commands that end a pending connection request or all of them */
    if (bcmbt_get16(cmd) == OP(0x01, 0x000A) && len == 10)
        bcmbt_conn_clear(&p->conn, cmd + 3);
    else if (bcmbt_get16(cmd) == OP(0x03, 0x0003))
        bcmbt_conn_clear_all(&p->conn);
    return r;
}

uint32_t bcmbt_policy_credit_epoch(const bcmbt_policy *p)
{
    return p->ev_gen;
}

void bcmbt_policy_send_failed(bcmbt_policy *p, uint32_t epoch)
{
    /* same epoch: sent_since still counts this command, take exactly it back; a newer
     * credit event already reset the count without it */
    if (epoch == p->ev_gen && p->sent_since != 0 && p->sent_since != 0xffu)
        p->sent_since--;
}

void bcmbt_policy_power_reset(bcmbt_policy *p)
{
    bcmbt_conn_clear_all(&p->conn);
    p->ncmd_last = 1;
    p->sent_since = 0;
    p->ev_gen++;
}
